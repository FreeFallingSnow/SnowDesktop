#pragma once

#include "settings_ipc_codec.h"
#include "platform/runtime_module_status.h"
#include "settings_snapshot.h"
#include "settings_host_actions.h"
#include "widget/settings/widget_settings_service.h"
#include "layout/page_layout_settings.h"
#include "icons/large_icon_settings.h"
#include "icons/icon_appearance.h"
#include "icons/icon_library.h"
#include "settings_search_index.h"

// Private same-executable wire schema. Keep field lists explicit: no
// runtime pointers, object layout, native padding or persistence APIs.
namespace snowdesktop::settings_ipc
{
#define SD_IPC_FIELDS(Type, ...) \
    template<> struct Fields<Type> { \
        static constexpr std::string_view Names = #__VA_ARGS__; \
        template<class Value> static auto Tie(Value& v) { return std::tie(__VA_ARGS__); } \
    }

SD_IPC_FIELDS(EdgeLightSettings, v.direction, v.spread, v.feather, v.ambient, v.primary, v.opposite, v.minimumWidth, v.widthVariation, v.innerGlow, v.outerGlow, v.glowStrength, v.glowFalloff, v.glowThreshold, v.shadowStrength, v.shadowFalloff);
SD_IPC_FIELDS(PanelGradientStop, v.position, v.color, v.opacity);
SD_IPC_FIELDS(PanelGradient, v.enabled, v.angle, v.start, v.end, v.stops);
SD_IPC_FIELDS(PersonalizationSettings,
    v.widgetBgR, v.widgetBgG, v.widgetBgB, v.widgetBorderR,
    v.widgetBorderG, v.widgetBorderB, v.widgetAlpha, v.widgetBorderAlpha,
    v.widgetBorderWidth, v.widgetEdgeHighlightEnabled, v.widgetEdgeHighlightWidth, v.widgetEdgeHighlightStrength, v.edgeLight,
    v.gradientEndA, v.nativeWidgetScale, v.barHeight, v.scrollableTitleBarOnTop, v.widgetTransformCursors, v.categorizedTabHeight, v.luaWidgetContentRowHeight,
    v.showCategoryTabCounts, v.showGroupTabCounts, v.popupHoverOpen, v.popupHoverDelayMs, v.popupCloseOnMouseLeave, v.backgroundPreset, v.cornerRadius, v.contextMenuStyle,
    v.glassEnabled, v.glassBlurRadius, v.acrylicEnabled, v.contentTheme, v.panelGradient,
    v.groupTabHoverSwitch, v.categoryTabHoverSwitch, v.tabHoverDelayMs,
    v.windowPinBorderEnabled, v.windowPinBorderR, v.windowPinBorderG, v.windowPinBorderB,
    v.windowPinBorderWidth, v.windowPinBorderOpacity, v.folderDoubleClickPreview);
SD_IPC_FIELDS(SurfaceTheme, v.mode, v.customized, v.appearance);
SD_IPC_FIELDS(BarMonitorTheme, v.preset, v.appearance);
SD_IPC_FIELDS(BarMonitorThemes, v.defaultTheme, v.appWindow, v.maximizedWindow);
SD_IPC_FIELDS(StatusBarAppearanceRule, v.enabled, v.theme);
SD_IPC_FIELDS(SystemTaskbarDynamicRule,
    v.enabled, v.themeMode, v.contentTheme, v.appearance);
SD_IPC_FIELDS(DockAppearanceRule, v.enabled, v.appearancePreset, v.appearance);
SD_IPC_FIELDS(DockFullscreenException, v.executable, v.policy);
SD_IPC_FIELDS(DockFullscreenApplication, v.name, v.executable);
SD_IPC_FIELDS(DockTrayRule, v.executable, v.matchPath, v.enabled, v.doubleClick);
SD_IPC_FIELDS(DockMonitorOverride, v.position, v.edgeAttached, v.edgeCentered, v.singleIsland, v.thicknessScale,
    v.showOnlyWhenSummoned, v.allowDesktopContentOverlap, v.reserveScreenSpace,
    v.showFrequentItems, v.keepWhenDesktopHidden, v.showRunningArea,
    v.hoverEffect, v.hoverScale, v.launchEffect, v.windowEffect);
SD_IPC_FIELDS(StatusBarMonitorOverride, v.position, v.scale, v.showOnlyWhenSummoned, v.reserveScreenSpace, v.edgeRevealGesture,
    v.controlCenterSingleIcon);
SD_IPC_FIELDS(PresetBarVisibility, v.reserveScreenSpace, v.showOnlyWhenSummoned);
SD_IPC_FIELDS(DesktopStyleOptions, v.companionPosition, v.companionAttached, v.companion,
    v.island, v.merged, v.side, v.islandStatus, v.sideStatus);
SD_IPC_FIELDS(DesktopStylePreferences, v.first, v.last, v.other);
SD_IPC_FIELDS(DockSettings, v.desktopStylePresets,
    v.position, v.edgeAttached, v.edgeDistanceScale, v.floatingShortcutMode, v.floatingHotkeyModifiers,
    v.floatingHotkeyVirtualKey, v.floatingEdgeSwipeEnabled, v.summonOnAppMinimize, v.edgeRevealGesture, v.edgeHoverDelayMs, v.fullscreenPolicy, v.fullscreenExceptions, v.maximizedAppExceptions, v.monitorScope, v.monitorVisibility, v.showWindowsButton,
    v.showQuickSearchButton, v.startIconBorder, v.quickSearchIconBorder, v.recycleBinIconBorder,
    v.showRunningApps, v.showWindowPreviews, v.minimizeWindowsIntoApplicationIcon, v.singleClickLaunchItems, v.freeItemOrder, v.startMenuKeepTaskbarHidden, v.startMenuKeepTaskbarHiddenOnWinKey, v.showFrequentItems, v.keepWhenDesktopHidden,
    v.allowDesktopContentOverlap, v.showOnlyWhenSummoned, v.reserveScreenSpace, v.lastMonitorUseHomeSize, v.mergedBarHeight, v.frequentItemCount, v.thicknessScale, v.mergedIconScale,
    v.systemTaskbarAutoHide, v.suppressSystemTaskbar, v.suppressSystemTaskbarAllMonitors, v.systemTaskbarAlignment, v.systemTaskbarBackdropEnabled, v.systemTaskbarFollowPersonalization,
    v.systemTaskbarContentTheme, v.systemTaskbarAppearance, v.systemTaskbarVisibleWindow, v.systemTaskbarMaximizedWindow,
    v.systemTaskbarShellUi, v.hoverEffect, v.hoverScale, v.launchEffect, v.windowEffect,
    v.followComponentAppearance, v.customAppearance, v.appearancePreset, v.classicTaskbarSystemTheme, v.trayApplications,
    v.followComponentCornerRadius, v.cornerRadius, v.attentionDotSizeScale, v.attentionDotOffset,
    v.blurReservedSpace, v.maximizedWindow, v.appWindow,
    v.edgeCentered, v.singleIsland, v.showWindowTitles, v.windowTitlesOnlyMultiple, v.lastMonitorOverride, v.otherMonitorOverride,
    v.lastMonitorThemes, v.otherMonitorThemes, v.runningAreaCurrentMonitorOnly, v.mergedCenterWidthScalePercent);
SD_IPC_FIELDS(NavigationSettings,
    v.enabled, v.modifiers, v.virtualKey, v.desktopViewMode, v.lastCollapsed, v.layout, v.prefixes, v.defaultEngine, v.engines, v.colors,
    v.mappingViewMode, v.widgetSortByInitial, v.appSuggestionsEnabled, v.favoritesEnabled, v.favorites);
SD_IPC_FIELDS(QuickNavigationLayout, v.expandedWidth, v.collapsedWidth, v.maximumHeight,
    v.visibleRows, v.padding, v.searchHeight, v.iconSize, v.gridGap, v.rowGap,
    v.fontSize, v.secondaryFontSize, v.searchFontSize, v.resultRowHeight, v.labelLines,
    v.cornerRadius, v.searchRadius, v.tabRadius, v.itemRadius);
SD_IPC_FIELDS(QuickNavigationSearchEngine, v.id, v.name, v.prefix, v.url);
SD_IPC_FIELDS(QuickNavigationFavorite, v.type, v.target, v.desktopKey, v.name);
SD_IPC_FIELDS(calendar::DisplayPreferences, v.enabled, v.calendar, v.holidaysEnabled, v.region);
SD_IPC_FIELDS(shell_extensions::Selection, v.provider, v.command, v.label, v.placement);
SD_IPC_FIELDS(shell_extensions::HiddenItem, v.id, v.context);
SD_IPC_FIELDS(shell_extensions::Rule, v.id, v.category, v.shown);
SD_IPC_FIELDS(shell_extensions::LocationOverride, v.id, v.context, v.visibility);
SD_IPC_FIELDS(shell_extensions::Preferences, v.enabled, v.selections, v.hidden, v.shown, v.rulesVersion, v.rules, v.overrides, v.showAll);
SD_IPC_FIELDS(TrayPanelSettings, v.id, v.horizontalScroll, v.items);
SD_IPC_FIELDS(StatusBarItemMonitorVisibility,
    v.menu, v.cpu, v.memory, v.gpu, v.processorPower, v.traffic, v.diskIo, v.tray, v.controlCenter,
    v.clock, v.notifications, v.quickSearch, v.taskView, v.foregroundAppName, v.showDesktop);
SD_IPC_FIELDS(StatusBarSettings,
    v.enabled, v.position, v.monitorScope, v.monitorVisibility, v.scale, v.theme,
    v.clock, v.tray, v.network, v.volume, v.battery, v.controlCenter,
    v.cpu, v.memory, v.gpu, v.traffic, v.audioControls, v.brightnessControls,
    v.wifiControls, v.bluetoothControls, v.mediaControls, v.powerControls,
    v.pinnedTrayItems, v.trayOrder, v.menu, v.quickSearch, v.taskView,
    v.clockSystemPanel, v.controlCenterSystemPanel, v.inputMethodSystemPanel, v.leftOrder, v.rightOrder,
    v.legacyShellUi, v.maximizedWindow, v.legacyVisibleWindow, v.noWindow, v.inputMethod,
    v.quickControlOrder, v.hiddenQuickControls, v.clockShowSeconds, v.timeNotificationRightAligned, v.batteryPercentage, v.showDesktop,
    v.controlCenterSingleIcon, v.notifications, v.reserveScreenSpace, v.summonOnlyWhenMaximizedApps, v.showOnlyWhenSummoned, v.edgeRevealGesture,
    v.foregroundAppName, v.foregroundAppNameCentered, v.appWindow, v.metricOrder,
    v.lastMonitorOverride, v.otherMonitorOverride, v.lastMonitorThemes, v.otherMonitorThemes,
    v.trayHorizontalScroll, v.trayPanels,
    v.cpuTemperature, v.cpuPower, v.cpuFrequency, v.gpuTemperature, v.gpuPower, v.gpuFrequency, v.gpuAdapterId,
    v.processorPower, v.diskIo, v.itemMonitorVisibility,
    v.foregroundAppNameBefore, v.foregroundAppNameAfter);
SD_IPC_FIELDS(app_fonts::Selection, v.package, v.family);
SD_IPC_FIELDS(PopupAppearanceRule, v.enabled, v.theme);
SD_IPC_FIELDS(runtime_modules::Target, v.process, v.name, v.explorer, v.access, v.hook32);
SD_IPC_FIELDS(runtime_modules::SkippedWindow, v.process, v.name, v.title);
SD_IPC_FIELDS(runtime_modules::Status, v.module, v.allowed, v.active, v.error, v.residencyKnown, v.targets, v.administratorTargets, v.fullscreenSkipped);
SD_IPC_FIELDS(taskbar_hook::SymbolStatus, v.phase, v.received, v.total, v.error, v.step);
SD_IPC_FIELDS(runtime_modules::Snapshot, v.policyRevision, v.modules, v.explorerSymbols, v.taskbarSymbols, v.showDesktopFallback);
SD_IPC_FIELDS(runtime_modules::Policy, v.allowed);
SD_IPC_FIELDS(GameModeSettings,
    v.hotkeyModifiers, v.hotkeyVirtualKey, v.automatic, v.anyFullscreen,
    v.maskDockWidgets, v.maskStatusInformation, v.games, v.fullscreenExclusions, v.reclaimResources);
SD_IPC_FIELDS(animation::SpeedOverrides, v.popup, v.windowTransition, v.contextMenu);

SD_IPC_FIELDS(diagnostics::Retention, v.dumpCount, v.dumpMiB, v.dumpDays, v.logMiB, v.automatic);
SD_IPC_FIELDS(GeneralSettings,
    v.agentOperationsEnabled, v.showAgentInputBorder, v.steamShowRunningStatus, v.steamRoomVisible, v.runtimeModules,
    v.diagnosticLogModules, v.diagnosticRetention, v.autoStartEnabled, v.autoStartPriority, v.softwareDesktopEnabled, v.dockContentStorageEnabled, v.nativeStorageWidgetsEnabled, v.dockContentStorageDirectory, v.demoModeEnabled, v.doubleClickHideDesktop,
    v.desktopIdleHideEnabled, v.desktopIdleHideDelaySeconds, v.desktopIdleHideAutoRestore, v.desktopIdleHidePauseWithWindows,
    v.screenTimeEnabled,
    v.softwareDesktopHotkeyEnabled, v.softwareDesktopHotkeyModifiers, v.softwareDesktopHotkeyVirtualKey,
    v.forceRestartHotkeyEnabled, v.forceRestartHotkeyModifiers, v.forceRestartHotkeyVirtualKey,
    v.desktopPassthroughHotkeyEnabled, v.desktopPassthroughHotkeyModifiers, v.desktopPassthroughHotkeyVirtualKey,
    v.desktopPassthroughHoldAltEnabled, v.pageNavigationKeyboardEnabled,
    v.pageNavigationPreviousModifiers, v.pageNavigationPreviousVirtualKey, v.pageNavigationNextModifiers, v.pageNavigationNextVirtualKey,
    v.quickNavTheme, v.collectionPopupTheme, v.dockEnabled,
    v.calendarDisplay, v.language, v.font, v.animationMode, v.popupAnimationEffect, v.barPopupAnimationEffect, v.animationSpeed,
    v.animationSpeedOverrides,
    v.contextMenuSubmenuEffect,
    v.widgetHoverExpandEffect, v.widgetHoverVisibilityEffect,
    v.animationFrameLimit, v.animationEnergySaver, v.animationOnBattery,
    v.quickNavigationAppearance, v.collectionPopupAppearance, v.globalQuickNavigationAppearance,
    v.globalCollectionPopupAppearance, v.tooltipAppearanceOverride, v.barPanelAppearanceOverride, v.shellExtensions, v.statusBar,
    v.contextMenuExpandQuickActions, v.contextMenuHidePageManagement, v.contextMenuHideMoreManagement, v.tooltipFontSize,
    v.gridPreviewHotkeyEnabled, v.gridPreviewHotkeyModifiers, v.gridPreviewHotkeyVirtualKey,
    v.touchSimulationEnabled, v.touchSimulationModifiers, v.touchSimulationKey,
    v.showDesktopOnWallpaperClick, v.nativeWindowSlideAnimationEnabled, v.gameMode,
    v.nativeDesktopArrangeByRows, v.nativeDesktopArrangeStartNewLine, v.nativeDesktopArrangeSplitRows);
SD_IPC_FIELDS(CategoryRule,
    v.id, v.customLabel, v.extensions, v.enabled);
SD_IPC_FIELDS(CategorySettings,
    v.tabFontSize, v.rules, v.collectProgramsEnabled);
SD_IPC_FIELDS(IconBeautifySettings,
    v.enabled, v.preset, v.mode, v.backgroundOpacity,
    v.glassEnabled, v.glassBlurRadius, v.edgeHighlightEnabled,
    v.edgeHighlightWidth, v.edgeHighlightStrength, v.edgeLight,
    v.gradientEnabled, v.gradientDirection, v.backgroundStartR, v.backgroundStartG,
    v.backgroundStartB, v.backgroundEndR, v.backgroundEndG, v.backgroundEndB,
    v.shape, v.contentScale, v.textureHighlightStrength, v.textureHighlightSize,
    v.textureHighlightAngle, v.textureShadeStrength, v.textureEdgeHighlight, v.filterEnabled,
    v.filterStrength, v.filterTintR, v.filterTintG, v.filterTintB,
    v.outlineEnabled, v.outlineWidth, v.outlineOpacity, v.outlineR,
    v.outlineG, v.outlineB, v.shadowStrength, v.backgroundSource, v.backgroundGradient, v.filterMode);
SD_IPC_FIELDS(IconShadowSettings, v.fan, v.dock, v.exposedWidget, v.desktop, v.popup, v.quickNavigation, v.subject,
    v.fanStrength, v.dockStrength, v.exposedWidgetStrength, v.desktopStrength, v.popupStrength, v.quickNavigationStrength,
    v.subjectStrength, v.dockThumbnailBadge, v.dockThumbnailBadgeStrength);
SD_IPC_FIELDS(DesktopDisplaySettings,
    v.dockEnabled, v.iconSpacingScale,
    v.scrollingIconSpacingYScale, v.listRowSpacingScale,
    v.itemIconSizeScale, v.iconOpacity, v.exposedWidgetIconOpacity,
    v.titleOpacity, v.titleShadowStrength, v.exposedWidgetTitleOpacity,
    v.exposedWidgetTitleShadowStrength, v.itemFontSizeCu,
    v.listItemFontSizeCu, v.fanTitleFontSizeCu, v.itemFontWeight, v.desktopTitleLines, v.largeFolderTitleLines, v.scrollingTitleLines, v.shortcutArrowMode, v.iconBeautify, v.titleEllipsis, v.groupComponentBadges, v.beautifyFileThumbnails,
    v.iconShadows);
SD_IPC_FIELDS(SettingsRoute,
    v.page, v.widgetInstanceId, v.focusId, v.itemKey, v.guideTopic, v.widgetSurface);
SD_IPC_FIELDS(LargeIconSettingsRequest, v.key, v.session, v.revision, v.action, v.config, v.path, v.fields);
SD_IPC_FIELDS(IconAppearanceRecord, v.target, v.name, v.settings, v.themeId, v.available, v.followGlobalTheme);
SD_IPC_FIELDS(IconAppearanceChoice, v.id, v.name, v.settings);
SD_IPC_FIELDS(IconAppearanceRequest, v.action, v.target, v.session, v.revision, v.settings, v.themeId, v.followGlobalTheme);
SD_IPC_FIELDS(IconAppearanceSnapshot, v.entries, v.themes, v.current, v.session, v.revision,
    v.succeeded, v.available, v.independent, v.error, v.previewPng, v.nativeControlSource, v.globalSettings);
SD_IPC_FIELDS(IconLibraryGroup, v.id, v.name, v.source, v.packageId, v.packageVersion, v.sourceUri, v.shareTitle, v.description, v.license, v.author, v.rightsConfirmed, v.workshopItem, v.workshopOwner, v.workshopHash, v.publishedUrl, v.accounts);
SD_IPC_FIELDS(IconLibraryEntry, v.id, v.format, v.name, v.previewPath, v.width, v.height, v.missing,
    v.source, v.packageId, v.packageVersion, v.packageEntryId, v.uses, v.groupIds, v.localOwned, v.groupNames);
SD_IPC_FIELDS(IconLibraryRequest, v.action, v.ids, v.paths, v.name, v.destination, v.target, v.format, v.session, v.revision, v.groupId, v.title, v.description, v.license, v.coverPath, v.rightsConfirmed, v.preparationId, v.operationId);
SD_IPC_FIELDS(IconLibrarySnapshot, v.groups, v.entries, v.imported, v.importedGroupId, v.failures, v.revision, v.session, v.busy, v.succeeded,
    v.error, v.target, v.targetName, v.workshopAvailable, v.coverPath, v.preparationId, v.publishedUrl, v.completedAction, v.operationId, v.progress, v.hasOverride);
SD_IPC_FIELDS(LargeIconSettingsSnapshot, v.key, v.name, v.imagePath, v.session, v.revision,
    v.available, v.editable, v.succeeded, v.maxColumns, v.maxRows, v.config, v.error,
    v.landscapePath, v.portraitPath, v.source, v.landscapeSource, v.portraitSource, v.accent, v.gameCoverContent,
    v.frameWidth, v.frameHeight, v.frameColumns, v.frameRows, v.frameLimit, v.unitScale, v.durationScale, v.frameWidths, v.frameHeights, v.animations, v.neutral,
    v.defaultConfig, v.imageWidth, v.imageHeight, v.hasEdgeColor, v.loading, v.edgeColor, v.itemCount, v.anyFill, v.mixedFields);
SD_IPC_FIELDS(SettingsActionResult,
    v.status, v.completedDomains, v.failedDomains, v.message, v.dockApplications);
SD_IPC_FIELDS(SettingsValues,
    v.personalization, v.dock, v.navigation, v.general,
    v.category, v.desktop);
SD_IPC_FIELDS(SettingsDomainRevisions,
    v.personalization, v.dock, v.systemTaskbar, v.navigation,
    v.general, v.category, v.desktop);
SD_IPC_FIELDS(DesktopContentMigrationStatus, v.completed, v.total, v.running, v.failed, v.storing, v.locationLocked);
SD_IPC_FIELDS(SettingsSnapshot,
    v.revision, v.generation, v.initialized, v.sessionActive,
    v.route, v.values, v.domainRevisions, v.dirtyDomains,
    v.pendingPreviewDomains, v.pendingCommitDomains, v.retryRequired, v.externalReplacementPending,
    v.lastActionMessage, v.desktopContentMigration);
SD_IPC_FIELDS(SettingsHostActions::Request,
    v.action, v.widgetInstanceId, v.value, v.boolValue,
    v.hotkeyTarget, v.modifiers, v.virtualKey,
    v.desktopStyleDockPosition, v.desktopStyleDockAttached, v.desktopStyleMonitorRole, v.barMonitorVisibility);
SD_IPC_FIELDS(PageLayoutEntry,
    v.id, v.name, v.columns, v.rows, v.itemCount,
    v.widgetCount, v.guideCount, v.role, v.monitorOrdinal, v.visible,
    v.activeOnLastMonitor, v.maxColumns, v.maxRows, v.gridConfigured);
SD_IPC_FIELDS(PageLayoutSnapshot,
    v.revision, v.monitorCount, v.pages, v.editable, v.nativePages);
SD_IPC_FIELDS(PageRemovalImpact,
    v.valid, v.itemCount, v.widgetCount, v.addedPageCount);
SD_IPC_FIELDS(PageGridChangeImpact,
    v.valid, v.pageId, v.previousColumns, v.previousRows,
    v.columns, v.rows, v.displacedItemCount, v.displacedWidgetCount,
    v.resizedWidgetCount);
SD_IPC_FIELDS(PageLayoutOperationResult,
    v.status, v.message, v.snapshot);
SD_IPC_FIELDS(StaticSettingSearchDescriptor,
    v.page, v.focusId, v.label, v.description,
    v.context, v.keywords, v.visible);
SD_IPC_FIELDS(WidgetSettingSearchFieldDescriptor,
    v.key, v.focusId, v.label, v.description,
    v.groupLabel, v.visible);
SD_IPC_FIELDS(WidgetSettingsSearchDescriptor,
    v.instanceId, v.widgetName, v.fields, v.installed,
    v.visible);
SD_IPC_FIELDS(SettingsSearchIndexInput,
    v.languageTag, v.staticSettings, v.widgets, v.debugVisible);
SD_IPC_FIELDS(widget_runtime::InteractionValue,
    v.type, v.boolean, v.integer, v.number,
    v.string, v.array, v.object);
SD_IPC_FIELDS(widget_runtime::WidgetSettingCondition,
    v.key, v.operation, v.values);
SD_IPC_FIELDS(widget_runtime::WidgetSettingOption,
    v.value, v.label);
SD_IPC_FIELDS(widget_runtime::WidgetSettingFieldSchema,
    v.key, v.label, v.description, v.agentDescription, v.group,
    v.validationMessage, v.rawType, v.searchKey, v.binding,
    v.access, v.emptyLabel, v.noResultsLabel, v.minimum,
    v.maximum, v.step, v.minimumLength, v.maximumLength,
    v.required, v.showWhen, v.enabledWhen, v.dependsOn,
    v.options, v.extensions, v.durationUnit, v.permissionOnEnable,
    v.permissionByValue, v.permissionValueFrom);
SD_IPC_FIELDS(widget_runtime::WidgetSettingPermissionHelper,
    v.path, v.sha256, v.purpose, v.operations, v.reason, v.denied);
SD_IPC_FIELDS(widget_runtime::WidgetSettingPermissionReview,
    v.permission, v.packageName, v.author, v.version, v.sourceId,
    v.sourceExternalItemId, v.identity, v.networkDomains, v.nativeHelpers);
SD_IPC_FIELDS(widget_runtime::WidgetSettingGroupSchema,
    v.id, v.label, v.description, v.collapsible,
    v.defaultExpanded);
SD_IPC_FIELDS(widget_runtime::WidgetSettingPresetSchema,
    v.id, v.label, v.values, v.isDefault,
    v.hostAppearanceValues);
SD_IPC_FIELDS(widget_runtime::WidgetHostAppearanceState,
    v.followPersonalization, v.presetId, v.backgroundColor, v.borderColor,
    v.backgroundOpacity, v.borderOpacity, v.borderWidth, v.edgeHighlightEnabled,
    v.edgeHighlightWidth, v.edgeHighlightStrength, v.edgeLight, v.gradientEndOpacity, v.glassEnabled,
    v.acrylicEnabled, v.contentTheme, v.panelGradient);
SD_IPC_FIELDS(widget_runtime::WidgetHostAppearancePatch,
    v.followPersonalization, v.presetId, v.backgroundColor, v.borderColor,
    v.backgroundOpacity, v.borderOpacity, v.borderWidth, v.edgeHighlightEnabled,
    v.edgeHighlightWidth, v.edgeHighlightStrength, v.edgeLight, v.gradientEndOpacity, v.glassEnabled,
    v.acrylicEnabled, v.contentTheme, v.clearContentTheme, v.panelGradient);
SD_IPC_FIELDS(widget_runtime::WidgetSettingOpaqueState,
    v.configured, v.available, v.canChoose, v.canClear,
    v.displayLabel, v.secretLength);
SD_IPC_FIELDS(widget_runtime::WidgetSettingFieldState,
    v.schema, v.currentValue, v.defaultValue, v.hasStoredValue,
    v.visible, v.enabled, v.valid, v.validationError,
    v.diagnosticCode, v.searchQuery, v.opaque, v.currentPermissionGranted);
SD_IPC_FIELDS(widget_runtime::WidgetInstanceSettingsPage,
    v.id, v.title, v.icon, v.inNavigation);
SD_IPC_FIELDS(widget_runtime::WidgetSettingsSnapshot,
    v.widgetId, v.packageId, v.widgetName, v.instanceHeading, v.settingsSurface, v.generation,
    v.revision, v.preview, v.customStyle, v.fields,
    v.groups, v.presets, v.defaultPresetId, v.hostAppearance, v.defaultPresetWouldChange);
SD_IPC_FIELDS(widget_runtime::WidgetSettingMutationGuard,
    v.widgetId, v.generation, v.revision);
SD_IPC_FIELDS(widget_runtime::WidgetSettingMutationResult,
    v.status, v.generation, v.revision, v.errorCode,
    v.message);
SD_IPC_FIELDS(widget_runtime::WidgetSettingSecretReadResult,
    v.result, v.plaintext);
SD_IPC_FIELDS(widget_runtime::WidgetSettingSearchResult,
    v.id, v.title, v.source, v.type);
SD_IPC_FIELDS(widget_runtime::WidgetSettingSearchSnapshot,
    v.widgetId, v.settingKey, v.generation, v.requestId,
    v.query, v.pending, v.completed, v.errorCode,
    v.results);
SD_IPC_FIELDS(widget_runtime::WidgetSettingsLoadResult,
    v.status, v.snapshot, v.errorCode, v.message);
SD_IPC_FIELDS(widget_runtime::WidgetSettingsSnapshotChanged,
    v.widgetId, v.generation, v.revision);
SD_IPC_FIELDS(widget_runtime::WidgetSettingSearchCompleted,
    v.widgetId, v.settingKey, v.generation, v.requestId);

#undef SD_IPC_FIELDS
} // namespace snowdesktop::settings_ipc
