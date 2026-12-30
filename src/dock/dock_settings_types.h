#pragma once

#include "dock_layout_settings.h"
#include "dock_attention_dot.h"
#include "dock_fullscreen_types.h"
#include "dock_tray_types.h"
#include "dock_settings_defaults.h"
#include "theme/bar_monitor_themes.h"
#include "theme/personalization_types.h"

#include <windows.h>
#include <cstddef>
#include <vector>

enum class SystemTaskbarThemeMode
{
    Native = 0,
    FollowGlobal = 1,
    Dark = 2,
    Light = 3,
    GlassDark = 4,
    GlassLight = 5,
    AcrylicDark = 6,
    AcrylicLight = 7,
    Custom = 8,
    Transparent = 9,
    GlassTransparent = 10
};
inline constexpr int kSystemTaskbarThemeModeCount = static_cast<int>(SystemTaskbarThemeMode::GlassTransparent) + 1;

struct SystemTaskbarDynamicRule
{
    bool operator==(const SystemTaskbarDynamicRule&) const = default;

    bool enabled = false;
    SystemTaskbarThemeMode themeMode = SystemTaskbarThemeMode::Native;
    int contentTheme = -1; // -1=follow selected theme
    PersonalizationSettings appearance =
        PersonalizationSettings::AcrylicDarkPreset();
};

struct DockAppearanceRule
{
    bool operator==(const DockAppearanceRule&) const = default;

    bool enabled = false;
    int appearancePreset = -1; // -1 follows the global theme.
    PersonalizationSettings appearance;
};

// Preset choices are profile settings, independent of the active layout.
struct PresetBarVisibility
{
    bool reserveScreenSpace = false;
    bool showOnlyWhenSummoned = false;
    bool operator==(const PresetBarVisibility&) const = default;
};

struct DesktopStyleOptions
{
    DockPosition companionPosition = DockPosition::Bottom;
    bool companionAttached = false;
    PresetBarVisibility companion, island;
    PresetBarVisibility merged{true}, side{true}, islandStatus{true}, sideStatus{true};
    bool operator==(const DesktopStyleOptions&) const = default;
};

struct DesktopStylePreferences
{
    DesktopStyleOptions first, last, other;
    bool operator==(const DesktopStylePreferences&) const = default;

    DesktopStyleOptions& For(BarMonitorRole role)
    {
        return role == BarMonitorRole::Last ? last : role == BarMonitorRole::Other ? other : first;
    }
    const DesktopStyleOptions& For(BarMonitorRole role) const
    {
        return role == BarMonitorRole::Last ? last : role == BarMonitorRole::Other ? other : first;
    }
};

struct DockSettings : DockLayoutSettings
{
    DesktopStylePreferences desktopStylePresets;
    DockMonitorOverride lastMonitorOverride, otherMonitorOverride;
    snowdesktop::BarMonitorThemes lastMonitorThemes, otherMonitorThemes;
    int monitorVisibility = kDefaultBarMonitorVisibility;
    bool showWindowTitles = false;
    bool windowTitlesOnlyMultiple = true;
    bool runningAreaCurrentMonitorOnly = false;

    [[nodiscard]] bool ShowsWindowTitles(std::size_t windowCount) const noexcept
    {
        return showWindowTitles && windowCount > (windowTitlesOnlyMultiple ? 1u : 0u);
    }

    DockMonitorLayout MonitorLayout(BarMonitorRole role) const
    {
        if (role == BarMonitorRole::First)
            return {*this, hoverEffect, hoverScale, launchEffect, windowEffect};
        const auto& value = role == BarMonitorRole::Last ? lastMonitorOverride : otherMonitorOverride;
        return {ApplyDockMonitorOverride(*this, value), value.hoverEffect.value_or(hoverEffect),
            value.hoverScale.value_or(hoverScale), value.launchEffect.value_or(launchEffect),
            value.windowEffect.value_or(windowEffect)};
    }
    bool operator==(const DockSettings&) const = default;

    [[nodiscard]] bool HasAppearanceScenes() const noexcept
    {
        return appWindow.enabled || maximizedWindow.enabled || lastMonitorThemes.appWindow ||
            lastMonitorThemes.maximizedWindow || otherMonitorThemes.appWindow || otherMonitorThemes.maximizedWindow;
    }

    [[nodiscard]] bool UsesReservedSpaceBackdrop(BarMonitorRole role = BarMonitorRole::First) const noexcept
    {
        const auto layout = MonitorLayout(role);
        return blurReservedSpace && layout.reserveScreenSpace && !layout.edgeAttached && !layout.showOnlyWhenSummoned;
    }

    bool blurReservedSpace = false;
    // Legacy field name retained in the persisted format. This now controls
    // only the hotkey trigger; edge-swipe invocation is independently enabled.
    bool floatingShortcutMode = true;
    UINT floatingHotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT floatingHotkeyVirtualKey = 'D';
    bool floatingEdgeSwipeEnabled = true;
    bool summonOnAppMinimize = true;
    int edgeRevealGesture = 0; // 0=swipe, 1=hover; preserve existing swipe preferences.
    int edgeHoverDelayMs = snowdesktop::dock_settings_rules::kDefaultEdgeHoverDelayMs;
    DockFullscreenPolicy fullscreenPolicy = DockFullscreenPolicy::FullProtection;
    std::vector<DockFullscreenException> fullscreenExceptions;
    std::vector<std::wstring> maximizedAppExceptions;
    std::vector<DockTrayRule> trayApplications = snowdesktop::dock_tray::Defaults();
    // Running applications remain enabled; task thumbnails are optional.
    // Keep the persisted names for compatibility with existing preferences.
    bool showRunningApps = true;
    bool showWindowPreviews = true;
    bool minimizeWindowsIntoApplicationIcon = true;
    bool singleClickLaunchItems = false;
    bool freeItemOrder = false;
    bool startMenuKeepTaskbarHidden = false;
    bool startMenuKeepTaskbarHiddenOnWinKey = false;
    bool startIconBorder = true;
    bool quickSearchIconBorder = true;
    bool recycleBinIconBorder = true;
    bool followComponentAppearance = true;
    bool followComponentCornerRadius = true;
    float cornerRadius = 12.0f;
    float attentionDotSizeScale = snowdesktop::dock_attention_dot::kDefaultSizeScale;
    float attentionDotOffset = snowdesktop::dock_attention_dot::kDefaultOffset;
    int appearancePreset = kAppearancePresetCustom;
    PersonalizationSettings customAppearance;
    DockAppearanceRule maximizedWindow, appWindow;
    int hoverEffect = 2;
    float hoverScale = 1.28f;
    int launchEffect = 1;
    int windowEffect = 1;
    bool systemTaskbarAutoHide = false;
    bool suppressSystemTaskbar = false;
    bool suppressSystemTaskbarAllMonitors = false;
    int systemTaskbarAlignment = 1; // 0=靠左, 1=居中
    bool systemTaskbarBackdropEnabled = false;
    bool systemTaskbarFollowPersonalization = true;
    int systemTaskbarContentTheme = -1; // -1=跟随全局, 0=浅色, 1=深色
    // Windows 10 shares one shell theme across taskbars and system panels.
    int classicTaskbarSystemTheme = -1; // -1=match appearance, 0=light, 1=dark
    PersonalizationSettings systemTaskbarAppearance =
        PersonalizationSettings::AcrylicDarkPreset();
    SystemTaskbarDynamicRule systemTaskbarVisibleWindow;
    SystemTaskbarDynamicRule systemTaskbarMaximizedWindow;
    SystemTaskbarDynamicRule systemTaskbarShellUi;
};
