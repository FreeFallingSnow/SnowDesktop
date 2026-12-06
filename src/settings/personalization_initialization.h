#pragma once

#include "profile_initialization.h"
#include "theme/personalization.h"
#include "ui/menu/modern_menu_appearance_rules.h"

#include <filesystem>

namespace snowdesktop
{
// Keep legacy field defaults and preset recipes unchanged. Only an unused
// profile receives the new initial theme; even unreadable files count as user
// state, so a load failure never opts an existing profile into a new appearance.
inline bool LoadInitialPersonalization(
    const std::filesystem::path& path,
    PersonalizationSettings& settings,
    bool* categorizedTabHeightLoaded = nullptr,
    bool* contextMenuStyleMigrated = nullptr)
{
    if (IsNewSettingsProfile(path))
    {
        settings = PersonalizationSettings::GlassDarkPreset();
        settings.contextMenuStyle = static_cast<int>(
            modern_menu::appearance_rules::DefaultForCurrentWindows());
    }
    else if (!HasSavedProfileFile(path))
        settings.contextMenuStyle = static_cast<int>(
            modern_menu::appearance_rules::LegacyFollowForCurrentWindows());
    return LoadPersonalization(path.c_str(), settings, categorizedTabHeightLoaded,
        contextMenuStyleMigrated);
}
}
