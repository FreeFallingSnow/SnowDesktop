/**
 * @file types.h
 * @brief 桌面网格系统核心类型定义
 * @details 定义桌面网格布局、桌面项、组件、文件夹条目等核心数据结构，
 *          以及 PIDL 智能包装器和枚举上下文等辅助类型
 */

#pragma once
#include <shlobj.h>

#include "constants.h"
#include "icons/large_icon_config_types.h"
#include "layout/category_collection_types.h"
#include "layout/folder_library_types.h"
#include "layout/folder_sort_types.h"
#include "layout/list_detail_types.h"
#include "widget/runtime/widget_bar_placement.h"
#include "layout/native_widget_layout.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <unordered_map>
#include <atomic>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>

enum class IconState : uint8_t {
    Loading,
    IconReady,
    FullQuality
};

// Only meaningful for a successful refinement of the current file version.
// A native 32px resource can satisfy a 64px request without being enlarged.
struct IconRefinement
{
    std::uint16_t requestedSize = 0;
    bool thumbnail = false; // Includes Shell folder previews as well as media.
};

// ── Grid Layout Types ──────────────────────

/**
 * @brief 网格单元格
 * @details 表示桌面网格中的一个单元格位置，包含页面ID、列号和行号
 */
struct GridCell
{
    std::wstring pageId;
    int column = 0;
    int row = 0;
};

/**
 * @brief 网格跨度
 * @details 表示单元格在网格中占据的列数和行数
 */
struct GridSpan
{
    int columns = 1;
    int rows = 1;
};

/**
 * @brief 布局记录
 * @details 记录桌面项在网格中的完整布局信息，包含单元格位置、跨度和传统布局槽位
 */
struct LayoutRecord
{
    GridCell cell;
    GridSpan span;
    std::optional<snowdesktop::LargeIconConfig> largeIcon;
    bool hasGrid = false;
    int legacySlot = -1;
};

/**
 * @brief 网格页面
 * @details 表示一个显示器对应的网格页面，包含显示器边界、工作区、网格行列数及边距等布局参数
 */
struct GridPage
{
    std::wstring id;
    std::wstring monitorId;
    RECT bounds{};
    RECT workArea{};
    // System work area before SnowDesktop reserves space for its Dock.
    // Page visual metrics use this stable area so changing layout spacing
    // cannot resize icons when the floating Dock margin changes.
    RECT visualWorkArea{};
    bool isPrimary = false;
    UINT dpiX = 96;
    UINT dpiY = 96;
    int columns = 1;
    int rows = 1;
    int cellWidth = kCellWidth;
    int cellHeight = kMinCellHeight;
    // Stable center-to-center pitch before the configurable gap is applied.
    // Item visual metrics use this pitch so spacing cannot resize icons.
    int itemPitchWidth = kCellWidth;
    int itemPitchHeight = kMinCellHeight;
    int gapX = 0;
    int gapY = 0;
    int marginX = kGridMarginX;
    int marginY = kGridMarginY;
    // Native grid capacity belongs to the monitor, even as saved pages rotate through it.
    RECT systemWorkArea{};
    GridSpan defaultDimensions{};
};

/**
 * @brief 待处理的网格移动
 * @details 记录网格项待执行的目标单元格移动操作
 */
struct PendingGridMove
{
    size_t index = 0;
    GridCell cell;
};

/**
 * @brief 待处理的组件移动
 * @details 记录组件待执行的目标单元格移动操作
 */
struct PendingWidgetMove
{
    size_t index = 0;
    GridCell cell;
};

/** 桌面组件类型 */
enum class DesktopWidgetType
{
    Collection,      /**< 集合组件 */
    CollectionGroup, /**< 集合组组件 */
    FileGroup,       /**< 文件组组件 */
    FileCategories,  /**< 文件分类组件 */
    FolderMapping,   /**< 文件夹映射组件 */
    LuaScript,       /**< Lua 脚本组件 */
    Guide,           /**< 分页指南组件 */
    LuaStack,        /**< 宿主管理的 Lua 组件堆叠 */
    Count,           /**< 组件类型注册表边界；不得用于持久化 */
};

