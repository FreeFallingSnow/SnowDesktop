#pragma once

#include <windows.h>
#include "platform/runtime_module_types.h"
#include "diagnostics/diagnostic_retention.h"
#include "platform/auto_start_rules.h"
#include "desktop/desktop_idle_hide_preferences.h"

#include <string>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "animation_preferences.h"
#include "ui/render/app_font_types.h"
#include "ui/render/native_tooltip_settings.h"
#include "ui/input/touch_simulator.h"
#include "system/calendar/calendar_display.h"
#include "dock/dock_layout_settings.h"
#include "theme/surface_theme_types.h"
#include "shell_extension_settings_types.h"
#include "system/status_bar/status_bar_settings_types.h"

struct GameModeSettings
{
    static constexpr std::size_t MaxApplications = 128;
    UINT hotkeyModifiers = 0;
    UINT hotkeyVirtualKey = 0;
    bool automatic = false;
    bool anyFullscreen = false;
    bool maskDockWidgets = true;
    bool maskStatusInformation = true;
    bool reclaimResources = false;
    std::vector<std::wstring> games;
    std::vector<std::wstring> fullscreenExclusions;

    bool operator==(const GameModeSettings&) const = default;
};

struct GeneralSettings
{
    // Runtime projection of SnowDesktop's unified per-user logon task. The
    // scheduled task remains the source of truth for both fields.
    bool autoStartEnabled = false;
    int autoStartPriority = snowdesktop::kUnavailableAutoStartPriority;
    bool agentOperationsEnabled = false;
    bool showAgentInputBorder = true;
    bool steamShowRunningStatus = false;
    bool steamRoomVisible = false;
    snowdesktop::runtime_modules::Policy runtimeModules;
    bool softwareDesktopEnabled = true;
    bool dockContentStorageEnabled = false;
    // Preserve the standalone Dock preference across enabling and disabling storage widgets.
    bool nativeStorageWidgetsEnabled = false;
    bool UsesContentStorage() const noexcept { return dockContentStorageEnabled || nativeStorageWidgetsEnabled; }
    std::wstring dockContentStorageDirectory;
    bool nativeDesktopArrangeByRows = false;
    bool nativeDesktopArrangeSplitRows = false;
    bool nativeDesktopArrangeStartNewLine = true;
    bool softwareDesktopHotkeyEnabled = false;
    UINT softwareDesktopHotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT softwareDesktopHotkeyVirtualKey = 'S';
    bool forceRestartHotkeyEnabled = true;
    UINT forceRestartHotkeyModifiers = MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
    UINT forceRestartHotkeyVirtualKey = 'S';
    bool touchSimulationEnabled = false;
    UINT touchSimulationModifiers = 0;
    UINT touchSimulationKey = snowdesktop::touch_simulation::DefaultKey;
    std::uint32_t diagnosticLogModules = 0;
    snowdesktop::diagnostics::Retention diagnosticRetention;
    bool demoModeEnabled = false;
    bool doubleClickHideDesktop = false;
    static constexpr bool kDefaultShowDesktopOnWallpaperClick = true;
    static constexpr bool kDefaultNativeWindowSlideAnimationEnabled = true;
    bool showDesktopOnWallpaperClick = kDefaultShowDesktopOnWallpaperClick;
    bool nativeWindowSlideAnimationEnabled = kDefaultNativeWindowSlideAnimationEnabled;
    bool desktopIdleHideEnabled = false;
    int desktopIdleHideDelaySeconds = snowdesktop::desktop_idle_hide::kDefaultDelaySeconds;
    bool desktopIdleHideAutoRestore = true;
    bool desktopIdleHidePauseWithWindows = false;
    // Missing values stay enabled so an upgrade starts collecting. The
    // settings page can turn collection off without deleting history.
    bool screenTimeEnabled = true;
    GameModeSettings gameMode;
    // The shortcut toggles temporary desktop/Dock passthrough; only this
    // shortcut preference is persisted, never the active passthrough state.
    bool desktopPassthroughHotkeyEnabled = false;
    UINT desktopPassthroughHotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT desktopPassthroughHotkeyVirtualKey = VK_OEM_3;
    bool desktopPassthroughHoldAltEnabled = false;
    bool pageNavigationKeyboardEnabled = true;
    UINT pageNavigationPreviousModifiers = 0;
    UINT pageNavigationPreviousVirtualKey = VK_PRIOR;
    UINT pageNavigationNextModifiers = 0;
    UINT pageNavigationNextVirtualKey = VK_NEXT;
    bool gridPreviewHotkeyEnabled = false;
    UINT gridPreviewHotkeyModifiers = 0;
    UINT gridPreviewHotkeyVirtualKey = VK_MENU;
    int quickNavTheme = 1;
    // 0=dark, 1=light, 2=dark acrylic, 3=light acrylic.
    // Dark preserves the legacy collection-popup appearance when absent.
    int collectionPopupTheme = 0;
    snowdesktop::SurfaceTheme quickNavigationAppearance;
    snowdesktop::SurfaceTheme collectionPopupAppearance;
    // Last successfully applied bindings; independent surfaces keep their own
    // snapshots. Missing fields preserve the legacy global-preset resolver.
    snowdesktop::SurfaceTheme globalQuickNavigationAppearance;
    snowdesktop::SurfaceTheme globalCollectionPopupAppearance;
    snowdesktop::PopupAppearanceRule tooltipAppearanceOverride;
    snowdesktop::PopupAppearanceRule barPanelAppearanceOverride;
    bool dockEnabled = kDefaultDockEnabled;
    snowdesktop::StatusBarSettings statusBar;
    int animationMode = snowdesktop::animation::DefaultMode;
    int popupAnimationEffect = 2;
    int barPopupAnimationEffect = snowdesktop::animation::BarSlide;
    int contextMenuSubmenuEffect = snowdesktop::animation::submenu_effect::Off;
    int widgetHoverExpandEffect = snowdesktop::animation::NoEffect;
    static constexpr int kDefaultWidgetHoverVisibilityEffect = snowdesktop::animation::Fade;
    int widgetHoverVisibilityEffect = kDefaultWidgetHoverVisibilityEffect;
    int animationSpeed = 1;
    snowdesktop::animation::SpeedOverrides animationSpeedOverrides;
    int animationFrameLimit = 0;
    bool animationEnergySaver = true;
    bool animationOnBattery = false;
    snowdesktop::calendar::DisplayPreferences calendarDisplay;
    snowdesktop::shell_extensions::Preferences shellExtensions;
    bool contextMenuExpandQuickActions = false;
    bool contextMenuHidePageManagement = false;
    bool contextMenuHideMoreManagement = false;
    snowdesktop::app_fonts::Selection font;
    int tooltipFontSize = snowdesktop::kDefaultTooltipFontSize;
    char language[85] = "system";
    bool operator==(const GeneralSettings&) const = default;
};
