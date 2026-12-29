#pragma once
/**
 * @file constants.h
 * @brief 全局常量定义
 * @details 包含窗口类名、透明色键值、图标尺寸、网格布局参数、系统托盘消息、
 *          桌面图标CLSID、右键菜单命令、外壳变更通知、定时器ID、快捷导航、
 *          集合弹出面板布局等所有全局常量
 */
#include <windows.h>

// ── 窗口类名 ──────────────────────────────────
constexpr wchar_t kWindowClassName[] = L"SnowDesktopNativeProofWindow";
constexpr wchar_t kControlWindowClassName[] = L"SnowDesktopControlWindow";
constexpr wchar_t kInputWindowClassName[] = L"SnowDesktopInputWindow";
constexpr wchar_t kQuickNavigationWindowClassName[] = L"SnowDesktopQuickNavigationWindow";
constexpr wchar_t kFloatingDockWindowClassName[] = L"SnowDesktopFloatingDockWindow";
constexpr wchar_t kFloatingPopupWindowClassName[] = L"SnowDesktopFloatingPopupWindow";
constexpr wchar_t kDragPreviewWindowClassName[] = L"SnowDesktopDragPreviewWindow";
constexpr wchar_t kHiddenBySnowDesktopProp[] = L"SnowDesktop.HiddenExplorerIconLayer";

// ── 透明色键值 ────────────────────────────────
constexpr COLORREF kTransparentKey = RGB(1, 2, 3);

// ── 图标与网格布局 ────────────────────────────
constexpr int kIconSize = 64;
constexpr float kListItemIconSize = 32.0f;
// Baseline source resolution for call sites that do not have a concrete
// destination yet. Layout-aware loaders choose a 64..256 pixel bucket.
constexpr int kIconBitmapSize = 96;
constexpr int kCellWidth = 92;
constexpr int kMinCellHeight = 116;
constexpr int kGridMarginX = 6;
constexpr int kGridMarginY = 6;
constexpr int kMarginX = kGridMarginX;
constexpr int kMarginY = 6;
constexpr int kTextTop = 70;
// The 15 cu baseline keeps legacy row-height geometry stable. New layouts and
// reset actions use the separate 16 cu configurable default below.
constexpr float kItemFontSize = 15.0f;
constexpr float kDefaultItemFontSizeCu = 16.0f;
constexpr float kMinimumItemFontSizeCu = 10.0f;
constexpr float kMaximumItemFontSizeCu = 24.0f;
constexpr float kDefaultItemIconSizeScale = 1.0f;
constexpr int kMinimumItemIconSizePercent = 50;
constexpr int kMaximumItemIconSizePercent = 130;
constexpr float kMinimumItemIconSizeScale = kMinimumItemIconSizePercent / 100.0f;
constexpr float kMaximumItemIconSizeScale = kMaximumItemIconSizePercent / 100.0f;
constexpr float kItemLineHeight = kItemFontSize * 7.0f / 6.0f;
constexpr float kItemBaseline = kItemFontSize * 5.0f / 6.0f;
constexpr int kTextCollapsedHeight = 28;
constexpr int kTextExpandedHeight = 48;
constexpr int kTextHeight = kTextCollapsedHeight;
constexpr float kGapPercentX = 0.16f;
constexpr float kGapPercentY = 0.14f;
constexpr wchar_t kDockPageId[] = L"__snowdesktop_dock__";
constexpr wchar_t kDockFolderPopupWidgetId[] =
    L"__dock_folder_popup__";
constexpr int kDockSpacing = 12;
constexpr int kDockSeparatorGap = 16;

// ── 重命名编辑框控件ID ────────────────────────
constexpr int kRenameEditId = 1001;

// ── 系统托盘通知 ──────────────────────────────
constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kActivateExistingInstanceMessage = WM_APP + 6;
constexpr UINT_PTR kTrayIconId = 1;

