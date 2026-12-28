#include "app/app.h"
#include "desktop_content_migration_mask.h"
#include "desktop/desktop_icon_settings.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "desktop/windows_desktop_layout.h"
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
    std::string identity{};
    bool batchable = false;
};

// Constructed on the Shell STA after collision handling has resolved the
// actual name. Only owned PIDLs and value data cross to the UI thread.
struct ContentMoveMetadata
{
    std::optional<std::string> identity;
    std::optional<DesktopItem> item;
};

// One bounded Shell operation. Match by source, never by completion order:
// a skipped file must not inherit another file's collision-resolved name.
struct ContentTransfer
{
    std::vector<ContentMove> moves;
    std::vector<ContentMoveMetadata> metadata;
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result =
        std::make_shared<snowdesktop::ShellFileOperationResult>();

    snowdesktop::ShellFileOperationRequest Take(std::vector<ContentMove>& pending, size_t& next)
    {
        constexpr size_t maxFiles = 8;
        moves.push_back(std::move(pending[next++]));
        while (moves.size() < maxFiles && next < pending.size() && moves.front().batchable &&
            pending[next].batchable && pending[next].directory == moves.front().directory)
            moves.push_back(std::move(pending[next++]));
        metadata.resize(moves.size());

        snowdesktop::ShellFileOperationRequest request;
        request.backgroundMaintenance = true;
        request.result = result;
        request.desktopDuplicate = moves.front().duplicate;
        if (request.desktopDuplicate) return request;

        // Keep Shell no-overwrite protection for collisions after planning.
        auto& step = request.steps.emplace_back();
        step.function = FO_MOVE;
        step.destination = moves.front().directory.wstring();
        step.flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_RENAMEONCOLLISION;
        if (moves.size() == 1) step.destinationName = moves.front().destinationName;
        for (const auto& move : moves)
        {
            step.sources.push_back(move.source.wstring());
            step.migrationIdentities.push_back(move.identity);
        }
        return request;
    }

    void ReadOutputs()
    {
        if (const auto& duplicate = moves.front().duplicate)
        {
            metadata.front().identity = snowdesktop::desktop_content_identity::Read(duplicate->Keep());
            return;
        }
        snowdesktop::shell_refresh::Request read;
        for (const auto& output : result->outputs)
            if (!output.destination.empty()) read.referencedFiles.push_back(output.destination);
        snowdesktop::shell_refresh::Snapshot snapshot;
        snowdesktop::shell_refresh::ReadReferencedFiles(read, snapshot);
        for (size_t i = 0; i < result->outputs.size(); ++i)
        {
            const auto& path = result->outputs[i].destination;
            if (path.empty()) continue;
            metadata[i].identity = snowdesktop::desktop_content_identity::Read(path);
            const auto item = std::ranges::find(snapshot.desktopItems, ToUpperInvariant(path), &DesktopItem::layoutKey);
            if (item != snapshot.desktopItems.end()) metadata[i].item.emplace(std::move(*item));
        }
    }
};

struct CheckedContent
{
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
    return result;
}

// Snapshot only names and membership on the UI thread. Never retain an
// item pointer, a live widget or an apartment-bound Shell object here.
struct ContentScan
{
    struct Reference
    {
        std::wstring key;
        bool owned;
        bool widget;
    };
    std::vector<Reference> references;
    std::vector<std::wstring> layoutKeys;
    std::vector<std::pair<std::wstring, std::wstring>> items;
};

struct ContentPlan
{
    enum class State { Failed, InvalidDirectory, Ready, Returned };
    State state = State::Failed;
    bool createdDirectory = false;
    bool retry = false;
    std::vector<ContentMove> moves;
};

