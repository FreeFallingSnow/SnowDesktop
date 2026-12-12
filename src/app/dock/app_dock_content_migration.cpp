#include "app/app.h"
#include "common/utils.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_content_identity.h"
#include "desktop/desktop_item_reference_migration.h"
#include "desktop/desktop_membership_recovery.h"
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

std::wstring DesktopApp::ActiveDesktopContentDirectory() const
{
    if (!generalSettings_.dockContentStorageEnabled) return desktopContentManagedDirectory_;
    return contentDirectory::Directory(generalSettings_.dockContentStorageDirectory);
}

bool DesktopApp::UpdateDesktopContentAddress(const std::wstring& oldKey, const std::wstring& destination)
{
    if (oldKey.empty() || destination.empty()) return false;
    const auto newKey = ToUpperInvariant(destination);
    if (oldKey != newKey)
    {
        if (auto identity = desktopContentFileIdentities_.extract(oldKey); identity)
            desktopContentFileIdentities_.insert_or_assign(newKey, std::move(identity.mapped()));
        if (auto record = layoutRecords_.extract(oldKey); record)
            layoutRecords_.insert_or_assign(newKey, std::move(record.mapped()));
    }
    return MigrateQuickNavigationDesktopFavorite(oldKey, destination);
}

void DesktopApp::FollowDesktopFileMoves(const snowdesktop::ShellFileOperationResult& result)
{
    const auto roots = contentDirectory::DesktopRoots(ActiveDesktopContentDirectory());
    for (const auto& output : result.outputs)
    {
        if (output.referencesSource || PathsEqualInsensitive(output.source, output.destination) ||
            !contentDirectory::IsDesktopFile(roots, output.source) ||
            !contentDirectory::IsDesktopFile(roots, output.destination)) continue;
        RebindDesktopContentPath(ToUpperInvariant(output.source), output.destination);
    }
}

void DesktopApp::RebindDesktopContentPath(const std::wstring& oldKey, const std::wstring& destination)
{
    namespace migration = snowdesktop::desktop_item_reference_migration;
    const auto newKey = ToUpperInvariant(destination);
    if (oldKey == newKey) return;
    migration::MigrateReferences(widgets_, dockEntries_, oldKey, newKey);
    bool mappingChanged = false;
    const auto rebindMapping = [&](DesktopWidget& widget) {
        mappingChanged |= migration::MigrateFolderMappingSource(widget, oldKey, destination);
    };
    for (auto& widget : widgets_) rebindMapping(widget);
    if (dockFolderPopupOpen_) rebindMapping(dockFolderPopupWidget_);
    if (folderPreview_ && folderPreview_->folderHome) rebindMapping(folderPreview_->folderHome->data);
    for (auto& [host, preview] : inactiveInlineFolderPreviews_) rebindMapping(preview.model.data);
    if (mappingChanged) SyncFolderChangeNotifications();
    if (UpdateDesktopContentAddress(oldKey, destination))
        NotifyQuickNavigationFavoritesChanged();
    // Moving across volumes can change the file ID.
    auto identity = snowdesktop::desktop_content_identity::Read(destination);
    if (identity.empty()) desktopContentFileIdentities_.erase(newKey);
    else desktopContentFileIdentities_.insert_or_assign(newKey, std::move(identity));
}

