/**
 * @file drop_model.h
 * @brief 拖放操作 (Drag-and-Drop) 的完整类型系统
 *
 * 本文件定义了桌面拖放操作所需的所有数据结构与枚举类型。
 * 整个拖放流程分为三个阶段：
 *   - 拖出阶段：DropPayload 对即将拖拽的条目进行分类；DragSourceList / DragSourceEntry
 *     追踪每个拖拽条目的来源信息（来源组件、原始位置等）。
 *   - 悬停阶段：DropPreviewList / DropLanding 规划条目将要落地的位置与方式。
 *   - 落地阶段：PendingLandingCache / PendingLandingEntry 缓存尚未执行的落地操作，
 *     用于延后执行（如跨组件移动需要先完成源侧删除再执行目标侧插入）。
 *
 * DropAction 枚举控制拖放行为的语义（移动 / 复制 / 链接），
 * DropSourceKind / DropTargetKind / DropLandingKind 分别描述源类型、目标类型和落地类型。
 */

#pragma once

#include "slot_contract.h"
#include "common/types.h"
#include "common/utils.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>
#include <windows.h>
#include <oleidl.h>

class Container;
class Slot;
enum class HitRegion;
class Item;

/**
 * @enum DropAction
 * @brief 拖放操作的语义类型
 *
 * 决定拖拽条目到达目标后的处理方式：
 *   - Move：  移动操作，条目从源移除并添加到目标（默认行为）。
 *   - Copy：  复制操作，条目在源保留并在目标创建副本。
 *   - Link：  链接操作，目标创建指向源的引用/快捷方式。
 *
 * 用户可通过键盘修饰键切换默认行为：
 *   Shift = Move，Ctrl = Copy，Alt = Link。
 */
enum class DropAction
{
    Move,
    Copy,
    Link,
};

// Clipboard sources can offer COPY | LINK for an ordinary file copy. Keep
// cut/move intent first, but never turn an offered copy into a shortcut just
// because LINK is also present. Missing/empty preferences default to copying.
inline DropAction DropActionFromClipboardEffect(DWORD preferredEffect) noexcept
{
    if (preferredEffect & DROPEFFECT_MOVE) return DropAction::Move;
    if (preferredEffect & DROPEFFECT_COPY) return DropAction::Copy;
    if (preferredEffect & DROPEFFECT_LINK) return DropAction::Link;
    return DropAction::Copy;
}

/**
 * @brief 根据键盘修饰键推导拖放操作类型
 * @param mods            键盘修饰键标志位（Windows MK_* 常量组合）
 * @param defaultAction   未匹配任何修饰键时的默认操作（默认为 Move）
 * @return 匹配的 DropAction 枚举值
 *
 * 优先级：Alt > Ctrl > Shift。
 * 例如用户按住 Ctrl 拖拽时返回 DropAction::Copy。
 */
inline DropAction DropActionFromMods(int mods, DropAction defaultAction = DropAction::Move)
{
    if (mods & MK_ALT) return DropAction::Link;
    if (mods & MK_CONTROL) return DropAction::Copy;
    if (mods & MK_SHIFT) return DropAction::Move;
    return defaultAction;
}

/**
 * @brief 将拖放操作类型转换为对应的键盘修饰键标志
 * @param action 拖放操作类型
 * @return Windows MK_* 常量（MK_CONTROL / MK_ALT），Move 返回 0
 *
 * 用于在菜单或配置界面中展示应按下哪个修饰键以触发对应操作。
 */
inline int DropActionToMods(DropAction action)
{
    switch (action)
    {
    case DropAction::Copy: return MK_CONTROL;
    case DropAction::Link: return MK_ALT;
    case DropAction::Move:
    default:
        return 0;
    }
}

/**
 * @struct DropPayload
 * @brief 对即将拖拽的条目进行分类与信息提取
 *
 * 将拖拽源条目（Item* 列表）按类型归类，提取各类型特定的元数据，
 * 供后续的拖放预览与落地决策使用。
 *
 * 分类维度：
 *   - hasWidgets：       是否包含 Widget（小组件）。
 *   - hasDesktopIcons：  是否包含桌面图标（DesktopIcon）。
 *   - hasFolderEntries： 是否包含文件夹条目（FolderEntryIcon）。
 *   - hasExternalFiles： 是否包含外部文件（ExternalFileItem）。
 *
 * 辅助数据：
 *   - filePaths：    收集所有可提取的文件系统路径。
 *   - desktopKeys：  收集桌面图标的布局键（用于快速查重）。
 */
