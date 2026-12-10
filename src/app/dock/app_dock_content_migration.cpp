#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include <algorithm>
#include "shell/staged_file_move.h"
#include "desktop/desktop_item_reference_migration.h"
#include "desktop/desktop_content_directory.h"
#include "dock/dock_pin_cleanup.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"
#include <filesystem>
#include <unordered_set>

namespace
{
namespace storage = snowdesktop::dock_content_storage;
namespace fs = std::filesystem;
namespace desktopContent = snowdesktop::desktop_content_directory;
using namespace snowdesktop::staged_file_move;
constexpr wchar_t kStagePrefix[] = L".SnowDesktopDock-";

std::string StorageKey(const std::wstring& path)
{
    return WideToUtf8(ToUpperInvariant(path));
}

fs::path ReturnDirectory(const fs::path& home, const fs::path& source)
{
    const auto userDesktop = snowdesktop::desktop_source::Directory();
    if (userDesktop.empty() || snowdesktop::debug_profile::Enabled() ||
        PathsEqualInsensitive(home.wstring(), userDesktop))
        return home;
    const auto desktops = snowdesktop::desktop_source::SystemDesktops();
    if (std::ranges::none_of(desktops, [&](const auto& desktop) {
            return PathsEqualInsensitive(desktop.wstring(), home.wstring());
        }))
        return home;

    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return home;
    const DWORD access = FILE_ADD_SUBDIRECTORY |
        ((attributes & FILE_ATTRIBUTE_DIRECTORY) ? 0 : FILE_ADD_FILE);
    const auto directory = CreateFileW(home.c_str(), access,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (directory == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_ACCESS_DENIED ? fs::path(userDesktop) : home;
    CloseHandle(directory);
    return home;
}

bool ValidMove(const storage::Move& move, const fs::path& source, const fs::path& target, const fs::path& stage)
{
    return IsFilePath(source) && IsFilePath(target) && IsFilePath(stage) && !move.sourceStamp.empty() &&
        PathsEqualInsensitive(stage.parent_path().wstring(), target.parent_path().wstring()) &&
        stage.filename().wstring().starts_with(kStagePrefix) &&
        !PathsEqualInsensitive(target.wstring(), source.wstring()) &&
        !desktopContent::Contains(source.lexically_normal(), stage.lexically_normal());
}

bool IsMissingMigrationPath(fs::path path)
{
    if (!IsFilePath(path) || GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED) return false;
    // A storage folder may have been removed along with its files. Walk only
    // through paths Windows reports missing, then check the readable parent.
    while (path.has_filename())
    {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
        if (snowdesktop::dock_pin_cleanup::IsMissingLocalFile(path.wstring())) return true;
        path = path.parent_path();
    }
    return false;
}
}

void DesktopApp::RecordDockContentStorageOutputs(const snowdesktop::ShellFileOperationResult& result, DropAction action)
{
    for (const auto& output : result.outputs)
    {
        const std::wstring home = action == DropAction::Move
            ? fs::path(output.source).parent_path().wstring() : snowdesktop::desktop_source::Directory();
        const auto source = StorageKey(output.source);
        const auto target = StorageKey(output.destination);
        if (const auto found = dockContentStorage_.homes.find(source); found != dockContentStorage_.homes.end())
        {
            dockContentStorage_.homes.try_emplace(target, found->second);
            if (source != target && action == DropAction::Move) dockContentStorage_.homes.erase(found);
        }
        else if (!home.empty()) dockContentStorage_.homes.try_emplace(target, WideToUtf8(home));
    }
    if (!result.outputs.empty()) RequestLayoutSave();
}

void DesktopApp::DeferDockContentMigration()
{
    dockContentMigrationInFlight_ = false;
    dockContentMigrationDeferred_ = true;
    if (settingsController_)
        settingsController_->SetDesktopContentMigrationStatus({dockContentStorage_.completed,
            dockContentStorage_.total, false, true, generalSettings_.dockContentStorageEnabled});
    ShowBalloonNotification(L"SnowDesktop", _LW("settings.desktopContentStorage.migrationPending"));
    RequestShellRefresh();
}

void DesktopApp::ContinueDockContentMigration()
{
    if (exitRequested_ || dockContentMigrationInFlight_ || dockContentMigrationDeferred_ ||
        !desktopItemsReady_ || layoutReload_.Pending() || dragSession_.HasContext() ||
        shellFileOperationInFlight_ != 0 || HasActiveContextMenuSession()) return;
    const bool enabled = generalSettings_.dockContentStorageEnabled;
    const auto reportProgress = [&](bool running) {
        if (settingsController_)
            settingsController_->SetDesktopContentMigrationStatus({
                dockContentStorage_.completed, dockContentStorage_.total, running, false, enabled});
    };
    // An unstarted copy can outlive files moved manually outside SnowDesktop.
    // Retire it only when no source, destination or staged data can be resumed.
    if (const auto& pending = dockContentStorage_.move;
        pending && pending->phase == storage::MovePhase::Copying && pending->targetStamp.empty())
    {
        const fs::path source(Utf8ToWide(pending->source));
        const fs::path target(Utf8ToWide(pending->target));
        const fs::path stage(Utf8ToWide(pending->stagingDirectory));
        if (ValidMove(*pending, source, target, stage) && IsMissingMigrationPath(source) &&
            IsMissingMigrationPath(target) && IsMissingMigrationPath(stage))
        {
            dockContentStorage_.homes.erase(StorageKey(source.wstring()));
            dockContentStorage_.move.reset();
            dockContentStorage_.reconciledEnabled.reset();
        }
    }
    if (!dockContentStorage_.move)
    {
        if (dockContentStorage_.reconciledEnabled == enabled &&
            (enabled || dockContentStorage_.homes.empty()))
        {
            reportProgress(false);
            return;
        }
        fs::path source;
        std::string home;
        if (enabled)
        {
            const auto desktop = snowdesktop::desktop_source::Directory();
            const auto desktops = snowdesktop::debug_profile::Enabled()
                ? std::vector<fs::path>{desktop} : snowdesktop::desktop_source::SystemDesktops();
            // Explicit mappings keep their underlying desktop file. A folder
            // displayed by a mapping also stays at its configured location.
            const auto eligible = [&](const std::wstring& path) {
                const fs::path parent = fs::path(path).parent_path();
                return !desktop.empty() && IsFilePath(path) && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                    std::ranges::any_of(desktops, [&](const auto& root) {
                        return PathsEqualInsensitive(parent.wstring(), root.wstring());
                    }) &&
                    (PathsEqualInsensitive(parent.wstring(), desktop) || CanRemove(path)) &&
                    std::ranges::none_of(dockEntries_, [&](const auto& entry) {
                        return entry.type == DockEntryType::DesktopItem && entry.keepOnDesktop &&
                            PathsEqualInsensitive(entry.reference, path);
                    }) && std::ranges::none_of(widgets_, [&](const auto& widget) {
                        return widget.type == DesktopWidgetType::FolderMapping &&
                            (PathsEqualInsensitive(widget.sourceFolderPath, path) ||
                                PathsEqualInsensitive(widget.sourceDesktopItemKey, path));
                    });
            };
            const bool count = dockContentStorage_.total == 0;
            std::unordered_set<std::string> pending;
            const auto consider = [&](const auto& path) {
                if ((!source.empty() && !count) || !eligible(path)) return;
                if (source.empty()) source = path;
                if (count) pending.insert(StorageKey(path));
            };
            for (const auto& entry : dockEntries_)
                if (entry.type == DockEntryType::DesktopItem) consider(entry.reference);
            for (const auto& widget : widgets_)
                if ((source.empty() || count) && (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories) &&
                    IsDockContentWidget(widget))
                    for (const auto& path : widget.itemKeys)
                        consider(path);
            if (count) dockContentStorage_.total = static_cast<int>(pending.size());
            home = WideToUtf8(source.parent_path().wstring());
        }
        else
        {
            std::erase_if(dockContentStorage_.homes, [](const auto& entry) {
                const auto path = Utf8ToWide(entry.first);
                return PathsEqualInsensitive(fs::path(path).parent_path().wstring(), Utf8ToWide(entry.second)) ||
                    IsMissingMigrationPath(path);
            });
            if (!dockContentStorage_.homes.empty())
            {
                dockContentStorage_.total = dockContentStorage_.completed + static_cast<int>(dockContentStorage_.homes.size());
                const auto& [path, origin] = *dockContentStorage_.homes.begin();
                source = Utf8ToWide(path);
                home = origin;
            }
        }
        if (source.empty())
        {
            dockContentStorage_.reconciledEnabled = enabled;
            dockContentStorage_.total = dockContentStorage_.completed;
            if (!SaveLayoutSlots(false)) DeferDockContentMigration();
            else reportProgress(false);
            return;
        }
        const auto index = FindItemIndexByKey(source.wstring());
        if (index < items_.size()) source = items_[index].parsingName;
        const fs::path destination = enabled
            ? fs::path(desktopContent::PrepareDirectory(generalSettings_.dockContentStorageDirectory))
            : ReturnDirectory(Utf8ToWide(home), source);
        const DWORD destinationAttributes = destination.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(destination.c_str());
        if (destinationAttributes == INVALID_FILE_ATTRIBUTES || !(destinationAttributes & FILE_ATTRIBUTE_DIRECTORY))
        { DeferDockContentMigration(); return; }
        const auto stamp = FileIdentity(source, true);
        const auto target = UniqueDestination(destination, source.filename());
        const auto stage = StageDirectory(destination, kStagePrefix);
        storage::Move move{WideToUtf8(source.wstring()), WideToUtf8(target.wstring()),
            WideToUtf8(stage.wstring()), home, stamp, {}, enabled};
        if (!ValidMove(move, source, target, stage))
        {
            DeferDockContentMigration();
            return;
        }
        dockContentStorage_.reconciledEnabled.reset();
        dockContentStorage_.move = std::move(move);
        if (!SaveLayoutSlots(false)) { DeferDockContentMigration(); return; }
    }

    auto& move = *dockContentStorage_.move;
    dockContentStorage_.total = std::max(dockContentStorage_.total, dockContentStorage_.completed + 1);
    reportProgress(true);
    const fs::path source(Utf8ToWide(move.source));
    fs::path target(Utf8ToWide(move.target)), stage(Utf8ToWide(move.stagingDirectory));
    if (!ValidMove(move, source, target, stage)) { DeferDockContentMigration(); return; }
    if (!move.storing && move.phase == storage::MovePhase::Copying &&
        GetFileAttributesW(stage.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
    {
        const auto directory = ReturnDirectory(target.parent_path(), source);
        if (!PathsEqualInsensitive(directory.wstring(), target.parent_path().wstring()))
        {
            target = UniqueDestination(directory, source.filename());
            stage = StageDirectory(directory, kStagePrefix);
            move.target = WideToUtf8(target.wstring());
            move.stagingDirectory = WideToUtf8(stage.wstring());
            if (!ValidMove(move, source, target, stage) || !SaveLayoutSlots(false))
            { DeferDockContentMigration(); return; }
        }
    }
    const fs::path payloadDirectory = stage / L"payload";
    const fs::path stagedFile = payloadDirectory / source.filename();
    if (move.phase == storage::MovePhase::Copying)
    {
        if (FileIdentity(source, true) != move.sourceStamp ||
            !PrepareStage(stage, source.filename(), move.source))
        { DeferDockContentMigration(); return; }
        snowdesktop::ShellFileOperationRequest request;
        request.steps.push_back({FO_COPY, {source.wstring()}, payloadDirectory.wstring(),
            static_cast<FILEOP_FLAGS>(FOF_NOCONFIRMATION | FOF_NOCONFIRMMKDIR | FOF_NOERRORUI | FOF_RENAMEONCOLLISION)});
        dockContentMigrationInFlight_ = true;
        if (!QueueShellFileOperation(std::move(request), [this, stagedFile](bool succeeded) {
            dockContentMigrationInFlight_ = false;
            if (!succeeded || !dockContentStorage_.move) { DeferDockContentMigration(); return; }
            auto& current = *dockContentStorage_.move;
            current.targetStamp = FileIdentity(stagedFile, false);
            if (current.targetStamp.empty()) { DeferDockContentMigration(); return; }
            current.phase = storage::MovePhase::Copied;
            if (!SaveLayoutSlots(false)) { DeferDockContentMigration(); return; }
            ContinueDockContentMigration();
            if (!dockContentMigrationInFlight_) RequestShellRefresh();
        })) DeferDockContentMigration();
        return;
    }

    if (move.phase == storage::MovePhase::Copied)
    {
        const bool sourceAvailable = GetFileAttributesW(source.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (move.targetStamp.empty() || (sourceAvailable && FileIdentity(source, true) != move.sourceStamp))
        { DeferDockContentMigration(); return; }
        if (FileIdentity(target, false) != move.targetStamp)
        {
            if (FileIdentity(stagedFile, false) != move.targetStamp || (sourceAvailable && !SameEntries(source, stagedFile)))
            { DeferDockContentMigration(); return; }
            if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
            {
                const auto replacement = UniqueDestination(target.parent_path(), source.filename());
                if (replacement.empty()) { DeferDockContentMigration(); return; }
                move.target = WideToUtf8(replacement.wstring());
                if (!SaveLayoutSlots(false)) { DeferDockContentMigration(); return; }
                RequestShellRefresh();
                return;
            }
            if (!MoveFileExW(stagedFile.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            { DeferDockContentMigration(); return; }
        }
        if (sourceAvailable && !SameEntries(source, target)) { DeferDockContentMigration(); return; }
        const auto oldKey = ToUpperInvariant(source.wstring());
        const auto newKey = ToUpperInvariant(target.wstring());
        snowdesktop::shell_refresh::Request request;
        request.referencedFiles.push_back(target.wstring());
        snowdesktop::shell_refresh::Snapshot snapshot;
        snowdesktop::shell_refresh::ReadReferencedFiles(request, snapshot);
        if (snapshot.desktopItems.empty()) { DeferDockContentMigration(); return; }
        CloseCollectionPopup();
        if (const auto outputIndex = FindItemIndexByKey(newKey); outputIndex < items_.size())
        {
            if (items_[outputIndex].iconBitmap) EraseD2DIconCacheForBitmap(items_[outputIndex].iconBitmap);
            items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(outputIndex));
            RefreshDesktopItemIndexCache();
        }
        const auto index = FindItemIndexByKey(oldKey);
        auto& replacement = snapshot.desktopItems.front();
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
        snowdesktop::desktop_item_reference_migration::MigrateReferences(widgets_, dockEntries_, oldKey, newKey);
        if (auto record = layoutRecords_.extract(oldKey); record)
        {
            record.key() = newKey;
            layoutRecords_.insert(std::move(record));
        }
        dockContentStorage_.homes.erase(StorageKey(source.wstring()));
        if (move.storing) dockContentStorage_.homes[StorageKey(target.wstring())] = move.home;
        move.phase = storage::MovePhase::Committed;
        RefreshDesktopItemIndexCache();
        InvalidateDockShellMetadata();
        LayoutItems();
        InvalidateDragStaticScene();
        InvalidateDockContainers();
        if (!SaveLayoutSlots(false)) { DeferDockContentMigration(); return; }
    }

    if (move.targetStamp.empty() || FileIdentity(target, false) != move.targetStamp)
    { DeferDockContentMigration(); return; }
    const auto finish = [this, stage](bool succeeded) {
        dockContentMigrationInFlight_ = false;
        if (!succeeded) { DeferDockContentMigration(); return; }
        CleanStage(stage);
        dockContentStorage_.move.reset();
        ++dockContentStorage_.completed;
        if (!SaveLayoutSlots(false)) { DeferDockContentMigration(); return; }
        ContinueDockContentMigration();
        if (!dockContentMigrationInFlight_) RequestShellRefresh();
    };
    const auto attr = GetFileAttributesW(source.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES)
    {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) finish(true);
        else DeferDockContentMigration();
        return;
    }
    if (FileIdentity(source, true) != move.sourceStamp || !SameEntries(source, target))
    { DeferDockContentMigration(); return; }
    dockContentMigrationInFlight_ = true;
    std::vector<snowdesktop::ShellFileOperationStep> steps;
    steps.push_back({FO_DELETE, {source.wstring()}, {},
        static_cast<FILEOP_FLAGS>(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI)});
    if (!QueueShellFileOperation(std::move(steps), finish)) DeferDockContentMigration();
}
