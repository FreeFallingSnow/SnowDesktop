#include "diagnostic_log_export.h"

#include "data/full_data_backup.h"
#include "data/stored_zip_archive.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <string_view>

namespace snowdesktop::diagnostics
{
namespace
{
using Path = std::filesystem::path;
constexpr auto kMaxPayloadBytes = backup::kMaxArchiveBytes - 1024 * 1024;

struct DeleteWorkspace
{
    Path path;
    ~DeleteWorkspace()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

bool IsMissing(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

enum class SnapshotResult { Copied, Missing, Failed };

SnapshotResult SnapshotFile(const Path& source, const Path& destination,
    std::uint64_t& remaining, bool allowAppend)
{
    // Logs may be open for append. A dump still being written is incomplete.
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE |
        (allowAppend ? FILE_SHARE_WRITE : 0);
    const auto handle = CreateFileW(source.c_str(), GENERIC_READ,
        share, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return IsMissing(GetLastError()) ? SnapshotResult::Missing : SnapshotResult::Failed;
    const std::unique_ptr<void, decltype(&CloseHandle)> input(handle, &CloseHandle);

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return SnapshotResult::Failed;

    const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
        info.nFileSizeLow;
    if (size > remaining)
        return SnapshotResult::Failed;

    std::filesystem::create_directories(destination.parent_path());
    std::ofstream output(destination, std::ios::binary);
    if (!output)
        return SnapshotResult::Failed;
    std::array<char, 64 * 1024> buffer;
    std::uint64_t unread = size;
    while (unread && output)
    {
        const auto chunk = static_cast<DWORD>(std::min<std::uint64_t>(unread, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), chunk, &read, nullptr) || !read)
            break;
        output.write(buffer.data(), read);
        unread -= read;
    }
    output.close();
    if (unread || !output)
    {
        // Do not pass an incomplete snapshot to the archive writer.
        std::filesystem::remove(destination);
        return SnapshotResult::Failed;
    }
    remaining -= size;
    return SnapshotResult::Copied;
}
}

LogExportStatus ExportLogs(const Path& runtimeLog, const Path& destination) noexcept
try
{
    if (runtimeLog.empty() || _wcsicmp(destination.extension().c_str(), L".zip") != 0)
        return LogExportStatus::Failed;

    // A unique sibling workspace keeps the final replacement on one volume.
    // A failed export leaves any previously saved ZIP intact.
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name))))
        return LogExportStatus::Failed;
    const auto directory = destination.parent_path() / (std::wstring(L".SnowDesktop-logs-") + name);
    if (!std::filesystem::create_directory(directory))
        return LogExportStatus::Failed;
    const DeleteWorkspace workspace{directory};
    const auto staged = directory / L"files";
    const auto data = runtimeLog.parent_path();
    const auto crash = data / L"crashdumps";
    const auto wer = crash / L"wer";

    bool copied = false;
    bool skipped = false;
    std::uint64_t remaining = kMaxPayloadBytes;
    const auto snapshot = [&](const Path& source, const Path& entry, bool allowAppend = true) {
        const auto result = SnapshotFile(source, staged / entry, remaining, allowAppend);
        copied |= result == SnapshotResult::Copied;
        skipped |= result == SnapshotResult::Failed;
    };
    const auto safeDirectory = [&](const Path& path) {
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            skipped |= !IsMissing(GetLastError());
            return false;
        }
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        {
            skipped = true;
            return false;
        }
        return true;
    };
    const auto dumps = [&](const Path& source, const Path& prefix, std::wstring_view filePrefix) {
        std::error_code error;
        for (std::filesystem::directory_iterator it(source, error), end;
             !error && it != end; it.increment(error))
        {
            const auto name = it->path().filename();
            if (name.native().starts_with(filePrefix) && _wcsicmp(name.extension().c_str(), L".dmp") == 0)
                snapshot(it->path(), prefix / name, false);
        }
        skipped |= static_cast<bool>(error);
    };

    snapshot(runtimeLog, L"SnowDesktop.log");
    snapshot(Path(runtimeLog.native() + L".1"), L"SnowDesktop.log.1");
    snapshot(data / L"SnowDesktop_crash.log", L"SnowDesktop_crash.log");
    if (safeDirectory(crash))
    {
        snapshot(crash / L"crash.log", L"crashdumps/crash.log");
        dumps(crash, L"crashdumps", L"SnowDesktop_");
        if (safeDirectory(wer))
            dumps(wer, L"crashdumps/wer", L"SnowDesktop.exe.");
    }
    if (!copied)
        return skipped ? LogExportStatus::Failed : LogExportStatus::Empty;

    std::string error;
    const auto archive = directory / L"diagnostics.zip";
    if (!backup::WriteStoredZipArchive(staged, archive, error) ||
        !MoveFileExW(archive.c_str(), destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return LogExportStatus::Failed;
    return skipped ? LogExportStatus::Partial : LogExportStatus::Saved;
}
catch (...)
{
    return LogExportStatus::Failed;
}
}