struct DropPayload
{
    std::vector<Item*> items;
    std::vector<std::wstring> filePaths;
    std::vector<std::wstring> desktopKeys;
    bool hasWidgets = false;
    bool hasDesktopIcons = false;
    bool hasFolderEntries = false;
    bool hasExternalFiles = false;

    /**
     * @brief 从源条目列表构造 DropPayload
     * @param sourceItems 拖拽的源条目列表
     * @return 填充完成的 DropPayload
     *
     * 遍历每个条目并依据其运行时类型进行分流处理：
     *   - Widget：仅标记 hasWidgets，不收集路径。
     *   - DesktopIcon：提取布局键（layoutKey）和真实文件路径，
     *     跳过 Clsid 类型的虚拟图标。
     *   - FolderEntryIcon / ExternalFileItem：分别标记对应标志，
     *     并收集文件路径。
     */
    static DropPayload From(const std::vector<Item*>& sourceItems);
};

/**
 * @enum DropSourceKind
 * @brief 拖拽条目的来源类型
 *
 * 用于 DragSourceEntry 中标记每个被拖拽项来自何处。
 * 不同来源在落地时可能需要不同的处理逻辑（例如桌面图标移到文件夹
 * 等价于文件移动，而 Widget 拖拽不涉及文件系统操作）。
 */
enum class DropSourceKind
{
    DesktopIcon,    ///< 来自桌面的图标（DesktopIcon）
    FolderEntry,    ///< 来自文件夹视图内部的条目
    ExternalFile,   ///< 来自桌面外部（如资源管理器拖入）的文件
    SearchResult,   ///< 临时搜索投影中的真实文件引用，无组件成员索引
    Widget,         ///< 来自 Widget 组件自身
    CollectionGroupEntry, ///< 来自集合组中的集合标签
    FileGroupEntry, ///< 来自文件组中的来源标签
    Unknown,        ///< 来源未知
};

/**
 * @enum DropTargetKind
 * @brief 拖放目标的类型
 *
 * 描述当前鼠标悬停的目标区域属于哪种容器。
 * 决定落地策略（例如拖到 KeyedWidget 按插入索引放置，
 * 拖到 FolderMapping 按文件路径处理）。
 */
enum class DropTargetKind
{
    Desktop,        ///< 桌面主区域（GridCell 定位）
    KeyedWidget,    ///< 带有布局键的 Widget 内部
    FolderMapping,  ///< 映射文件夹
    External,       ///< 桌面外部（如资源管理器窗口）
    Handoff,        ///< 移交给其他组件处理
    Unknown,        ///< 目标未知
};

/**
 * @enum DropLandingKind
 * @brief 条目落地方式
 *
 * DropLanding 使用此枚举描述每个被拖拽条目最终应如何放置。
 * 与 DropTargetKind 不同，LandingKind 关注的是"放置动作本身"，
 * 而非目标区域的类型。
 */
enum class DropLandingKind
{
    None,           ///< 未指定（不执行落地）
    DesktopCell,    ///< 放置到桌面的某个网格单元格
    WidgetIndex,    ///< 插入到 Widget 内部的指定索引位置
    Folder,         ///< 放置到某个文件夹中
    External,       ///< 放置到桌面外部（通常是跨进程拖放）
};

/**
 * @struct DragSourceEntry
 * @brief 单个拖拽条目的来源信息
 *
 * 记录被拖拽条目的来源类型、原始 Item 指针、在源容器中的索引、
 * 原始网格位置、显示名称等。拖放操作完成前，这些信息用于：
 *   - 在目标侧决定插入位置
 *   - 在源侧执行删除/移除操作时定位原始条目
 *   - 生成落地的回退方案（如原始位置恢复）
 */
struct DragSourceEntry
{
    DropSourceKind kind = DropSourceKind::Unknown;
    Item* item = nullptr;
    std::shared_ptr<Item> retainedItem; ///< Snapshot used when the visible source can change during drag.
    size_t sourceIndex = 0;
    size_t desktopIndex = static_cast<size_t>(-1);
    size_t memberIndex = static_cast<size_t>(-1);
    std::wstring desktopKey;
    std::wstring filePath;
    std::wstring displayName;
    std::wstring dockReference;
    std::wstring widgetId;
    DockEntryType dockEntryType = DockEntryType::DesktopItem;
    bool fromDock = false;
    GridCell originalCell;
    GridSpan originalSpan;
    bool protectedDesktopIcon = false;
    bool desktopWidgetIcon = false;
    std::optional<DesktopWidgetType> widgetType;
};