constexpr bool SupportsStorageRenderer(DesktopWidgetType type)
{
    return type == DesktopWidgetType::Collection || type == DesktopWidgetType::CollectionGroup ||
        type == DesktopWidgetType::FileCategories || type == DesktopWidgetType::FolderMapping ||
        type == DesktopWidgetType::FileGroup;
}

// ── PIDL Wrapper ───────────────────────────

/**
 * @brief PIDL 智能包装器
 * @details 封装 PIDLIST_ABSOLUTE 的生命周期管理，支持移动语义，禁止拷贝。自动调用 ILFree 释放
 */
struct Pidl
{
    PIDLIST_ABSOLUTE value = nullptr;

    Pidl() = default;
    explicit Pidl(PIDLIST_ABSOLUTE pidl) : value(pidl) {}
    ~Pidl() { reset(); }

    Pidl(const Pidl&) = delete;
    Pidl& operator=(const Pidl&) = delete;

    Pidl(Pidl&& other) noexcept : value(other.value) { other.value = nullptr; }

    Pidl& operator=(Pidl&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            value = other.value;
            other.value = nullptr;
        }
        return *this;
    }

    void reset(PIDLIST_ABSOLUTE pidl = nullptr)
    {
        if (value != nullptr)
        {
            ILFree(value);
        }
        value = pidl;
    }

    [[nodiscard]] PIDLIST_ABSOLUTE get() const { return value; }
};

// ── DesktopItem ────────────────────────────

/**
 * @brief 桌面项
 * @details 表示桌面上的一个图标项，包含名称、PIDL、图标、布局信息、选择状态等属性。
 *          支持移动语义，管理图标位图的生命周期
 */
struct DesktopItem
{
    std::wstring name;
    std::wstring parsingName;
    std::wstring layoutKey;
    std::wstring desktopIconClsid;
    std::wstring typeName;
    std::optional<FILETIME> modifiedTime;
    std::optional<std::uint64_t> fileSize;
    Pidl absolutePidl;
    Pidl childPidl;
    HBITMAP iconBitmap = nullptr;
    SIZE iconBitmapSize{};
    int sysIconIndex = -1;
    RECT bounds{};
    int slot = 0;
    GridCell gridCell;
    GridSpan gridSpan;
    std::optional<snowdesktop::LargeIconConfig> largeIcon;
    bool selected = false;
    bool shortcutArrow = false;
    bool isShortcut = false;
    bool isApplicationShortcut = false;
    snowdesktop::category_collection_rules::ShortcutTarget shortcutTarget;
    bool iconIsMediaThumbnail = false;
    bool isCut = false;
    IconState iconState = IconState::Loading;
    IconRefinement iconRefinement;

    DesktopItem() = default;

    DesktopItem(DesktopItem&& other) noexcept
        : name(std::move(other.name)),
          parsingName(std::move(other.parsingName)),
          layoutKey(std::move(other.layoutKey)),
          desktopIconClsid(std::move(other.desktopIconClsid)),
          typeName(std::move(other.typeName)),
          modifiedTime(other.modifiedTime),
          fileSize(other.fileSize),
          absolutePidl(std::move(other.absolutePidl)),
          childPidl(std::move(other.childPidl)),
          iconBitmap(other.iconBitmap),
          iconBitmapSize(other.iconBitmapSize),
          sysIconIndex(other.sysIconIndex),
          bounds(other.bounds),
          slot(other.slot),
          gridCell(std::move(other.gridCell)),
          gridSpan(other.gridSpan),
          largeIcon(std::move(other.largeIcon)),
          selected(other.selected),
          shortcutArrow(other.shortcutArrow),
          isShortcut(other.isShortcut),
          isApplicationShortcut(other.isApplicationShortcut),
          shortcutTarget(std::move(other.shortcutTarget)),
          iconIsMediaThumbnail(other.iconIsMediaThumbnail),
          isCut(other.isCut),
          iconState(other.iconState),
          iconRefinement(other.iconRefinement)
    {
        other.iconBitmap = nullptr;
        other.iconBitmapSize = {};
    }