ContentPlan PrepareContentMoves(const ContentScan& scan, const fs::path& storageDirectory, bool enabled)
{
    snowdesktop::performance::Scope trace("shared.maintenance", "desktop_content_scan");
    ContentPlan plan;
    const fs::path desktop = snowdesktop::desktop_source::Directory();
    if (desktop.empty() || !contentDirectory::ValidDirectory(storageDirectory.wstring()))
    {
        plan.state = ContentPlan::State::InvalidDirectory;
        return plan;
    }
    const DWORD attributes = GetFileAttributesW(storageDirectory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)))
        return plan;
    if (enabled && attributes == INVALID_FILE_ATTRIBUTES)
    {
        if (contentDirectory::PrepareDirectory(storageDirectory.wstring()).empty()) return plan;
        plan.createdDirectory = true;
    }
    const auto desktops = snowdesktop::debug_profile::Enabled()
        ? std::vector<fs::path>{desktop} : snowdesktop::desktop_source::SystemDesktops();

    const auto inWindowsDesktop = [&](const fs::path& path) {
        return std::ranges::any_of(desktops, [&](const auto& root) {
            return contentDirectory::IsTopLevelFile(root, path);
        });
    };
    std::unordered_map<std::wstring, const std::wstring*> paths;
    paths.reserve(scan.items.size());
    for (const auto& [key, path] : scan.items)
        if (!key.empty()) paths.try_emplace(ToUpperInvariant(key), &path);
    const auto actualPath = [&](const std::wstring& key) -> const std::wstring& {
        const auto found = paths.find(ToUpperInvariant(key));
        return found != paths.end() && !found->second->empty() ? *found->second : key;
    };

    std::unordered_set<std::wstring> storageOwned;
    for (const auto& reference : scan.references)
    {
        if (!reference.owned) continue;
        const fs::path path(actualPath(reference.key));
        // A collected folder cannot be moved into itself.
        if (reference.widget && path.is_absolute() &&
            contentDirectory::Contains(path.lexically_normal(), storageDirectory.lexically_normal())) continue;
        storageOwned.insert(ToUpperInvariant(path.wstring()));
    }

    std::unordered_set<std::wstring> visited;
    auto& moves = plan.moves;
    std::vector<duplicates::Candidate> candidates;
    auto& needsRetry = plan.retry;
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
                const auto found = paths.find(ToUpperInvariant(other));
                if (found == paths.end() || !PathsEqualInsensitive(*found->second, other)) continue;
                const bool shared = !PathsEqualInsensitive(root.wstring(), desktop.wstring());
                const bool keepStored = !shared && enabled &&
                    (collected || storageOwned.contains(ToUpperInvariant(other)));
                candidates.push_back({path.wstring(), *found->second, shared, keepStored});
            }
        }
        if (stored == belongsInStorage) return;
        if (!stored && !inWindowsDesktop(path)) return;
        const DWORD sourceAttributes = GetFileAttributesW(path.c_str());
        if (sourceAttributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD error = GetLastError();
            needsRetry |= error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
            return;
        }
        moves.push_back({key, path, belongsInStorage ? storageDirectory : desktop, belongsInStorage});
        // Preserve Shell's stop-on-error semantics for directory trees.
        moves.back().batchable = !(sourceAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    };
    for (const auto& reference : scan.references)
        consider(reference.key);
    for (const auto& key : scan.layoutKeys)
        if (contentDirectory::IsTopLevelFile(storageDirectory, actualPath(key)))
            consider(key);

    for (const auto& [key, path] : scan.items)
        if (contentDirectory::IsTopLevelFile(storageDirectory, path) &&
            !snowdesktop::shell_item_visibility::IsAlwaysHidden(path))
            consider(key);

    if (!enabled)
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
            plan.state = ContentPlan::State::Returned;
            return plan;
        }
        if (hasFiles && moves.empty()) needsRetry = true;
    }

    if (!candidates.empty())
    {
        auto checked = CheckContent(std::move(candidates));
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
    }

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
            if (occurrence != 0) move.batchable = false;
            break;
        }
        needsRetry |= move.destinationName.empty();
    }
    std::erase_if(moves, [](const auto& move) { return !move.duplicate && move.destinationName.empty(); });

    for (auto& move : moves)
        if (!move.duplicate)
            move.identity = snowdesktop::desktop_content_identity::Read(move.source.wstring());
    plan.state = ContentPlan::State::Ready;
    return plan;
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

bool DesktopApp::UpdateDesktopContentAddress(const std::wstring& oldKey, const std::wstring& destination,
    bool& usageChanged)
{
    if (oldKey.empty() || destination.empty()) return false;
    const auto newKey = ToUpperInvariant(destination);
    if (oldKey != newKey)
    {
        if (auto identity = desktopContentFileIdentities_.extract(oldKey); identity)
            desktopContentFileIdentities_.insert_or_assign(newKey, std::move(identity.mapped()));
        if (auto record = layoutRecords_.extract(oldKey); record)
            layoutRecords_.insert_or_assign(newKey, std::move(record.mapped()));
        // Suggestions and frequent Dock items follow the same verified move as
        // favorites. Duplicate reconciliation must not count a history twice.
        if (auto previous = dockUsageStats_.extract(oldKey); previous)
        {
            auto& current = dockUsageStats_[newKey];
            current.launchCount = std::max(current.launchCount, previous.mapped().launchCount);
            current.lastUsed = std::max(current.lastUsed, previous.mapped().lastUsed);
            usageChanged = true;
        }
    }
    return MigrateQuickNavigationDesktopFavorite(oldKey, destination);
}

