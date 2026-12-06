#pragma once

#include <filesystem>

namespace snowdesktop
{
// An inaccessible file still counts as existing user state.
inline bool HasSavedProfileFile(const std::filesystem::path& path)
{
    std::error_code error;
    const bool exists = std::filesystem::exists(path, error);
    return exists || bool(error);
}

inline bool IsNewSettingsProfile(const std::filesystem::path& personalizationPath)
{
    if (HasSavedProfileFile(personalizationPath))
        return false;

    // Older profiles may have saved settings or desktop data without an appearance file.
    const auto directory = personalizationPath.parent_path();
    for (const auto* name : {L"SnowDesktop.general.json", L"SnowDesktop.dock.json",
             L"SnowDesktop.navigation.json", L"SnowDesktop.categories.json",
             L"SnowDesktop.layout.json", L"SnowDesktop.storage.json"})
    {
        if (HasSavedProfileFile(directory / name))
            return false;
    }
    return true;
}
}