/**
 * @struct DragSourceList
 * @brief 本次拖拽操作的全部来源信息
 *
 * 是 DragSourceEntry 的集合容器，同时记录源容器（Container* origin）的
 * 整体属性（是否来自 Widget、Widget 类型、包含哪些类型的条目等）。
 *
 * 提供两个便捷方法：
 *   - FilePaths()：  提取所有条目的文件路径列表。
 *   - DesktopKeys()：提取所有桌面图标的布局键列表。
 *
 * Empty() 可用于判断当前是否为空拖拽（无有效条目）。
 */
struct DragSourceList
{
    std::vector<DragSourceEntry> entries;
    Container* origin = nullptr;
    snowdesktop::slot_contract::SlotSurfaceKind originSurface =
        snowdesktop::slot_contract::SlotSurfaceKind::Desktop;
    bool hasOriginSurface = false;
    bool hasOriginWidget = false;
    std::wstring originWidgetId;
    DesktopWidgetType originWidgetType = DesktopWidgetType::Collection;
    bool hasDesktopIcons = false;
    bool hasFolderEntries = false;
    bool hasExternalFiles = false;
    bool hasWidgets = false;
    bool hasCollectionGroupEntries = false;
    bool hasFileGroupEntries = false;
    /**
     * 拖拽项是否来自文件组的来源标签。
     *
     * 映射文件夹标签为了支持在 Desktop / Dock / FileGroup 之间移动，
     * 仍属于 Widget 载荷家族，不能同时设置 hasFileGroupEntries；本标记只
     * 描述它的文件组标签视觉/插入语义，不参与载荷家族分类。
     */
    bool hasFileGroupSourceLabels = false;
    bool hasSearchResults = false;
    std::wstring retainedViewId;
    std::wstring librarySourceFolder;
    std::optional<std::uint64_t> dropSelectionRevision;

    bool Empty() const { return entries.empty(); }

    // A mapped desktop root is a second view of the same files. Keep the
    // folder payload for local sorting, explicit copies and physical drops.
    bool MapsDesktopFiles() const
    {
        return hasFolderEntries && !hasSearchResults && !entries.empty() &&
            std::all_of(entries.begin(), entries.end(), [](const auto& entry) {
                return entry.kind == DropSourceKind::FolderEntry && !entry.desktopKey.empty();
            });
    }

    bool HasDesktopWidgetIcons() const
    {
        return std::any_of(entries.begin(), entries.end(),
            [](const DragSourceEntry& entry) { return entry.desktopWidgetIcon; });
    }

    // Keep sourceIndex stable: previews and asynchronous file operations use
    // it to join landings back to the original mixed selection.
    DragSourceList WithoutDesktopWidgetIcons() const
    {
        DragSourceList filtered = *this;
        std::erase_if(filtered.entries,
            [](const DragSourceEntry& entry) { return entry.desktopWidgetIcon; });
        filtered.hasWidgets = std::any_of(filtered.entries.begin(), filtered.entries.end(),
            [](const DragSourceEntry& entry) { return entry.kind == DropSourceKind::Widget; });
        return filtered;
    }

    /**
     * @brief 桌面放置是否直接以鼠标所在格为请求落点。
     *
     * Dock、外部来源和组条目在落桌面时没有可复用的桌面项目左上角，
     * 必须按鼠标中心命中；普通桌面项目仍保留抓取点相对组原点的偏移。
     */
    bool UsesPointerDesktopPlacement() const
    {
        using Surface = snowdesktop::slot_contract::
            SlotSurfaceKind;
        return Empty() || !origin || hasSearchResults ||
            SourceSurfaceKind() == Surface::Dock ||
            hasCollectionGroupEntries ||
            UsesFileGroupSourceInsertion() ||
            (hasOriginWidget &&
                originWidgetType ==
                    DesktopWidgetType::CollectionGroup);
    }