    DesktopItem& operator=(DesktopItem&& other) noexcept
    {
        if (this != &other)
        {
            if (iconBitmap != nullptr)
            {
                DeleteObject(iconBitmap);
            }

            name = std::move(other.name);
            parsingName = std::move(other.parsingName);
            layoutKey = std::move(other.layoutKey);
            desktopIconClsid = std::move(other.desktopIconClsid);
            typeName = std::move(other.typeName);
            modifiedTime = other.modifiedTime;
            fileSize = other.fileSize;
            absolutePidl = std::move(other.absolutePidl);
            childPidl = std::move(other.childPidl);
            iconBitmap = other.iconBitmap;
            iconBitmapSize = other.iconBitmapSize;
            sysIconIndex = other.sysIconIndex;
            bounds = other.bounds;
            slot = other.slot;
            gridCell = std::move(other.gridCell);
            gridSpan = other.gridSpan;
            largeIcon = std::move(other.largeIcon);
            selected = other.selected;
            shortcutArrow = other.shortcutArrow;
            isShortcut = other.isShortcut;
            isApplicationShortcut = other.isApplicationShortcut;
            shortcutTarget = std::move(other.shortcutTarget);
            iconIsMediaThumbnail = other.iconIsMediaThumbnail;
            isCut = other.isCut;
            iconState = other.iconState;
            iconRefinement = other.iconRefinement;
            other.iconBitmap = nullptr;
            other.iconBitmapSize = {};
        }
        return *this;
    }

    ~DesktopItem()
    {
        if (iconBitmap != nullptr)
        {
            DeleteObject(iconBitmap);
        }
    }
};

// ── FolderEntry ────────────────────────────

/**
 * @brief 文件夹条目
 * @details 表示文件夹映射组件中的一个文件或子目录条目，包含路径、图标、选择状态等信息
 */
struct FolderEntry
{
    // Keep the filesystem name for classification, search and public callers.
    std::wstring name;
    std::wstring displayName;
    std::wstring fullPath;
    std::wstring typeName;
    bool isDirectory = false;
    FILETIME lastWriteTime{};
    std::optional<std::uint64_t> fileSize;
    int sysIconIndex = -1;
    HBITMAP iconBitmap = nullptr;
    SIZE iconBitmapSize{};
    bool selected = false;
    bool isCut = false;
    bool shortcutArrow = false;
    bool isShortcut = false;
    bool isApplicationShortcut = false;
    snowdesktop::category_collection_rules::ShortcutTarget shortcutTarget;
    bool iconIsMediaThumbnail = false;
    IconState iconState = IconState::Loading;
    IconRefinement iconRefinement;

    FolderEntry() = default;

    const std::wstring& DisplayName() const
    {
        return displayName.empty() ? name : displayName;
    }

    FolderEntry(const FolderEntry& other)
        : name(other.name),
          displayName(other.displayName),
          fullPath(other.fullPath),
          typeName(other.typeName),
          isDirectory(other.isDirectory),
          lastWriteTime(other.lastWriteTime),
          fileSize(other.fileSize),
          sysIconIndex(other.sysIconIndex),
          iconBitmap(nullptr),
          iconBitmapSize(other.iconBitmapSize),
          selected(other.selected),
          isCut(other.isCut),
          shortcutArrow(other.shortcutArrow),
          isShortcut(other.isShortcut),
          isApplicationShortcut(other.isApplicationShortcut),
          shortcutTarget(other.shortcutTarget),
          iconIsMediaThumbnail(other.iconIsMediaThumbnail),
          iconState(other.iconState),
          iconRefinement(other.iconRefinement)
    {
        if (other.iconBitmap != nullptr)
        {
            iconBitmap = CopyFolderEntryBitmap(other.iconBitmap, iconBitmapSize);
        }
    }

