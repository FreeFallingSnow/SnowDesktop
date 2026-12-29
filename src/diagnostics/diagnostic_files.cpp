#include "diagnostic_files.h"
#include "diagnostic_retention.h"

#include <windows.h>
#include <algorithm>
#include <cwchar>
#include <string_view>
#include <system_error>
#include <utility>

namespace snowdesktop::diagnostics
{
namespace
{
using Path = std::filesystem::path;

bool Available(const Path& path, bool directory, bool& incomplete)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        const auto error = GetLastError();
        if (error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND) incomplete = true;
        return false;
    }
    if ((attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) ||
        ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory)
    {
        incomplete = true;
        return false;
    }
    return true;
}

bool OwnedDump(const Path& path, bool wer)
{
    if (_wcsicmp(path.extension().c_str(), L".dmp") != 0) return false;
    const auto stem = path.stem().native();
    std::wstring_view name(stem);
    const auto digits = [](std::wstring_view part) {
        return !part.empty() && part.find_first_not_of(L"0123456789") == part.npos;
    };
    const std::wstring_view prefix = wer ? L"SnowDesktop.exe." : L"SnowDesktop_";
    if (!name.starts_with(prefix)) return false;
    name.remove_prefix(prefix.size());
    if (wer) return digits(name);
    const auto separator = name.find(L'_');
    return separator != name.npos && digits(name.substr(0, separator)) && digits(name.substr(separator + 1));
}

std::uint64_t Join(DWORD high, DWORD low) noexcept
{
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

bool Describe(HANDLE handle, DiagnosticFile& file)
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
        return false;
    file.bytes = Join(info.nFileSizeHigh, info.nFileSizeLow);
    file.modified = Join(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
    file.fileId = Join(info.nFileIndexHigh, info.nFileIndexLow);
    file.volume = info.dwVolumeSerialNumber;
    return true;
}

bool Remove(const Path& data, const DiagnosticFile& file)
{
    // Recheck the parents and the selected file after enumeration. Refuse
    // active writers and changes since inspection, and delete through the same handle.
    bool failed = false;
    if (!Available(data, true, failed)) return false;
    auto parent = data;
    for (const auto& component : file.relative.parent_path())
    {
        parent /= component;
        if (!Available(parent, true, failed)) return false;
    }
    const auto path = data / file.relative;
    const HANDLE handle = CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DiagnosticFile selected{};
    FILE_DISPOSITION_INFO disposition{TRUE};
    const bool deleted = Describe(handle, selected) &&
        selected.volume == file.volume && selected.fileId == file.fileId &&
        selected.modified == file.modified && selected.bytes == file.bytes &&
        SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition));
    CloseHandle(handle);
    return deleted;
}
}

Inventory InspectFiles(const Path& data, FileGroup group, std::stop_token stop)
{
    Inventory result;
    if (!data.is_absolute())
    {
        result.incomplete = true;
        return result;
    }
    if (!Available(data, true, result.incomplete)) return result;
    const auto add = [&](FileGroup kind, const Path& relative) {
        const auto path = data / relative;
        if (!Available(path, false, result.incomplete)) return;
        DiagnosticFile file{};
        file.group = kind;
        file.relative = relative;
        const HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
        {
            result.incomplete = true;
            return;
        }
        const bool valid = Describe(handle, file);
        CloseHandle(handle);
        if (valid) result.files.push_back(std::move(file));
        else result.incomplete = true;
    };
    const bool logs = group == FileGroup::All || group == FileGroup::Logs;
    if (logs || group == FileGroup::Runtime)
    {
        add(FileGroup::Runtime, L"SnowDesktop.log");
        add(FileGroup::Runtime, L"SnowDesktop.log.1");
    }
    if (group == FileGroup::Runtime) return result;
    if (logs || group == FileGroup::CrashLog)
        add(FileGroup::CrashLog, L"SnowDesktop_crash.log");
    const Path crash = L"crashdumps";
    if (!Available(data / crash, true, result.incomplete)) return result;
    if (logs || group == FileGroup::CrashLog)
        add(FileGroup::CrashLog, crash / L"crash.log");
    if (group != FileGroup::Dumps && group != FileGroup::All) return result;

    const auto dumpStart = result.files.size();
    for (bool wer : {false, true})
    {
        const auto directory = wer ? crash / L"wer" : crash;
        if (wer && !Available(data / directory, true, result.incomplete)) continue;
        std::error_code error;
        for (std::filesystem::directory_iterator it(data / directory, error), end;
             !error && it != end; it.increment(error))
        {
            if (stop.stop_requested()) return result;
            const auto name = it->path().filename();
            if (OwnedDump(name, wer)) add(FileGroup::Dumps, directory / name);
        }
        if (error) result.incomplete = true;
    }
    // Export prioritizes logs and then the newest dumps when the ZIP fills.
    std::sort(result.files.begin() + static_cast<std::ptrdiff_t>(dumpStart), result.files.end(),
        [](const auto& a, const auto& b) {
            return a.modified != b.modified ? a.modified > b.modified : a.relative < b.relative;
        });
    return result;
}

bool ClearFiles(const Path& data, FileGroup group) noexcept
try
{
    if (group != FileGroup::Runtime && group != FileGroup::CrashLog && group != FileGroup::Dumps) return false;
    const auto inventory = InspectFiles(data, group);
    bool success = !inventory.incomplete;
    for (const auto& file : inventory.files)
        if (!Remove(data, file)) success = false;
    return success;
}
catch (...) { return false; }

std::size_t PruneDumps(const Path& data, std::stop_token stop) noexcept
try
{
    const auto policy = activeRetention.load();
    if (!policy.automatic || !policy.Valid() || stop.stop_requested()) return 0;
    auto inventory = InspectFiles(data, FileGroup::Dumps, stop);
    if (inventory.incomplete || stop.stop_requested()) return 0;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    constexpr auto ticksPerDay = 86400ull * 10000000;
    const auto cutoff = Join(now.dwHighDateTime, now.dwLowDateTime) - policy.dumpDays * ticksPerDay;
    const auto budget = policy.dumpMiB * 1024ull * 1024;
    std::uintmax_t bytes = 0;
    std::size_t kept = 0, removed = 0;
    for (const auto& file : inventory.files)
    {
        if (stop.stop_requested() || activeRetention.load() != policy) break;
        const bool expired = policy.dumpDays && file.modified < cutoff;
        // Retain the newest nonempty dump even when it exceeds the size budget.
        if (file.bytes && !expired && (!kept ||
            (kept < policy.dumpCount && bytes <= budget && file.bytes <= budget - bytes)))
        {
            bytes += file.bytes;
            ++kept;
        }
        else if (Remove(data, file)) ++removed;
    }
    return removed;
}
catch (...) { return 0; }
}