// ── 托盘右键菜单命令 ──────────────────────────
constexpr UINT kTrayReloadCommand = 40001;
constexpr UINT kTraySortByNameCommand = 40002;
constexpr UINT kTrayToggleDesktopMode = 40003;
constexpr UINT kTrayExitCommand = 40005;
constexpr UINT kTraySortByTypeCommand = 40006;
constexpr UINT kTraySettingsCommand = 40012;
constexpr UINT kTrayDesktopIconThisPC = 40007;
constexpr UINT kTrayDesktopIconUserFiles = 40008;
constexpr UINT kTrayDesktopIconNetwork = 40009;
constexpr UINT kTrayDesktopIconControlPanel = 40010;
constexpr UINT kTrayDesktopIconRecycleBin = 40011;
constexpr UINT kTrayRestartCommand = 40013;
constexpr UINT kTrayRestartExplorerCommand = 40014;
constexpr UINT kTrayDesktopNamespaceFirst = 40100;
constexpr UINT kTrayDesktopNamespaceLast = 40299;

// ── 桌面特殊图标CLSID ─────────────────────────
constexpr wchar_t kDesktopIconClsidThisPC[] = L"{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
constexpr wchar_t kDesktopIconClsidUserFiles[] = L"{59031A47-3F72-44A7-89C5-5595FE6B30EE}";
constexpr wchar_t kDesktopIconClsidNetwork[] = L"{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}";
constexpr wchar_t kDesktopIconClsidControlPanel[] = L"{5399E694-6CE5-4D6C-8FCE-1D8870FDCBA0}";
constexpr wchar_t kDesktopIconClsidRecycleBin[] = L"{645FF040-5081-101B-9F08-00AA002F954E}";
constexpr wchar_t kDesktopIconClsidApplications[] = L"{4234D49B-0245-4DF3-B780-3893943456E1}";