    FolderEntry& operator=(const FolderEntry& other)
    {
        if (this != &other)
        {
            if (iconBitmap != nullptr)
            {
                DeleteObject(iconBitmap);
                iconBitmap = nullptr;
                iconBitmapSize = {};
            }
            name = other.name;
            displayName = other.displayName;
            fullPath = other.fullPath;
            typeName = other.typeName;
            isDirectory = other.isDirectory;
            lastWriteTime = other.lastWriteTime;
            fileSize = other.fileSize;
            sysIconIndex = other.sysIconIndex;
            iconBitmapSize = other.iconBitmapSize;
            selected = other.selected;
            isCut = other.isCut;
            shortcutArrow = other.shortcutArrow;
            isShortcut = other.isShortcut;
            isApplicationShortcut = other.isApplicationShortcut;
            shortcutTarget = other.shortcutTarget;
            iconIsMediaThumbnail = other.iconIsMediaThumbnail;
            iconState = other.iconState;
            iconRefinement = other.iconRefinement;
            if (other.iconBitmap != nullptr)
            {
                iconBitmap = CopyFolderEntryBitmap(other.iconBitmap, iconBitmapSize);
            }
        }
        return *this;
    }

private:
    static HBITMAP CopyFolderEntryBitmap(HBITMAP source, SIZE& outSize)
    {
        if (source == nullptr) return nullptr;
        BITMAP bm{};
        if (GetObjectW(source, sizeof(bm), &bm) == 0) return nullptr;
        HDC screenDc = GetDC(nullptr);
        HDC srcDc = CreateCompatibleDC(screenDc);
        HDC dstDc = CreateCompatibleDC(screenDc);
        HBITMAP result = CreateCompatibleBitmap(screenDc, bm.bmWidth, bm.bmHeight);
        HBITMAP oldSrc = static_cast<HBITMAP>(SelectObject(srcDc, source));
        HBITMAP oldDst = static_cast<HBITMAP>(SelectObject(dstDc, result));
        BitBlt(dstDc, 0, 0, bm.bmWidth, bm.bmHeight, srcDc, 0, 0, SRCCOPY);
        SelectObject(srcDc, oldSrc);
        SelectObject(dstDc, oldDst);
        DeleteDC(srcDc);
        DeleteDC(dstDc);
        ReleaseDC(nullptr, screenDc);
        outSize = { bm.bmWidth, bm.bmHeight };
        return result;
    }

public:

    ~FolderEntry()
    {
        if (iconBitmap != nullptr)
        {
            DeleteObject(iconBitmap);
        }
    }

    FolderEntry(FolderEntry&& other) noexcept
        : name(std::move(other.name)),
          displayName(std::move(other.displayName)),
          fullPath(std::move(other.fullPath)),
          typeName(std::move(other.typeName)),
          isDirectory(other.isDirectory),
          lastWriteTime(other.lastWriteTime),
          fileSize(other.fileSize),
          sysIconIndex(other.sysIconIndex),
          iconBitmap(other.iconBitmap),
          iconBitmapSize(other.iconBitmapSize),
          selected(other.selected),
          isCut(other.isCut),
          shortcutArrow(other.shortcutArrow),
          isShortcut(other.isShortcut),
          isApplicationShortcut(other.isApplicationShortcut),
          shortcutTarget(std::move(other.shortcutTarget)),
          iconIsMediaThumbnail(other.iconIsMediaThumbnail),
          iconState(other.iconState),
          iconRefinement(other.iconRefinement)
    {
        other.iconBitmap = nullptr;
        other.iconBitmapSize = {};
    }

    FolderEntry& operator=(FolderEntry&& other) noexcept
    {
        if (this != &other)
        {
            if (iconBitmap != nullptr)
            {
                DeleteObject(iconBitmap);
            }
            name = std::move(other.name);
            displayName = std::move(other.displayName);
            fullPath = std::move(other.fullPath);
            typeName = std::move(other.typeName);
            isDirectory = other.isDirectory;
            lastWriteTime = other.lastWriteTime;
            fileSize = other.fileSize;
            sysIconIndex = other.sysIconIndex;
            iconBitmap = other.iconBitmap;
            iconBitmapSize = other.iconBitmapSize;
            selected = other.selected;
            isCut = other.isCut;
            shortcutArrow = other.shortcutArrow;
            isShortcut = other.isShortcut;
            isApplicationShortcut = other.isApplicationShortcut;
            shortcutTarget = std::move(other.shortcutTarget);
            iconIsMediaThumbnail = other.iconIsMediaThumbnail;
            iconState = other.iconState;
            iconRefinement = other.iconRefinement;
            other.iconBitmap = nullptr;
            other.iconBitmapSize = {};
        }
        return *this;
    }
};

// Saved ownership for a desktop member temporarily removed by an installer.
struct MissingDesktopWidgetItem
{
    std::wstring key;
    size_t index = 0;
    std::int64_t missingSince = 0; // UTC Unix seconds; survives host restarts.