void DesktopApp::FollowDesktopFileMoves(const snowdesktop::ShellFileOperationResult& result)
{
    const auto roots = contentDirectory::DesktopRoots(ActiveDesktopContentDirectory());
    bool usageChanged = false;
    for (const auto& output : result.outputs)
    {
        if (output.referencesSource || PathsEqualInsensitive(output.source, output.destination) ||
            !contentDirectory::IsDesktopFile(roots, output.source) ||
            !contentDirectory::IsDesktopFile(roots, output.destination)) continue;
        RebindDesktopContentPath(ToUpperInvariant(output.source), output.destination, usageChanged);
    }
    if (usageChanged) SaveDockUsageStats();
}

void DesktopApp::RebindDesktopContentPath(const std::wstring& oldKey, const std::wstring& destination, bool& usageChanged,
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
    if (UpdateDesktopContentAddress(oldKey, destination, usageChanged))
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
    bool usageChanged = false;
    if (!replaced.empty())
    {
        for (auto& widget : widgets_)
            snowdesktop::desktop_membership_recovery::Forget(widget, replaced);
        std::erase_if(dockEntries_, [&](const DockEntry& entry) {
            return entry.type == DockEntryType::DesktopItem &&
                std::ranges::find(replaced, ToUpperInvariant(entry.reference)) != replaced.end();
        });
        for (const auto& key : replaced)
        {
            desktopContentFileIdentities_.erase(key);
            usageChanged |= dockUsageStats_.erase(key) != 0;
        }
    }
    for (const auto& [key, path] : recovered) RebindDesktopContentPath(key, path, usageChanged);
    if (usageChanged) SaveDockUsageStats();
    return !recovered.empty() || !replaced.empty();
}

