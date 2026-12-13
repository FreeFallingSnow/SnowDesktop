#include "widget_package_manager.h"
#include "widget_package_limits.h"
#include "widget_package_maintenance.h"
#include "widget_package_read.h"
#include "platform/process_lifetime.h"

#include <windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace snowdesktop::widget
{
namespace
{
using detail::PathContainsReparsePoint;
using detail::PathUtf8;
using detail::Timestamp;
using detail::Utf8ToWide;

void RecordCleanupError(std::string& error, const std::filesystem::path& path,
    const std::string& detail)
{
    if (error.empty())
        error = "cannot clean component version " + PathUtf8(path) + ": " + detail;
}

bool RemoveQuarantinedEntry(const std::filesystem::path& path, DWORD attributes,
    std::string& error)
{
    const BOOL removed = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
        ? RemoveDirectoryW(path.c_str()) : DeleteFileW(path.c_str());
    if (removed) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
    if (code == ERROR_ACCESS_DENIED && (attributes & FILE_ATTRIBUTE_READONLY) != 0)
    {
        // The standard library handles read-only files without changing
        // attributes on the ordinary deletion path.
        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (!ec) return true;
        RecordCleanupError(error, path, ec.message());
        return false;
    }
    RecordCleanupError(error, path, std::system_category().message(static_cast<int>(code)));
    return false;
}

bool RemoveQuarantinedDirectory(const std::filesystem::path& path, std::string& error)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    constexpr DWORD directoryAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & directoryAttributes) != FILE_ATTRIBUTE_DIRECTORY)
    {
        RecordCleanupError(error, path, "cannot verify a regular directory");
        return false;
    }

    WIN32_FIND_DATAW entry{};
    const auto pattern = path / L"*";
    HANDLE handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry,
        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const DWORD code = GetLastError();
        if (code == ERROR_INVALID_PARAMETER || code == ERROR_NOT_SUPPORTED)
            handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry,
                FindExSearchNameMatch, nullptr, 0);
    }
    if (handle != INVALID_HANDLE_VALUE)
    {
        const std::unique_ptr<void, decltype(&FindClose)> search(handle, FindClose);
        bool removedChildren = true;
        do
        {
            const std::wstring_view name(entry.cFileName);
            if (name == L"." || name == L"..") continue;
            const auto child = path / name;
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            {
                RecordCleanupError(error, child, "reparse point left in quarantine");
                removedChildren = false;
            }
            else if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                if (!RemoveQuarantinedDirectory(child, error)) removedChildren = false;
            }
            else if (!RemoveQuarantinedEntry(child, entry.dwFileAttributes, error))
            {
                removedChildren = false;
            }
        } while (FindNextFileW(search.get(), &entry));
        if (const DWORD code = GetLastError(); code != ERROR_NO_MORE_FILES)
        {
            RecordCleanupError(error, path, std::system_category().message(static_cast<int>(code)));
            return false;
        }
        if (!removedChildren) return false;
    }
    else if (const DWORD code = GetLastError(); code != ERROR_FILE_NOT_FOUND)
    {
        RecordCleanupError(error, path, std::system_category().message(static_cast<int>(code)));
        return false;
    }

    return RemoveQuarantinedEntry(path, attributes, error);
}

bool RemoveQuarantinedTree(const std::filesystem::path& path, std::string& error)
{
    if (PathContainsReparsePoint(path))
    {
        RecordCleanupError(error, path, "directory contains a reparse point");
        return false;
    }
    return RemoveQuarantinedDirectory(path, error);
}