    bool operator==(const MissingDesktopWidgetItem&) const = default;
};

struct LibraryFolderContent
{
    std::vector<FolderEntry> entries;
    std::vector<std::wstring> itemKeys;
    std::wstring categoryId;
    std::vector<std::wstring> categoryOrder;
    std::optional<bool> available;
    int scroll = 0;
    int tabScroll = 0;
    int sortMode = -1;
    bool sortAscending = true;
    snowdesktop::list_detail_rules::Column sortColumn = snowdesktop::list_detail_rules::Column::None;
    bool contentSortAscending = true;
};

/**
 * @brief 桌面组件
 * @details 表示桌面上的一个组件实例，可以是集合、文件分类、文件夹映射或 Lua 脚本组件。
 *          包含位置、尺寸、滚动状态及内部条目列表等完整状态信息
 */
struct DesktopWidget
{
    std::wstring id;
    DesktopWidgetType type = DesktopWidgetType::Collection;
    std::wstring title;
    std::wstring customTitle;
    std::wstring scriptTitle;
    // Empty means Demo Mode infers a category from the collection contents.
    std::wstring demoIconCategory;
    // Presentation of this component's Dock entrance; retained on the desktop.
    std::string dockIconAssetId;
    std::wstring sourceFolderPath;
    // A library retains its Shell address while its list binds to a physical directory.
    std::wstring sourceLibraryAddress;
    const std::wstring& FolderSourceAddress() const
    {
        return sourceLibraryAddress.empty() ? sourceFolderPath : sourceLibraryAddress;
    }
    // Original icon replaced by an explicit folder/shortcut conversion. This
    // is separate from itemKeys, which orders the mapped directory contents.
    std::wstring sourceDesktopItemKey;
    GridCell gridCell;
    GridSpan gridSpan;
    GridSpan minGridSpan{ 1, 1 };
    snowdesktop::WidgetBarPlacement barPlacement;
    snowdesktop::native_widgets::Placement nativePlacement;
    // Storage components share an ID and members. Their software grid is
    // always authoritative for grid occupancy, even when Windows is visible.
    // A native return has no software drop coordinate. This hint never reserves cells.
    GridCell dockReturnCell;
    GridSpan nativeStorageSpan{0, 0};
    bool nativeStorageLocked = false;
    bool nativeStorageHidden = false;
    bool nativeStorageHoverOnly = false;
    bool nativeStorageCollapsed = false;
    bool nativeStorageExpandOnHover = false;
    GridSpan projectedStorageSpan{0, 0}; // Runtime only. Never persisted as the software span.
    bool IsProjectedStorage() const noexcept { return projectedStorageSpan.columns > 0; }
    GridSpan ViewSpan() const noexcept { return IsProjectedStorage() ? projectedStorageSpan : gridSpan; }
    GridSpan NativeSpan() const noexcept { return nativeStorageSpan.columns > 0 ? nativeStorageSpan : gridSpan; }
    bool ViewHoverOnly() const noexcept { return IsProjectedStorage() ? nativeStorageHoverOnly : showOnHoverOnly; }
    bool& ViewHoverOnly() noexcept { return IsProjectedStorage() ? nativeStorageHoverOnly : showOnHoverOnly; }
    bool ViewCollapsed() const noexcept { return IsProjectedStorage() ? nativeStorageCollapsed : titleBarCollapsed; }
    bool& ViewCollapsed() noexcept { return IsProjectedStorage() ? nativeStorageCollapsed : titleBarCollapsed; }
    bool ViewExpandOnHover() const noexcept { return IsProjectedStorage() ? nativeStorageExpandOnHover : titleBarExpandOnHover; }
    bool& ViewExpandOnHover() noexcept { return IsProjectedStorage() ? nativeStorageExpandOnHover : titleBarExpandOnHover; }
    GridSpan maxGridSpan{ 0, 0 }; // 0 means unrestricted (up to the current grid page)
    RECT bounds{};
    float cellScale = 1.0f; // Runtime layout cache; recalculated by LayoutItems().
    bool keepInitialComposition = false; // Runtime only, until a new widget is first hidden.
    bool selected = false;
    bool autoCollect = false;
    // Empty preserves the legacy All scope; IDs reference category settings.
    std::vector<std::wstring> autoCollectCategoryIds;
    bool dissolveWhenSingle = false; // Only groups created by the pair-drop gesture.
    bool listMode = false;
    int listColumns = 1;
    bool fanPopup = false; // Per-object popup layout; preserves the inline view.
    bool showDetails = false;
    bool detailShowModified = false;
    bool detailShowType = false;
    bool detailShowSize = false;
    float detailModifiedPosition =
        snowdesktop::list_detail_rules::kDefaultModifiedPosition;
    float detailTypePosition =
        snowdesktop::list_detail_rules::kDefaultTypePosition;
    float detailSizePosition =
        snowdesktop::list_detail_rules::kDefaultSizePosition;
    snowdesktop::list_detail_rules::Column contentSortColumn =
        snowdesktop::list_detail_rules::Column::None;
    bool contentSortAscending = true;
    bool showTitle = false;
    bool bottomBarHover = true;
    int scrollOffset = 0;
    int tabScrollOffset = 0;
    // Folder mappings share this order across their desktop, FileGroup and
    // Dock-popup hosts. -1 preserves an explicitly dragged/manual order.
    int folderSortMode = -1;
    bool folderSortAscending = true;
    std::wstring activeCategoryId;
    std::vector<std::wstring> categoryTabOrder;
    bool collectionRenderer = false; // Lua package accepts an existing native collection.
    bool acceptsStorageSources = false; // Runtime package capability for new bindings.
    std::wstring collectionRendererId; // Native collection -> renderer instance, independent of its package.
    bool HasCollectionRenderer() const { return SupportsStorageRenderer(type) && !collectionRendererId.empty(); }
    bool HasLuaRenderer() const { return type == DesktopWidgetType::LuaScript || HasCollectionRenderer(); }

