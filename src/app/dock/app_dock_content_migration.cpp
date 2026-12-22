#include "app/app.h"
#include "common/utils.h"
#include "desktop/desktop_content_directory.h"
#include "desktop/desktop_content_duplicates.h"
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
namespace duplicates = snowdesktop::desktop_content_duplicates;

struct ContentMove
{
    std::wstring key;
    fs::path source;
    fs::path directory;
    bool storing = false;
    std::wstring destinationName{};
    std::shared_ptr<duplicates::Match> duplicate{};
};

// Constructed on the Shell STA after collision handling has resolved the
// actual name. Only owned PIDLs and value data cross to the UI thread.
struct ContentMoveMetadata
{
    std::optional<std::string> identity;
    std::optional<DesktopItem> item;
};

struct CheckedContent
{
    bool complete = false;
    std::unordered_set<std::wstring> deferred;
    std::vector<std::shared_ptr<duplicates::Match>> matches;
};

CheckedContent CheckContent(std::vector<duplicates::Candidate> candidates)
{
    CheckedContent result;
    std::unordered_set<std::wstring> handled;
    std::ranges::stable_sort(candidates, std::greater{}, &duplicates::Candidate::publicDesktop);
    for (auto& candidate : candidates)
    {
        if (handled.contains(candidate.stored))
        {
            if (result.deferred.contains(ToUpperInvariant(candidate.stored)))
                result.deferred.insert(ToUpperInvariant(candidate.desktop));
            continue;
        }
        auto match = std::make_shared<duplicates::Match>(std::move(candidate));
        const auto comparison = match->Compare();
        if (comparison == duplicates::Comparison::Different) continue;
        handled.insert(match->candidate.stored);
        if (comparison == duplicates::Comparison::Identical)
            result.matches.push_back(std::move(match));
        else
        {
            result.deferred.insert(ToUpperInvariant(match->candidate.stored));
            result.deferred.insert(ToUpperInvariant(match->candidate.desktop));
        }
    }
    result.complete = true;
    return result;
}

// Resolve competing placements before the normal path migration rebinds
// mappings and favorites. A public original never inherits Dock ownership.
void MergePlacements(std::vector<DesktopWidget>& widgets, std::vector<DockEntry>& pins,
    const std::wstring& oldKey, const std::wstring& newKey, bool publicDesktop, const auto& inDock)
{
    const auto isPin = [](const DockEntry& entry, const auto& key) {
        return entry.type == DockEntryType::DesktopItem && PathsEqualInsensitive(entry.reference, key);
    };
    const auto contains = [](const DesktopWidget& widget, const auto& key) {
        return std::ranges::any_of(widget.itemKeys, [&](const auto& item) { return PathsEqualInsensitive(item, key); }) ||
            std::ranges::any_of(widget.missingItems, [&](const auto& item) { return PathsEqualInsensitive(item.key, key); });
    };
    enum class Owner { None, Widget, Dock };
    const auto ownerOf = [&](const auto& key) {
        if (std::ranges::any_of(pins, [&](const auto& pin) { return isPin(pin, key) && !pin.keepOnDesktop; }))
            return Owner::Dock;
        auto owner = Owner::None;
        for (const auto& widget : widgets)
        {
            if (widget.type != DesktopWidgetType::Collection && widget.type != DesktopWidgetType::FileCategories)
                continue;
            if (!contains(widget, key)) continue;
            if (inDock(widget)) return Owner::Dock;
            owner = Owner::Widget;
        }
        return owner;
    };
    const auto retained = ownerOf(newKey);
    const auto discarded = ownerOf(oldKey);
    const bool transferDock = !publicDesktop && discarded == Owner::Dock && retained != Owner::Dock;
    const bool transferWidget = discarded == Owner::Widget && retained == Owner::None;
    for (auto& widget : widgets)
    {
        if (widget.type != DesktopWidgetType::Collection && widget.type != DesktopWidgetType::FileCategories) continue;
        if (contains(widget, oldKey) && !(inDock(widget) ? transferDock : transferWidget))
            snowdesktop::desktop_membership_recovery::Forget(widget, {oldKey});
        if (transferDock && retained == Owner::Widget && contains(widget, newKey) && !inDock(widget))
            snowdesktop::desktop_membership_recovery::Forget(widget, {newKey});
    }
    const bool retainedPin = std::ranges::any_of(pins, [&](const auto& pin) { return isPin(pin, newKey); });
    const bool transferPin = transferDock && std::ranges::any_of(pins, [&](const auto& pin) {
        return isPin(pin, oldKey) && !pin.keepOnDesktop;
    });
    std::erase_if(pins, [&](const auto& pin) {
        if (isPin(pin, newKey)) return transferPin && pin.keepOnDesktop;
        if (!isPin(pin, oldKey)) return false;
        return pin.keepOnDesktop ? retainedPin || transferPin : !transferPin;
    });
}
}

