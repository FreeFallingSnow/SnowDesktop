#include "settings_update_rules.h"
#include "dock/dock_settings.h"
#include "general_settings_types.h"
#include "navigation/navigation_settings_types.h"

#include <cstring>

namespace snowdesktop::settings_update_rules
{

bool IsGeneralContentStorageOnlyCommit(
    const GeneralSettings& before, const GeneralSettings& after)
{
    // Compare all fields so a coalesced unrelated edit still gets its usual
    // side effects, including fields introduced in future settings versions.
    auto storage = before;
    storage.nativeStorageWidgetsEnabled = after.nativeStorageWidgetsEnabled;
    storage.dockContentStorageEnabled = after.dockContentStorageEnabled;
    storage.dockContentStorageDirectory = after.dockContentStorageDirectory;
    return storage == after && before != after;
}

bool IsGeneralShortcutOnlyCommit(
    const GeneralSettings& before,
    const GeneralSettings& after) noexcept
{
    const bool shortcutOrGameModeChanged =
        before.gameMode != after.gameMode ||
        before.forceRestartHotkeyEnabled != after.forceRestartHotkeyEnabled ||
        before.forceRestartHotkeyModifiers != after.forceRestartHotkeyModifiers ||
        before.forceRestartHotkeyVirtualKey != after.forceRestartHotkeyVirtualKey ||
        before.touchSimulationEnabled != after.touchSimulationEnabled ||
        before.touchSimulationModifiers != after.touchSimulationModifiers ||
        before.touchSimulationKey != after.touchSimulationKey ||
        before.softwareDesktopHotkeyEnabled != after.softwareDesktopHotkeyEnabled ||
        before.softwareDesktopHotkeyModifiers != after.softwareDesktopHotkeyModifiers ||
        before.softwareDesktopHotkeyVirtualKey != after.softwareDesktopHotkeyVirtualKey ||
        before.desktopPassthroughHotkeyEnabled !=
            after.desktopPassthroughHotkeyEnabled ||
        before.desktopPassthroughHotkeyModifiers !=
            after.desktopPassthroughHotkeyModifiers ||
        before.desktopPassthroughHotkeyVirtualKey !=
            after.desktopPassthroughHotkeyVirtualKey ||
        before.pageNavigationKeyboardEnabled !=
            after.pageNavigationKeyboardEnabled ||
        before.pageNavigationPreviousModifiers !=
            after.pageNavigationPreviousModifiers ||
        before.pageNavigationPreviousVirtualKey !=
            after.pageNavigationPreviousVirtualKey ||
        before.pageNavigationNextModifiers !=
            after.pageNavigationNextModifiers ||
        before.pageNavigationNextVirtualKey !=
            after.pageNavigationNextVirtualKey ||
        before.gridPreviewHotkeyEnabled != after.gridPreviewHotkeyEnabled ||
        before.gridPreviewHotkeyModifiers != after.gridPreviewHotkeyModifiers ||
        before.gridPreviewHotkeyVirtualKey != after.gridPreviewHotkeyVirtualKey;
    return shortcutOrGameModeChanged &&
        before.agentOperationsEnabled == after.agentOperationsEnabled &&
        before.showAgentInputBorder == after.showAgentInputBorder &&
        before.steamShowRunningStatus == after.steamShowRunningStatus &&
        before.steamRoomVisible == after.steamRoomVisible &&
        before.runtimeModules == after.runtimeModules &&
        before.autoStartEnabled == after.autoStartEnabled &&
        before.autoStartPriority == after.autoStartPriority &&
        before.softwareDesktopEnabled == after.softwareDesktopEnabled &&
        before.nativeStorageWidgetsEnabled == after.nativeStorageWidgetsEnabled &&
        before.dockContentStorageEnabled == after.dockContentStorageEnabled &&
        before.dockContentStorageDirectory == after.dockContentStorageDirectory &&
        before.nativeDesktopArrangeByRows == after.nativeDesktopArrangeByRows &&
        before.nativeDesktopArrangeSplitRows == after.nativeDesktopArrangeSplitRows &&
        before.nativeDesktopArrangeStartNewLine == after.nativeDesktopArrangeStartNewLine &&
        before.diagnosticLogModules == after.diagnosticLogModules &&
        before.diagnosticRetention == after.diagnosticRetention &&
        before.demoModeEnabled == after.demoModeEnabled &&
        before.doubleClickHideDesktop == after.doubleClickHideDesktop &&
        before.desktopPassthroughHoldAltEnabled == after.desktopPassthroughHoldAltEnabled &&
        before.showDesktopOnWallpaperClick == after.showDesktopOnWallpaperClick &&
        before.nativeWindowSlideAnimationEnabled == after.nativeWindowSlideAnimationEnabled &&
        before.desktopIdleHideEnabled == after.desktopIdleHideEnabled &&
        before.desktopIdleHideDelaySeconds == after.desktopIdleHideDelaySeconds &&
        before.desktopIdleHideAutoRestore == after.desktopIdleHideAutoRestore &&
        before.desktopIdleHidePauseWithWindows == after.desktopIdleHidePauseWithWindows &&
        before.screenTimeEnabled == after.screenTimeEnabled &&
        before.contextMenuExpandQuickActions == after.contextMenuExpandQuickActions &&
        before.contextMenuHidePageManagement == after.contextMenuHidePageManagement &&
        before.contextMenuHideMoreManagement == after.contextMenuHideMoreManagement &&
        before.quickNavTheme == after.quickNavTheme &&
        before.collectionPopupTheme == after.collectionPopupTheme &&
        before.quickNavigationAppearance == after.quickNavigationAppearance &&
        before.collectionPopupAppearance == after.collectionPopupAppearance &&
        before.globalQuickNavigationAppearance == after.globalQuickNavigationAppearance &&
        before.globalCollectionPopupAppearance == after.globalCollectionPopupAppearance &&
        before.tooltipAppearanceOverride == after.tooltipAppearanceOverride &&
        before.barPanelAppearanceOverride == after.barPanelAppearanceOverride &&
        before.font == after.font &&
        before.tooltipFontSize == after.tooltipFontSize &&
        before.dockEnabled == after.dockEnabled &&
        before.statusBar == after.statusBar &&
        before.animationMode == after.animationMode &&
        before.popupAnimationEffect == after.popupAnimationEffect &&
        before.barPopupAnimationEffect == after.barPopupAnimationEffect &&
        before.contextMenuSubmenuEffect == after.contextMenuSubmenuEffect &&
        before.widgetHoverExpandEffect == after.widgetHoverExpandEffect &&
        before.widgetHoverVisibilityEffect == after.widgetHoverVisibilityEffect &&
        before.animationSpeed == after.animationSpeed &&
        before.animationSpeedOverrides == after.animationSpeedOverrides &&
        before.animationFrameLimit == after.animationFrameLimit &&
        before.animationEnergySaver == after.animationEnergySaver &&
        before.animationOnBattery == after.animationOnBattery &&
        std::strcmp(before.language, after.language) == 0;
}

bool IsGeneralLoggingOnlyCommit(const GeneralSettings& before,
    const GeneralSettings& after) noexcept
{
    return (before.diagnosticLogModules != after.diagnosticLogModules ||
        before.diagnosticRetention != after.diagnosticRetention) &&
        before.gameMode == after.gameMode &&
        before.agentOperationsEnabled == after.agentOperationsEnabled &&
        before.showAgentInputBorder == after.showAgentInputBorder &&
        before.steamShowRunningStatus == after.steamShowRunningStatus &&
        before.steamRoomVisible == after.steamRoomVisible &&
        before.runtimeModules == after.runtimeModules &&
        before.autoStartEnabled == after.autoStartEnabled &&
        before.autoStartPriority == after.autoStartPriority &&
        before.softwareDesktopEnabled == after.softwareDesktopEnabled &&
        before.nativeStorageWidgetsEnabled == after.nativeStorageWidgetsEnabled &&
        before.dockContentStorageEnabled == after.dockContentStorageEnabled &&
        before.dockContentStorageDirectory == after.dockContentStorageDirectory &&
        before.nativeDesktopArrangeByRows == after.nativeDesktopArrangeByRows &&
        before.nativeDesktopArrangeSplitRows == after.nativeDesktopArrangeSplitRows &&
        before.nativeDesktopArrangeStartNewLine == after.nativeDesktopArrangeStartNewLine &&
        before.softwareDesktopHotkeyEnabled == after.softwareDesktopHotkeyEnabled &&
        before.softwareDesktopHotkeyModifiers == after.softwareDesktopHotkeyModifiers &&
        before.softwareDesktopHotkeyVirtualKey == after.softwareDesktopHotkeyVirtualKey &&
        before.forceRestartHotkeyEnabled == after.forceRestartHotkeyEnabled &&
        before.forceRestartHotkeyModifiers == after.forceRestartHotkeyModifiers &&
        before.forceRestartHotkeyVirtualKey == after.forceRestartHotkeyVirtualKey &&
        before.touchSimulationEnabled == after.touchSimulationEnabled &&
        before.touchSimulationModifiers == after.touchSimulationModifiers &&
        before.touchSimulationKey == after.touchSimulationKey &&
        before.demoModeEnabled == after.demoModeEnabled &&
        before.doubleClickHideDesktop == after.doubleClickHideDesktop &&
        before.showDesktopOnWallpaperClick == after.showDesktopOnWallpaperClick &&
        before.nativeWindowSlideAnimationEnabled == after.nativeWindowSlideAnimationEnabled &&
        before.desktopIdleHideEnabled == after.desktopIdleHideEnabled &&
        before.desktopIdleHideDelaySeconds == after.desktopIdleHideDelaySeconds &&
        before.desktopIdleHideAutoRestore == after.desktopIdleHideAutoRestore &&
        before.desktopIdleHidePauseWithWindows == after.desktopIdleHidePauseWithWindows &&
        before.screenTimeEnabled == after.screenTimeEnabled &&
        before.desktopPassthroughHotkeyEnabled == after.desktopPassthroughHotkeyEnabled &&
        before.desktopPassthroughHotkeyModifiers == after.desktopPassthroughHotkeyModifiers &&
        before.desktopPassthroughHotkeyVirtualKey == after.desktopPassthroughHotkeyVirtualKey &&
        before.desktopPassthroughHoldAltEnabled == after.desktopPassthroughHoldAltEnabled &&
        before.pageNavigationKeyboardEnabled == after.pageNavigationKeyboardEnabled &&
        before.pageNavigationPreviousModifiers == after.pageNavigationPreviousModifiers &&
        before.pageNavigationPreviousVirtualKey == after.pageNavigationPreviousVirtualKey &&
        before.pageNavigationNextModifiers == after.pageNavigationNextModifiers &&
        before.pageNavigationNextVirtualKey == after.pageNavigationNextVirtualKey &&
        before.gridPreviewHotkeyEnabled == after.gridPreviewHotkeyEnabled &&
        before.gridPreviewHotkeyModifiers == after.gridPreviewHotkeyModifiers &&
        before.gridPreviewHotkeyVirtualKey == after.gridPreviewHotkeyVirtualKey &&
        before.quickNavTheme == after.quickNavTheme &&
        before.collectionPopupTheme == after.collectionPopupTheme &&
        before.quickNavigationAppearance == after.quickNavigationAppearance &&
        before.collectionPopupAppearance == after.collectionPopupAppearance &&
        before.globalQuickNavigationAppearance == after.globalQuickNavigationAppearance &&
        before.globalCollectionPopupAppearance == after.globalCollectionPopupAppearance &&
        before.tooltipAppearanceOverride == after.tooltipAppearanceOverride &&
        before.barPanelAppearanceOverride == after.barPanelAppearanceOverride &&
        before.dockEnabled == after.dockEnabled &&
        before.statusBar == after.statusBar &&
        before.animationMode == after.animationMode &&
        before.popupAnimationEffect == after.popupAnimationEffect &&
        before.barPopupAnimationEffect == after.barPopupAnimationEffect &&
        before.contextMenuSubmenuEffect == after.contextMenuSubmenuEffect &&
        before.widgetHoverExpandEffect == after.widgetHoverExpandEffect &&
        before.widgetHoverVisibilityEffect == after.widgetHoverVisibilityEffect &&
        before.animationSpeed == after.animationSpeed &&
        before.animationSpeedOverrides == after.animationSpeedOverrides &&
        before.animationFrameLimit == after.animationFrameLimit &&
        before.animationEnergySaver == after.animationEnergySaver &&
        before.animationOnBattery == after.animationOnBattery &&
        before.calendarDisplay == after.calendarDisplay &&
        before.shellExtensions == after.shellExtensions &&
        before.contextMenuExpandQuickActions == after.contextMenuExpandQuickActions &&
        before.contextMenuHidePageManagement == after.contextMenuHidePageManagement &&
        before.contextMenuHideMoreManagement == after.contextMenuHideMoreManagement &&
        before.font == after.font &&
        before.tooltipFontSize == after.tooltipFontSize &&
        std::strcmp(before.language, after.language) == 0;
}

bool IsNavigationShortcutOnlyCommit(
    const NavigationSettings& before,
    const NavigationSettings& after)
{
    const bool shortcutChanged = before.enabled != after.enabled ||
        before.modifiers != after.modifiers ||
        before.virtualKey != after.virtualKey;
    NavigationSettings comparable = before;
    comparable.enabled = after.enabled;
    comparable.modifiers = after.modifiers;
    comparable.virtualKey = after.virtualKey;
    return shortcutChanged && comparable == after;
}

bool IsFloatingDockShortcutOnlyCommit(
    const DockSettings& before,
    const DockSettings& after) noexcept
{
    const bool shortcutChanged =
        before.floatingShortcutMode != after.floatingShortcutMode ||
        before.floatingHotkeyModifiers != after.floatingHotkeyModifiers ||
        before.floatingHotkeyVirtualKey != after.floatingHotkeyVirtualKey;
    if (!shortcutChanged)
        return false;

    DockSettings comparableBefore = before;
    DockSettings comparableAfter = after;
    NormalizeDockSettings(comparableBefore);
    NormalizeDockSettings(comparableAfter);
    comparableBefore.floatingShortcutMode =
        comparableAfter.floatingShortcutMode;
    comparableBefore.floatingHotkeyModifiers =
        comparableAfter.floatingHotkeyModifiers;
    comparableBefore.floatingHotkeyVirtualKey =
        comparableAfter.floatingHotkeyVirtualKey;
    return comparableBefore == comparableAfter;
}

} // namespace snowdesktop::settings_update_rules