std::size_t RemoveRetiredVersions(const std::filesystem::path& root, std::string& error)
{
    if (PathContainsReparsePoint(root))
    {
        RecordCleanupError(error, root, "cleanup directory contains a reparse point");
        return 0;
    }
    std::vector<std::filesystem::path> tickets;
    std::error_code ec;
    if (!std::filesystem::exists(root, ec) && !ec) return 0;
    for (std::filesystem::directory_iterator it(root, ec), end;
        !ec && it != end; it.increment(ec))
    {
        const auto& path = it->path();
        if (path.parent_path() == root && WidgetPackageValidator::IsUuid(PathUtf8(path.filename())))
            tickets.push_back(path);
    }
    if (ec) RecordCleanupError(error, root, ec.message());
    std::size_t removed = 0;
    for (const auto& ticket : tickets)
        if (RemoveQuarantinedTree(ticket, error)) ++removed;
    return removed;
}

constexpr std::size_t kTimestampLength = 19; // YYYYMMDD-HHMMSS-mmm
constexpr std::size_t kUuidLength = 36;
constexpr std::uint64_t kQuarantineGrace = 24ull * 60 * 60 * 10'000'000; // FILETIME ticks

bool IsTimestamp(std::string_view text)
{
    if (text.size() != kTimestampLength) return false;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const char character = text[index];
        if ((index == 8 || index == 15) ? character != '-' : (character < '0' || character > '9'))
            return false;
    }
    return true;
}

bool IsDisposableQuarantineName(std::string_view name)
{
    // Staged copies and successful uninstall entries share the timestamp suffix.
    if (name.size() > kTimestampLength + 1 &&
        name[name.size() - kTimestampLength - 1] == '-' &&
        IsTimestamp(name.substr(name.size() - kTimestampLength)))
        return true;

    if (name.size() <= kUuidLength ||
        !WidgetPackageValidator::IsUuid(name.substr(name.size() - kUuidLength)))
        return false;

    const auto prefix = name.substr(0, name.size() - kUuidLength);
    constexpr std::string_view provider = "provider-";
    if (prefix.size() == provider.size() + kTimestampLength + 1 &&
        prefix.starts_with(provider) && prefix.ends_with('-'))
        return IsTimestamp(prefix.substr(provider.size(), prefix.size() - provider.size() - 1));

    // Committed install failures and rejected inactive versions use a ticket.
    // A preserved unregistered package has a different marker.
    for (const std::string_view marker : {"-failed-", "-rejected-"})
    {
        if (prefix.size() > kUuidLength + 1 + marker.size() && prefix.ends_with(marker) &&
            prefix[kUuidLength] == '-' && WidgetPackageValidator::IsUuid(prefix.substr(0, kUuidLength)))
        {
            return WidgetPackageValidator::IsSemVer(prefix.substr(kUuidLength + 1,
                prefix.size() - kUuidLength - 1 - marker.size()));
        }
    }
    return false;
}

bool IsOldScratchEntry(const std::filesystem::path& path, std::uint64_t cutoff, bool directory = true)
{
    const HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    FILE_BASIC_INFO info{};
    const bool read = GetFileInformationByHandleEx(handle, FileBasicInfo, &info, sizeof(info)) != FALSE;
    CloseHandle(handle);
    // ChangeTime tracks a rename into quarantine even when old package contents
    // and directory write times are preserved by the move.
    constexpr DWORD directoryAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    return read && (info.FileAttributes & directoryAttributes) ==
        (directory ? static_cast<DWORD>(FILE_ATTRIBUTE_DIRECTORY) : 0u) &&
        info.ChangeTime.QuadPart > 0 && info.LastWriteTime.QuadPart > 0 &&
        static_cast<std::uint64_t>(std::max(info.ChangeTime.QuadPart, info.LastWriteTime.QuadPart)) < cutoff;
}

