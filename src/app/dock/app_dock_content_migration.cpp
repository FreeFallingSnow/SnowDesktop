#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include <algorithm>
#include "data/atomic_file.h"
#include "desktop/desktop_item_reference_migration.h"
#include "dock/dock_content_storage.h"
#include "dock/dock_pin_cleanup.h"
#include <filesystem>

namespace
{
namespace storage = snowdesktop::dock_content_storage;
namespace fs = std::filesystem;
constexpr wchar_t kStagePrefix[] = L".SnowDesktopDock-";

std::string StorageKey(const std::wstring& path)
{
    return WideToUtf8(ToUpperInvariant(path));
}

bool IsFilePath(const fs::path& path)
{
    return path.is_absolute() && !path.filename().empty() &&
        path.wstring().find(L'\0') == std::wstring::npos &&
        path.relative_path().wstring().find_first_of(L"<>:\"|?*") == std::wstring::npos;
}

std::string FileIdentity(const fs::path& path, bool includeWriteTime)
{
    const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool read = GetFileInformationByHandle(handle, &info) != FALSE;
    CloseHandle(handle);
    if (!read || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    auto identity = std::to_string(info.dwVolumeSerialNumber) + ":" +
        std::to_string(info.nFileIndexHigh) + ":" + std::to_string(info.nFileIndexLow) + ":" +
        std::to_string(info.ftCreationTime.dwHighDateTime) + ":" + std::to_string(info.ftCreationTime.dwLowDateTime);
    if (includeWriteTime)
        identity += ":" + std::to_string(info.ftLastWriteTime.dwHighDateTime) + ":" +
            std::to_string(info.ftLastWriteTime.dwLowDateTime) + ":" +
            std::to_string(info.nFileSizeHigh) + ":" + std::to_string(info.nFileSizeLow);
    return identity;
}

// Directory identity alone cannot detect edits to an existing child file.
// A copy is only eligible for source cleanup if both trees still agree.
bool SameEntries(const fs::path& left, const fs::path& right)
{
    const auto sameEntry = [](const fs::path& a, const fs::path& b) {
        WIN32_FILE_ATTRIBUTE_DATA x{}, y{};
        if (!GetFileAttributesExW(a.c_str(), GetFileExInfoStandard, &x) ||
            !GetFileAttributesExW(b.c_str(), GetFileExInfoStandard, &y)) return false;
        constexpr DWORD mask = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
        if ((x.dwFileAttributes & mask) != (y.dwFileAttributes & mask) ||
            (x.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if (x.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return true;
        return x.nFileSizeHigh == y.nFileSizeHigh && x.nFileSizeLow == y.nFileSizeLow &&
            CompareFileTime(&x.ftLastWriteTime, &y.ftLastWriteTime) == 0;
    };
    if (!sameEntry(left, right)) return false;
    std::error_code error;
    if (!fs::is_directory(left, error)) return !error;
    std::size_t count = 0;
    const fs::recursive_directory_iterator end;
    for (fs::recursive_directory_iterator it(left, error); !error && it != end; it.increment(error))
    {
        if (!sameEntry(it->path(), right / it->path().lexically_relative(left))) return false;
        ++count;
    }
    if (error) return false;
    std::size_t otherCount = 0;
    for (fs::recursive_directory_iterator it(right, error); !error && it != end; it.increment(error))
        ++otherCount;
    return !error && count == otherCount;
}

fs::path UniqueDestination(const fs::path& directory, const fs::path& name)
{
    auto candidate = directory / name;
    for (int number = 2; number < 10000; ++number)
    {
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES)
            return GetLastError() == ERROR_FILE_NOT_FOUND ? candidate : fs::path{};
        candidate = directory / (name.stem().wstring() + L" (" + std::to_wstring(number) + L")" + name.extension().wstring());
    }
    return {};
}

fs::path StageDirectory(const fs::path& directory)
{
    GUID id{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, static_cast<int>(std::size(text)))) return {};
    return directory / (std::wstring(kStagePrefix) + text);
}

bool ValidMove(const storage::Move& move, const fs::path& source, const fs::path& target, const fs::path& stage)
{
    return IsFilePath(source) && IsFilePath(target) && IsFilePath(stage) && !move.sourceStamp.empty() &&
        PathsEqualInsensitive(stage.parent_path().wstring(), target.parent_path().wstring()) &&
        stage.filename().wstring().starts_with(kStagePrefix) &&
        !PathsEqualInsensitive(target.wstring(), source.wstring()) &&
        !storage::Contains(source.lexically_normal(), stage.lexically_normal());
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
    ShowBalloonNotification(L"SnowDesktop", _LW("settings.desktopContentStorage.migrationPending"));
    RequestShellRefresh();
}

void DesktopApp::ContinueDockContentMigration()
{
    if (exitRequested_ || dockContentMigrationInFlight_ || dockContentMigrationDeferred_ ||
        !desktopItemsReady_ || layoutReload_.Pending() || dragSession_.HasContext() ||
        shellFileOperationInFlight_ != 0 || HasActiveContextMenuSession()) return;
    const bool enabled = generalSettings_.dockContentStorageEnabled;
    if (!dockContentStorage_.move)
    {
        if (dockContentStorage_.reconciledEnabled == enabled &&
            (enabled || dockContentStorage_.homes.empty())) return;
        fs::path source;
        std::string home;
        if (enabled)
        {
            const auto desktop = snowdesktop::desktop_source::Directory();
            // Explicit mappings keep their underlying desktop file. A folder
            // displayed by a mapping also stays at its configured location.
            const auto eligible = [&](const std::wstring& path) {
                return !desktop.empty() && IsFilePath(path) && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
                    PathsEqualInsensitive(fs::path(path).parent_path().wstring(), desktop) &&
                    std::ranges::none_of(dockEntries_, [&](const auto& entry) {
                        return entry.type == DockEntryType::DesktopItem && entry.keepOnDesktop &&
                            PathsEqualInsensitive(entry.reference, path);
                    }) && std::ranges::none_of(widgets_, [&](const auto& widget) {
                        return widget.type == DesktopWidgetType::FolderMapping &&
                            (PathsEqualInsensitive(widget.sourceFolderPath, path) ||
                                PathsEqualInsensitive(widget.sourceDesktopItemKey, path));
                    });
            };
            for (const auto& entry : dockEntries_)
                if (source.empty() && entry.type == DockEntryType::DesktopItem && eligible(entry.reference))
                    source = entry.reference;
            for (const auto& widget : widgets_)
                if (source.empty() && (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories) &&
                    IsDockContentWidget(widget))
                    for (const auto& path : widget.itemKeys)
                        if (eligible(path)) { source = path; break; }
            home = WideToUtf8(desktop);
        }
        else
        {
            std::erase_if(dockContentStorage_.homes, [](const auto& entry) {
                const auto path = Utf8ToWide(entry.first);
                return PathsEqualInsensitive(fs::path(path).parent_path().wstring(), Utf8ToWide(entry.second)) ||
                    snowdesktop::dock_pin_cleanup::IsMissingLocalFile(path);
            });
            if (!dockContentStorage_.homes.empty())
            {
                const auto& [path, origin] = *dockContentStorage_.homes.begin();
                source = Utf8ToWide(path);
                home = origin;
            }
        }
        if (source.empty())
        {
            dockContentStorage_.reconciledEnabled = enabled;
            if (!SaveLayoutSlots(false)) DeferDockContentMigration();
            return;
        }
        const auto index = FindItemIndexByKey(source.wstring());
        if (index < items_.size()) source = items_[index].parsingName;
        const fs::path destination = enabled
            ? storage::PrepareDirectory(generalSettings_.dockContentStorageDirectory) : Utf8ToWide(home);
        const DWORD destinationAttributes = destination.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(destination.c_str());
        if (destinationAttributes == INVALID_FILE_ATTRIBUTES || !(destinationAttributes & FILE_ATTRIBUTE_DIRECTORY))
        { DeferDockContentMigration(); return; }
        const auto stamp = FileIdentity(source, true);
        const auto target = UniqueDestination(destination, source.filename());
        const auto stage = StageDirectory(destination);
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
    const fs::path source(Utf8ToWide(move.source)), target(Utf8ToWide(move.target)), stage(Utf8ToWide(move.stagingDirectory));
    if (!ValidMove(move, source, target, stage)) { DeferDockContentMigration(); return; }
    const fs::path payloadDirectory = stage / L"payload";
    const fs::path stagedFile = payloadDirectory / source.filename();
    const fs::path marker = stage / L".snowdesktop-owner";
    if (move.phase == storage::MovePhase::Copying)
    {
        if (FileIdentity(source, true) != move.sourceStamp) { DeferDockContentMigration(); return; }
        std::error_code error;
        if (fs::create_directory(stage, error))
        {
            SetFileAttributesW(stage.c_str(), FILE_ATTRIBUTE_HIDDEN);
            if (!snowdesktop::atomic_file::WriteAll(marker, move.source, {}, nullptr))
            { DeferDockContentMigration(); return; }
        }
        else
        {
            std::string owner;
            if (error || FileIdentity(stage, false).empty() ||
                !snowdesktop::atomic_file::ReadAll(marker, owner, nullptr) || owner != move.source)
            { DeferDockContentMigration(); return; }
            // A previous process could have stopped during the copy. Discard
            // that incomplete output inside this operation's private folder.
            fs::remove_all(stagedFile, error);
            if (error) { DeferDockContentMigration(); return; }
        }
        fs::create_directory(payloadDirectory, error);
        if (error || FileIdentity(payloadDirectory, false).empty()) { DeferDockContentMigration(); return; }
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
    const auto finish = [this, marker, payloadDirectory, stage](bool succeeded) {
        dockContentMigrationInFlight_ = false;
        if (!succeeded) { DeferDockContentMigration(); return; }
        DeleteFileW(marker.c_str());
        RemoveDirectoryW(payloadDirectory.c_str());
        RemoveDirectoryW(stage.c_str());
        dockContentStorage_.move.reset();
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