// ── 右键菜单命令ID ────────────────────────────
constexpr UINT kContextOpenCommand = 41001;
constexpr UINT kContextLargeIconCreate = 41970;
constexpr UINT kContextLargeIconSettings = 41971;
constexpr UINT kContextLargeIconRestore = 41972;
constexpr UINT kContextLargeIconPickSettings = 41973;
constexpr UINT kContextLargeIconBackgroundFirst = 41980; // 11 preset commands
constexpr UINT kContextLargeIconEffectFirst = 41992; // Six effect commands; ends at 41997.
constexpr UINT kContextLargeIconHoverOnly = 41998;
constexpr UINT kContextLargeIconKeepWhenHidden = 41999;
constexpr UINT kContextRenameCommand = 41002;
constexpr UINT kContextCutCommand = 41003;
constexpr UINT kContextCopyCommand = 41004;
constexpr UINT kContextPasteCommand = 41005;
constexpr UINT kContextPasteAsFileCommand = 41075;
constexpr UINT kContextDeleteCommand = 41006;
constexpr UINT kContextRefreshCommand = 41007;
constexpr UINT kContextSortByNameCommand = 41008;
constexpr UINT kContextSortByTypeCommand = 41009;
constexpr UINT kContextMoreCommand = 41010;
constexpr UINT kContextManageMenuCommand = 41065;
constexpr UINT kContextSelectAllCommand = 41011;
constexpr UINT kContextGridAddRow = 41012;
constexpr UINT kContextGridRemoveRow = 41013;
constexpr UINT kContextGridAddColumn = 41014;
constexpr UINT kContextGridRemoveColumn = 41015;
constexpr UINT kContextSpacingIncrease = 41016;
constexpr UINT kContextSpacingDecrease = 41017;
constexpr UINT kContextAddCollectionWidget = 41018;
constexpr UINT kContextAddCollectionGroupWidget = 41047;
constexpr UINT kContextAddFileGroupWidget = 41048;
constexpr UINT kContextRevealLocationCommand = 41049;
constexpr UINT kContextWidgetOpen = 41019;
constexpr UINT kContextWidgetRename = 41020;
constexpr UINT kContextWidgetDelete = 41021;
constexpr UINT kContextWidgetEdit = 41032;
constexpr UINT kContextWidgetInstanceSettings = 43005;
constexpr UINT kContextAddFileCategoryWidget = 41022;
constexpr UINT kContextWidgetManualCollect = 41023;
constexpr UINT kContextWidgetToggleAutoCollect = 41024;
constexpr UINT kContextWidgetAutoCollectAll = 42000;
constexpr UINT kContextWidgetAutoCollectCategoryFirst = 42001;
constexpr UINT kContextWidgetAutoCollectCategoryLast = 42399;
constexpr UINT kContextWidgetToggleListMode = 41025;
constexpr UINT kContextWidgetListColumnsFirst = 41067;
constexpr UINT kContextWidgetListColumnsLast = kContextWidgetListColumnsFirst + 3;
constexpr UINT kContextFavoriteQuickNavigationCommand = 41071;
constexpr UINT kQuickNavigationFavoriteFileCommand = 41072;
constexpr UINT kQuickNavigationFavoriteFolderCommand = 41073;
constexpr UINT kContextPopupFan = 41064;
constexpr UINT kContextAddFolderMappingWidget = 41026;
constexpr UINT kContextAddLuaWidgetFirst = 41450;
constexpr UINT kContextAddLuaWidgetSearch = 41490;
constexpr UINT kContextAddLuaWidgetFilterAll = 41491;
constexpr UINT kContextAddLuaWidgetFilterBuiltin = 41492;
constexpr UINT kContextAddLuaWidgetFilterInstalled = 41493;
constexpr UINT kContextAddLuaWidgetFilterDevelopment = 41494;
constexpr UINT kContextOpenSteamWorkshop = 41495;
constexpr UINT kContextAddLuaWidgetEmpty = 41496;
constexpr UINT kContextAddLuaWidgetPageStatus = 41497;
constexpr UINT kContextAddLuaWidgetPreviousPage = 41498;
constexpr UINT kContextAddLuaWidgetNextPage = 41499;
constexpr UINT kContextLuaWidgetMenuFirst = 41600;
constexpr UINT kContextLuaWidgetMenuLast = 41799;
constexpr UINT kContextWidgetOpenFolder = 41027;
constexpr UINT kContextWidgetToggleFolderView = 41028;
constexpr UINT kContextWidgetSortByName = 41029;
constexpr UINT kContextWidgetSortByType = 41030;
constexpr UINT kContextWidgetSortByDate = 41031;
constexpr UINT kContextSortByNameDescCommand = 41033;
constexpr UINT kContextSortByTypeDescCommand = 41034;
constexpr UINT kContextWidgetSortByNameDesc = 41035;
constexpr UINT kContextWidgetSortByTypeDesc = 41036;
constexpr UINT kContextWidgetSortByDateDesc = 41037;
constexpr UINT kContextWidgetShowOnHover = 41038;
constexpr UINT kContextWidgetShowOnHoverOn = 41038;
constexpr UINT kContextWidgetKeepWhenHiddenOn = 41050;
constexpr UINT kContextWidgetKeepWhenHiddenOff = 41051;
constexpr UINT kContextWidgetPrivacyMode = 41043;
constexpr UINT kContextWidgetPrivacyModeOn = 41043;
constexpr UINT kContextWidgetPrivacyModeOff = 41044;
constexpr UINT kContextWidgetToggleFileCategories = 41045;
constexpr UINT kContextWidgetToggleSearchBox = 41046;
constexpr UINT kContextWidgetToggleDateGroup = 41042;
constexpr UINT kContextWidgetShowOnHoverOff = 41041;
constexpr UINT kContextWidgetToggleCollectionMode = 41039;
constexpr UINT kContextCopyPathCommand = 41052;
constexpr UINT kContextRunAsAdministratorCommand = 41053;
constexpr UINT kContextPropertiesCommand = 41054;
constexpr UINT kContextFetchWebsiteIconCommand = 41062;
constexpr UINT kContextWidgetDetailName = 41055;
constexpr UINT kContextWidgetSortBySize = 41056;
constexpr UINT kContextWidgetSortBySizeDesc = 41057;
constexpr UINT kContextWidgetDetailModified = 41058;
constexpr UINT kContextWidgetDetailType = 41059;
constexpr UINT kContextWidgetDetailSize = 41060;
constexpr UINT kContextWidgetToggleLargeFolderTitleless = 41061;
constexpr UINT kContextWidgetToggleExpandOnHover = 41063;
constexpr UINT kContextWidgetToggleSingleCellMode = 41066;
constexpr UINT kContextWidgetToggleLock = 41083;
constexpr UINT kContextWidgetDemoCategoryFirst = 41900;
constexpr UINT kContextWidgetDemoCategoryLast = 41912;
constexpr UINT kContextSpacingPresetFirst = 41150;
constexpr UINT kContextNewMenu = 41400;
constexpr UINT kContextSettingsCommand = 41401;
constexpr UINT kContextGridAdjustmentMenu = 41402;
constexpr UINT kContextGridAdjustmentDone = 41403;
constexpr UINT kContextFontSizePresetFirst = 42400;
constexpr UINT kContextListFontSizePresetFirst = 42500;
constexpr UINT kContextFontWeightPresetFirst = 42600;
constexpr UINT kContextPreviewCollectionWidget = 41430;
constexpr UINT kContextPreviewFileCategoryWidget = 41431;
constexpr UINT kContextPreviewFolderMappingWidget = 41432;
constexpr UINT kContextPreviewCollectionGroupWidget = 41433;
constexpr UINT kContextPreviewFileGroupWidget = 41434;
constexpr UINT kContextBarAddWidgetMenu = 41435;
constexpr UINT kContextBarAddWidgetFilterNote = 41436;
constexpr UINT kContextDockSettingsSubmenu = 41437;
constexpr UINT kContextPreviewLuaWidgetFirst = 41440;
constexpr UINT kContextPagePrev = 41407;
constexpr UINT kContextPageNext = 41408;
constexpr UINT kContextPageAdd = 41409;
constexpr UINT kContextPageRename = 41554;
constexpr UINT kContextPageDelete = 41555;
constexpr UINT kContextPageNameInput = 41556;
constexpr UINT kContextPageRenameCancel = 41557;
constexpr UINT kContextWindowsDisplaySettings = 41562;
constexpr UINT kContextWindowsPersonalization = 41563;
constexpr UINT kContextPinFirstPage = 41410;
constexpr UINT kContextPinLastPage = 41411;
constexpr UINT kContextGridRecommended169First = 41414;
constexpr UINT kContextGridRecommended169Last = 41418;
constexpr UINT kContextGridRecommended1610First = 41419;
constexpr UINT kContextGridRecommended1610Last = 41423;
constexpr UINT kContextDisplayAppearanceMore = 41424;
constexpr UINT kContextPageJumpFirst = 41500;
constexpr UINT kContextPageJumpLast  = 41550;
constexpr UINT kContextDockPositionBottom = 41800;
constexpr UINT kContextDockPositionTop = 41801;
constexpr UINT kContextDockPositionLeft = 41802;
constexpr UINT kContextDockPositionRight = 41803;
constexpr UINT kContextDockLayoutIsland = 41804;
constexpr UINT kContextDockLayoutEdge = 41805;
constexpr UINT kContextDockDetailedSettings = 41807;
constexpr UINT kContextDockShowFrequentItems = 41808;
constexpr UINT kContextDockRemoveFrequentItem = 41809;
constexpr UINT kContextDockCloseApplication = 41810;
constexpr UINT kContextDockKeepWhenHiddenOn = 41811;
constexpr UINT kContextDockKeepWhenHiddenOff = 41812;
constexpr UINT kContextLuaLogicalSlotMovePrevious = 41813;
constexpr UINT kContextLuaLogicalSlotMoveNext = 41814;
constexpr UINT kContextLuaLogicalSlotRemove = 41815;
constexpr UINT kContextWidgetOpenComponentPanel = 41816;
constexpr UINT kContextDockPinMoveToDock = 41817;
constexpr UINT kContextDockCreateMapping = 41818;
constexpr UINT kContextDockPinCurrentFolder = 41819;
constexpr UINT kContextDockSingleClickLaunch = 41820;
constexpr UINT kContextDockShowOnlyWhenSummoned = 41821;
constexpr UINT kContextDockRecycleBinIconBorder = 41823;