bool DesktopApp::RecoverDesktopContentReferences(bool completeRead)
{
    if (desktopContentFileIdentities_.empty() || dockContentMigrationInFlight_) return false;
    const fs::path storage = ActiveDesktopContentDirectory();
    if (storage.empty()) return false;
    const auto desktops = contentDirectory::DesktopRoots();
    const auto inScope = [&](const fs::path& path) {
        return contentDirectory::IsTopLevelFile(storage, path) || contentDirectory::IsDesktopFile(desktops, path);
    };

    std::unordered_map<std::wstring, std::string> actual;
    std::unordered_map<std::string, std::wstring> candidates;
    for (const auto& [key, expected] : desktopContentFileIdentities_)
    {
        if (!inScope(key)) continue;
        auto identity = snowdesktop::desktop_content_identity::Read(key);
        if (identity == expected) continue;
        candidates.try_emplace(expected);
        actual.try_emplace(key, std::move(identity));
    }
    if (actual.empty()) return false;

    // Check the observed items only when a tracked path no longer identifies
    // its original file. Hard links can give two candidates the same ID.
    std::unordered_set<std::string> ambiguous;
    for (const auto& item : items_)
    {
        if (!inScope(item.parsingName)) continue;
        const auto identity = snowdesktop::desktop_content_identity::Read(item.parsingName);
        const auto candidate = candidates.find(identity);
        if (candidate == candidates.end()) continue;
        auto& match = candidate->second;
        if (match.empty()) match = item.parsingName;
        else if (!PathsEqualInsensitive(match, item.parsingName)) ambiguous.insert(identity);
    }

    std::vector<std::pair<std::wstring, std::wstring>> recovered;
    std::vector<std::wstring> replaced;
    for (const auto& [key, current] : actual)
    {
        const auto& expected = desktopContentFileIdentities_.at(key);
        const auto& found = candidates.at(expected);
        if (!found.empty() && !ambiguous.contains(expected) &&
            !desktopContentFileIdentities_.contains(ToUpperInvariant(found)))
            recovered.emplace_back(key, found);
        else if (completeRead && !current.empty())
            replaced.push_back(key);
    }
    // A replacement remains available at its real path. The previous Dock
    // ownership is cleared only when the identity proves it is a different file.
    if (!replaced.empty())
    {
        for (auto& widget : widgets_)
            snowdesktop::desktop_membership_recovery::Forget(widget, replaced);
        std::erase_if(dockEntries_, [&](const DockEntry& entry) {
            return entry.type == DockEntryType::DesktopItem &&
                std::ranges::find(replaced, ToUpperInvariant(entry.reference)) != replaced.end();
        });
        for (const auto& key : replaced) desktopContentFileIdentities_.erase(key);
    }
    for (const auto& [key, path] : recovered) RebindDesktopContentPath(key, path);
    return !recovered.empty() || !replaced.empty();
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
    const fs::path storageDirectory = ActiveDesktopContentDirectory();
    if (storageDirectory.empty() || !contentDirectory::ValidDirectory(storageDirectory.wstring())) return;
    const bool returning = !enabled;
    const auto publishIdle = [this](bool locked) {
        if (!settingsController_) return;
        snowdesktop::DesktopContentMigrationStatus status;
        status.locationLocked = locked;
        settingsController_->SetDesktopContentMigrationStatus(status);
    };
    if (returning) publishIdle(true);
    const DWORD storageAttributes = GetFileAttributesW(storageDirectory.c_str());
    if (storageAttributes != INVALID_FILE_ATTRIBUTES &&
        (!(storageAttributes & FILE_ATTRIBUTE_DIRECTORY) || (storageAttributes & FILE_ATTRIBUTE_REPARSE_POINT)))
    {
        scheduleRetry();
        return;
    }
    if (enabled && storageAttributes == INVALID_FILE_ATTRIBUTES)
    {
        if (contentDirectory::PrepareDirectory(configured).empty())
        {
            scheduleRetry();
            return;
        }
        SyncFolderChangeNotifications();
    }
    if (enabled && !PathsEqualInsensitive(desktopContentManagedDirectory_, storageDirectory.wstring()))
    {
        const auto previous = std::exchange(desktopContentManagedDirectory_, storageDirectory.wstring());
        if (!SaveLayoutSlots(false))
        {
            desktopContentManagedDirectory_ = previous;
            scheduleRetry();
            return;
        }
    }
    const auto desktops = snowdesktop::debug_profile::Enabled()
        ? std::vector<fs::path>{desktop} : snowdesktop::desktop_source::SystemDesktops();

    const auto inWindowsDesktop = [&](const fs::path& path) {
        return std::ranges::any_of(desktops, [&](const auto& root) {
            return contentDirectory::IsTopLevelFile(root, path);
        });
    };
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

    if (returning)
    {
        // This also sees files that have no layout entry, including hidden
        // user files. A disabled, never-authorized directory is never scanned.
        std::error_code error;
        bool hasFiles = false;
        for (fs::directory_iterator entry(storageDirectory, error), end;
            !error && entry != end; entry.increment(error))
        {
            const auto path = entry->path().wstring();
            if (snowdesktop::shell_item_visibility::IsAlwaysHidden(path)) continue;
            hasFiles = true;
            consider(ToUpperInvariant(path));
        }
        if (error == std::errc::no_such_file_or_directory)
        {
            std::error_code parentError;
            if (fs::is_directory(storageDirectory.parent_path(), parentError)) error.clear();
        }
        needsRetry |= static_cast<bool>(error);
        if (!hasFiles && !needsRetry && moves.empty())
        {
            auto root = std::exchange(desktopContentManagedDirectory_, {});
            auto identities = std::exchange(desktopContentFileIdentities_, {});
            if (SaveLayoutSlots(false))
            {
                publishIdle(false);
                SyncFolderChangeNotifications();
            }
            else
            {
                desktopContentManagedDirectory_ = std::move(root);
                desktopContentFileIdentities_ = std::move(identities);
                scheduleRetry();
            }
            return;
        }
        if (hasFiles && moves.empty()) needsRetry = true;
    }

    // Plan every name before queuing the first move. Existing files stay in
    // place, and queued moves cannot claim each other's names.
    auto desktopRoots = desktops;
    desktopRoots.push_back(storageDirectory);
    std::unordered_set<std::wstring> destinations;
    for (auto& move : moves)
    {
        const auto sourceKey = ToUpperInvariant(move.source.wstring());
        for (unsigned occurrence = 0; occurrence < 10000; ++occurrence)
        {
            const auto name = occurrence == 0 ? move.source.filename() :
                contentDirectory::CollisionName(move.source, sourceKey, occurrence);
            const auto key = ToUpperInvariant(name.wstring());
            if (destinations.contains(key)) continue;
            bool conflict = false;
            bool unavailable = false;
            for (const auto& root : desktopRoots)
            {
                const auto candidate = root / name;
                if (PathsEqualInsensitive(move.source.wstring(), candidate.wstring())) continue;
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
                {
                    conflict = true;
                    break;
                }
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND &&
                    PathsEqualInsensitive(root.wstring(), move.directory.wstring()))
                {
                    unavailable = true;
                    break;
                }
            }
            if (unavailable) break;
            if (conflict) continue;
            destinations.insert(key);
            move.destinationName = name.wstring();
            break;
        }
        needsRetry |= move.destinationName.empty();
    }
    std::erase_if(moves, [](const auto& move) { return move.destinationName.empty(); });

    if (moves.empty())
    {
        for (auto& drop : std::exchange(nativeDesktopDrops_, {}))
        {
            std::erase_if(drop.paths, [&](const auto& path) { return !inWindowsDesktop(path); });
            PlaceNativeDropIcons(std::move(drop.paths), drop.screenPoint);
        }
        if (needsRetry) scheduleRetry();
        return;
    }
    std::vector<std::pair<std::wstring, std::string>> previousIdentities;
    for (const auto& move : moves)
    {
        const auto key = ToUpperInvariant(move.key);
        auto identity = snowdesktop::desktop_content_identity::Read(move.source.wstring());
        const auto previous = desktopContentFileIdentities_.find(key);
        if (!identity.empty() && (previous == desktopContentFileIdentities_.end() || previous->second != identity))
        {
            previousIdentities.emplace_back(key,
                previous == desktopContentFileIdentities_.end() ? std::string{} : previous->second);
            desktopContentFileIdentities_.insert_or_assign(key, std::move(identity));
        }
    }
    // An already tracked file can have a brand new owner (or none at all).
    // Persist that decision before moving, even when its file ID hasn't changed.
    if ((layoutSavePending_ || !previousIdentities.empty()) && !SaveLayoutSlots(false))
    {
        // Leave the source in place until we can save the ordinary layout
        // identity that will let us find it after an interruption.
        for (auto& [key, previous] : previousIdentities)
        {
            if (previous.empty()) desktopContentFileIdentities_.erase(key);
            else desktopContentFileIdentities_.insert_or_assign(key, std::move(previous));
        }
        nextDesktopContentCheck_ = UINT64_MAX;
        scheduleRetry();
        return;
    }
    nextDesktopContentCheck_ = UINT64_MAX;
    struct Batch
    {
        int finished = 0;
        int total = 0;
        bool needsRetry = false;
        bool moved = false;
        std::vector<NativeDesktopDrop> drops;
    };
    auto batch = std::make_shared<Batch>();
    batch->total = static_cast<int>(moves.size());
    batch->needsRetry = needsRetry;
    batch->drops = std::exchange(nativeDesktopDrops_, {});
    dockContentMigrationInFlight_ = true;
    if (settingsController_)
        settingsController_->SetDesktopContentMigrationStatus({0, batch->total, true, false, moves.front().storing, true});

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

        auto finish = [this, batch, result = request.result, move, scheduleRetry, publishIdle, returning](bool) {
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
                const auto index = FindItemIndexByKey(oldKey);
                if (index < items_.size())
                {
                    auto& item = items_[index];
                    item.layoutKey = newKey;
                    item.parsingName = output.destination;
                    item.absolutePidl.reset();
                    item.childPidl.reset();
                    if (!snapshot.desktopItems.empty())
                    {
                        auto& replacement = snapshot.desktopItems.front();
                        item.name = std::move(replacement.name);
                        item.absolutePidl = std::move(replacement.absolutePidl);
                        item.childPidl = std::move(replacement.childPidl);
                    }
                }
                else if (!snapshot.desktopItems.empty())
                    items_.push_back(std::move(snapshot.desktopItems.front()));
                RebindDesktopContentPath(oldKey, output.destination);
                for (auto& drop : batch->drops)
                    for (auto& path : drop.paths)
                        if (PathsEqualInsensitive(path, output.source)) path = output.destination;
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
                for (auto& drop : batch->drops)
                {
                    std::erase_if(drop.paths, [this](const auto& path) { return !CanPinExistingDesktopPaths({path}); });
                    PlaceNativeDropIcons(std::move(drop.paths), drop.screenPoint);
                }
                publishIdle(returning);
                if (batch->needsRetry) scheduleRetry();
                else nextDesktopContentCheck_ = 0; // Ownership may have changed while the Shell was moving files.
                if (batch->moved) RequestShellRefresh();
            }
            else if (settingsController_)
                settingsController_->SetDesktopContentMigrationStatus({
                    batch->finished, batch->total, true, false, move.storing, true});
        };
        if (!QueueShellFileOperation(std::move(request), finish)) finish(false);
    }
}