bool IsDisposableStagingName(const std::filesystem::path& path, bool directory)
{
    const auto filename = path.filename().native();
    std::wstring_view name(filename);
    const auto separator = name.find(L'-');
    if (separator == name.npos) return false;
    const auto purpose = name.substr(0, separator);
    name.remove_prefix(separator + 1);
    if (directory)
    {
        if (purpose != L"archive" && purpose != L"validation" && purpose != L"install" &&
            purpose != L"provider" && purpose != L"development") return false;
    }
    else
    {
        if (purpose != L"workshop" || !name.ends_with(L".snowwidget")) return false;
        name.remove_suffix(std::wstring_view(L".snowwidget").size());
    }
    if (name.starts_with(L"pid"))
    {
        const auto ownerEnd = name.find(L'-');
        if (ownerEnd == name.npos || !process_lifetime::Exited(name.substr(3, ownerEnd - 3))) return false;
        name.remove_prefix(ownerEnd + 1);
    }
    const auto suffix = PathUtf8(std::filesystem::path(name));
    const auto prefixLength = directory ? kTimestampLength : kUuidLength;
    if (suffix.size() != prefixLength + 1 + kUuidLength || suffix[prefixLength] != '-' ||
        !WidgetPackageValidator::IsUuid(std::string_view(suffix).substr(prefixLength + 1))) return false;
    const auto prefix = std::string_view(suffix).substr(0, prefixLength);
    return directory ? IsTimestamp(prefix) : WidgetPackageValidator::IsUuid(prefix);
}

void RestorePackageDirectory(const std::filesystem::path& quarantine,
    const std::filesystem::path& original, std::string& error)
{
    std::error_code restoreError;
    std::filesystem::rename(quarantine, original, restoreError);
    if (restoreError)
        error += "; cannot restore package directory: " + restoreError.message();
}
}

std::size_t CleanWidgetPackageQuarantine(const std::filesystem::path& quarantine,
    std::string& error)
{
    error.clear();
    std::error_code ec;
    const auto root = std::filesystem::absolute(quarantine, ec).lexically_normal();
    if (ec || root.filename() != L"quarantine" || root.parent_path().filename() != L"widgets" ||
        PathContainsReparsePoint(root))
    {
        RecordCleanupError(error, quarantine, "unsafe quarantine directory");
        return 0;
    }
    if (!std::filesystem::exists(root, ec) && !ec) return 0;

    auto removed = RemoveRetiredVersions(root / L"expired-installed-versions", error);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto ticks = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    if (ticks <= kQuarantineGrace) return removed;
    const auto cutoff = ticks - kQuarantineGrace;
    std::vector<std::filesystem::path> expired;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto& path = it->path();
        if (path.parent_path() == root && IsDisposableQuarantineName(PathUtf8(path.filename())) &&
            IsOldScratchEntry(path, cutoff))
            expired.push_back(path);
    }
    if (ec) RecordCleanupError(error, root, ec.message());
    for (const auto& path : expired)
        if (IsOldScratchEntry(path, cutoff) && RemoveQuarantinedTree(path, error)) ++removed;
    return removed;
}

std::size_t CleanWidgetPackageStaging(const std::filesystem::path& staging, std::string& error)
{
    error.clear();
    std::error_code ec;
    const auto root = std::filesystem::absolute(staging, ec).lexically_normal();
    if (ec || root.filename() != L"staging" || root.parent_path().filename() != L"widgets" ||
        PathContainsReparsePoint(root))
    {
        RecordCleanupError(error, staging, "unsafe staging directory");
        return 0;
    }
    if (!std::filesystem::exists(root, ec) && !ec) return 0;

    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto ticks = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    if (ticks <= kQuarantineGrace) return 0;
    const auto cutoff = ticks - kQuarantineGrace;
    std::vector<std::pair<std::filesystem::path, bool>> expired;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto path = it->path();
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const bool directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (IsDisposableStagingName(path, directory) && IsOldScratchEntry(path, cutoff, directory))
            expired.emplace_back(path, directory);
    }
    if (ec) RecordCleanupError(error, root, ec.message());
    std::size_t removed = 0;
    for (const auto& [path, directory] : expired)
    {
        if (!IsOldScratchEntry(path, cutoff, directory) || !IsDisposableStagingName(path, directory)) continue;
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (directory ? RemoveQuarantinedTree(path, error) : RemoveQuarantinedEntry(path, attributes, error))
            ++removed;
    }
    return removed;
}