// ── 外壳变更通知 ──────────────────────────────
constexpr UINT kShellChangeMessage = WM_APP + 2;
constexpr UINT kFolderChangeMessage = WM_APP + 23;
constexpr UINT kFolderSubscriptionReadyMessage = WM_APP + 24;
constexpr UINT kBackgroundShellReadyMessage = WM_APP + 25;
constexpr UINT kIconLoadedMessage = WM_APP + 3;
constexpr UINT kQuickNavigationAppsIndexedMessage = WM_APP + 4;
constexpr UINT kCommitRenameMessage = WM_APP + 5;
constexpr UINT kShellFileOperationCompletedMessage = WM_APP + 7;
constexpr UINT kForegroundInteractionChangedMessage = WM_APP + 8;
constexpr UINT kDockWindowListChangedMessage = WM_APP + 9;
constexpr UINT kSteamWorkshopSubscriptionReadyMessage = WM_APP + 10;
constexpr UINT kSteamWorkshopSubscriptionChangedMessage = WM_APP + 11;
constexpr UINT kDemoIconDecodedMessage = WM_APP + 12;
constexpr UINT kLargeIconAssetsReadyMessage = WM_APP + 97;
constexpr UINT kWidgetConsentResolvedMessage = WM_APP + 13;
constexpr UINT kWidgetConsentOpenedMessage = WM_APP + 14;
constexpr UINT kWidgetAudioAnalysisWakeMessage = WM_APP + 15;
constexpr UINT kWidgetTaskWakeMessage = WM_APP + 21;
constexpr UINT kWidgetPackageCatalogChangedMessage = WM_APP + 27;
constexpr UINT kDesktopPassthroughExitMessage = WM_APP + 22;
constexpr UINT kFloatingPopupExternalPointerMessage = WM_APP + 16;
constexpr UINT kQuickNavigationEverythingSearchMessage = WM_APP + 17;
constexpr UINT kUrlDropDownloadCompletedMessage = WM_APP + 18;
constexpr UINT kWebsiteIconReadyMessage = WM_APP + 20;
constexpr UINT kSteamEntitlementChangedMessage = WM_APP + 19;
constexpr UINT_PTR kShellChangeTimerId = 2;
// Briefly coalesce external notifications/retry after an active interaction.
// Completed file operations and metadata reads bypass this delay entirely.
constexpr UINT kShellChangeDebounceMs = 50;

