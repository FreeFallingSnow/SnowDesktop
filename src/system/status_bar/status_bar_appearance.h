#pragma once
#include <algorithm>
#include "theme/personalization.h"
#include "status_bar_settings.h"
#include <array>

namespace snowdesktop
{
// Keep every existing persisted mode stable when adding transparent choices.
inline constexpr int kStatusBarThemeTransparentDarkText = 7;
inline constexpr int kStatusBarThemeTransparentLightText = 8;
inline constexpr std::array<int, 10> StatusBarThemeModes{-1, 0, 1, 5, 6, 2, 3,
    kStatusBarThemeTransparentDarkText, kStatusBarThemeTransparentLightText, 4};
inline int StatusBarThemeSelection(int mode)
{
    const auto found = std::find(StatusBarThemeModes.begin(), StatusBarThemeModes.end(), mode);
    return found == StatusBarThemeModes.end() ? 0 : static_cast<int>(found - StatusBarThemeModes.begin());
}
// A bar follows the actual desktop appearance. Popup presets deliberately use
// different opacity/material defaults and must not be substituted here.
inline PersonalizationSettings ResolveStatusBarAppearance(const SurfaceTheme& theme,
    const PersonalizationSettings& global)
{
    if (theme.mode < 0) return global;
    if (theme.mode == 4) return theme.appearance;
    if (theme.mode == kStatusBarThemeTransparentDarkText || theme.mode == kStatusBarThemeTransparentLightText)
        return ResolveBarMonitorTheme({theme.mode == kStatusBarThemeTransparentDarkText ?
            kBarThemeTransparentDarkText : kBarThemeTransparentLightText, {}}, global);
    if (theme.mode == 5 || theme.mode == 6)
        return MakeAppearancePreset(theme.mode == 5 ? kAppearancePresetGlassDark : kAppearancePresetGlassLight);
    return MakeAppearancePreset(AppearancePresetFromFourThemeSelection(theme.mode));
}

// Supply the taskbar monitor's state for the bar's own display. Resolving a
// transient scene never changes the user's default or saved custom appearance.
struct StatusBarSceneState
{
    bool appWindow = false;
    bool maximizedOrFullscreen = false;
    BarMonitorRole role = BarMonitorRole::First;
};

inline const SurfaceTheme& ResolveStatusBarSceneTheme(const StatusBarSettings& settings,
    const StatusBarSceneState& state)
{
    if (settings.maximizedWindow.enabled && state.maximizedOrFullscreen) return settings.maximizedWindow.theme;
    if (settings.appWindow.enabled && state.appWindow) return settings.appWindow.theme;
    return settings.theme;
}

inline PersonalizationSettings ResolveStatusBarAppearance(const StatusBarSettings& settings,
    const PersonalizationSettings& global, const StatusBarSceneState& state)
{
    if (state.role == BarMonitorRole::First)
        return ResolveStatusBarAppearance(ResolveStatusBarSceneTheme(settings, state), global);
    const auto& themes = state.role == BarMonitorRole::Last ? settings.lastMonitorThemes : settings.otherMonitorThemes;
    const auto scene = ActiveBarThemeScene(themes, state.appWindow, state.maximizedOrFullscreen,
        settings.appWindow.enabled, settings.maximizedWindow.enabled);
    const auto& selection = themes.At(scene);
    if (!selection && scene != BarThemeScene::Default)
        return ResolveStatusBarAppearance(scene == BarThemeScene::MaximizedWindow ?
            settings.maximizedWindow.theme : settings.appWindow.theme, global);
    const auto& theme = BarThemeUsesScreenDefault(selection) ? themes.defaultTheme : selection;
    return theme ? ResolveBarMonitorTheme(*theme, global) : ResolveStatusBarAppearance(settings.theme, global);
}
}