bool DesktopApp::IsStoredDesktopContentPath(const std::wstring& path) const
{
    return contentDirectory::IsTopLevelFile(
        contentDirectory::Directory(generalSettings_.dockContentStorageDirectory), path);
}

std::wstring DesktopApp::ActiveDesktopContentDirectory() const
{
    if (!generalSettings_.UsesContentStorage()) return desktopContentManagedDirectory_;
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

void DesktopApp::RebindDesktopContentPath(const std::wstring& oldKey, const std::wstring& destination,
    std::optional<std::string> capturedIdentity)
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
    auto identity = capturedIdentity ? std::move(*capturedIdentity) :
        snowdesktop::desktop_content_identity::Read(destination);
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
        renameController_.IsActive() || !pendingRenames_.empty() ||
        shellFileOperationInFlight_ != 0 || HasActiveContextMenuSession()) return;

    const auto now = GetTickCount64();
    if (now < nextDesktopContentCheck_) return;
    // The existing desktop watchdog has no maintenance work while this
    // deadline is inactive. Events or an incomplete move can arm it again.
    nextDesktopContentCheck_ = UINT64_MAX;
    snowdesktop::performance::Scope trace("shared.maintenance", "desktop_content");
    const bool enabled = generalSettings_.UsesContentStorage();
    const bool returning = !enabled;
    const auto publishIdle = [this](bool locked) {
        if (!settingsController_) return;
        snowdesktop::DesktopContentMigrationStatus status;
        status.locationLocked = locked;
        settingsController_->SetDesktopContentMigrationStatus(status);
    };
    const auto scheduleRetry = [this, publishIdle, returning] {
        publishIdle(returning);
        constexpr std::uint64_t retryDelayMs = 10000;
        nextDesktopContentCheck_ = std::min(nextDesktopContentCheck_,
            static_cast<std::uint64_t>(GetTickCount64()) + retryDelayMs);
    };
    const fs::path desktop = snowdesktop::desktop_source::Directory();
    const auto configured = generalSettings_.dockContentStorageDirectory;
    const fs::path storageDirectory = ActiveDesktopContentDirectory();
    if (desktop.empty() || storageDirectory.empty() || !contentDirectory::ValidDirectory(storageDirectory.wstring()))
    {
        publishIdle(returning && !desktopContentManagedDirectory_.empty());
        return;
    }
    if (returning && settingsController_)
    {
        const auto snapshot = settingsController_->Snapshot();
        if (!snapshot || !snapshot->desktopContentMigration.running) publishIdle(true);
    }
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

    // Membership, not the active desktop, owns a physical file. Resolve group
    // members once via their source widgets and never traverse mapped folders.
    std::unordered_set<std::wstring> storageOwned;
    std::vector<std::wstring> references;
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem)
        {
            references.push_back(entry.reference);
            if (!entry.keepOnDesktop) storageOwned.insert(ToUpperInvariant(actualPath(entry.reference)));
        }
    for (const auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::Collection && widget.type != DesktopWidgetType::FileCategories) continue;
        references.insert(references.end(), widget.itemKeys.begin(), widget.itemKeys.end());
        if (!UsesWidgetContentStorage(widget)) continue;
        for (const auto& key : widget.itemKeys)
        {
            const fs::path path(actualPath(key));
            // Personal and public desktops follow the same Shell move
            // policy as the Dock. Never move a folder into itself.
            if (path.is_absolute() && contentDirectory::Contains(path.lexically_normal(), storageDirectory.lexically_normal()))
                continue;
            storageOwned.insert(ToUpperInvariant(path.wstring()));
        }
    }

    std::unordered_set<std::wstring> visited;
    std::vector<ContentMove> planned;
    std::vector<duplicates::Candidate> candidates;
    bool retryPending = false;
    const auto consider = [&](const std::wstring& key) {
        const fs::path path = actualPath(key);
        const auto actualKey = ToUpperInvariant(path.wstring());
        if (!visited.insert(actualKey).second || !path.has_filename()) return;
        const bool stored = contentDirectory::IsTopLevelFile(storageDirectory, path);
        const bool collected = storageOwned.contains(actualKey);
        const bool belongsInStorage = enabled && collected;
        // Compare only files which span the extra directory and Windows.
        // Two Windows desktop folders never form a pair with each other.
        if (stored && !snowdesktop::shell_item_visibility::IsAlwaysHidden(actualKey))
        {
            for (const auto& root : desktops)
            {
                const auto other = (root / path.filename()).wstring();
                const auto index = FindItemIndexByKey(other);
                if (index >= items_.size() || !PathsEqualInsensitive(items_[index].parsingName, other)) continue;
                const bool shared = !PathsEqualInsensitive(root.wstring(), desktop.wstring());
                const bool keepStored = !shared && enabled &&
                    (collected || storageOwned.contains(ToUpperInvariant(other)));
                candidates.push_back({path.wstring(), items_[index].parsingName, shared, keepStored});
            }
        }
        if (stored == belongsInStorage) return;
        if (!stored && !inWindowsDesktop(path)) return;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD error = GetLastError();
            retryPending |= error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
            return;
        }
        planned.push_back({key, path, belongsInStorage ? storageDirectory : desktop, belongsInStorage});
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
        retryPending |= static_cast<bool>(error);
        if (!hasFiles && !retryPending && planned.empty())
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
        if (hasFiles && planned.empty()) retryPending = true;
    }

    const auto submit = [this, returning, scheduleRetry, publishIdle](
        std::vector<ContentMove> moves, bool needsRetry) {
        // Only a collision at the actual destination requires an alternate name.
        // Reserve full paths, so unrelated moves can still use the same name.
        std::unordered_set<std::wstring> destinations;
        for (auto& move : moves)
        {
            if (move.duplicate) continue;
            const auto sourceKey = ToUpperInvariant(move.source.wstring());
            for (unsigned occurrence = 0; occurrence < 10000; ++occurrence)
            {
                const auto name = occurrence == 0 ? move.source.filename() :
                    contentDirectory::CollisionName(move.source, sourceKey, occurrence);
                const auto candidate = move.directory / name;
                const auto key = ToUpperInvariant(candidate.wstring());
                if (destinations.contains(key)) continue;
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) break;
                destinations.insert(key);
                move.destinationName = name.wstring();
                break;
            }
            needsRetry |= move.destinationName.empty();
        }
        std::erase_if(moves, [](const auto& move) { return !move.duplicate && move.destinationName.empty(); });

        if (moves.empty())
        {
            for (auto& drop : std::exchange(nativeDesktopDrops_, {}))
            {
                std::erase_if(drop.paths, [this](const auto& path) { return !CanPinExistingDesktopPaths({path}); });
                PlaceNativeDropIcons(std::move(drop.paths), drop.screenPoint);
            }
            if (needsRetry) scheduleRetry();
            else publishIdle(returning);
            return;
        }
        std::vector<std::pair<std::wstring, std::string>> previousIdentities;
        for (const auto& move : moves)
        {
            // A recycled copy has a different identity from its survivor. Never
            // restore the discarded object's identity onto the retained path.
            if (move.duplicate) continue;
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
            std::vector<DesktopItem> additions;
            ULONGLONG lastProgress = 0;
            bool storing = false;
        };
        auto batch = std::make_shared<Batch>();
        batch->total = static_cast<int>(moves.size());
        batch->needsRetry = needsRetry;
        batch->storing = moves.front().storing;
        batch->lastProgress = GetTickCount64();
        batch->drops = std::exchange(nativeDesktopDrops_, {});
        dockContentMigrationInFlight_ = true;
        if (settingsController_)
            settingsController_->SetDesktopContentMigrationStatus({0, batch->total, true, false, batch->storing, true});

        for (const auto& move : moves)
        {
            snowdesktop::ShellFileOperationRequest request;
            request.backgroundMaintenance = true;
            request.result = std::make_shared<snowdesktop::ShellFileOperationResult>();
            // Keep the Shell's no-overwrite collision behavior if another process
            // creates the chosen name after planning and before the move runs.
            if (move.duplicate) request.desktopDuplicate = move.duplicate;
            else
                request.steps.push_back({FO_MOVE, {move.source.wstring()}, move.directory.wstring(),
                    static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_RENAMEONCOLLISION),
                    {}, move.destinationName});

            auto metadata = std::make_shared<ContentMoveMetadata>();
            auto readOutputs = [metadata, result = request.result, duplicate = move.duplicate, source = move.source.wstring()] {
                if (duplicate)
                {
                    metadata->identity = snowdesktop::desktop_content_identity::Read(duplicate->Keep());
                    return;
                }
                // Each maintenance request has exactly one source.
                for (const auto& output : result->outputs)
                {
                    if (!PathsEqualInsensitive(output.source, source) || output.destination.empty()) continue;
                    metadata->identity = snowdesktop::desktop_content_identity::Read(output.destination);
                    snowdesktop::shell_refresh::Request read;
                    read.referencedFiles.push_back(output.destination);
                    snowdesktop::shell_refresh::Snapshot snapshot;
                    snowdesktop::shell_refresh::ReadReferencedFiles(read, snapshot);
                    if (!snapshot.desktopItems.empty()) metadata->item.emplace(std::move(snapshot.desktopItems.front()));
                    break;
                }
            };
            auto finish = [this, batch, result = request.result, metadata, move, scheduleRetry, publishIdle, returning](bool succeeded) {
                bool moved = false;
                if (move.duplicate && succeeded)
                {
                    const auto& survivor = move.duplicate->Keep();
                    const auto oldKey = ToUpperInvariant(move.duplicate->Discard());
                    const auto newKey = ToUpperInvariant(survivor);
                    MergePlacements(widgets_, dockEntries_, oldKey, newKey, move.duplicate->candidate.publicDesktop,
                        [this](const auto& widget) { return IsDockContentWidget(widget); });
                    desktopContentFileIdentities_.erase(oldKey);
                    if (layoutRecords_.contains(newKey)) layoutRecords_.erase(oldKey);
                    RebindDesktopContentPath(oldKey, survivor, std::move(metadata->identity));
                    for (auto& drop : batch->drops)
                        for (auto& path : drop.paths)
                            if (PathsEqualInsensitive(path, oldKey)) path = survivor;
                    RefreshCollectedKeysCache();
                    moved = true;
                }
                for (const auto& output : result->outputs)
                {
                    if (!PathsEqualInsensitive(output.source, move.source.wstring()) || output.destination.empty()) continue;
                    moved = true;
                    const auto oldKey = ToUpperInvariant(move.key);
                    const auto newKey = ToUpperInvariant(output.destination);
                    const auto index = FindItemIndexByKey(oldKey);
                    if (index < items_.size())
                    {
                        auto& item = items_[index];
                        item.layoutKey = newKey;
                        item.parsingName = output.destination;
                        item.absolutePidl.reset();
                        item.childPidl.reset();
                        if (metadata->item)
                        {
                            auto& replacement = *metadata->item;
                            item.name = std::move(replacement.name);
                            item.absolutePidl = std::move(replacement.absolutePidl);
                            item.childPidl = std::move(replacement.childPidl);
                        }
                        itemIndexByKeyCache_.erase(oldKey);
                        itemIndexByKeyCache_.try_emplace(newKey, index);
                    }
                    else if (metadata->item)
                        batch->additions.push_back(std::move(*metadata->item));
                    if (collectedKeysCache_.erase(oldKey)) collectedKeysCache_.insert(newKey);
                    RebindDesktopContentPath(oldKey, output.destination, std::move(metadata->identity));
                    for (auto& drop : batch->drops)
                        for (auto& path : drop.paths)
                            if (PathsEqualInsensitive(path, output.source)) path = output.destination;
                    break;
                }

                batch->moved |= moved;
                batch->needsRetry |= !moved;
                if (++batch->finished == batch->total)
                {
                    if (batch->moved)
                    {
                        // DesktopIcon holds pointers into items_. Append only at
                        // the rebuild boundary, including after partial success.
                        for (auto& item : batch->additions)
                            if (FindItemIndexByKey(item.layoutKey) >= items_.size())
                                items_.push_back(std::move(item));
                        RefreshDesktopItemIndexCache();
                        LayoutItems();
                        InvalidateDragStaticScene();
                        InvalidateDockContainers();
                        RequestLayoutSave();
                    }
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
                else
                {
                    if (moved) RequestLayoutSave();
                    if (!settingsController_) return;
                    // Bound progress traffic without delaying a phase change or
                    // the final state. Every move still updates its own references.
                    const auto tick = GetTickCount64();
                    if (move.storing != batch->storing || tick - batch->lastProgress >= 100)
                    {
                        batch->lastProgress = tick;
                        batch->storing = move.storing;
                        settingsController_->SetDesktopContentMigrationStatus({
                            batch->finished, batch->total, true, false, batch->storing, true});
                    }
                }
            };
            if (!QueueShellFileOperation(std::move(request), finish, std::move(readOutputs))) finish(false);
        }
    };

    if (candidates.empty())
    {
        submit(std::move(planned), retryPending);
        return;
    }
    dockContentMigrationInFlight_ = true;
    const auto revision = layoutSaveRevision_;
    const auto shellRevision = shellRefreshRevision_.Current();
    const HWND receiver = controlHwnd_ ? controlHwnd_ : hwnd_;
    const bool queued = shellModelWork_.Submit(L"desktop-content-compare",
        [pairs = std::move(candidates)]() mutable { return CheckContent(std::move(pairs)); },
        [this, revision, shellRevision, submit, scheduleRetry,
            moves = std::move(planned), needsRetry = retryPending](CheckedContent checked) mutable {
            dockContentMigrationInFlight_ = false;
            if (exitRequested_) return;
            if (!checked.complete) { scheduleRetry(); return; }
            if (revision != layoutSaveRevision_ || shellRevision != shellRefreshRevision_.Current() ||
                layoutReload_.Pending() || shellFileOperationInFlight_ || !pendingRenames_.empty() ||
                mouseDown_ || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
                renameController_.IsActive() || HasActiveContextMenuSession())
            {
                nextDesktopContentCheck_ = 0;
                return;
            }
            auto skip = std::move(checked.deferred);
            needsRetry |= !skip.empty();
            for (const auto& match : checked.matches)
            {
                skip.insert(ToUpperInvariant(match->Keep()));
                skip.insert(ToUpperInvariant(match->Discard()));
            }
            std::erase_if(moves, [&](const auto& move) { return skip.contains(ToUpperInvariant(move.source.wstring())); });
            for (auto& match : checked.matches)
                moves.push_back({ToUpperInvariant(match->Discard()), match->Discard(), {},
                    match->candidate.keepStored, {}, std::move(match)});
            submit(std::move(moves), needsRetry);
        }, receiver, kBackgroundShellReadyMessage);
    if (!queued)
    {
        dockContentMigrationInFlight_ = false;
        scheduleRetry();
    }
}