    /** @brief 当前载荷是否能够交给桌面 Shell 图标处理。 */
    bool SupportsDesktopShellHandoff() const
    {
        return !hasWidgets || (HasDesktopWidgetIcons() &&
            !WithoutDesktopWidgetIcons().hasWidgets && hasDesktopIcons);
    }

    /**
     * @brief 是否应按文件组来源标签的插入语义处理。
     *
     * 除文件组自身的来源标签外，Dock 中的映射文件夹组件也会作为一个
     * 新来源插入文件组。两者必须共用标签命中、插入索引和不裁剪预览。
     */
    bool UsesFileGroupSourceInsertion() const
    {
        if (hasFileGroupSourceLabels)
            return true;
        if (entries.empty()) return false;
        return std::all_of(
            entries.begin(), entries.end(),
            [](const DragSourceEntry& entry) {
                return entry.fromDock &&
                    entry.kind == DropSourceKind::Widget &&
                    (entry.dockEntryType == DockEntryType::FolderMapping ||
                     entry.dockEntryType == DockEntryType::DesktopFiles);
            });
    }

    /**
     * @brief 绑定运行时来源，并同步来源面元数据。
     *
     * 文件组等代理容器会把逻辑来源改绑到实际子组件。origin 与
     * originSurface 必须一起更新，否则同一子组件会被错误分类为
     * “同实例但不同 Surface”，从而被槽位契约拒绝。
     */
    void BindRuntimeOrigin(Container* value);

    /**
     * @brief 获取不依赖运行时容器生命周期的来源面类型。
     *
     * 内部拖拽在建立 DragSourceList 时记录来源面。容器树或临时弹窗
     * 重建后，即使 origin 已解除绑定，命中规则仍可安全使用该稳定元数据。
     */
    snowdesktop::slot_contract::SlotSurfaceKind
        SourceSurfaceKind() const
    {
        if (hasOriginSurface)
            return originSurface;
        return hasExternalFiles
            ? snowdesktop::slot_contract::
                SlotSurfaceKind::External
            : snowdesktop::slot_contract::
                SlotSurfaceKind::Desktop;
    }

    /** Classify this runtime source for the centralized slot contract. */
    snowdesktop::slot_contract::DragPayloadKind SlotPayloadKind() const;

    /**
     * @brief 获取所有条目的文件路径
     * @return 非空文件路径列表
     */
    std::vector<std::wstring> FilePaths() const
    {
        std::vector<std::wstring> paths;
        for (const auto& entry : entries)
            if (!entry.filePath.empty())
                paths.push_back(entry.filePath);
        return paths;
    }

    /**
     * @brief 获取所有桌面图标的布局键
     * @return 非空布局键列表
     */
    std::vector<std::wstring> DesktopKeys() const
    {
        std::vector<std::wstring> keys;
        for (const auto& entry : entries)
            if (!entry.desktopKey.empty())
                keys.push_back(entry.desktopKey);
        return keys;
    }
};

/**
 * @struct DropLanding
 * @brief 单个条目的落地规划
 *
 * 记录某个被拖拽条目应落在哪里、以何种方式放置。
 * 由拖放预览阶段（如鼠标悬停时的实时布局计算）填充，
 * 最终传递给 PendingLandingCache 执行实际落地。
 */
struct DropLanding
{
    DropLandingKind kind = DropLandingKind::None;
    size_t sourceIndex = 0;
    GridCell cell;
    GridSpan span{1, 1};
    size_t insertIndex = 0;
    DesktopWidget* widget = nullptr;
    std::wstring widgetId;
    // Preview-local virtual page geometry. The page is registered only by a
    // successful commit; hovering or cancelling never changes saved pages.
    std::optional<GridSpan> plannedPageSize;
    // Keep a fixed item's outline when auto-arrange hides the ordinary ones.
    bool showManualDesktopPlacement = false;
};

struct DesktopInsertionTarget
{
    GridCell cell;
    std::wstring neighborKey;
    bool after = false;
    bool horizontal = false;
};

struct DesktopIconInsertion
{
    struct Placement
    {
        std::wstring key;
        GridCell cell;
        std::uint64_t ticket = 0;
        size_t sourceIndex = 0;
    };
    RECT line{};
    DesktopInsertionTarget target;
    std::vector<Placement> placements;
};

