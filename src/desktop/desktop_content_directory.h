#pragma once

#include "desktop/desktop_source.h"

#include <algorithm>
#include <filesystem>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::desktop_content_directory
{
inline constexpr wchar_t kDirectoryName[] = L"SnowDesktopOutSide";

inline std::wstring Directory(const std::wstring& configured)
{
    if (!configured.empty()) return configured;
    PWSTR documents = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DONT_VERIFY, nullptr, &documents))) return {};
    const auto path = std::filesystem::path(documents) / kDirectoryName;
    CoTaskMemFree(documents);
    return path.wstring();
}

inline bool Contains(const std::filesystem::path& parent, const std::filesystem::path& child)
{
    auto left = parent.begin();
    auto right = child.begin();
    for (; left != parent.end(); ++left, ++right)
    {
        if (left->empty()) continue;
        if (right == child.end() || _wcsicmp(left->c_str(), right->c_str()) != 0) return false;
    }
    return true;
}

inline bool IsTopLevelFile(const std::filesystem::path& directory, const std::filesystem::path& path)
{
    if (directory.empty() || !path.is_absolute() || !path.has_filename()) return false;
    auto root = directory.lexically_normal();
    if (!root.has_filename()) root = root.parent_path();
    return _wcsicmp(root.c_str(), path.lexically_normal().parent_path().c_str()) == 0;
}

inline std::vector<std::filesystem::path> DesktopRoots(std::wstring_view extraDirectory = {})
{
    auto roots = debug_profile::Enabled() ? std::vector<std::filesystem::path>{desktop_source::Directory()}
                                        : desktop_source::SystemDesktops();
    if (!extraDirectory.empty()) roots.emplace_back(extraDirectory);
    return roots;
}

inline bool IsDesktopFile(const std::vector<std::filesystem::path>& roots, const std::filesystem::path& path)
{
    return std::ranges::any_of(roots, [&](const auto& root) { return IsTopLevelFile(root, path); });
}

// The alternate name is derived from the original path, so it can be found
// again by reading the directories even after an interrupted session.
inline std::filesystem::path CollisionName(const std::filesystem::path& source,
    std::wstring_view normalizedSource, unsigned occurrence = 1)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const wchar_t character : normalizedSource)
    {
        hash ^= static_cast<std::uint64_t>(character);
        hash *= 1099511628211ull;
    }
    auto suffix = L" (" + std::to_wstring(hash);
    if (occurrence > 1) suffix += L"-" + std::to_wstring(occurrence);
    suffix += L")";
    auto extension = source.extension().wstring();
    auto name = source.stem().wstring();
    if (suffix.size() + extension.size() >= 255) extension.clear();
    if (name.size() + suffix.size() + extension.size() > 255)
        name.resize(255 - suffix.size() - extension.size());
    return name + suffix + extension;
}

inline bool ValidDirectory(const std::wstring& configured)
{
    if (configured.empty()) return true;
    if (configured.find(L'\0') != std::wstring::npos) return false;
    const std::filesystem::path path(configured);
    const auto normalized = path.lexically_normal();
    if (!normalized.is_absolute() || normalized == normalized.root_path() ||
        normalized.relative_path().wstring().find_first_of(L"<>:\"|?*") != std::wstring::npos) return false;
    for (const auto& desktop : desktop_source::SystemDesktops())
        if (Contains(desktop.lexically_normal(), normalized)) return false;
    return true;
}

// Only check a newly configured destination. A directory already managed by
// the application can contain collected files.
inline bool CanUseNewDirectory(const std::wstring& configured)
{
    const std::filesystem::path requested(configured);
    if (!ValidDirectory(configured) || _wcsicmp(requested.filename().c_str(), kDirectoryName) != 0)
        return false;
    std::error_code error;
    const auto parent = std::filesystem::canonical(requested.parent_path(), error);
    if (error) return false;
    const auto directory = parent / kDirectoryName;
    if (!ValidDirectory(directory.wstring())) return false;
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND && std::filesystem::is_directory(parent, error);
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
    return std::filesystem::is_empty(directory, error) && !error;
}

inline bool CanChangeDirectory(const std::wstring& before, const std::wstring& after)
{
    if (before == after) return true;
    const auto current = Directory(before);
    const auto requested = Directory(after);
    return (!requested.empty() && _wcsicmp(current.c_str(), requested.c_str()) == 0) ||
        CanUseNewDirectory(requested);
}

inline std::wstring PrepareDirectory(const std::wstring& configured)
{
    const auto directory = Directory(configured);
    if (directory.empty() || !ValidDirectory(directory)) return {};
    std::error_code error;
    const auto location = std::filesystem::weakly_canonical(directory, error);
    if (error || !ValidDirectory(location.wstring())) return {};
    std::filesystem::create_directories(location, error);
    return error ? std::wstring{} : location.wstring();
}
}
