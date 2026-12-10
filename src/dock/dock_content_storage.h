#pragma once

#include <filesystem>
#include <string>
#include <vector>
#include "desktop/desktop_source.h"

namespace snowdesktop::dock_content_storage
{
inline std::wstring Directory(const std::wstring& configured)
{
    if (!configured.empty()) return configured;
    PWSTR documents = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DONT_VERIFY, nullptr, &documents))) return {};
    const auto path = std::filesystem::path(documents) / L"SnowDesktopDock";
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