bool WidgetPackageManager::TrimInstalledVersions(std::string& error, std::string_view packageId)
{
    error.clear();
    struct History
    {
        bool hasCurrent = false;
        std::vector<const InstalledPackage*> restorable;
    };
    std::unordered_map<std::string, History> histories;
    for (const auto& package : *packages_)
    {
        if (package.builtin || package.development || package.unregistered ||
            (!packageId.empty() && package.manifest.id != packageId))
            continue;
        const auto entry = registry_.entries.find(package.manifest.id);
        if (entry == registry_.entries.end() || entry->second.source != package.source)
            continue;
        auto& history = histories[package.manifest.id];
        if (package.manifest.version == entry->second.activeVersion)
            history.hasCurrent = true;
        else
            history.restorable.push_back(&package);
    }

    std::vector<const InstalledPackage*> expired;
    for (auto& [id, history] : histories)
    {
        (void)id;
        auto& versions = history.restorable;
        if (!history.hasCurrent || versions.size() <= kMaxRestorablePackageVersions)
            continue;
        std::sort(versions.begin(), versions.end(), [](const auto* left, const auto* right) {
            return WidgetPackageValidator::IsNewerSemVer(left->manifest.version,
                right->manifest.version);
        });
        expired.insert(expired.end(),
            versions.begin() + static_cast<std::ptrdiff_t>(kMaxRestorablePackageVersions),
            versions.end());
    }

    std::error_code ec;
    const auto retiredRoot = std::filesystem::absolute(
        paths_.quarantine / L"expired-installed-versions", ec).lexically_normal();
    if (ec || PathContainsReparsePoint(retiredRoot))
    {
        RecordCleanupError(error, paths_.quarantine,
            ec ? ec.message() : "cleanup directory contains a reparse point");
        return false;
    }
    if (!expired.empty())
        std::filesystem::create_directory(retiredRoot, ec);
    const bool hasRetiredDirectory = !ec && std::filesystem::exists(retiredRoot, ec);
    if (ec) RecordCleanupError(error, retiredRoot, ec.message());
    if (!hasRetiredDirectory) return error.empty();

    std::unordered_set<std::filesystem::path> retired;
    for (const auto* package : expired)
    {
        const auto& id = package->manifest.id;
        const auto& version = package->manifest.version;
        const auto path = paths_.installed / Utf8ToWide(id) / Utf8ToWide(version);
        const auto manifestPath = path / L"widget.json";
        const auto ticket = GenerateUuid();
        if (!WidgetPackageValidator::IsUuid(id) || !WidgetPackageValidator::IsSemVer(version) ||
            !WidgetPackageValidator::IsUuid(ticket) || package->root != path ||
            PathContainsReparsePoint(manifestPath))
        {
            RecordCleanupError(error, path, "unsafe installed version path");
            continue;
        }
        PackageManifest manifest;
        ValidationReport report;
        if (!validator_.ReadManifest(manifestPath, manifest, report) ||
            manifest.id != id || manifest.version != version)
        {
            RecordCleanupError(error, path, "installed version identity changed before cleanup");
            continue;
        }
        std::filesystem::rename(path, retiredRoot / Utf8ToWide(ticket), ec);
        if (ec) RecordCleanupError(error, path, ec.message());
        else retired.insert(path);
    }
    if (!retired.empty())
    {
        auto remaining = std::make_shared<std::vector<InstalledPackage>>(*packages_);
        std::erase_if(*remaining, [&](const auto& package) {
            return retired.contains(package.root);
        });
        packages_ = std::move(remaining);
        catalogueRevision_.reset();
    }
    return error.empty();
}

