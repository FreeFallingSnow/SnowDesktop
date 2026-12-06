#pragma once

#include "personalization_types.h"
#include <array>
#include <optional>
#include <string>

struct JsonValue;

namespace snowdesktop
{
inline constexpr int kBarThemeFollowGlobal = -1;
inline constexpr int kBarThemeUseScreenDefault = -2;
inline constexpr int kBarThemeTransparentDarkText = 14;
inline constexpr int kBarThemeTransparentLightText = 15;

enum class BarThemeScene { Default, AppWindow, MaximizedWindow };
inline constexpr std::array kBarThemeScenes{
    BarThemeScene::Default, BarThemeScene::AppWindow, BarThemeScene::MaximizedWindow};

struct BarMonitorTheme
{
    int preset = kBarThemeFollowGlobal;
    PersonalizationSettings appearance = [] {
        PersonalizationSettings value;
        value.backgroundPreset = kAppearancePresetCustom;
        return value;
    }();
    bool operator==(const BarMonitorTheme&) const = default;
};

struct BarMonitorThemes
{
    std::optional<BarMonitorTheme> defaultTheme, appWindow, maximizedWindow;
    bool operator==(const BarMonitorThemes&) const = default;

    static constexpr auto Member(BarThemeScene scene)
    {
        switch (scene)
        {
        case BarThemeScene::AppWindow: return &BarMonitorThemes::appWindow;
        case BarThemeScene::MaximizedWindow: return &BarMonitorThemes::maximizedWindow;
        default: return &BarMonitorThemes::defaultTheme;
        }
    }

    const auto& At(BarThemeScene scene) const { return this->*Member(scene); }
    auto& At(BarThemeScene scene) { return this->*Member(scene); }
};

inline constexpr auto BarThemeSceneKey(BarThemeScene scene)
{
    switch (scene)
    {
    case BarThemeScene::AppWindow: return "appWindow";
    case BarThemeScene::MaximizedWindow: return "maximizedWindow";
    default: return "defaultTheme";
    }
}

inline BarThemeScene ActiveBarThemeScene(const BarMonitorThemes& themes, bool appWindow,
    bool maximized, bool firstAppWindowEnabled, bool firstMaximizedEnabled)
{
    if (maximized && (themes.maximizedWindow || firstMaximizedEnabled)) return BarThemeScene::MaximizedWindow;
    if (appWindow && (themes.appWindow || firstAppWindowEnabled)) return BarThemeScene::AppWindow;
    return BarThemeScene::Default;
}

inline bool BarThemeUsesScreenDefault(const std::optional<BarMonitorTheme>& theme)
{
    return theme && theme->preset == kBarThemeUseScreenDefault;
}

PersonalizationSettings ResolveBarMonitorTheme(const BarMonitorTheme& theme,
    const PersonalizationSettings& global);
bool DecodeBarMonitorThemes(const JsonValue& input, const char* key, BarMonitorThemes& output, bool statusBar);
std::string EncodeBarMonitorThemes(const BarMonitorThemes& themes, bool statusBar);
}
