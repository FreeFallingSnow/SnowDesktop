#include "app/app.h"
#include "common/utils.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_item_reference_migration.h"
#include "dock/dock_drop_model.h"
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

    constexpr std::uint64_t checkIntervalMs = 10000;
    const auto now = GetTickCount64();
    if (now < nextDesktopContentCheck_) return;
    nextDesktopContentCheck_ = now + checkIntervalMs;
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
    const auto rebind = [this](const std::wstring& oldKey, const std::wstring& newKey) {
        if (oldKey == newKey) return;
        snowdesktop::desktop_item_reference_migration::MigrateReferences(widgets_, dockEntries_, oldKey, newKey);
        if (auto record = layoutRecords_.extract(oldKey); record)
        {
            record.key() = newKey;
            layoutRecords_.insert(std::move(record));
        }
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
        rebind(item.layoutKey, key);
        item.layoutKey = key;
        recovered = true;
    }
    if (recovered)
    {
        RefreshDesktopItemIndexCache();
        RefreshCollectedKeysCache();
        LayoutItems();
        RequestLayoutSave();
    }

    const auto actualPath = [this](const std::wstring& key) -> std::wstring {
        const auto index = FindItemIndexByKey(key);
        return index < items_.size() && !items_[index].parsingName.empty() ? items_[index].parsingName : key;
    };

    std::unordered_set<std::wstring> mapped;
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem && entry.keepOnDesktop)
            mapped.insert(ToUpperInvariant(actualPath(entry.reference)));
    for (const auto& widget : widgets_)
        if (widget.type == DesktopWidgetType::FolderMapping)
        {
            mapped.insert(ToUpperInvariant(actualPath(widget.sourceDesktopItemKey)));
            mapped.insert(ToUpperInvariant(widget.sourceFolderPath));
        }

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

    std::unordered_set<std::wstring> known = mapped;
    for (const auto& entry : layoutRecords_) known.insert(ToUpperInvariant(actualPath(entry.first)));
    std::unordered_set<std::wstring> visited;
    std::vector<ContentMove> moves;
    const auto consider = [&](const std::wstring& key) {
        const fs::path path = actualPath(key);
        const auto actualKey = ToUpperInvariant(path.wstring());
        if (!visited.insert(actualKey).second || mapped.contains(actualKey) || !path.has_filename()) return;
        const bool stored = contentDirectory::IsTopLevelFile(storageDirectory, path);
        const bool belongsInStorage = enabled && dockOwned.contains(actualKey);
        if (stored == belongsInStorage) return;
        if (!stored && !inWindowsDesktop(path)) return;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        moves.push_back({key, path, belongsInStorage ? storageDirectory : desktop, belongsInStorage});
    };
    for (const auto& key : references)
    {
        known.insert(ToUpperInvariant(actualPath(key)));
        consider(key);
    }
    for (const auto& entry : layoutRecords_)
        if (contentDirectory::IsTopLevelFile(storageDirectory, actualPath(entry.first)))
            consider(entry.first);

    // The merged desktop already has the files from both roots. Give newly
    // discovered storage entries their own Dock slot when room is available.
    if (enabled && !mapped.contains(ToUpperInvariant(storageDirectory.wstring())))
    {
        std::vector<std::wstring> unassigned;
        const auto hasCapacity = DockDropServices().capacity;
        for (const auto& item : items_)
        {
            const auto& path = item.parsingName;
            if (!contentDirectory::IsTopLevelFile(storageDirectory, path) ||
                known.contains(ToUpperInvariant(path)) ||
                snowdesktop::shell_item_visibility::IsAlwaysHidden(path)) continue;
            if (!hasCapacity(unassigned.size() + 1)) break;
            unassigned.push_back(path);
        }
        if (AddMaterializedItemsToDock(unassigned, dockEntries_.size()))
        {
            ApplyPageMapping();
            LayoutItems();
            RequestLayoutSave();
        }
    }

    if (moves.empty()) return;
    struct Batch
    {
        int finished = 0;
        int total = 0;
    };
    auto batch = std::make_shared<Batch>();
    batch->total = static_cast<int>(moves.size());
    dockContentMigrationInFlight_ = true;
    if (settingsController_)
        settingsController_->SetDesktopContentMigrationStatus({0, batch->total, true, false, moves.front().storing});

    std::unordered_set<std::wstring> destinations;
    for (const auto& move : moves)
    {
        snowdesktop::ShellFileOperationRequest request;
        request.backgroundMaintenance = true;
        request.result = std::make_shared<snowdesktop::ShellFileOperationResult>();
        const auto destination = move.directory / move.source.filename();
        const bool collision = !destinations.insert(ToUpperInvariant(destination.wstring())).second ||
            GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES;
        const auto name = collision ? contentDirectory::CollisionName(move.source, ToUpperInvariant(move.source.wstring()))
            : fs::path{};
        request.steps.push_back({FO_MOVE, {move.source.wstring()}, move.directory.wstring(),
            static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_RENAMEONCOLLISION),
            {}, name.wstring()});

        auto finish = [this, batch, result = request.result, move, rebind](bool) {
            for (const auto& output : result->outputs)
            {
                if (!PathsEqualInsensitive(output.source, move.source.wstring()) || output.destination.empty()) continue;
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
                rebind(oldKey, newKey);
                RefreshDesktopItemIndexCache();
                RefreshCollectedKeysCache();
                LayoutItems();
                InvalidateDragStaticScene();
                InvalidateDockContainers();
                RequestLayoutSave();
            }

            if (++batch->finished == batch->total)
            {
                dockContentMigrationInFlight_ = false;
                if (settingsController_) settingsController_->SetDesktopContentMigrationStatus({});
                RequestShellRefresh();
            }
            else if (settingsController_)
                settingsController_->SetDesktopContentMigrationStatus({
                    batch->finished, batch->total, true, false, move.storing});
        };
        if (!QueueShellFileOperation(std::move(request), finish)) finish(false);
    }
}