// ── 定时器ID与间隔 ────────────────────────────
constexpr UINT_PTR kRecycleBinPollTimerId = 3;
constexpr UINT kRecycleBinPollIntervalMs = 2000;
constexpr UINT kRecycleBinPollMediumIntervalMs = 15000;
constexpr UINT kRecycleBinPollLongIntervalMs = 120000;
constexpr UINT kRecycleBinPollVeryLongIntervalMs = 300000;
constexpr UINT kRecycleBinPollHugeIntervalMs = 600000;
constexpr UINT_PTR kDesktopHostWatchTimerId = 4;
constexpr UINT kDesktopHostWatchIntervalMs = 2000;
constexpr UINT_PTR kWidgetRefreshTimerId = 5;
constexpr UINT kWidgetRefreshIntervalMs = 1000;
constexpr DWORD kSteamWorkshopSubscriptionFallbackPollIntervalMs = 60000;
constexpr UINT_PTR kCollectionPopupDwellTimerId = 6;
constexpr UINT kCollectionPopupDwellIntervalMs = 50;
constexpr DWORD kCollectionPopupDwellDelayMs = 600;
constexpr DWORD kPageNotifyVisibleMs = 1800;
constexpr DWORD kPageNotifyFadeMs = 500;
constexpr UINT_PTR kDisplayTopologyRefreshTimerId = 8;
constexpr UINT kDisplayTopologyRefreshDebounceMs = 750;
constexpr UINT_PTR kHiddenHintTimerId = 9;
constexpr UINT kHiddenHintVisibleMs = 2000;
constexpr UINT_PTR kWidgetAddedHintTimerId = 10;
constexpr UINT kWidgetAddedHintVisibleMs = 2000;
constexpr UINT_PTR kDockHandoffDwellTimerId = 11;
constexpr UINT kDockHandoffDwellIntervalMs = 40;
constexpr DWORD kDockHandoffDwellDelayMs = 520;
constexpr UINT_PTR kCollectionGroupTabDwellTimerId = 12;
constexpr UINT kCollectionGroupTabDwellIntervalMs = 40;
constexpr DWORD kCollectionGroupTabDwellDelayMs = 420;
constexpr UINT_PTR kDockWindowPreviewHoverTimerId = 13;
constexpr UINT kDockWindowPreviewHoverFallbackMs = 400;
constexpr UINT_PTR kCompactCollectionHandoffDwellTimerId = 14;
constexpr UINT kCompactCollectionHandoffDwellIntervalMs = 40;
constexpr DWORD kCompactCollectionHandoffDwellDelayMs = 520;
constexpr UINT_PTR kTaskbarRevealGuardTimerId = 15;
constexpr UINT kTaskbarRevealGuardIntervalMs = 100;
constexpr float kIconBeautifyCornerRadiusRatio = 0.35f;
constexpr float kIconBeautifyCornerExponent = 4.0f;