bool WidgetPackageManager::Rollback(const std::string& packageId,
    const std::string& version, std::string& error)
{
    if (!registry_.entries.contains(packageId))
    {
        error = "package has no installed version registry";
        return false;
    }
    const auto target = paths_.installed / Utf8ToWide(packageId) /
        Utf8ToWide(version);
    PackageManifest manifest;
    const auto report = validator_.ValidateDirectory(target, &manifest);
    if (!report.Ok() || manifest.id != packageId || manifest.version != version)
    {
        error = "requested rollback version is invalid or missing";
        return false;
    }
    auto pending = *this;
    pending.registry_.entries.at(packageId).activeVersion = version;
    if (!pending.Refresh(error, false)) return false;
    const bool foundInCatalog = std::any_of(pending.packages_->begin(),
        pending.packages_->end(), [&](const auto& package) {
            return package.selected && package.root == target &&
                package.manifest.id == packageId && package.manifest.version == version;
        });
    if (!foundInCatalog)
    {
        error = "requested rollback version is invalid or missing";
        return false;
    }
    if (!pending.registry_.Save(paths_.registry, error)) return false;
    *this = std::move(pending);
    return true;
}

bool WidgetPackageManager::QuarantineInactiveVersion(
    const InstalledPackage& package, std::string& error)
{
    const auto& id = package.manifest.id;
    const auto& version = package.manifest.version;
    const auto registered = registry_.entries.find(id);
    if (registered == registry_.entries.end() || registered->second.source != package.source ||
        registered->second.activeVersion == version ||
        !WidgetPackageValidator::IsUuid(id) || !WidgetPackageValidator::IsSemVer(version))
    {
        error = "cannot quarantine the active or unowned package version";
        return false;
    }
    const auto source = paths_.installed / Utf8ToWide(id) / Utf8ToWide(version);
    if (source != package.root || PathContainsReparsePoint(source) ||
        PathContainsReparsePoint(paths_.quarantine))
    {
        error = "cannot quarantine an unsafe package version path";
        return false;
    }
    const auto quarantine = paths_.quarantine /
        Utf8ToWide(id + "-" + version + "-rejected-" + GenerateUuid());
    auto pending = *this;
    std::error_code ec;
    std::filesystem::rename(source, quarantine, ec);
    if (ec)
    {
        error = "cannot quarantine rejected package version: " + ec.message();
        return false;
    }
    if (!pending.Refresh(error))
    {
        RestorePackageDirectory(quarantine, source, error);
        return false;
    }
    *this = std::move(pending);
    return true;
}

bool WidgetPackageManager::Uninstall(const std::string& packageId,
    std::string& error, bool deferWorkshopRestore, std::string_view expectedWorkshopItem)
{
    const auto registered = registry_.entries.find(packageId);
    if (registered == registry_.entries.end())
    {
        if (!expectedWorkshopItem.empty()) return true;
        error = "package is not installed";
        return false;
    }
    const auto& sourceRef = registered->second.source;
    if (!expectedWorkshopItem.empty() &&
        (sourceRef.providerId != "steam-workshop" ||
            SteamPublishedFileId(sourceRef.externalItemId) != expectedWorkshopItem))
    {
        error = "the installed Workshop source changed during uninstall";
        return false;
    }
    const auto source = paths_.installed / Utf8ToWide(packageId);
    const auto quarantine = paths_.quarantine /
        (Utf8ToWide(packageId) + L"-uninstalled-" + Utf8ToWide(Timestamp()));
    auto pending = *this;
    pending.registry_.entries.erase(packageId);
    if (deferWorkshopRestore && sourceRef.providerId == "steam-workshop")
    {
        const auto item = SteamPublishedFileId(sourceRef.externalItemId);
        if (!item.empty())
            pending.registry_.steamOfflineUninstalls[item] = registered->second.enabled;
    }
    if (!registered->second.enabled && std::any_of(
            packages_->begin(), packages_->end(), [&](const auto& package) {
                return package.development && package.manifest.id == packageId;
            }))
        pending.registry_.disabledDevelopmentIds.insert(packageId);

    std::error_code ec;
    std::filesystem::rename(source, quarantine, ec);
    if (ec)
    {
        error = "cannot move package to quarantine: " + ec.message();
        return false;
    }
    if (!pending.Refresh(error, false) ||
        !pending.registry_.Save(paths_.registry, error))
    {
        RestorePackageDirectory(quarantine, source, error);
        return false;
    }
    *this = std::move(pending);
    return true;
}
}