std::unordered_set<std::wstring> DesktopApp::StoredDesktopIconKeys() const
{
    std::unordered_set<std::wstring> owned;
    if (!generalSettings_.UsesContentStorage() || snowdesktop::debug_profile::Enabled() ||
        generalSettings_.demoModeEnabled) return owned;
    const auto collect = [&](const std::wstring& key) {
        if (snowdesktop::IsStandardDesktopIconClsid(key)) owned.insert(ToUpperInvariant(key));
    };
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem && !entry.keepOnDesktop)
            collect(entry.reference);
    for (const auto& widget : widgets_)
        if ((widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories) &&
            UsesWidgetContentStorage(widget))
            for (const auto& key : widget.itemKeys) collect(key);
    return owned;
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
    // A standard Shell object has no file to move. Resolve its owners even
    // when the directory is empty or the final storage scope was disabled.
    if (!snowdesktop::debug_profile::Enabled() && !generalSettings_.demoModeEnabled)
    {
        if (SyncStoredDesktopIcons(StoredDesktopIconKeys()))
        {
            shellModelWork_.Submit(L"native-desktop-icon-visibility",
                [] { return snowdesktop::windows_desktop_layout::RefreshDesktopIcons(); },
                [](HRESULT) {}, controlHwnd_ ? controlHwnd_ : hwnd_, kBackgroundShellReadyMessage);
            RequestShellRefresh();
        }
    }
    const fs::path storageDirectory = ActiveDesktopContentDirectory();
    if (storageDirectory.empty())
    {
        publishIdle(false);
        return;
    }
    if (returning && settingsController_)
    {
        const auto snapshot = settingsController_->Snapshot();
        if (!snapshot || !snapshot->desktopContentMigration.running) publishIdle(true);
    }

    ContentScan scan;
    for (const auto& entry : dockEntries_)
        if (entry.type == DockEntryType::DesktopItem)
            scan.references.push_back({entry.reference, !entry.keepOnDesktop, false});
    // A mapping owns its desktop entrance, never the files listed inside.
    // A converted shortcut and the directory it points at are distinct.
    for (const auto& widget : widgets_)
    {
        if (widget.type == DesktopWidgetType::FolderMapping)
        {
            const auto& entrance = widget.sourceDesktopItemKey.empty()
                ? widget.FolderSourceAddress() : widget.sourceDesktopItemKey;
            if (!entrance.empty())
                scan.references.push_back({snowdesktop::folder_mapping_visibility::SourcePathKey(entrance),
                    enabled && (generalSettings_.nativeStorageWidgetsEnabled || IsDockContentWidget(widget)), true});
            continue;
        }
        if (widget.type != DesktopWidgetType::Collection && widget.type != DesktopWidgetType::FileCategories) continue;
        const bool owned = UsesWidgetContentStorage(widget);
        for (const auto& key : widget.itemKeys)
            scan.references.push_back({key, owned, true});
    }
    scan.layoutKeys.reserve(layoutRecords_.size());
    for (const auto& entry : layoutRecords_) scan.layoutKeys.push_back(entry.first);
    scan.items.reserve(items_.size());
    for (const auto& item : items_) scan.items.emplace_back(item.layoutKey, item.parsingName);

    const auto submit = [this, returning, scheduleRetry, publishIdle](
        std::vector<ContentMove> moves, bool needsRetry) {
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
        nextDesktopContentCheck_ = UINT64_MAX;
        struct Batch
        {
            int finished = 0;
            int total = 0;
            bool needsRetry = false;
            bool usageChanged = false;
            bool moved = false;
            bool sourceChanged = false;
            std::vector<NativeDesktopDrop> drops;
            std::vector<DesktopItem> additions;
            ULONGLONG lastProgress = 0;
            snowdesktop::DesktopContentMigrationMask mask;
            bool storing = false;
        };
        auto batch = std::make_shared<Batch>();
        batch->total = static_cast<int>(moves.size());
        batch->needsRetry = needsRetry;
        batch->storing = moves.front().storing;
        batch->lastProgress = GetTickCount64();
        batch->drops = std::exchange(nativeDesktopDrops_, {});
        dockContentMigrationInFlight_ = true;
        // Only explicit storage switches announce a running phase before
        // planning. Ordinary pinning, rename and retry must not flash a mask.
        if (!customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled && settingsController_)
        {
            const auto snapshot = settingsController_->Snapshot();
            if (snapshot && snapshot->desktopContentMigration.running)
                batch->mask.Show(instance_, desktopWindows_.host, CurrentPersonalization().contentTheme == 1,
                    batch->storing, batch->total);
        }
        if (settingsController_)
            settingsController_->SetDesktopContentMigrationStatus({0, batch->total, true, false, batch->storing, true});

        for (size_t next = 0; next < moves.size();)
        {
            auto transfer = std::make_shared<ContentTransfer>();
            auto request = transfer->Take(moves, next);
            auto readOutputs = [transfer] { transfer->ReadOutputs(); };
            auto finish = [this, batch, transfer, scheduleRetry, publishIdle, returning](bool succeeded) {
                snowdesktop::performance::Scope delivery("shared.maintenance", "desktop_content_apply");
                const auto& first = transfer->moves.front();
                size_t committed = 0;
                if (first.duplicate && succeeded)
                {
                    const auto& survivor = first.duplicate->Keep();
                    const auto oldKey = ToUpperInvariant(first.duplicate->Discard());
                    const auto newKey = ToUpperInvariant(survivor);
                    MergePlacements(widgets_, dockEntries_, oldKey, newKey, first.duplicate->candidate.publicDesktop,
                        [this](const auto& widget) { return IsDockContentWidget(widget); });
                    desktopContentFileIdentities_.erase(oldKey);
                    if (layoutRecords_.contains(newKey)) layoutRecords_.erase(oldKey);
                    RebindDesktopContentPath(oldKey, survivor, batch->usageChanged,
                        std::move(transfer->metadata.front().identity));
                    for (auto& drop : batch->drops)
                        for (auto& path : drop.paths)
                            if (PathsEqualInsensitive(path, oldKey)) path = survivor;
                    RefreshCollectedKeysCache();
                    ++committed;
                }
                // Shell reports completed outputs even on partial failure.
                for (size_t i = 0; i < transfer->result->outputs.size(); ++i)
                {
                    const auto& output = transfer->result->outputs[i];
                    const auto source = std::ranges::find_if(transfer->moves, [&](const auto& move) {
                        return PathsEqualInsensitive(output.source, move.source.wstring());
                    });
                    if (source == transfer->moves.end() || output.destination.empty()) continue;
                    auto& metadata = transfer->metadata[i];
                    ++committed;
                    const auto oldKey = ToUpperInvariant(source->key);
                    const auto newKey = ToUpperInvariant(output.destination);
                    const auto index = FindItemIndexByKey(oldKey);
                    if (index < items_.size())
                    {
                        auto& item = items_[index];
                        item.layoutKey = newKey;
                        item.parsingName = output.destination;
                        item.absolutePidl.reset();
                        item.childPidl.reset();
                        if (metadata.item)
                        {
                            auto& replacement = *metadata.item;
                            item.name = std::move(replacement.name);
                            item.absolutePidl = std::move(replacement.absolutePidl);
                            item.childPidl = std::move(replacement.childPidl);
                        }
                        itemIndexByKeyCache_.erase(oldKey);
                        itemIndexByKeyCache_.try_emplace(newKey, index);
                    }
                    else if (metadata.item)
                        batch->additions.push_back(std::move(*metadata.item));
                    if (collectedKeysCache_.erase(oldKey)) collectedKeysCache_.insert(newKey);
                    RebindDesktopContentPath(oldKey, output.destination, batch->usageChanged,
                        std::move(metadata.identity));
                    for (auto& drop : batch->drops)
                        for (auto& path : drop.paths)
                            if (PathsEqualInsensitive(path, output.source)) path = output.destination;
                }

                const bool moved = committed != 0;
                batch->moved |= moved;
                batch->sourceChanged |= transfer->result->migrationSourceChanged;
                batch->needsRetry |= committed != transfer->moves.size();
                batch->finished += static_cast<int>(transfer->moves.size());
                if (batch->finished == batch->total)
                {
                    if (batch->usageChanged) SaveDockUsageStats();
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
                    batch->mask.Hide();
                    publishIdle(returning);
                    if (batch->needsRetry) scheduleRetry();
                    else nextDesktopContentCheck_ = 0; // Ownership may have changed while the Shell was moving files.
                    // Recover the original file or clear stale ownership before retrying.
                    if (batch->moved || batch->sourceChanged) RequestShellRefresh();
                }
                else
                {
                    if (moved) RequestLayoutSave();
                    if (!settingsController_) return;
                    // Bound progress traffic without delaying a phase change or
                    // the final state. Every move still updates its own references.
                    const auto tick = GetTickCount64();
                    if (first.storing != batch->storing || tick - batch->lastProgress >= 100)
                    {
                        batch->lastProgress = tick;
                        batch->storing = first.storing;
                        if (customDesktopVisible_ || generalSettings_.softwareDesktopEnabled) batch->mask.Hide();
                        else batch->mask.Update(batch->storing, batch->finished);
                        settingsController_->SetDesktopContentMigrationStatus({
                            batch->finished, batch->total, true, false, batch->storing, true});
                    }
                }
            };
            if (!QueueShellFileOperation(std::move(request), finish, std::move(readOutputs))) finish(false);
        }
    };

    // Never start a move on mere queue acceptance. A later layout write,
    // Shell event or active interaction invalidates the prepared operation.
    using Outcome = DesktopContentCheckpoint::Outcome;
    const auto checkpoint = [this](std::function<void(Outcome)> complete) {
        dockContentMigrationInFlight_ = true;
        const bool accepted = SaveLayoutSlots(false, true);
        nextDesktopContentCheck_ = UINT64_MAX;
        if (accepted && layoutSavePending_)
            desktopContentCheckpoint_ = {layoutSaveRevision_, Outcome::Pending, std::move(complete)};
        else
            complete(accepted ? Outcome::Saved : Outcome::Failed); // Synchronous fallback or enqueue failure.
    };
    const auto rescan = [this] {
        // The initial Shell refresh from Settings may have landed while
        // scanning. Use its new model without waiting for the watchdog.
        nextDesktopContentCheck_ = 0;
        if (!shellReloadPending_) ContinueDockContentMigration();
    };
    const auto revision = layoutSaveRevision_;
    const auto current = [this, enabled, storageDirectory, shellRevision = shellRefreshRevision_.Current()] {
        return !exitRequested_ && desktopItemsReady_ && !layoutReload_.Pending() &&
            shellRevision == shellRefreshRevision_.Current() && enabled == generalSettings_.UsesContentStorage() &&
            storageDirectory == ActiveDesktopContentDirectory() && !shellFileOperationInFlight_ &&
            pendingRenames_.empty() && !mouseDown_ && !dragSession_.HasContext() &&
            !dragDropController_.IsTransportActive() && !renameController_.IsActive() && !HasActiveContextMenuSession();
    };
    dockContentMigrationInFlight_ = true;
    const HWND receiver = controlHwnd_ ? controlHwnd_ : hwnd_;
    const bool queued = shellModelWork_.Submit(L"desktop-content-plan",
        [scan = std::move(scan), storageDirectory, enabled] {
            return PrepareContentMoves(scan, storageDirectory, enabled);
        },
        [this, revision, current, storageDirectory, enabled, submit, checkpoint, scheduleRetry, publishIdle, rescan](ContentPlan plan) {
            dockContentMigrationInFlight_ = false;
            if (exitRequested_) return;
            if (plan.createdDirectory) SyncFolderChangeNotifications();
            if (revision != layoutSaveRevision_ || !current())
            {
                rescan();
                return;
            }
            if (plan.state == ContentPlan::State::Failed) { scheduleRetry(); return; }
            if (plan.state == ContentPlan::State::InvalidDirectory) { publishIdle(!enabled); return; }
            if (plan.state == ContentPlan::State::Returned)
            {
                auto root = std::exchange(desktopContentManagedDirectory_, {});
                auto identities = std::exchange(desktopContentFileIdentities_, {});
                checkpoint([this, root = std::move(root), identities = std::move(identities),
                    scheduleRetry, publishIdle](Outcome outcome) mutable {
                    dockContentMigrationInFlight_ = false;
                    if (outcome == Outcome::Failed)
                    {
                        desktopContentManagedDirectory_ = std::move(root);
                        desktopContentFileIdentities_ = std::move(identities);
                        scheduleRetry();
                        return;
                    }
                    publishIdle(!desktopContentManagedDirectory_.empty());
                    SyncFolderChangeNotifications();
                    if (outcome == Outcome::Superseded) nextDesktopContentCheck_ = 0;
                });
                return;
            }

            const bool newRoot = enabled && !PathsEqualInsensitive(desktopContentManagedDirectory_, storageDirectory.wstring());
            auto previousRoot = desktopContentManagedDirectory_;
            if (newRoot) desktopContentManagedDirectory_ = storageDirectory.wstring();
            std::vector<std::wstring> addedIdentities;
            for (auto& move : plan.moves)
            {
                // A recycled copy has a different identity from its survivor. Never
                // restore the discarded object's identity onto the retained path.
                if (move.duplicate) continue;
                const auto key = ToUpperInvariant(move.key);
                // A retry may precede the complete Shell refresh that reconciles
                // a replacement. Do not adopt that replacement as the old owner.
                if (const auto previous = desktopContentFileIdentities_.find(key);
                    previous != desktopContentFileIdentities_.end())
                    move.identity = previous->second;
                else if (!move.identity.empty())
                {
                    addedIdentities.push_back(key);
                    desktopContentFileIdentities_.emplace(key, move.identity);
                }
            }
            // Persist ownership before moving, even when the file ID is unchanged.
            if (!newRoot && addedIdentities.empty() && (plan.moves.empty() || !layoutSavePending_))
            {
                submit(std::move(plan.moves), plan.retry);
                return;
            }
            checkpoint([this, current, submit, scheduleRetry, rescan, plan = std::move(plan),
                previousRoot = std::move(previousRoot), addedIdentities = std::move(addedIdentities)]
                (Outcome outcome) mutable {
                dockContentMigrationInFlight_ = false;
                if (outcome == Outcome::Superseded)
                {
                    rescan();
                    return;
                }
                if (outcome == Outcome::Failed)
                {
                    // Leave the source in place until we can save the ordinary layout
                    // identity that will let us find it after an interruption.
                    desktopContentManagedDirectory_ = std::move(previousRoot);
                    for (const auto& key : addedIdentities) desktopContentFileIdentities_.erase(key);
                    nextDesktopContentCheck_ = UINT64_MAX;
                    scheduleRetry();
                    return;
                }
                if (!current())
                {
                    rescan();
                    return;
                }
                submit(std::move(plan.moves), plan.retry);
            });
        }, receiver, kBackgroundShellReadyMessage);
    if (!queued)
    {
        dockContentMigrationInFlight_ = false;
        scheduleRetry();
    }
}