    std::wstring packageId;        ///< Lua package UUID used by layouts/runtime
    std::wstring packageSourceProvider; ///< Package provider captured for recovery
    std::wstring packageSourceExternalItemId; ///< Provider item identity captured for recovery
    std::wstring packageSourceUrl; ///< Human-facing package source page
    bool showOnHoverOnly = false;
    bool keepWhenDesktopHidden = false;
    bool privacyMode = false;
    bool positionLocked = false;
    bool scrollContainerMode = false;
    // Applies only to a standalone 1x1 native storage widget.
    bool singleCellIconMode = false;
    bool titleBarCollapsed = false;
    bool titleBarExpandOnHover = false;
    bool largeFolderTitleless = false;
    bool userRenamed = false; // Compatibility mirror of !customTitle.empty().
    bool dateHeaders = false;
    bool dateSortAscending = false; // Session-only, independent of the ungrouped order.
    bool showFileCategories = false;
    bool showSearchBox = false;
    std::vector<std::wstring> itemKeys;
    // Temporarily absent desktop members never occupy visible collection slots.
    std::vector<MissingDesktopWidgetItem> missingItems;
    std::vector<std::wstring> childWidgetIds;
    std::vector<FolderEntry> folderEntries;
    std::shared_ptr<const snowdesktop::item_location::LibraryLocations> libraryLocations;
    // Each tab binds an included physical directory to the ordinary mapping view.
    std::wstring activeLibraryLocation;
    std::optional<bool> libraryFolderAvailable;
    std::unordered_map<std::wstring, LibraryFolderContent> inactiveLibraryFolders;
};

/** Dock 中的引用类型。Dock 只保存布局引用，不复制实际文件。 */
enum class DockEntryType
{
    DesktopItem,
    Collection,
    FolderMapping,
    DesktopFiles,
    CollectionGroup,
    FileGroup,
    Separator,
    QuickSearch,
};

enum class DockEntrySection { Fixed, Files };

constexpr bool IsDockLayoutEntry(DockEntryType type)
{
    return type == DockEntryType::Separator || type == DockEntryType::QuickSearch;
}

constexpr bool IsGroupWidgetType(DesktopWidgetType type)
{
    return type == DesktopWidgetType::CollectionGroup || type == DesktopWidgetType::FileGroup;
}

