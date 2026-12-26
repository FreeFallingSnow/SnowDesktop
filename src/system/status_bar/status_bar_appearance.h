#pragma once
#include <algorithm>
#include <cstdint>
#include "theme/personalization.h"
#include "status_bar_settings.h"
#include <array>

namespace snowdesktop
{
inline bool StatusBarGlassMatchesDock(const PersonalizationSettings& bar,
    const PersonalizationSettings& dock)
{
    return bar.glassEnabled && dock.glassEnabled &&
        bar.glassBlurRadius == dock.glassBlurRadius &&
        bar.widgetBgR == dock.widgetBgR && bar.widgetBgG == dock.widgetBgG &&
        bar.widgetBgB == dock.widgetBgB && bar.widgetAlpha == dock.widgetAlpha &&
        bar.acrylicEnabled == dock.acrylicEnabled &&
        (!bar.acrylicEnabled || bar.contentTheme == dock.contentTheme) &&
        bar.panelGradient.enabled == dock.panelGradient.enabled &&
        (!bar.panelGradient.enabled || bar.panelGradient == dock.panelGradient) &&
        bar.widgetBorderAlpha == dock.widgetBorderAlpha &&
        (bar.widgetBorderAlpha <= 0.f || (bar.widgetBorderWidth == dock.widgetBorderWidth &&
            bar.widgetBorderR == dock.widgetBorderR && bar.widgetBorderG == dock.widgetBorderG &&
            bar.widgetBorderB == dock.widgetBorderB)) &&
        bar.widgetEdgeHighlightEnabled == dock.widgetEdgeHighlightEnabled &&
        (!bar.widgetEdgeHighlightEnabled || (bar.widgetEdgeHighlightWidth == dock.widgetEdgeHighlightWidth &&
            bar.widgetEdgeHighlightStrength == dock.widgetEdgeHighlightStrength && bar.edgeLight == dock.edgeLight));
}

// Keep every existing persisted mode stable when adding transparent choices.
inline constexpr int kStatusBarThemeTransparentDarkText = 7;
inline constexpr int kStatusBarThemeTransparentLightText = 8;
struct StatusBarThemeChoice
{
    int mode;
    const char* label;
};

inline constexpr std::array kStatusBarThemeChoices{
    StatusBarThemeChoice{-1, "app.settings.taskbar_follow_global"},
    StatusBarThemeChoice{0, "app.settings.dark"},
    StatusBarThemeChoice{1, "app.settings.light"},
    StatusBarThemeChoice{5, "app.settings.dark_glass"},
    StatusBarThemeChoice{6, "app.settings.light_glass"},
    StatusBarThemeChoice{kStatusBarThemeTransparentGlass, "app.settings.transparent_glass"},
    StatusBarThemeChoice{2, "app.settings.dark_acrylic"},
    StatusBarThemeChoice{3, "app.settings.light_acrylic"},
    StatusBarThemeChoice{kStatusBarThemeTransparentDarkText, "statusBar.transparentDarkText"},
    StatusBarThemeChoice{kStatusBarThemeTransparentLightText, "statusBar.transparentLightText"},
    StatusBarThemeChoice{4, "app.settings.custom"}};

inline int StatusBarThemeSelection(int mode)
{
    const auto found = std::ranges::find(kStatusBarThemeChoices, mode, &StatusBarThemeChoice::mode);
    return found == kStatusBarThemeChoices.end() ? 0 : static_cast<int>(found - kStatusBarThemeChoices.begin());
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
    if (theme.mode == kStatusBarThemeTransparentGlass)
        return MakeAppearancePreset(kAppearancePresetGlassTransparent);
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
    std::uint32_t maximizedProcess = 0;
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
