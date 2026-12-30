#pragma once

#include "icons/large_icon_config_types.h"
#include "icons/icon_appearance.h"
#include "dock/dock_layout_settings.h"

#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace snowdesktop::layout_storage
{
inline constexpr int kCurrentSchemaVersion = 1;

struct PageRecord
{
    std::string id;
    std::optional<std::string> name;
    std::optional<int> columns;
    std::optional<int> rows;
};

struct ItemRecord
{
    std::string key;
    std::optional<std::string> page;
    std::optional<int> column;
    std::optional<int> row;
    int width = 1;
    int height = 1;
    std::optional<LargeIconConfig> largeIcon;
};

struct MissingItemRecord
{
    std::string key;
    int index = 0;
    std::int64_t missingSince = 0;
};

struct MissingIconTargetRecord
{
    std::string target;
    std::int64_t missingSince = 0;
};

struct WidgetRecord
{
    std::string id;
    std::string page;
    int column = 0;
    int row = 0;
    int width = 1;
    int height = 1;
    std::string type;
    std::optional<std::string> title;
    std::optional<std::string> customTitle;
    std::optional<std::string> titleMode;
    std::string demoIconCategory;
    std::string dockIconAssetId;
    std::string sourceFolderPath;
    std::string sourceDesktopItemKey;
    std::string packageId;
    std::string collectionRendererId;
    bool collectionRenderer = false;
    std::string packageSourceProvider;
    std::string packageSourceExternalItemId;
    std::string packageSourceUrl;
    int barPosition = 0;
    std::string barChoice;
    int barOrder = 0;
    int barVisibility = kAllBarMonitorRoles;
    bool barShortcut = false;
    bool barDockPrimary = false;
    std::string nativeDisplay, nativeGroup;
    int nativeAnchorX = 10000, nativeAnchorY = 0, nativeX = 0, nativeY = 0;
    int nativeFitAxis = 0;
    std::string dockReturnPage;
    int dockReturnColumn = 0, dockReturnRow = 0;
    int nativeWidth = 0, nativeHeight = 0;
    bool nativeStorageLocked = false, nativeStorageHidden = false;
    std::optional<bool> nativeStorageHoverOnly;
    std::optional<bool> nativeStorageCollapsed;
    std::optional<bool> nativeStorageExpandOnHover;
    std::string activeCategory;
    std::vector<std::string> categoryTabOrder;
    int scrollOffset = 0;
    int tabScrollOffset = 0;
    int folderSortMode = -1;
    bool folderSortAscending = true;
    bool autoCollect = false;
    std::vector<std::string> autoCollectCategoryIds;
    bool dissolveWhenSingle = false;
    bool listMode = false;
    int listColumns = 1;
    bool fanPopup = false;
    bool showDetails = false;
    bool detailShowModified = false;
    bool detailShowType = false;
    bool detailShowSize = false;
    std::optional<float> detailModifiedWidth;
    std::optional<float> detailTypeWidth;
    std::optional<float> detailSizeWidth;
    std::optional<float> detailModifiedPosition;
    std::optional<float> detailTypePosition;
    std::optional<float> detailSizePosition;
    std::string contentSortColumn = "none";
    bool contentSortAscending = true;
    bool dateHeaders = false;
    bool showFileCategories = false;
    bool showSearchBox = false;
    bool showOnHoverOnly = false;
    bool privacyMode = false;
    bool positionLocked = false;
    bool scrollContainerMode = false;
    bool singleCellIconMode = false;
    bool titleBarCollapsed = false;
    bool titleBarExpandOnHover = false;
    bool largeFolderTitleless = false;
    bool keepWhenDesktopHidden = false;
    std::optional<bool> showTitle;
    std::optional<bool> bottomBarHover;
    std::optional<bool> userRenamed;
    std::vector<std::string> items;
    std::vector<MissingItemRecord> missingItems;
    std::vector<std::string> childWidgets;
};

struct DockRecord
{
    std::string type;
    std::string reference;
    bool keepOnDesktop = false;
    int folderSortMode = 0;
    bool folderSortAscending = true;
    std::vector<std::string> folderItems;
    bool listMode = false;
    int listColumns = 1;
    bool fanPopup = false;
    bool showSearchBox = false;
    bool showFileCategories = false;
    bool dateHeaders = false;
    std::vector<std::string> categoryTabOrder;
    bool detailShowModified = false;
    bool detailShowType = false;
    bool detailShowSize = false;
    std::optional<float> detailModifiedPosition;
    std::optional<float> detailTypePosition;
    std::optional<float> detailSizePosition;
    std::optional<int> freeOrderSection;
};

struct Document
{
    int sourceSchemaVersion = 0;
    int schemaVersion = kCurrentSchemaVersion;
    // Present even when the user removed every system readout.
    std::optional<int> readoutLayoutVersion;
    std::optional<int> mergedDockReservationVersion;
    std::optional<int> widgetTitleSchemaVersion;
    std::optional<int> widgetContentOptionsSchemaVersion;
    std::optional<int> desktopAutoArrangeMode;
    std::optional<bool> desktopAutoArrangeAscending;
    std::optional<std::string> desktopContentRoot;
    std::vector<std::pair<std::string, std::string>> desktopContentFileIdentities;
    std::optional<std::string> firstPageMonitor;
    std::optional<std::string> lastPageMonitor;
    std::optional<bool> dockEnabled;
    // Absent in older layouts: retain the current Dock preferences on restore.
    std::optional<DockLayoutSettings> dockLayout;
    std::optional<int> dockMonitorVisibility;
    // cu-native font sizes. The fields without the Cu suffix are legacy point
    // values that are converted once when older layouts are loaded.
    std::optional<float> itemFontSizeCu;
    std::optional<float> listItemFontSizeCu;
    // Older layouts use the icon title size for fan labels.
    std::optional<float> fanTitleFontSizeCu;
    std::optional<float> itemFontSize;
    std::optional<float> listItemFontSize;
    std::optional<float> itemFontWeight;
    std::optional<int> desktopTitleLines;
    std::optional<int> largeFolderTitleLines;
    std::optional<int> scrollingTitleLines;
    std::optional<bool> titleEllipsis;
    std::optional<float> iconSpacing;
    std::optional<float> scrollingIconSpacingY;
    std::optional<float> listRowSpacing;
    std::optional<float> componentSpacing;
    std::optional<int> iconSizePercent;
    std::optional<float> iconSizeScale; // Legacy multiplier, read only.
    std::optional<float> desktopIconOpacity;
    std::optional<float> exposedWidgetIconOpacity;
    std::optional<float> titleOpacity;
    std::optional<float> titleShadowStrength;
    std::optional<float> exposedWidgetTitleOpacity;
    std::optional<float> exposedWidgetTitleShadowStrength;
    // Legacy layout-wide migration input. New layouts persist the widget field.
    std::optional<bool> collectionLargeFolderTitleless;
    std::optional<int> shortcutArrowMode;
    std::optional<bool> groupComponentBadges;
    std::optional<bool> iconBeautifyEnabled;
    std::optional<bool> beautifyFileThumbnails;
    std::optional<bool> iconShadowFan;
    std::optional<bool> iconShadowDock;
    std::optional<bool> iconShadowDockThumbnailBadge;
    std::optional<bool> iconShadowExposedWidget;
    std::optional<bool> iconShadowDesktop;
    std::optional<bool> iconShadowPopup;
    std::optional<bool> iconShadowQuickNavigation;
    std::optional<bool> iconShadowSubject;
    std::optional<bool> iconShadowStrengthsAreRelative;
    std::optional<int> iconShadowFanStrength;
    std::optional<int> iconShadowDockStrength;
    std::optional<int> iconShadowDockThumbnailBadgeStrength;
    std::optional<int> iconShadowExposedWidgetStrength;
    std::optional<int> iconShadowDesktopStrength;
    std::optional<int> iconShadowPopupStrength;
    std::optional<int> iconShadowQuickNavigationStrength;
    std::optional<int> iconShadowSubjectStrength;
    std::optional<int> iconBeautifyPreset;
    std::optional<bool> iconBeautifyGlassEnabled;
    std::optional<float> iconBeautifyGlassBlurRadius;
    std::optional<bool> iconBeautifyEdgeHighlightEnabled;
    std::optional<float> iconBeautifyEdgeHighlightWidth;
    std::optional<float> iconBeautifyEdgeHighlightStrength;
    std::optional<EdgeLightSettings> iconBeautifyEdgeLight;
    std::optional<PanelGradient> iconBeautifyBackgroundGradient;
    std::optional<int> iconBeautifyBackgroundSource;
    std::optional<int> iconBeautifyFilterMode;

    std::optional<int> iconBeautifyMode;
    std::optional<float> iconBeautifyBgOpacity;
    std::optional<bool> iconBeautifyGradientEnabled;
    std::optional<int> iconBeautifyGradientDirection;
    std::optional<float> iconBeautifyBgStartR;
    std::optional<float> iconBeautifyBgStartG;
    std::optional<float> iconBeautifyBgStartB;
    std::optional<float> iconBeautifyBgEndR;
    std::optional<float> iconBeautifyBgEndG;
    std::optional<float> iconBeautifyBgEndB;
    std::optional<int> iconBeautifyShape;
    std::optional<float> iconBeautifyContentScale;
    // Legacy migration input. New layouts persist numeric texture controls.
    std::optional<int> iconBeautifyFinish;
    std::optional<float> iconBeautifyTextureHighlightStrength;
    std::optional<float> iconBeautifyTextureHighlightSize;
    std::optional<float> iconBeautifyTextureHighlightAngle;
    std::optional<float> iconBeautifyTextureShadeStrength;
    std::optional<float> iconBeautifyTextureEdgeHighlight;
    std::optional<bool> iconBeautifyFilterEnabled;
    std::optional<float> iconBeautifyFilterStrength;
    std::optional<float> iconBeautifyFilterTintR;
    std::optional<float> iconBeautifyFilterTintG;
    std::optional<float> iconBeautifyFilterTintB;
    std::optional<bool> iconBeautifyOutlineEnabled;
    // Legacy migration input. New layouts persist iconBeautifyOutlineEnabled.
    std::optional<int> iconBeautifyOutlineMode;
    std::optional<float> iconBeautifyOutlineWidth;
    std::optional<float> iconBeautifyOutlineOpacity;
    std::optional<float> iconBeautifyOutlineR;
    std::optional<float> iconBeautifyOutlineG;
    std::optional<float> iconBeautifyOutlineB;
    std::optional<float> iconBeautifyShadowStrength;
    std::vector<std::pair<std::string, std::string>> iconOverrides;
    std::vector<IconAppearanceRecord> iconBeautifyOverrides;
    std::vector<MissingIconTargetRecord> missingIconTargets;
    std::vector<PageRecord> pages;
    std::vector<PageRecord> nativeWidgetGrids;
    std::vector<ItemRecord> items;
    std::vector<WidgetRecord> widgets;
    std::vector<DockRecord> dockEntries;
    std::vector<std::string> navTabOrder;
};

enum class LoadStatus
{
    Missing,
    LoadedPrimary,
    RecoveredBackup,
    Invalid,
};

struct LoadResult
{
    LoadStatus status = LoadStatus::Missing;
    std::string error;
};

std::filesystem::path BackupPath(const std::filesystem::path& layoutPath);
bool ParseDocument(std::string_view contents, Document& document,
    std::string* error = nullptr);
bool ValidateDocument(std::string_view contents, std::string* error = nullptr);
bool NeedsGridInitialization(const Document& document) noexcept;
LoadResult LoadDocument(const std::filesystem::path& layoutPath,
    Document& document);
bool SaveDocument(const std::filesystem::path& layoutPath,
    std::string_view contents, std::string* error = nullptr);
// A new desktop root must not recover placements from the previous root.
bool SaveReboundDocument(const std::filesystem::path& layoutPath,
    std::string_view contents, std::string* error = nullptr);
std::string SerializeDockLayout(const DockLayoutSettings& settings, int monitorVisibility = kDefaultBarMonitorVisibility);
std::string SerializeMissingItems(const std::vector<MissingItemRecord>& items);
std::string SerializeMissingIconTargets(const std::vector<MissingIconTargetRecord>& targets);
// Clear placement records and reset Dock layout while preserving appearance.
bool BuildClearedDocument(std::string_view contents, std::string& cleared,
    std::string* error = nullptr);
// Caller must first create a user-visible layout backup. Commit both the
// primary and recovery document so automatic recovery cannot revive old items.
bool SaveClearedDocument(const std::filesystem::path& layoutPath,
    std::string_view cleared, std::string* error = nullptr);
bool ClearLayoutAndStorage(const std::filesystem::path& layoutPath,
    const std::filesystem::path& storagePath, std::string* error = nullptr);
// Acquire both delete rights before changing either member; failure leaves a
// visible layout backup that the user can retry, including a missing companion.
bool DeleteBackupPair(const std::filesystem::path& layoutPath,
    const std::filesystem::path& storagePath, std::string* error = nullptr);
// Prepare a fresh layout/storage pair in a new, exclusive experiment directory.
// The original layout, recovery file and component storage are never replaced.
bool PrepareInitializationExperiment(const std::filesystem::path& originalLayout,
    const std::filesystem::path& experimentDirectory, std::string* error = nullptr);
}