constexpr bool IsGroupDockEntryType(DockEntryType type)
{
    return type == DockEntryType::CollectionGroup || type == DockEntryType::FileGroup;
}

constexpr bool IsWidgetDockEntryType(DockEntryType type)
{
    return type == DockEntryType::Collection ||
        type == DockEntryType::FolderMapping || type == DockEntryType::DesktopFiles ||
        IsGroupDockEntryType(type);
}

constexpr bool IsLogicalDockEntryType(DockEntryType type)
{
    return type == DockEntryType::Collection || type == DockEntryType::DesktopFiles ||
        IsGroupDockEntryType(type);
}

constexpr DockEntryType DockEntryTypeForWidget(DesktopWidgetType type)
{
    return type == DesktopWidgetType::Collection ? DockEntryType::Collection
        : type == DesktopWidgetType::CollectionGroup ? DockEntryType::CollectionGroup
        : type == DesktopWidgetType::FileGroup ? DockEntryType::FileGroup
        : type == DesktopWidgetType::FolderMapping ? DockEntryType::FolderMapping
        : type == DesktopWidgetType::FileCategories ? DockEntryType::DesktopFiles
        : DockEntryType::DesktopItem;
}

/**
 * @brief 主屏 Dock 条目。
 * @details DesktopItem 使用 layoutKey，Collection/FolderMapping/DesktopFiles 使用 widget id。
 *          DesktopItem 的 keepOnDesktop=true 表示 Ctrl“假复制”；
 *          组件始终是唯一实例，进入 Dock 后不会保留桌面入口。
 *          Separator 使用独立的布局 ID。
 */
struct DockEntry
{
    DockEntryType type = DockEntryType::DesktopItem;
    std::wstring reference;
    bool keepOnDesktop = false;
    bool selected = false;
    // Direct folder items and folder shortcuts have no persistent
    // FolderMapping widget, so their popup order belongs to the Dock entry.
    int folderSortMode =
        snowdesktop::folder_sort_rules::kName;
    bool folderSortAscending = true;
    std::vector<std::wstring> folderItemKeys;
    // Direct folder items have no source widget. Persist the popup display
    // options on the Dock entry so they can use the same list/detail view as
    // widget-backed folder popups.
    bool listMode = false;
    int listColumns = 1;
    bool fanPopup = false;
    bool showSearchBox = false;
    bool showFileCategories = false;
    bool dateHeaders = false;
    bool dateSortAscending = false; // Session-only, independent of the ungrouped order.
    std::vector<std::wstring> categoryTabOrder;
    bool detailShowModified = false;
    bool detailShowType = false;
    bool detailShowSize = false;
    float detailModifiedPosition =
        snowdesktop::list_detail_rules::kDefaultModifiedPosition;
    float detailTypePosition =
        snowdesktop::list_detail_rules::kDefaultTypePosition;
    float detailSizePosition =
        snowdesktop::list_detail_rules::kDefaultSizePosition;
    // Runtime rank from the saved array or an explicit Dock edit. Shell
    // classification may regroup entries but must not overwrite this order.
    std::optional<size_t> userOrder;
    // Custom separators have an explicit section in both modes.
    std::optional<DockEntrySection> freeOrderSection;
};

struct DockUsageRecord
{
    int launchCount = 0;
    int lastUsed = 0;
};

/**
 * @brief 桌面窗口句柄集合
 * @details 缓存桌面相关的重要窗口句柄，包括 Progman、DefView、ListView 等
 */
struct DesktopWindows
{
    HWND progman = nullptr;
    HWND defView = nullptr;
    HWND listView = nullptr;
    HWND host = nullptr;
};

/**
 * @brief DefView 搜索结果
 * @details 存储通过 FindWindow 搜索 DefView 窗口的结果，并限定为
 * Explorer Shell 进程创建的真实桌面视图。
 */
struct DefViewSearch
{
    HWND defView = nullptr;
    HWND parent = nullptr;
    DWORD shellProcessId = 0;
};

/**
 * @brief 显示器枚举上下文
 * @details 在枚举显示器时传递的上下文参数，用于收集所有显示器的虚拟坐标和网格页面信息
 */
struct MonitorEnumContext
{
    int virtualLeft = 0;
    int virtualTop = 0;
    std::vector<GridPage>* pages = nullptr;
};
