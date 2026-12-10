#include "shell/staged_file_move.h"

#include "data/atomic_file.h"

#include <windows.h>
#include <objbase.h>

namespace snowdesktop::staged_file_move
{
namespace fs = std::filesystem;

bool IsFilePath(const fs::path& path)
{
    return path.is_absolute() && !path.filename().empty() &&
        path.wstring().find(L'\0') == std::wstring::npos &&
        path.relative_path().wstring().find_first_of(L"<>:\"|?*") == std::wstring::npos;
}

bool CanRemove(const fs::path& path)
{
    const auto handle = CreateFileW(path.c_str(), DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    CloseHandle(handle);
    return true;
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

fs::path StageDirectory(const fs::path& directory, std::wstring_view prefix)
{
    GUID id{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, static_cast<int>(std::size(text)))) return {};
    return directory / (std::wstring(prefix) + text);
}


bool PrepareStage(const fs::path& stage, const fs::path& fileName, std::string_view owner)
{
    if (fileName.empty() || fileName.has_parent_path() || fileName == L"." || fileName == L"..") return false;
    const auto marker = stage / L".snowdesktop-owner";
    const auto payload = stage / L"payload";
    std::error_code error;
    if (fs::create_directory(stage, error))
    {
        SetFileAttributesW(stage.c_str(), FILE_ATTRIBUTE_HIDDEN);
        if (!atomic_file::WriteAll(marker, owner, {}, nullptr))
        {
            RemoveDirectoryW(stage.c_str());
            return false;
        }
    }
    else
    {
        std::string stampedOwner;
        if (error || FileIdentity(stage, false).empty()) return false;
        if (!atomic_file::ReadAll(marker, stampedOwner, nullptr))
        {
            // A process can stop after creating the journal's directory but
            // before publishing the marker. Only an empty stage is reusable.
            if (!fs::is_empty(stage, error) || error || !atomic_file::WriteAll(marker, owner, {}, nullptr)) return false;
        }
        else if (stampedOwner != owner) return false;
        if (fs::exists(payload, error) && FileIdentity(payload, false).empty()) return false;
        if (error) return false;
        fs::remove_all(payload / fileName, error);
        if (error) return false;
    }
    fs::create_directory(payload, error);
    return !error && !FileIdentity(payload, false).empty();
}

void CleanStage(const fs::path& stage)
{
    DeleteFileW((stage / L".snowdesktop-owner").c_str());
    RemoveDirectoryW((stage / L"payload").c_str());
    RemoveDirectoryW(stage.c_str());
}
}