/**
 * @struct DropPreviewList
 * @brief 一次拖放操作的全部落地规划
 *
 * 包含目标容器（targetContainer）、目标 Widget、锚点单元格等全局信息，
 * 以及每个条目的 DropLanding 列表。
 *
 * 系统在拖拽过程中实时更新此结构（随鼠标移动重新计算布局），
 * 并在拖放完成时将 landings 转换为 PendingLandingCache 执行落地。
 */
struct PendingLandingCache;
struct DropPreviewList
{
    DropTargetKind targetKind = DropTargetKind::Unknown;
    DropAction action = DropAction::Move;
    Container* targetContainer = nullptr;
    DesktopWidget* targetWidget = nullptr;
    GridCell anchorCell;
    size_t insertIndex = 0;
    bool fileBacked = false;
    bool consumeDockSource = false;
    // File-backed Dock drops first materialize a managed desktop entry, then
    // pin that exact created path.  Keeping the intent in the preview lets the
    // asynchronous completion commit the Dock entry without diffing a stale
    // desktop-item snapshot.
    bool pinMaterializedItemsToDock = false;
    bool storeInDockDirectory = false;
    size_t dockInsertIndex = 0;
    std::optional<DockEntrySection> dockSection;
    HMONITOR dockMonitor = nullptr;
    size_t groupInsertIndex = 0;
    std::wstring activateChildId;
    std::vector<DropLanding> landings;
    bool hideDesktopPlacement = false;
    std::optional<DesktopIconInsertion> desktopInsertion;
    // The read stage ends before Shell can expand the final batch. Carry
    // only its live positions, never the original UI item's address.
    std::shared_ptr<const PendingLandingCache> readPlacement;

    bool Empty() const { return landings.empty(); }
};

inline DWORD DropEffectFromAction(DropAction action)
{
    if (action == DropAction::Copy) return DROPEFFECT_COPY;
    if (action == DropAction::Link) return DROPEFFECT_LINK;
    return DROPEFFECT_MOVE;
}

struct ItemDrop
{
    const std::vector<Item*>& items;
    const DragSourceList& sources;
    const DropPreviewList& preview;
    Slot* slot;
    HitRegion region;
    int modifiers;
    POINT point;
    DWORD allowedEffects;

    bool Allows(DropAction action) const { return (allowedEffects & DropEffectFromAction(action)) != 0; }
};

struct DropReceipt
{
    std::optional<DropAction> action;

    static DropReceipt Submitted(bool accepted, DropAction action)
    {
        return accepted ? DropReceipt{action} : DropReceipt{};
    }

    DWORD Effect() const
    {
        return action ? DropEffectFromAction(*action) : DROPEFFECT_NONE;
    }
};


/**
 * @struct PendingLandingEntry
 * @brief 待执行的单个落地操作
 *
 * 存储将某个条目实际放置到目标所需的所有参数。
 * 与 DropLanding 不同，此结构关注执行层面的细节：
 *   - sourcePath / sourceName：源文件路径和名称，用于文件级操作。
 *   - createdPath：落地后创建的文件路径（如文件复制结果）。
 *   - action：最终落地时采用的拖放操作类型（可能已变更）。
 *
 * 落地执行时使用这些参数在目标容器中创建对应的 Icon 或条目。
 */
struct PendingLandingEntry
{
    size_t sourceIndex = 0;
    DropAction action = DropAction::Move;
    DropLandingKind kind = DropLandingKind::None;
    std::wstring sourcePath;
    std::wstring sourceName;
    std::wstring createdPath;
    GridCell cell;
    GridSpan span{1, 1};
    size_t insertIndex = 0;
    DesktopWidget* widget = nullptr;
    std::wstring widgetId;
    std::optional<GridSpan> plannedPageSize;
    std::optional<snowdesktop::LargeIconConfig> copiedLargeIcon;
    // The current grid position has already participated in layout. Do not
    // replay an earlier insertion boundary when the Shell output arrives.
    bool reserved = false;
};

/**
 * @struct PendingFolderPlacement
 * @brief 文件操作完成后需要恢复的文件夹成员插入位置。
 *
 * FolderMapping 和 Dock 文件夹弹窗不使用桌面 layoutKey。它们在目录
 * 重新枚举后，通过操作前路径快照识别新增成员，再恢复拖放预览中的
 * 插入边界。widgetId 标识持久化 FolderMapping；popupSourceId 标识没有
 * 持久化组件的 Dock 文件夹入口。
 */
