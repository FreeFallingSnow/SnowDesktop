#include "app/app.h"
#include "common/utils.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_item_reference_migration.h"
#include "diagnostics/performance_trace.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"
#include "shell/shell_item_visibility.h"

#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace
{
namespace fs = std::filesystem;
namespace contentDirectory = snowdesktop::desktop_content_directory;

struct ContentMove
{
    std::wstring key;
    fs::path source;
    fs::path directory;
    bool storing = false;
    std::wstring destinationName{};
};
}

bool DesktopApp::IsStoredDesktopContentPath(const std::wstring& path) const
{
    return contentDirectory::IsTopLevelFile(
        contentDirectory::Directory(generalSettings_.dockContentStorageDirectory), path);
}

void DesktopApp::ContinueDockContentMigration()
{
    if (exitRequested_ || dockContentMigrationInFlight_ || !desktopItemsReady_ || layoutReload_.Pending() ||
        mouseDown_ || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        renameController_.IsActive() || shellFileOperationInFlight_ != 0 || HasActiveContextMenuSession()) return;

    const auto now = GetTickCount64();
    if (now < nextDesktopContentCheck_) return;
    // The existing desktop watchdog has no maintenance work while this
    // deadline is inactive. Events or an incomplete move can arm it again.
    nextDesktopContentCheck_ = UINT64_MAX;
    snowdesktop::performance::Scope trace("shared.maintenance", "desktop_content");
    const auto scheduleRetry = [this] {
        constexpr std::uint64_t retryDelayMs = 10000;
        nextDesktopContentCheck_ = std::min(nextDesktopContentCheck_,
            static_cast<std::uint64_t>(GetTickCount64()) + retryDelayMs);
    };
    const bool enabled = generalSettings_.dockContentStorageEnabled;
    const fs::path desktop = snowdesktop::desktop_source::Directory();
    const auto configured = generalSettings_.dockContentStorageDirectory;
    if (desktop.empty()) return;
    const fs::path storageDirectory = contentDirectory::Directory(configured);
    if (storageDirectory.empty() || !contentDirectory::ValidDirectory(storageDirectory.wstring())) return;
    if (enabled && GetFileAttributesW(storageDirectory.c_str()) == INVALID_FILE_ATTRIBUTES &&
        !contentDirectory::PrepareDirectory(configured).empty())
        SyncFolderChangeNotifications();
    const auto desktops = snowdesktop::debug_profile::Enabled()
        ? std::vector<fs::path>{desktop} : snowdesktop::desktop_source::SystemDesktops();

    const auto inWindowsDesktop = [&](const fs::path& path) {
        return std::ranges::any_of(desktops, [&](const auto& root) {
            return contentDirectory::IsTopLevelFile(root, path);
        });
    };
    const auto rebind = [this](const std::wstring& oldKey, const std::wstring& destination) {
        namespace migration = snowdesktop::desktop_item_reference_migration;
        const auto newKey = ToUpperInvariant(destination);
        if (oldKey == newKey) return;
        migration::MigrateReferences(widgets_, dockEntries_, oldKey, newKey);
        if (auto record = layoutRecords_.extract(oldKey); record)
        {
            record.key() = newKey;
            layoutRecords_.insert(std::move(record));
        }
        bool mappingChanged = false;
        const auto rebindMapping = [&](DesktopWidget& widget) {
            mappingChanged |= migration::MigrateFolderMappingSource(widget, oldKey, destination);
        };
        for (auto& widget : widgets_) rebindMapping(widget);
        if (dockFolderPopupOpen_) rebindMapping(dockFolderPopupWidget_);
        if (folderPreview_ && folderPreview_->folderHome) rebindMapping(folderPreview_->folderHome->data);
        for (auto& [host, preview] : inactiveInlineFolderPreviews_) rebindMapping(preview.model.data);
        if (mappingChanged) SyncFolderChangeNotifications();
    };

    // A refresh may have found a referenced file in the other physical root.
    // Persist its ordinary placement with the live path when both agree.
    bool recovered = false;
    for (auto& item : items_)
    {
        const auto key = ToUpperInvariant(item.parsingName);
        if (item.layoutKey == key || FindItemIndexByKey(key) < items_.size()) continue;
        const bool savedInStorage = contentDirectory::IsTopLevelFile(storageDirectory, item.layoutKey);
        const bool liveInStorage = contentDirectory::IsTopLevelFile(storageDirectory, item.parsingName);
        if ((!savedInStorage || !inWindowsDesktop(item.parsingName)) &&
            (!liveInStorage || !inWindowsDesktop(item.layoutKey))) continue;
        rebind(item.layoutKey, item.parsingName);
        item.layoutKey = key;
        recovered = true;
    }
    if (recovered)
    {
        RefreshDesktopItemIndexCache();
        RefreshCollectedKeysCache();
        LayoutItems();
        RequestLayoutSave();
        nextDesktopContentCheck_ = UINT64_MAX;
    }

    const auto actualPath = [this](const std::wstring& key) -> std::wstring {
        const auto index = FindItemIndexByKey(key);
        return index < items_.size() && !items_[index].parsingName.empty() ? items_[index].parsingName : key;
    };

    // A mapping provides another route to an item. Only an actual placement
    // in Dock or one of its storage components gives it Dock ownership.
    std::unordered_set<std::wstring> dockOwned;
    std::vector<std::wstring> references;
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem)
        {
            references.push_back(entry.reference);
            if (!entry.keepOnDesktop) dockOwned.insert(ToUpperInvariant(actualPath(entry.reference)));
        }
    for (const auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::Collection && widget.type != DesktopWidgetType::FileCategories) continue;
        references.insert(references.end(), widget.itemKeys.begin(), widget.itemKeys.end());
        if (IsDockContentWidget(widget))
            for (const auto& key : widget.itemKeys) dockOwned.insert(ToUpperInvariant(actualPath(key)));
    }

    std::unordered_set<std::wstring> visited;
    std::vector<ContentMove> moves;
    bool needsRetry = false;
    const auto consider = [&](const std::wstring& key) {
        const fs::path path = actualPath(key);
        const auto actualKey = ToUpperInvariant(path.wstring());
        if (!visited.insert(actualKey).second || !path.has_filename()) return;
        const bool stored = contentDirectory::IsTopLevelFile(storageDirectory, path);
        const bool collectedInDock = dockOwned.contains(actualKey);
        const bool belongsInStorage = enabled && collectedInDock;
        if (stored == belongsInStorage) return;
        if (!stored && !inWindowsDesktop(path)) return;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD error = GetLastError();
            needsRetry |= error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
            return;
        }
        moves.push_back({key, path, belongsInStorage ? storageDirectory : desktop, belongsInStorage});
    };
    for (const auto& key : references)
        consider(key);
    for (const auto& entry : layoutRecords_)
        if (contentDirectory::IsTopLevelFile(storageDirectory, actualPath(entry.first)))
            consider(entry.first);

    // A desktop grid record remembers where an icon is shown. The file itself
    // supplies the path, and only the existing Dock/component references own it.
    for (const auto& item : items_)
        if (contentDirectory::IsTopLevelFile(storageDirectory, item.parsingName) &&
            !snowdesktop::shell_item_visibility::IsAlwaysHidden(item.parsingName))
            consider(item.layoutKey);

    // Plan every name before queuing the first move. Existing files stay in
    // place, and queued moves cannot claim each other's names.
    std::unordered_set<std::wstring> destinations;
    for (auto& move : moves)
    {
        const auto sourceKey = ToUpperInvariant(move.source.wstring());
        for (unsigned occurrence = 0; occurrence < 10000; ++occurrence)
        {
            const auto name = occurrence == 0 ? move.source.filename() :
                contentDirectory::CollisionName(move.source, sourceKey, occurrence);
            const auto target = move.directory / name;
            const auto key = ToUpperInvariant(target.wstring());
            if (destinations.contains(key) || GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
                continue;
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) break;
            destinations.insert(key);
            move.destinationName = name.wstring();
            break;
        }
        needsRetry |= move.destinationName.empty();
    }
    std::erase_if(moves, [](const auto& move) { return move.destinationName.empty(); });

    if (moves.empty())
    {
        if (needsRetry) scheduleRetry();
        return;
    }
    struct Batch
    {
        int finished = 0;
        int total = 0;
        bool needsRetry = false;
        bool moved = false;
    };
    auto batch = std::make_shared<Batch>();
    batch->total = static_cast<int>(moves.size());
    batch->needsRetry = needsRetry;
    dockContentMigrationInFlight_ = true;
    if (settingsController_)
        settingsController_->SetDesktopContentMigrationStatus({0, batch->total, true, false, moves.front().storing});

    for (const auto& move : moves)
    {
        snowdesktop::ShellFileOperationRequest request;
        request.backgroundMaintenance = true;
        request.result = std::make_shared<snowdesktop::ShellFileOperationResult>();
        // Keep the Shell's no-overwrite collision behavior if another process
        // creates the chosen name after planning and before the move runs.
        request.steps.push_back({FO_MOVE, {move.source.wstring()}, move.directory.wstring(),
            static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_RENAMEONCOLLISION),
            {}, move.destinationName});

        auto finish = [this, batch, result = request.result, move, rebind, scheduleRetry](bool) {
            bool moved = false;
            for (const auto& output : result->outputs)
            {
                if (!PathsEqualInsensitive(output.source, move.source.wstring()) || output.destination.empty()) continue;
                moved = true;
                const auto oldKey = ToUpperInvariant(move.key);
                const auto newKey = ToUpperInvariant(output.destination);
                snowdesktop::shell_refresh::Request read;
                read.referencedFiles.push_back(output.destination);
                snowdesktop::shell_refresh::Snapshot snapshot;
                snowdesktop::shell_refresh::ReadReferencedFiles(read, snapshot);
                if (snapshot.desktopItems.empty()) continue;

                auto& replacement = snapshot.desktopItems.front();
                const auto index = FindItemIndexByKey(oldKey);
                if (index < items_.size())
                {
                    auto& item = items_[index];
                    item.layoutKey = newKey;
                    item.parsingName = std::move(replacement.parsingName);
                    item.name = std::move(replacement.name);
                    item.absolutePidl = std::move(replacement.absolutePidl);
                    item.childPidl = std::move(replacement.childPidl);
                }
                else items_.push_back(std::move(replacement));
                rebind(oldKey, output.destination);
                RefreshDesktopItemIndexCache();
                RefreshCollectedKeysCache();
                LayoutItems();
                InvalidateDragStaticScene();
                InvalidateDockContainers();
                RequestLayoutSave();
            }

            batch->moved |= moved;
            batch->needsRetry |= !moved;
            if (++batch->finished == batch->total)
            {
                dockContentMigrationInFlight_ = false;
                if (settingsController_) settingsController_->SetDesktopContentMigrationStatus({});
                if (batch->needsRetry) scheduleRetry();
                if (batch->moved) RequestShellRefresh();
            }
            else if (settingsController_)
                settingsController_->SetDesktopContentMigrationStatus({
                    batch->finished, batch->total, true, false, move.storing});
        };
        if (!QueueShellFileOperation(std::move(request), finish)) finish(false);
    }
}