// ── 组件刷新截止时间约束 ──────────────────────
// 旧 manifest.refreshIntervalMs 与 v2 schedule 均进入统一截止时间队列；
// 这里仅保留公开计时语义原有的间隔上下限。
constexpr UINT kWidgetRefreshMinIntervalMs = 16;      // 单组件声明刷新间隔下限
constexpr UINT kWidgetRefreshMaxIntervalMs = 86400000; // 上限（24h）

// ── 快捷导航 ──────────────────────────────────
constexpr int kQuickNavigationHotkeyId = 101;
constexpr int kFloatingDockHotkeyId = 102;
constexpr int kDesktopPassthroughHotkeyId = 103;
constexpr int kSettingsHotkeyProbeId = 104;
constexpr int kSoftwareDesktopHotkeyId = 105;
constexpr int kGameModeHotkeyId = 106;
// DoDragDrop owns a nested message loop, so the waitable animation timer in
// the outer application pump needs a WM_TIMER bridge while a local drag is
// visiting another process.
constexpr UINT_PTR kOleDragUiPumpTimerId = 21;
constexpr UINT kOleDragUiPumpIntervalMs = USER_TIMER_MINIMUM;
constexpr UINT_PTR kSettingsWindowRetryTimerId = 22;
constexpr UINT kSettingsWindowRetryIntervalMs = 250;
constexpr unsigned kSettingsWindowMaximumAutomaticRetries = 3;
constexpr UINT_PTR kQuickNavigationEverythingSearchTimerId = 23;
constexpr UINT kQuickNavigationEverythingSearchDebounceMs = 120;
// Registered SnowDesktop surfaces share one OLE handler, but OLE still emits
// DragLeave/DragEnter while crossing their individual top-level HWNDs. Keep
// the external session alive briefly so hover dwell survives that handoff.
constexpr UINT_PTR kExternalOleDragLeaveGraceTimerId = 24;
constexpr UINT kExternalOleDragLeaveGraceMs = 80;
// Native item drags normally advance from captured WM_MOUSEMOVE messages.
// Recover collection dwell from the physical pointer when another desktop
// surface transition starves that captured stream before it reaches an opener.
constexpr UINT_PTR kNativeDragHoverRecoveryTimerId = 25;
constexpr UINT_PTR kLargeIconRetryTimerId = 26;
constexpr UINT_PTR kRenameClickTimerId = 27;
constexpr UINT_PTR kPopupHoverTimerId = 28;
constexpr UINT_PTR kLayoutScrollSaveTimerId = 29;
constexpr UINT_PTR kFolderPreviewDragDwellTimerId = 30;
constexpr UINT kPopupHoverPollIntervalMs = 50;
constexpr UINT kNativeDragHoverRecoveryIntervalMs = 50;
constexpr UINT_PTR kFloatingDockEdgeSwipeTimerId = 16;
constexpr UINT kFloatingDockEdgeSwipeIntervalMs = 20;
constexpr DWORD kQuickNavigationEverythingResultBatchSize = 200;

// ── 集合弹出面板布局 ──────────────────────────
constexpr int kCollectionPopupPaddingX = 18;
constexpr int kCollectionPopupHeaderHeight = 54;
constexpr int kCollectionPopupBottomPadding = 18;
constexpr int kCollectionPopupGapX = 10;
constexpr int kCollectionPopupGapY = 8;

// ── 快捷导航单元格尺寸 ────────────────────────
constexpr int kQuickNavigationCellWidth = 72;
constexpr int kQuickNavigationCellHeight = 88;
constexpr int kQuickNavigationItemRowGap = 6;
constexpr int kQuickNavigationTextHeight = 36;