struct PendingFolderPlacement
{
    std::wstring widgetId;
    std::wstring popupSourceId;
    std::wstring sourceFolderPath;
    size_t insertIndex = 0;
    std::unordered_set<std::wstring> existingPaths;
    std::vector<std::wstring> sourceNames;
    // Tracked operations retain captured source order independently of the
    // order in which Shell publishes successful output records.
    std::vector<std::wstring> sourcePaths;
    // Tracked operations use actual outputs, including collision renames.
    std::vector<std::wstring> createdPaths;
    // Directory previews may adopt manual order on the first positional drop.
    // A sort selected while the file operation is pending takes precedence.
    struct PreviewSort { int mode; bool ascending; };
    std::optional<PreviewSort> previewSortAtDrop;
};

/**
 * @struct PendingLandingCache
 * @brief 挂起的落地操作缓存
 *
 * 用于在拖放操作的"提交"阶段之前暂存所有待执行的落地操作。
 * 典型使用场景：
 *   1. 用户从 Widget A 向 Widget B 拖拽条目。
 *   2. 系统先将落地操作写入 PendingLandingCache（此时不执行）。
 *   3. 源侧先执行条目移除（从 Widget A 删除）。
 *   4. 目标侧再读取缓存执行插入（添加到 Widget B）。
 *
 * 这种"先删除、后插入"的两阶段策略避免了跨组件移动时的状态不一致。
 *
 * existingDesktopKeys 用于在落地时快速判断目标桌面键是否已存在，
 * 避免创建重复的桌面图标。
 */
struct PendingLandingCache
{
    struct Boundary
    {
        size_t index = 0;
        std::wstring before;
        size_t order = 0;
    };
    struct FileVisual
    {
        size_t sourceIndex = 0;
        std::wstring sourcePath;
        std::wstring desktopKey;
        std::shared_ptr<FolderEntry> appearance;
        RECT sourceBounds{};
        std::wstring destination;
        std::optional<Boundary> position;
    };
    std::vector<FileVisual> files;
    std::unordered_set<std::wstring> movedSourceKeys;
    void UpdateMovedSourceKeys()
    {
        movedSourceKeys.clear();
        if (!movingFiles) return;
        for (const auto& source : files)
        {
            if (!source.sourcePath.empty()) movedSourceKeys.insert(ToUpperInvariant(source.sourcePath));
            if (!source.desktopKey.empty()) movedSourceKeys.insert(ToUpperInvariant(source.desktopKey));
        }
    }
    const FileVisual* FindFile(size_t sourceIndex) const
    {
        if (sourceIndex < files.size() && files[sourceIndex].sourceIndex == sourceIndex) return &files[sourceIndex];
        const auto file = std::find_if(files.begin(), files.end(),
            [sourceIndex](const auto& source) { return source.sourceIndex == sourceIndex; });
        return file == files.end() ? nullptr : &*file;
    }
    std::wstring originWidgetId;
    bool movingFiles = false;
    // A visible file request has two phases: waiting for Shell, then waiting
    // for its exact outputs to appear in the refreshed model.
    std::uint64_t visualId = 0;
    std::optional<std::uint64_t> dropSelectionRevision;
    bool waitingForFiles = false;
    HMONITOR dockMonitor = nullptr;
    size_t dockInsertIndex = 0;
    std::optional<DockEntrySection> dockSection;
    std::vector<PendingLandingEntry> entries;
    bool hideDesktopPlacement = false;
    std::optional<DesktopInsertionTarget> desktopInsertion;
    std::vector<PendingFolderPlacement> folderPlacements;
    std::unordered_set<std::wstring> existingDesktopKeys;
    bool active = false;
    DWORD tick = 0;

    /**
     * @brief 清空缓存，重置到未激活状态
     */
    void Clear()
    {
        files.clear();
        movedSourceKeys.clear();
        originWidgetId.clear();
        movingFiles = false;
        visualId = 0;
        dropSelectionRevision.reset();
        waitingForFiles = false;
        dockMonitor = nullptr;
        dockInsertIndex = 0;
        dockSection.reset();
        entries.clear();
        hideDesktopPlacement = false;
        desktopInsertion.reset();
        folderPlacements.clear();
        existingDesktopKeys.clear();
        active = false;
        tick = 0;
    }
};
