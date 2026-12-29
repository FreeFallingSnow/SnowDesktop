/**
 * @file widget.h
 * @brief 桌面组件（Widget）体系：组件类型定义与工厂函数
 *
 * 组件层级关系（自上而下）：
 * - Widget（纯 Item，不可接收拖放）← LuaScript
 * - WidgetContainer（Widget + ListContainer，可接收拖放）
 *   - Collection（分类集合，固定大小缩略图网格）
 *   - ScrollingItemWidget（可滚动的列表/图标视图基类）
 *     - FileCategories（文件分类面板，带分类标签页）
 *     - FolderMapping（映射文件夹，文件列表/图标模式）
 *
 * 设计要点：
 * - Widget 继承自 Item，表示桌面上一个可渲染、可拖动的矩形区域
 * - WidgetContainer 同时继承 Widget 和 ListContainer，使其既能渲染又能接收子项拖放
 * - ScrollingItemWidget 提供滚动条管理，供需要纵向滚动的列表/图标视图使用
 * - LuaScript 是纯渲染 Widget，无容器能力，完全由 Lua 脚本驱动
 */

#pragma once
#include "drag_drop/file_drop_presentation.h"
#include "ui/input/text_input_state.h"
#include "ui/render/inline_tooltip_backdrop.h"
#include "item.h"
#include "container.h"
#include "slot.h"
#include "layout/item_visual_metrics.h"
#include "layout/layout_spacing_rules.h"
#include "layout/list_detail_types.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <memory>
#include "ui/render/scroll_content_clip.h"

struct DesktopWidget;
struct CategorySettings;
class DesktopApp;
namespace snowdesktop::group_tab_drag_preview { struct Layout; }
namespace snowdesktop::text_input { enum class MenuCommand : UINT; struct MenuState; }
namespace snowdesktop::widget_runtime { struct WidgetSurfacePaint; }
namespace snowdesktop::popup_resize_transition { class Transition; }
class WidgetEngine;
class LuaScript;
namespace snowdesktop { struct WidgetFolderSearchState; }
namespace snowdesktop { struct LibraryLocationDrop; }
struct GridPage;
namespace snowdesktop
{
class WidgetPreviewScene;
struct WidgetRenderOptions;
struct WidgetPreviewItem;
}

/**
 * @enum WidgetHit
 * @brief 组件 chrome 区域的精细化命中测试结果
 *
 * 用于判断鼠标点击落在组件边框/底栏的哪个功能区，从而触发不同的交互行为。
 */
enum class WidgetHit {
    None,               ///< 未命中任何有效区域
    Content,            ///< 成员项区域（item 列表/网格区）
    MoveHandle,         ///< 底栏或无底栏组件左下手柄——拖拽移动组件
    ResizeHandle,       ///< 右下角 24px 缩放角 —— 拖拽调整组件大小
    CollapseToggleBtn,  ///< 顶部标题栏：收起或展开组件
    ListToggleBtn,      ///< FolderMapping：列表/图标模式切换按钮
    DateHeaderToggleBtn, ///< FileCategories：日期表头开关按钮
    OpenFolderBtn,      ///< FolderMapping：打开源文件夹按钮
    SourceTab,          ///< FileGroup：来源组件标签
    CategoryTab,        ///< FileCategories / FolderMapping：分类标签页
    LibraryLocationTab, ///< FolderMapping：Windows 库位置标签
    SearchBox,          ///< FileCategories / FolderMapping：搜索框
    SearchMoreBtn,      ///< 搜索结果区块的按需展开按钮
    CollectionOpenBtn,  ///< Collection：紧凑模式主体 / "全部" 马赛克按钮
    GuideAddWidgetBtn,  ///< Guide：打开“添加组件”菜单
    GuideDetailsBtn,    ///< Guide：展开或收起分页说明
    DetailsNameHeader,  ///< 详细信息：名称列表头
    DetailsModifiedHeader, ///< 详细信息：修改日期列表头
    DetailsTypeHeader,  ///< 详细信息：类型列表头
    DetailsSizeHeader,  ///< 详细信息：大小列表头
    DetailsModifiedDivider, ///< 详细信息：修改日期列宽分隔线
    DetailsTypeDivider, ///< 详细信息：类型列宽分隔线
    DetailsSizeDivider, ///< 详细信息：大小列宽分隔线
    IconTitle,          ///< 单格图标入口的标题及选择区域，不打开弹窗
};

// Native control identity and geometry, shared by automation and fixed demos.
// Keys are independent of localized labels and remain scoped to one widget.
struct WidgetControlRegion
{
    std::wstring key, name;
    RECT bounds{};
    WidgetHit hit = WidgetHit::None;
    std::string role = "button";
    std::optional<bool> checked;
    bool selected = false;
};

/**
 * @class Widget
 * @brief 纯 Item 组件，不具备容器（Container）能力
 *
 * Widget 是桌面上可渲染、可拖动的矩形区域，继承自 Item。
 * 它不继承 Container，因此不能作为拖放目标接收其他 Item。
 * 主要用于 LuaScript——由 Lua 脚本完全控制渲染和行为，
 * 不需要接收外部拖放。
 *
 * 职责范围：
 * - 提供标题、路径、图标等 Item 接口
 * - 管理组件位置（SetBounds/GetBounds）
 * - 通过 Draw 方法在 Direct2D 上下文中渲染自身
 * - 支持拖拽时创建数据对象（CreateDataObject）
 */
class Widget : public Item
{
public:
    Widget(DesktopWidget* data, DesktopApp* app);
    virtual ~Widget() = default;

    // Item interface
    std::wstring GetTitle() const override;
    std::wstring GetPath() const override;
    HBITMAP GetIconBitmap() const override;
    RECT GetBounds() const override;
    void SetBounds(RECT bounds) override;
    bool IsSelected() const override;
    void SetSelected(bool selected) override;
    Container* GetContainer() const override;
    void Draw(ID2D1DeviceContext* context, RECT rect, int state) override;
    virtual void DrawPreview(ID2D1DeviceContext* context, RECT frame,
        const snowdesktop::WidgetRenderOptions& options);
    ComPtr<IDataObject> CreateDataObject() override;

    DesktopWidget* GetWidgetData() const { return data_; }
    // Content options belong to the active child; the outer frame keeps its own data.
    virtual DesktopWidget* GetContentViewData() const { return data_; }
    DesktopApp* GetApp() const { return app_; }
    virtual float GetCellScale() const;
    float GetLayoutSpacingScale() const;
    snowdesktop::layout_spacing_rules::ContentSpacing GetScrollingIconSpacing() const;
    snowdesktop::layout_spacing_rules::ContentSpacing GetListSpacing() const;
    bool UsesLightContentTheme() const;
    virtual snowdesktop::PageItemVisualMetrics GetItemVisualMetrics() const;
    int Cu(float value) const;
    float FontCu(float value) const;
    IDWriteTextFormat* GetCuTextFormat(float value, bool bold, bool centered) const;
    IDWriteTextFormat* GetCuTextFormatWeight(float value, DWRITE_FONT_WEIGHT weight, bool centered) const;
    IDWriteTextFormat* GetCuFaTextFormat(float value) const;
    IDWriteTextFormat* GetCuFluentTextFormat(float value) const;
    float GetBarHeight() const;
    float GetBarScale() const;
    bool UsesTopTitleBar() const;
    float GetResizeBarHeight() const;
    int GetTitleBarResizeReserve() const;
    void SetRenderOptions(
        const snowdesktop::WidgetRenderOptions* options)
    {
        renderOptions_ = options;
    }
    const snowdesktop::WidgetRenderOptions* GetRenderOptions() const
    {
        return renderOptions_;
    }
    snowdesktop::WidgetPreviewScene* GetPreviewScene() const;
    bool IsPreviewRendering() const;
    bool IsPreviewInteractive() const;
    bool ShouldRegisterBackdrop() const;
    POINT GetRenderPointer() const;

protected:
    DesktopWidget* data_;
    DesktopApp* app_;
    const snowdesktop::WidgetRenderOptions* renderOptions_ = nullptr;
    mutable std::unordered_map<int, ComPtr<IDWriteTextFormat>> cuTextFormatCache_;
    mutable std::unordered_map<int, ComPtr<IDWriteTextFormat>> cuFaTextFormatCache_;
    mutable std::unordered_map<int, ComPtr<IDWriteTextFormat>> cuFluentTextFormatCache_;
};

class WidgetContainer;

struct WidgetMemberDestination
{
    WidgetContainer* view;
    DesktopWidget* model;
    size_t index;
    std::wstring activateChildId;
};

/**
 * @class WidgetContainer
 * @brief 可接收拖放的组件，Widget + ListContainer 的组合体
 *
 * WidgetContainer 同时继承 Widget（渲染和拖动能力）与 ListContainer（一维列表容器能力），
 * 使其桌面组件既能渲染自身 UI，又能作为拖放目标接收其他 Item。
 *
 * 重要约束：WidgetContainer 不接收其他 Widget 作为拖放目标（即不允许组件嵌套组件）。
 *
 * 主要职责：
 * - 定义组件 chrome 区域（边框、底栏、标题区、缩放角）的几何计算
 * - 提供命中测试（HitTestWidget/Handle），区分底栏拖拽与缩放
 * - 绘制组件边框、背景、标题、滚动条等 chrome 元素
 * - 拖放预览：HitTestDrag、DrawDropPreview 等虚拟接口
 * - 子类覆盖 GetMemberItem、DrawContent、DrawButtons 等实现具体内容
 */
class WidgetContainer : public Widget, public ListContainer
{
    friend struct NativeDragIntegrationAccess;
public:
    using Widget::Widget;

    // Forward Container pure virtuals to Widget implementations
    std::wstring GetTitle() const override { return Widget::GetTitle(); }
    RECT GetBounds() const override { return Widget::GetBounds(); }
    RECT PresentedSlotBounds(size_t index, RECT modelBounds) const override;
    const snowdesktop::file_drop_presentation::Layout& PendingFileLayout() const;
    std::vector<std::unique_ptr<Slot>> BuildSlots() override;

    // ── Chrome geometry ──────────────────────────────────
    RECT GetFrameRect() const;
    RECT GetLayoutFrameRect() const;
    bool IsCollapsed() const;
    bool IsSingleCellPresentation() const;
    bool IsSingleCellDesktopPoint(POINT point) const;
    bool IsSingleCellIconMode() const;
    bool IsLargeFolderMode() const;
    bool IsPrivacyActive() const;
    // A large-folder Collection draws its name inside the final grid cell once
    // that cell becomes the Show all mosaic. Only then may the chrome bottom
    // bar omit the title; otherwise the bottom title remains the collection's
    // only visible name and its rename anchor. The bar overlays the content edge
    // and never reserves height, so the grid keeps the complete frame.
    virtual bool HidesBottomBarTitle() const { return false; }
    RECT GetSingleCellIconRect() const;
    void DrawSingleCellContents(ID2D1DeviceContext* context, RECT body);
    RECT GetCollapseButtonRect() const;
    snowdesktop::PageItemVisualMetrics GetItemVisualMetrics() const override;
    RECT GetBodyRect() const;
    virtual int GetMemberColumnCount() const;
    virtual RECT GetMemberLayoutRect(size_t index) const
    {
        (void)index;
        return {};
    }
    RECT GetMoveHandleRect() const;
    RECT GetResizeHandleRect() const;
    RECT GetTitleRect() const;
    LONG GetScrollContentBottom() const;
    RECT GetScrollbarViewportRect() const;
    virtual RECT GetContentViewportRect() const { return GetBodyRect(); }
    virtual void ApplyMarqueeSelection(const RECT& contentRect)
    {
        (void)contentRect;
    }

    // ── Hit testing ──────────────────────────────────────
    virtual WidgetHit HitTestWidget(POINT pt) const;
    WidgetHit HitTestRendererFrame(POINT pt) const;
    virtual LuaScript* DesktopRenderer() { return nullptr; }
    bool PrefersNativeDragPresentation() const;
    bool UsesNativeDragPresentation() const;
    std::vector<WidgetControlRegion> GetControlRegions() const;
    bool HitResizeHandle(POINT pt) const;

    // ── Rendering ────────────────────────────────────────
    void DrawChrome(ID2D1DeviceContext* context, POINT mousePt) override;
    void DrawHoverRollSnapshot(ID2D1DeviceContext* context, POINT mousePt);
    void DrawPreview(ID2D1DeviceContext* context, RECT frame,
        const snowdesktop::WidgetRenderOptions& options) override;

    // ── Container drag virtuals ──────────────────────────
    HitRegion HitTestDrag(POINT pt, Slot*& outSlot) override;
    std::wstring GetDragHint(Slot* slot, HitRegion region,
        const std::vector<Item*>& sourceItems, Container* origin, int mods) const override;
    void DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region) override;
    bool DrawDateGroupDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region,
        const RECT* popupContent = nullptr);
    virtual float GetDropInsertionPad(Slot* slot, HitRegion region);
    bool NeedsShellReloadAfterDrop() const override { return true; }

    // ── Member access — subclasses override ──────────────
    virtual Item* GetMemberItem(size_t memberIndex) const { (void)memberIndex; return nullptr; }
    virtual std::vector<size_t> GetSelectedMemberIndices() const { return {}; }
    virtual void ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore)
    {
        (void)indices;
        (void)insertBefore;
    }
    DropReceipt OnItemsDropped(const ItemDrop& drop) override;
    using DropMembers = snowdesktop::file_drop_presentation::MemberView;
    virtual DropMembers VisibleDropMembers(const DesktopWidget& model) const;
    virtual DropMembers FilteredDropMembers(const DesktopWidget& model) const;
    virtual WidgetMemberDestination ResolveMemberDestination(Slot* slot, HitRegion region, POINT point);
    virtual std::wstring DropTabAt(POINT) const { return {}; }
    virtual void InvalidateActiveDropChild() {}
    size_t GroupDropInsertIndex(Slot* slot, HitRegion region, POINT point) const;
    virtual size_t GetDropInsertIndex(Slot* targetSlot, HitRegion region) const;
    virtual bool AllowsDesktopKey(const std::wstring& key) const { (void)key; return true; }

    // ── Content — subclasses override ────────────────────
    virtual void DrawContent(ID2D1DeviceContext* context, RECT body)
    {
        (void)context;
        (void)body;
    }
    virtual void DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered)
    {
        (void)context;
        (void)handleRect;
        (void)hovered;
    }
    virtual int GetBottomBarButtonCount() const { return 0; }

    // ── Scrollbar — subclasses override ──────────────────
    virtual int  GetScrollOffset() const { return 0; }
    virtual int  GetMaxScrollOffset() const { return 0; }
    virtual int  GetTotalContentHeight() const { return 0; }
    virtual int  GetVisibleContentHeight() const { return 0; }
    virtual void DrawScrollbar(ID2D1DeviceContext* context, bool hovered) const;
    void SetHostedFrame(const RECT* frame);
    void SetPopupFrame(const RECT* frame);
    float GetCellScale() const override;
    bool IsHosted() const { return hostedFrameActive_; }
    bool IsPopupHosted() const { return popupFrameActive_; }
    float MemberIconOpacity() const;

protected:
    HitRegion HitTestDragInDesktopFrame(POINT pt, Slot*& slot);
    virtual void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const;
    void AddControlRegion(std::vector<WidgetControlRegion>& regions,
        std::wstring key, std::wstring name, RECT bounds, WidgetHit hit,
        std::string role = "button", std::optional<bool> checked = {}, bool selected = false) const;
    bool DrawAnchoredTooltip(ID2D1DeviceContext* context, const std::wstring& text,
        RECT anchor, RECT frame, snowdesktop::InlineTooltipBackdrop& backdrop) const;
    mutable std::vector<std::unique_ptr<Item>> dragSourceCache_;
    mutable std::vector<std::unique_ptr<Item>> slotItemCache_;

    // ── Cached D2D resources (recreated only when frame/radius changes) ──
    Microsoft::WRL::ComPtr<ID2D1Geometry> cachedClipGeometry_;
    RECT cachedClipFrame_{ -1, -1, -1, -1 };
    float cachedClipRadius_ = 0.0f;
    RECT hostedFrame_{};
    bool hostedFrameActive_ = false;
    bool drawingHoverRollSnapshot_ = false;
    bool popupFrameActive_ = false;
    float popupFrameScale_ = 1.0f;

    /** @brief 获取或创建圆角矩形裁剪几何体，frame/radius 不变时跨帧复用。 */
    ID2D1Geometry* GetCachedClipGeometry(ID2D1Factory1* factory,
        const RECT& frame, float radius);
};

/**
 * @class ScrollingItemWidget
 * @brief 可滚动的列表/图标视图组件基类
 *
 * 作为 FileCategories 和 FolderMapping 的公共基类，
 * 封装了列表模式（listMode）与图标模式（SingleColumn）的切换逻辑，
 * 以及列表模式下统一的项目绘制方法（DrawListItem）。
 *
 * 滚动相关接口（GetScrollOffset、GetMaxScrollOffset 等）在此声明，
 * 由子类提供具体实现。滚动条绘制由 WidgetContainer::DrawScrollbar 统一处理。
 */
class ScrollingItemWidget : public WidgetContainer
{
    friend struct NativeDragIntegrationAccess;
    friend class DesktopApp;
public:
    ScrollingItemWidget(DesktopWidget* data, DesktopApp* app);
    DropMembers VisibleDropMembers(const DesktopWidget& model) const override;
    void AppendSearchDropRow(DropMembers& view, const std::wstring& ownerId, size_t member,
        const std::wstring& key, const FolderEntry* recursive) const;
    struct SearchPresentation
    {
        std::wstring widgetId;
        std::wstring text;
        size_t cursor = 0;
        size_t anchor = 0;
        bool focused = false;
        std::shared_ptr<snowdesktop::WidgetFolderSearchState> results;
    };
    SearchPresentation CaptureSearchPresentation() const;
    void RestoreSearchPresentation(const SearchPresentation& state);

    bool SingleColumn() const override;
    int GetScrollOffset() const override;
    void SetContentScrollOffset(int offset);
    virtual DesktopWidget* GetContentScrollModel() const { return data_; }
    int GetMaxScrollOffset() const override = 0;
    int GetTotalContentHeight() const override = 0;
    int GetVisibleContentHeight() const override = 0;
    RECT GetMemberLayoutRect(size_t index) const override = 0;

    struct MemberPaint
    {
        bool listMode;
        bool privacy;
        bool light;
        const DesktopWidget* demoCollection = nullptr;
        bool showLoadingSlots = false;
    };
    void DrawMemberCells(ID2D1DeviceContext* context, RECT viewport, size_t memberCount,
        const MemberPaint& paint, const std::function<void()>& drawBeforeCells = {});
    void DrawFolderSearchResult(ID2D1DeviceContext* context, RECT cell, const Item& item,
        const MemberListPresentation& presentation, bool light, bool hovered) const;

    void DrawListItem(ID2D1DeviceContext* context, RECT cell,
        HBITMAP iconBitmap, int sysIconIndex,
        const std::wstring& name, bool selected,
        bool iconIsMediaThumbnail,
        std::wstring_view demoIdentity = {},
        const DesktopWidget* demoCollection = nullptr,
        const ListItemDetails& details = {},
        std::optional<bool> lightTheme = std::nullopt,
        bool drawTitle = true, std::wstring_view iconIdentity = {},
        std::optional<RECT> hoverViewport = std::nullopt) const;

    int GetListRowHeight() const;
    RECT GetListItemTextRect(RECT cell) const;
    int GetDetailsHeaderHeight() const;
    bool IsDetailsVisible() const;
    RECT ApplyDetailsHeaderToViewport(RECT viewport) const;
    RECT GetDetailsHeaderRectFromViewport(RECT viewport) const;
    void DrawDetailsHeader(
        ID2D1DeviceContext* context, RECT itemViewport,
        std::optional<bool> lightTheme = std::nullopt) const;
    WidgetHit HitTestDetailsHeader(
        POINT point, RECT itemViewport) const;
    virtual const DesktopWidget* GetDetailsSortData() const;

    void DrawPrivacyPlaceholder(ID2D1DeviceContext* context, RECT rect,
        const std::wstring& name, bool isDir, bool showLabel = true,
        bool centerIconVertically = false,
        int forcedIconSize = 0) const;

    const std::wstring& GetSearchText() const { return searchText_; }
    void SetSearchText(const std::wstring& text);
    void AppendSearchChar(wchar_t ch);
    void BackspaceSearchText(bool word = false);
    void DeleteSearchText(bool word = false);
    void ClearSearchText();
    bool IsSearchFocused() const { return searchFocused_; }
    void SetSearchFocused(bool focused);
    size_t GetSearchCursorPosition() const { return searchCursorPos_; }
    size_t GetSearchSelectionAnchor() const
    {
        return searchSelectionAnchor_;
    }
    const std::wstring& GetSearchCompositionText() const
    {
        return searchCompositionText_;
    }
    size_t GetSearchCompositionCursor() const
    {
        return searchCompositionCursor_;
    }
    void SetSearchCursorPosition(size_t position);
    // Project a file group's editor state into its hosted source for layout and drawing.
    void SetSearchEditingState(
        bool focused,
        size_t cursor,
        size_t selectionAnchor,
        const std::wstring& compositionText,
        size_t compositionCursor);
    void MoveCursorLeft(bool extendSelection = false);
    void MoveCursorRight(bool extendSelection = false);
    void MoveCursorHome(bool extendSelection = false);
    void MoveCursorEnd(bool extendSelection = false);
    bool HandleSearchKey(WPARAM key);
    snowdesktop::text_input::MenuState GetSearchMenuState() const;
    void ExecuteSearchEditCommand(snowdesktop::text_input::MenuCommand command);
    void BeginSearchPointerSelection(
        POINT point, bool extendSelection);
    bool UpdateSearchPointerSelection(POINT point);
    void FinishSearchPointerSelection(POINT point);
    void EndSearchPointerSelection();
    std::optional<snowdesktop::text_input::DragSelection> TakeSearchTextDrag();
    bool GetSearchTextDropCaret(POINT point, RECT& caret,
        const snowdesktop::text_input::DragSelection* move) const;
    bool DropSearchText(POINT point, std::wstring_view text,
        const snowdesktop::text_input::DragSelection* move);
    bool IsSearchPointerSelecting() const
    {
        return searchPointerSelecting_;
    }
    void SetSearchComposition(
        HWND inputWindow, const std::wstring& text, size_t cursor);
    void CommitSearchComposition(
        const std::wstring& text);
    void ClearSearchComposition();
    void CancelSearchComposition();
    void BeginSearchComposition(HWND inputWindow);
    bool IsSearchComposing() const { return searchImeWindow_ != nullptr; }
    bool GetSearchCaretRect(RECT& rect) const;
    virtual RECT GetSearchBoxRect() const { return {}; }
    bool IsSearchActive() const { return !searchText_.empty(); }
    // Runtime-only search results; never added to persisted folder contents.
    bool UsesFolderSearch() const;
    void EnsureFolderSearch() const;
    void RefreshFolderSearch();
    size_t FolderSearchCount() const;
    RECT FolderSearchItemRect(size_t index) const;
    int FolderSearchContentHeight() const;
    int GetFolderSearchScrollOffset() const;
    bool SetFolderSearchScrollOffset(int offset);
    static std::unique_ptr<Item> CopyMemberForPress(const Item& item);
    std::vector<std::unique_ptr<Slot>> BuildFolderSearchSlots();
    Item* FolderSearchItem(size_t index, bool dragCache) const;
    std::vector<size_t> FolderSearchSelectedIndices() const;
    std::vector<Item*> FolderSearchSelectedItems() const;
    void ApplyFolderSearchMarquee(const RECT& contentRect);
    void DrawFolderSearch(ID2D1DeviceContext* context);
    std::wstring FolderSearchSourceId(const Item* item) const;
    std::wstring FolderSearchSourceId(size_t index) const;
    bool HitTestSearchDrop(POINT point, Slot*& slot, HitRegion& region);
    RECT GetFolderSearchMoreRect(size_t sectionIndex) const;
    size_t FolderSearchMoreAtPoint(POINT point) const;
    bool ExpandFolderSearchAtPoint(POINT point);
    std::wstring FolderSearchNotice() const;
    void DrawSearchBox(ID2D1DeviceContext* context);
    /** @brief 分类滚动组件共用的搜索框布局。 */
    RECT GetCategorizedSearchBoxRect(bool visible) const;
    /** @brief 分类滚动组件共用的标签区布局。 */
    RECT GetCategorizedTabsRect(bool visible, const RECT* preceding = nullptr,
        bool useCategoryVisibility = true) const;
    /** @brief 分类滚动组件共用的标签条高度（cu）。 */
    float GetCategorizedTabHeight() const;
    /** @brief 按标签条高度联动的标签字号（cu）。 */
    float GetCategorizedTabFontSize() const;
    /** @brief 标签行距（cu），= 标签条高度 + 4。 */
    float GetCategorizedTabRowPitch() const;
    /** @brief 搜索框高度（cu），= 标签条高度 − 4。 */
    float GetCategorizedSearchBoxHeight() const;
    /** @brief 分类标签（桌面文件/映射文件夹）是否显示文件数量。 */
    bool ShowCategoryTabItemCounts() const;
    /** @brief 集合组和文件组的来源标签是否显示文件数量。 */
    bool ShowGroupTabItemCounts() const;
    /** @brief 按共同字号测量并分配标签宽度。 */
    std::vector<int> BuildCategorizedTabWidths(
        const std::vector<std::wstring>& labels,
        int availableWidth) const;
    /**
     * @brief 绘制统一样式的单个分类标签。
     * @param visibleTabRect 裁剪后的可见与命中矩形，仅用于判空。
     * @param layoutTabRect 未裁剪的背景、边框与文字布局矩形。
     */
    void DrawCategorizedTab(
        ID2D1DeviceContext* context,
        RECT visibleTabRect,
        RECT layoutTabRect,
        const std::wstring& label,
        bool active,
        bool hovered,
        bool keyboardSelected = false) const;
    void SetCategorizedHostOptions(
        int tabRowOffset,
        bool searchVisibilityOverrideActive,
        bool searchVisible,
        bool tabsVisibilityOverrideActive,
        bool tabsVisible,
        bool searchAllCategories);
    void ClearCategorizedHostOptions();
    bool SearchAllCategories() const
    {
        return categorizedSearchAllCategories_;
    }
    int GetCategorizedTabRowOffset() const
    {
        return categorizedTabRowOffset_;
    }
    virtual std::wstring CategoryIdAtPoint(POINT pt) const { (void)pt; return L""; }
    virtual bool RevealAllForMemberDrop(const DragSourceList&, bool) { return false; }
    std::vector<std::wstring> GetCategoryTabOrder() const;
    bool BeginCategoryTabDrag(POINT point);
    bool UpdateCategoryTabDrag(POINT point, bool* orderChanged = nullptr);
    bool EndCategoryTabDrag(bool commit);
    bool HasCategoryTabPress() const;
    virtual bool TryScrollTabs(POINT pt, int delta, bool* changed = nullptr) { (void)pt; (void)delta; if (changed) *changed = false; return false; }
    virtual void EnsureCategoryTabVisible(size_t index)
    {
        (void)index;
    }

    BarStyle GetInsertionStyle() const override;

protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
    std::wstring searchPresentationId_;
    mutable std::shared_ptr<snowdesktop::WidgetFolderSearchState> folderSearch_;
    snowdesktop::ScrollContentFadeCache scrollContentFadeCache_;
    snowdesktop::ScrollContentFadeCache tabContentFadeCache_;
    std::wstring searchText_;
    snowdesktop::text_input::History searchHistory_;
    wchar_t searchHighSurrogate_ = 0;
    HWND searchImeWindow_ = nullptr;
    std::wstring searchDuplicateImeResult_;
    size_t searchCursorPos_ = 0;
    size_t searchSelectionAnchor_ = 0;
    std::wstring searchCompositionText_;
    size_t searchCompositionCursor_ = 0;
    bool searchFocused_ = false;
    bool searchPointerSelecting_ = false;
    bool searchSelectionDragArmed_ = false;

private:
    size_t GetSearchSelectionStart() const;
    size_t GetSearchSelectionEnd() const;
    bool HasSearchSelection() const;
    bool EraseSearchSelection();
    void ReplaceSearchSelection(const std::wstring& text);
    void ReplaceSearchRange(size_t start, size_t end, std::wstring_view text);
    void FinishSearchEdit(const snowdesktop::text_input::Snapshot& before);
    size_t HitTestSearchTextPosition(POINT point, RECT* caret = nullptr,
        std::optional<size_t>* hitCharacter = nullptr) const;
    std::wstring BuildSearchDisplayText(
        size_t& displayCursor,
        size_t& compositionStart,
        size_t& compositionLength) const;
    void DrawListItemTitle(ID2D1DeviceContext* context, RECT cell,
        RECT iconRect, const std::wstring& title,
        bool lightTheme, RECT hoverRect, std::wstring_view identity) const;
    snowdesktop::list_detail_rules::Columns GetDetailsColumns(
        int availableWidth) const;
    int categorizedTabRowOffset_ = 0;
    bool categorizedSearchVisibilityOverrideActive_ = false;
    bool categorizedSearchVisible_ = false;
    bool categorizedTabsVisibilityOverrideActive_ = false;
    bool categorizedTabsVisible_ = false;
    bool categorizedSearchAllCategories_ = false;
    std::wstring pressedCategoryTab_;
    std::wstring pressedCategorySourceId_;
    POINT categoryTabPressPoint_{};
    bool categoryTabDragging_ = false;
    std::vector<std::wstring> categoryTabOriginalOrder_;
};

/**
 * @class Collection
 * @brief 分类集合组件，固定大小缩略图网格
 *
 * Collection 是一种不可滚动的 WidgetContainer，成员以固定大小（136x92）
 * 的缩略图网格形式排列。支持分类标签，通过 CategoryIdAtPoint 确定
 * 点击位置属于哪个分类。
 *
 * 特性：
 * - 固定 item 尺寸（136x92），无滚动条
 * - 支持分类标签页点击切换
 * - "全部"马赛克按钮（GetAllButtonRect），点击展开所有分类
 * - 拖放插入样式为 VBar（竖线指示器）
 * - 无需外壳刷新（NeedsShellReloadAfterDrop = false）
 */
class Collection : public ScrollingItemWidget
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using ScrollingItemWidget::ScrollingItemWidget;
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::Collection);
    }
    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    void DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered) override;
    int GetBottomBarButtonCount() const override;
    WidgetHit HitTestWidget(POINT pt) const override;
    HitRegion HitTestDrag(POINT pt, Slot*& outSlot) override;
    std::wstring GetDragHint(Slot* slot, HitRegion region,
        const std::vector<Item*>& sourceItems, Container* origin,
        int mods) const override;
    std::vector<Item*> GetSelectedItems() const override;
    bool NeedsShellReloadAfterDrop() const override { return false; }
    Item* GetMemberItem(size_t idx) const override;
    std::vector<size_t> GetSelectedMemberIndices() const override;
    void ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore) override;

    size_t GetSlotCount() const override;
    int  GetItemHeight() const override;
    int  GetItemWidth()  const override;
    int GetMemberColumnCount() const override;
    Item* GetSlotItem(size_t idx) const override;

    int GetScrollOffset() const override;
    int WheelScrollDistance(int delta);
    int  GetMaxScrollOffset() const override;
    int  GetTotalContentHeight() const override;
    int  GetVisibleContentHeight() const override;
    RECT GetMemberLayoutRect(size_t index) const override;
    bool SingleColumn() const override;
    BarStyle GetInsertionStyle() const override;
    RECT GetContentViewportRect() const override;
    void ApplyMarqueeSelection(const RECT& contentRect) override;

    RECT GetAllButtonRect() const;
    RECT GetTitleCellRect() const;
    bool HidesBottomBarTitle() const override;
    RECT PresentedSlotBounds(size_t index, RECT modelBounds) const override;

private:
    int wheelRemainder_ = 0;
    RECT GetThumbnailIconRect(RECT rect) const;
    void DrawThumbnail(ID2D1DeviceContext* context, const DesktopItem& item,
        RECT rect, bool selected) const;
    mutable snowdesktop::InlineTooltipBackdrop titleTooltipBackdrop_;
};

/**
 * @class FileCategories
 * @brief 文件分类面板组件，带可滚动的分类标签页
 *
 * 继承自 ScrollingItemWidget，支持列表/图标模式切换。
 * 按文件类型分类（文档、图片、视频、音乐等），每个分类有独立的标签页，
 * 标签页支持横向滚动（TryScrollTabs）。
 *
 * 特性：
 * - 顶部分类标签栏，支持标签滚动
 * - 根据用户桌面文件自动分类（CollectTopLevelDesktopItems）
 * - 支持按分类过滤显示文件
 * - 列表模式与图标模式可通过 SingleColumn 切换
 * - 部分桌面键（DesktopKey）可被屏蔽（AllowsDesktopKey）
 */
class FileCategories : public ScrollingItemWidget
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using ScrollingItemWidget::ScrollingItemWidget;
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::FileCategories);
    }
    bool CollectTopLevelDesktopItems();
    bool PruneUncollectableItems();
    /**
     * @brief 判断指定桌面项当前是否仍由本组件的自动收纳管理。
     * @param layoutKey 桌面项布局键
     * @return 仍在自动收纳范围内返回 true；已保留但类别不再收纳时返回 false
     */
    bool AutoCollectsItem(const std::wstring& layoutKey) const;
    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    void DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered) override;
    int GetBottomBarButtonCount() const override { return 2; }
    WidgetHit HitTestWidget(POINT pt) const override;
    std::wstring CategoryIdAtPoint(POINT pt) const override;
    bool IsPointInTabsRect(POINT pt) const;
    bool TryScrollTabs(POINT pt, int delta, bool* changed = nullptr) override;
    void EnsureCategoryTabVisible(size_t index) override;
    std::wstring GetCategoryDisplayLabel(const std::wstring& categoryId) const;
    bool RevealAllForMemberDrop(const DragSourceList& sources, bool fileBacked) override;
    void InvalidateCategoryCache();
    std::vector<Item*> GetSelectedItems() const override;
    bool NeedsShellReloadAfterDrop() const override { return false; }
    Item* GetMemberItem(size_t idx) const override;
    std::vector<size_t> GetSelectedMemberIndices() const override;
    void ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore) override;
    DropMembers FilteredDropMembers(const DesktopWidget& model) const override;
    size_t GetDropInsertIndex(Slot* targetSlot, HitRegion region) const override;
    bool AllowsDesktopKey(const std::wstring& key) const override;

    struct LayoutSegment
    {
        bool isHeader = false;
        std::wstring label;          // valid when isHeader
        size_t firstItemIndex = 0;   // valid when !isHeader: first index into active keys
        size_t itemCount = 0;        // valid when !isHeader: number of items in this segment
        LONG y = 0;                  // top offset relative to content.top
        LONG height = 0;             // segment height in pixels
    };

    void EnsureLayout() const;
    const std::vector<LayoutSegment>& GetLayoutCache() const { return layoutCache_; }

    size_t GetSlotCount() const override;
    int  GetItemHeight() const override;
    int  GetItemWidth() const override;
    int GetMemberColumnCount() const override;
    Item* GetSlotItem(size_t idx) const override;

    int GetMaxScrollOffset() const override;
    int GetTotalContentHeight() const override;
    int GetVisibleContentHeight() const override;
    RECT GetMemberLayoutRect(size_t index) const override;
    RECT GetContentViewportRect() const override;
    void ApplyMarqueeSelection(const RECT& contentRect) override;

    const std::vector<std::wstring>& CachedCategoryKeys(const std::wstring& categoryId) const;
    const std::vector<std::wstring>& CachedVisibleCategoryIds() const;
    std::wstring CachedActiveCategoryId() const;

    RECT GetSearchBoxRect() const override;
    const std::vector<std::wstring>& GetSearchResultKeys() const;

private:
    struct CategorySnapshot
    {
        bool valid = false;
        size_t desktopItemCount = 0;
        std::vector<std::wstring> sourceKeys;
        std::unordered_map<std::wstring, std::vector<std::wstring>> keysByCategory;
        std::vector<std::wstring> visibleCategoryIds;
    };

    void EnsureCategorySnapshot() const;
    void InvalidateCategorySnapshot() const;
    /** @brief 在分类快照中查找布局键所属分类；未收录时返回空。 */
    std::wstring CachedCategoryIdForKey(const std::wstring& layoutKey) const;

    mutable CategorySnapshot categorySnapshot_;
    mutable std::vector<LayoutSegment> layoutCache_;
    mutable std::wstring layoutCacheCategory_;
    mutable bool layoutCacheListMode_ = false;
    mutable int layoutCacheItemHeight_ = 0;
    mutable int layoutCacheColumns_ = 0;
    mutable std::vector<std::wstring> searchResultCache_;
};

/**
 * @class FolderMapping
 * @brief 映射文件夹组件，显示文件夹内容的列表/图标视图
 *
 * 继承自 ScrollingItemWidget，映射磁盘上的一个文件夹到桌面组件中。
 * 支持列表模式和图标模式切换（由 ListToggleBtn 触发）。
 *
 * 特性：
 * - 显示文件夹内文件的列表或图标视图
 * - 底栏包含列表/图标切换按钮和打开源文件夹按钮
 * - 文件可拖入/拖出进行复制或移动
 * - 末尾始终包含一个空插槽（IncludeTrailingEmptySlot = true）
 * - 支持纵向滚动
 */
class FolderMapping : public ScrollingItemWidget
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using ScrollingItemWidget::ScrollingItemWidget;
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::FolderMapping);
    }
    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    void DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered) override;
    int GetBottomBarButtonCount() const override { return 3; }
    WidgetHit HitTestWidget(POINT pt) const override;
    std::vector<Item*> GetSelectedItems() const override;
    Item* GetMemberItem(size_t idx) const override;
    std::vector<size_t> GetSelectedMemberIndices() const override;
    void ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore) override;
    DropMembers FilteredDropMembers(const DesktopWidget& model) const override;
    size_t GetDropInsertIndex(Slot* targetSlot, HitRegion region) const override;

    size_t GetSlotCount() const override;
    int  GetItemHeight() const override;
    int  GetItemWidth()  const override;
    int GetMemberColumnCount() const override;
    bool IncludeTrailingEmptySlot() const override { return true; }
    Item* GetSlotItem(size_t idx) const override;

    int GetMaxScrollOffset() const override;
    int GetTotalContentHeight() const override;
    int GetVisibleContentHeight() const override;
    RECT GetMemberLayoutRect(size_t index) const override;
    RECT GetContentViewportRect() const override;
    void ApplyMarqueeSelection(const RECT& contentRect) override;
    bool NeedsShellReloadAfterDrop() const override { return false; }
    void SetInlinePreviewFrame(const RECT& frame);
    bool IsInlinePreview() const { return inlinePreview_; }
    RECT GetSearchBoxRect() const override;
    RECT GetLibraryTabsRect() const;
    std::optional<std::wstring> LibraryLocationAt(POINT point) const;
    std::wstring LibraryDestination(std::wstring_view location) const;
    bool HitTestLibraryLocationDrop(POINT point, Slot*& slot, HitRegion& region);
    bool BindDirectoryDrop(RECT bounds, std::wstring_view member, Slot*& slot, HitRegion& region);
    HitRegion HitTestDrag(POINT point, Slot*& slot) override;
    bool SelectLibraryLocation(std::wstring_view location);
    bool PreviewLibraryLocation(std::wstring_view location);
    bool RestoreLibraryLocationAfterDrag();
    void KeepLibraryLocationAfterDrag();
    static void AcceptLibraryLocationDrop(DesktopApp& app, const snowdesktop::LibraryLocationDrop& drop);
    bool BeginLibraryTabPress(POINT point);
    bool HasLibraryTabPress() const { return libraryTabPress_.has_value(); }
    bool UpdateLibraryTabDrag(POINT point);
    void EndLibraryTabPress(bool commit);
    bool HandleLibraryTabKey(WPARAM key, bool shift, bool repeated, const std::wstring& ownerId);
    bool OpenLibraryTabContextMenu(POINT point, POINT screenPoint, const std::wstring& ownerId);
    bool FocusLibraryTabs(bool fromFiles = false);
    bool HasLibraryTabFocus() const { return focusedLibraryLocation_.has_value() || focusedLibraryCategory_.has_value(); }
    void ClearLibraryTabFocus();
    std::wstring CategoryIdAtPoint(POINT pt) const override;
    bool RevealAllForMemberDrop(const DragSourceList& sources, bool fileBacked) override;
    bool TryScrollTabs(POINT pt, int delta, bool* changed = nullptr) override;
    void EnsureCategoryTabVisible(size_t index) override;
    const std::vector<size_t>& GetVisibleEntryIndices() const;
    const std::vector<std::wstring>& GetVisibleCategoryIds() const;
    size_t CategoryEntryCount(const std::wstring& categoryId) const;
    void InvalidateFilterCache();
    const CategorySettings& GetCategorySettingsForDisplay() const;

    const auto& PopupResizeTransition() const { return popupResizeTransition_; }
    void SetPopupResizeTransition(std::shared_ptr<snowdesktop::popup_resize_transition::Transition> transition)
    {
        popupResizeTransition_ = std::move(transition);
    }

    struct DateLayoutSegment
    {
        bool isHeader = false;
        std::wstring label;
        size_t firstItemIndex = 0;
        size_t itemCount = 0;
        LONG y = 0;
        LONG height = 0;
    };

    void EnsureDateLayout() const;
    const std::vector<DateLayoutSegment>& GetDateLayoutCache() const
    {
        return dateLayoutCache_;
    }

private:
    struct LibraryTab
    {
        std::wstring path;
        std::wstring label;
        RECT layout{};
        RECT visible{};
    };

    struct LibraryTabs
    {
        RECT bounds{};
        std::vector<LibraryTab> tabs;
        int totalWidth = 0;
    };

    struct LibraryTabPress
    {
        std::wstring address;
        std::wstring path;
        POINT point{};
        std::vector<std::wstring> order;
        std::vector<std::wstring> originalOrder;
        bool dragging = false;
        bool inside = true;
    };

    struct LibraryDragPreview
    {
        std::wstring address;
        std::wstring location;
        int scroll = 0;
        int searchScroll = 0;
    };

    std::vector<std::wstring> LibraryMemberOrder() const;
    LibraryTabs GetLibraryTabs(const std::vector<std::wstring>* order = nullptr) const;
    void DrawLibraryTabs(ID2D1DeviceContext* context);
    void EnsureLibraryTabVisible(std::wstring_view location);
    bool SaveLibraryMemberOrder(std::vector<std::wstring> order);
    bool ChangeLibraryLocation(std::wstring_view location, bool save);
    void EnsureCategorySnapshot() const;
    std::wstring CachedActiveCategoryId() const;

    std::shared_ptr<snowdesktop::popup_resize_transition::Transition> popupResizeTransition_;
    bool inlinePreview_ = false;
    int libraryTabScroll_ = 0;
    std::optional<LibraryTabPress> libraryTabPress_;
    std::optional<LibraryDragPreview> libraryDragPreview_;
    std::optional<std::wstring> focusedLibraryLocation_;
    std::optional<std::wstring> focusedLibraryCategory_;
    snowdesktop::ScrollContentFadeCache libraryTabFadeCache_;

    mutable std::vector<std::wstring> categorySnapshotPaths_;
    mutable std::unordered_map<std::wstring, std::vector<size_t>> entryIndicesByCategory_;
    mutable std::vector<std::wstring> visibleCategoryIds_;
    mutable std::vector<size_t> visibleEntryIndices_;
    mutable std::wstring visibleEntriesCategory_;
    mutable std::wstring visibleEntriesSearch_;
    mutable bool visibleEntriesDateHeaders_ = false;
    mutable bool categorySnapshotValid_ = false;
    mutable std::vector<DateLayoutSegment> dateLayoutCache_;
    mutable std::vector<size_t> dateLayoutSource_;
    mutable std::vector<size_t> dateLayoutHidden_;
    mutable std::vector<size_t> dateLayoutBoundaries_;
    mutable bool dateLayoutListMode_ = false;
    mutable int dateLayoutItemHeight_ = 0;
    mutable int dateLayoutColumns_ = 0;
};

/**
 * @brief 集合组中的集合标签项。
 *
 * 该适配器不拥有集合数据，只把被收纳的 Collection 组件暴露为可选择、
 * 可拖拽的列表项。
 */
class CollectionGroupEntryItem : public Item
{
public:
    CollectionGroupEntryItem(DesktopWidget* collection, Container* container,
        DesktopApp* app);
    std::wstring GetTitle() const override;
    std::wstring GetPath() const override;
    HBITMAP GetIconBitmap() const override;
    RECT GetBounds() const override;
    void SetBounds(RECT bounds) override;
    bool IsSelected() const override;
    void SetSelected(bool selected) override;
    Container* GetContainer() const override;
    void Draw(ID2D1DeviceContext* context, RECT rect, int state) override;
    ComPtr<IDataObject> CreateDataObject() override;
    const std::wstring& GetCollectionId() const;

private:
    DesktopWidget* collection_ = nullptr;
    Container* container_ = nullptr;
    DesktopApp* app_ = nullptr;
    RECT bounds_{};
};

/**
 * @brief 集合组组件，以可拖拽标签和可滚动图标区组织多个 Collection 组件。
 */
class CollectionGroup : public ScrollingItemWidget
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using ScrollingItemWidget::ScrollingItemWidget;
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::CollectionGroup);
    }

    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    WidgetMemberDestination ResolveMemberDestination(Slot* slot, HitRegion region, POINT point) override;
    std::wstring DropTabAt(POINT point) const override { return CategoryIdAtPoint(point); }
    void InvalidateActiveDropChild() override { InvalidateFilterCache(); }
    DropReceipt OnItemsDropped(const ItemDrop& drop) override;
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    void DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered) override;
    int GetBottomBarButtonCount() const override { return 1; }
    WidgetHit HitTestWidget(POINT pt) const override;
    HitRegion HitTestDrag(POINT pt, Slot*& outSlot) override;
    void DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot,
        HitRegion region) override;
    std::wstring GetDragHint(Slot* slot, HitRegion region,
        const std::vector<Item*>& sourceItems, Container* origin, int mods) const override;
    std::vector<Item*> GetSelectedItems() const override;
    Item* GetMemberItem(size_t idx) const override;
    std::vector<size_t> GetSelectedMemberIndices() const override;
    void ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore) override;
    DropMembers FilteredDropMembers(const DesktopWidget& model) const override;
    size_t GetDropInsertIndex(Slot* targetSlot, HitRegion region) const override;
    size_t GetSlotCount() const override;
    int GetItemHeight() const override;
    int GetItemWidth() const override;
    int GetMemberColumnCount() const override;
    Item* GetSlotItem(size_t idx) const override;
    bool SingleColumn() const override;
    bool NeedsShellReloadAfterDrop() const override { return false; }
    int GetMaxScrollOffset() const override;
    int GetTotalContentHeight() const override;
    int GetVisibleContentHeight() const override;
    RECT GetMemberLayoutRect(size_t index) const override;
    RECT GetContentViewportRect() const override;
    RECT GetSearchBoxRect() const override;
    DesktopWidget* GetContentViewData() const override;
    const DesktopWidget* GetDetailsSortData() const override;
    std::wstring CategoryIdAtPoint(POINT pt) const override;
    bool TryScrollTabs(POINT pt, int delta, bool* changed = nullptr) override;
    void ApplyMarqueeSelection(const RECT& contentRect) override;
    const std::vector<std::wstring>& GetVisibleCollectionIds() const;
    const std::vector<std::wstring>& GetVisibleItemKeys() const;
    std::wstring GetActiveCollectionId() const;
    CollectionGroupEntryItem* GetTabItemAtPoint(POINT pt) const;
    RECT GetTabRectById(const std::wstring& collectionId) const;
    snowdesktop::group_tab_drag_preview::Layout GetTabDragPreviewLayout() const;
    void EnsureTabVisible(size_t tabIndex);
    void InvalidateFilterCache();

private:
    mutable std::vector<std::wstring> visibleCollectionIds_;
    mutable std::vector<std::wstring> visibleItemKeys_;
    mutable std::wstring visibleSearchText_;
    mutable std::wstring visibleCategoryId_;
    mutable std::unique_ptr<CollectionGroupEntryItem> tabItemCache_;
    mutable std::unique_ptr<Slot> tabDropSlot_;
};

/**
 * @brief 文件组中的来源组件标签项。
 *
 * 标签只引用 FileCategories 或 FolderMapping 组件，不拥有或复制文件数据。
 */
class FileGroupEntryItem : public Item
{
public:
    FileGroupEntryItem(DesktopWidget* child, Container* container,
        DesktopApp* app);
    std::wstring GetTitle() const override;
    std::wstring GetPath() const override;
    HBITMAP GetIconBitmap() const override;
    RECT GetBounds() const override;
    void SetBounds(RECT bounds) override;
    bool IsSelected() const override;
    void SetSelected(bool selected) override;
    Container* GetContainer() const override;
    void Draw(ID2D1DeviceContext* context, RECT rect, int state) override;
    ComPtr<IDataObject> CreateDataObject() override;
    const std::wstring& GetChildWidgetId() const;

private:
    DesktopWidget* child_ = nullptr;
    Container* container_ = nullptr;
    DesktopApp* app_ = nullptr;
    RECT bounds_{};
};

/**
 * @brief 文件组组件，以来源标签托管桌面文件分类与映射文件夹。
 */
class FileGroup : public ScrollingItemWidget
{
protected:
    void CollectControlRegions(std::vector<WidgetControlRegion>& regions) const override;
public:
    using ScrollingItemWidget::ScrollingItemWidget;
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SurfaceForWidgetType(
                DesktopWidgetType::FileGroup);
    }

    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    WidgetMemberDestination ResolveMemberDestination(Slot* slot, HitRegion region, POINT point) override;
    std::wstring DropTabAt(POINT point) const override { return SourceIdAtPoint(point); }
    void InvalidateActiveDropChild() override { InvalidateHostedView(); }
    DropReceipt OnItemsDropped(const ItemDrop& drop) override;
    void DrawContent(ID2D1DeviceContext* context, RECT body) override;
    void DrawButtons(ID2D1DeviceContext* context, RECT handleRect,
        bool hovered) override;
    int GetBottomBarButtonCount() const override;
    WidgetHit HitTestWidget(POINT pt) const override;
    HitRegion HitTestDrag(POINT pt, Slot*& outSlot) override;
    void DrawDropPreview(ID2D1DeviceContext* context, Slot* slot,
        HitRegion region) override;
    float GetDropInsertionPad(Slot* slot, HitRegion region) override;
    std::wstring GetDragHint(Slot* slot, HitRegion region,
        const std::vector<Item*>& sourceItems, Container* origin,
        int mods) const override;
    std::vector<Item*> GetSelectedItems() const override;
    Item* GetMemberItem(size_t idx) const override;
    std::vector<size_t> GetSelectedMemberIndices() const override;
    void ReorderMembers(const std::vector<size_t>& indices,
        size_t insertBefore) override;
    DropMembers FilteredDropMembers(const DesktopWidget& model) const override;
    size_t GetDropInsertIndex(Slot* targetSlot,
        HitRegion region) const override;
    size_t GetSlotCount() const override;
    int GetItemHeight() const override;
    int GetItemWidth() const override;
    int GetMemberColumnCount() const override;
    Item* GetSlotItem(size_t idx) const override;
    bool SingleColumn() const override;
    DesktopWidget* GetContentScrollModel() const override;
    bool NeedsShellReloadAfterDrop() const override { return false; }
    int GetMaxScrollOffset() const override;
    int GetTotalContentHeight() const override;
    int GetVisibleContentHeight() const override;
    RECT GetMemberLayoutRect(size_t index) const override;
    RECT GetContentViewportRect() const override;
    RECT GetSearchBoxRect() const override;
    DesktopWidget* GetContentViewData() const override;
    const DesktopWidget* GetDetailsSortData() const override;
    std::wstring CategoryIdAtPoint(POINT pt) const override;
    bool TryScrollTabs(POINT pt, int delta, bool* changed = nullptr) override;
    void ApplyMarqueeSelection(const RECT& contentRect) override;

    const std::vector<std::wstring>& GetVisibleSourceIds() const;
    void DrawSourceTabs(ID2D1DeviceContext* context);
    std::wstring GetActiveSourceId() const;
    std::wstring SourceIdAtPoint(POINT pt) const;
    FileGroupEntryItem* GetSourceTabItemAtPoint(POINT pt) const;
    RECT GetSourceTabRectById(const std::wstring& childId) const;
    snowdesktop::group_tab_drag_preview::Layout GetTabDragPreviewLayout() const;
    void EnsureSourceTabVisible(size_t tabIndex);
    void EnsureCategoryTabVisible(size_t index) override;
    enum class HostedChange { Content, Translation };
    void InvalidateHostedView(HostedChange change = HostedChange::Content);
    ScrollingItemWidget* GetActiveSourceContainer() const;
    bool WithHostedLibraryView(const std::function<bool(FolderMapping&)>& operation);
    bool RestoreLibraryLocationsAfterDrag();
    ScrollingItemWidget* GetSourceContainerById(
        const std::wstring& childId) const;
    std::vector<Item*> GetHostedSelectedItemsForSource(
        const std::wstring& childId) const;
    std::vector<std::wstring> GetHostedVisibleCategoryIds() const;
    bool RevealAllForMemberDrop(const DragSourceList& sources, bool fileBacked) override;
    std::vector<std::wstring> GetHostedVisibleItemKeys() const;
    std::vector<size_t> GetHostedVisibleFolderIndices() const;
    bool IsGroupSearchActive() const;
    ScrollingItemWidget* GetSourceContainerForItem(
        const Item* item) const;

private:
    struct SearchResultRef
    {
        std::wstring sourceId;
        bool folderMapping = false;
        std::wstring desktopKey;
        size_t folderEntryIndex = static_cast<size_t>(-1);
    };

    // Desktop selection uses the complete filtered list, including rows that
    // have no materialized Slot while outside the scrolling viewport.
    friend class DesktopApp;
    friend class ScrollingItemWidget;

    const std::vector<SearchResultRef>&
        GetGroupSearchResults() const;
    Item* CreateGroupSearchItem(
        size_t index, bool dragCache) const;

    mutable std::vector<std::wstring> visibleSourceIds_;
    mutable std::unique_ptr<FileGroupEntryItem> sourceTabItemCache_;
    mutable std::unique_ptr<Slot> sourceTabDropSlot_;
    mutable std::unique_ptr<Slot> hostedDropSlot_;
    mutable std::unique_ptr<Item> hostedDropItem_;
    mutable RECT dropPreviewBounds_{};
    mutable size_t dropPreviewIndex_ = 0;
    mutable float dropPreviewItemPad_ = 0.0f;
    mutable bool dropPreviewValid_ = false;
    mutable bool dropPreviewSourceTab_ = false;
    mutable std::vector<SearchResultRef> groupSearchResults_;
    mutable std::wstring groupSearchCacheQuery_;
    mutable bool groupSearchCacheValid_ = false;
    mutable std::unordered_map<
        std::wstring,
        std::unique_ptr<ScrollingItemWidget>>
        hostedSourceCache_;
};

/**
 * @class LuaScript
 * @brief Lua 脚本驱动的纯渲染组件
 *
 * LuaScript 继承自 Widget（纯 Item），不具备容器能力，
 * 不接受外部拖放。其所有渲染和行为完全由关联的 Lua 脚本控制。
 *
 * 与 WidgetContainer 系列不同，LuaScript：
 * - 没有底栏、边框等 chrome 元素
 * - 没有成员项列表
 * - 不可以作为拖放目标
 * - 完全由 Lua 脚本的 Draw 回调决定呈现内容
 */
class LuaScript : public Widget
{
public:
    using Widget::Widget;
    LuaScript(DesktopWidget* data, DesktopApp* app, WidgetContainer* storage)
        : Widget(data, app), storage_(storage) {}
    void Draw(ID2D1DeviceContext* context, RECT rect, int state) override;
    void DrawCompositionSurface(
        ID2D1DeviceContext* context, RECT rect, int state,
        bool registerBackdrop, snowdesktop::widget_runtime::WidgetSurfacePaint* surfacePaint);
    void DrawPreview(ID2D1DeviceContext* context, RECT frame,
        const snowdesktop::WidgetRenderOptions& options) override;

private:
    WidgetContainer* storage_ = nullptr;
    void SyncStoragePresentation(WidgetEngine& engine);
    struct WidgetLoadResult { bool ok = false; bool customStyle = false; };
    WidgetLoadResult SafeLoadWidget(WidgetEngine* engine,
        const std::wstring& id, const std::wstring& scriptPath,
        bool preview);
    bool SafeRenderWidget(const std::wstring& id, const std::wstring& scriptPath,
        WidgetEngine* engine, ID2D1DeviceContext* context,
        RECT frame, int columns, int rows);
    bool SafeRenderBackgroundLayer(const std::wstring& id,
        WidgetEngine* engine, ID2D1DeviceContext* context, RECT frame,
        int columns, int rows, float inheritedBlurRadius,
        float cornerRadius);
    bool SafeReadFlags(WidgetEngine* engine, const std::wstring& scriptPath,
        bool& showTitle, bool& bottomBarHover);
    void DrawInternal(ID2D1DeviceContext* context, RECT rect, int state,
        WidgetEngine* engine, bool preview, bool registerBackdrop,
        snowdesktop::widget_runtime::WidgetSurfacePaint* surfacePaint = nullptr);

    ID2D1Geometry* GetCachedClipGeometry(ID2D1Factory1* factory,
        const RECT& frame, float radius);

    // Cached clip geometry (recreated only when frame/radius changes)
    Microsoft::WRL::ComPtr<ID2D1Geometry> cachedClipGeometry_;
    RECT cachedClipFrame_{ -1, -1, -1, -1 };
    float cachedClipRadius_ = 0.0f;
};

// Only the standalone face is replaced. Hosted popups and group tabs keep
// their concrete native container, selection, slots and drop implementation.
template<typename Native>
class ScriptedStorage final : public Native
{
public:
    ScriptedStorage(DesktopWidget* data, DesktopApp* app)
        : Native(data, app), renderer_(data, app, this) {}
    LuaScript* DesktopRenderer() override
    {
        return this->UsesNativeDragPresentation() ? nullptr : &renderer_;
    }
    WidgetHit HitTestWidget(POINT pt) const override
    {
        return OnHostedFrame(pt) ? Native::HitTestWidget(pt) : this->HitTestRendererFrame(pt);
    }
    HitRegion HitTestDrag(POINT pt, Slot*& slot) override
    {
        if (OnHostedFrame(pt)) return Native::HitTestDrag(pt, slot);
        if (this->UsesNativeDragPresentation())
            return this->IsHosted() ? this->HitTestDragInDesktopFrame(pt, slot) : Native::HitTestDrag(pt, slot);
        slot = nullptr;
        return this->HitTestRendererFrame(pt) == WidgetHit::None ? HitRegion::None : HitRegion::SortAfter;
    }
    void DrawPreview(ID2D1DeviceContext* context, RECT frame,
        const snowdesktop::WidgetRenderOptions& options) override
    {
        if (this->IsHosted()) Native::DrawPreview(context, frame, options);
        else renderer_.DrawPreview(context, frame, options);
    }
private:
    bool OnHostedFrame(POINT pt) const
    {
        if (!this->IsHosted()) return false;
        const RECT frame = this->GetFrameRect();
        return PtInRect(&frame, pt) != FALSE;
    }
    LuaScript renderer_;
};

/**
 * @brief 创建组件实例的工厂函数
 *
 * 根据 DesktopWidget::Type 决定创建哪种组件子类：
 * - Type::Collection    → Collection
 * - Type::FileCategories → FileCategories
 * - Type::FolderMapping → FolderMapping
 * - Type::LuaScript     → LuaScript
 * - 其他                → WidgetContainer
 *
 * @param data  组件数据源（持久化配置）
 * @param app   桌面应用主对象指针
 * @return 新创建的组件实例，已确定具体子类类型
 */
std::unique_ptr<Widget> CreateWidget(DesktopWidget* data, DesktopApp* app);

/**
 * @brief 共享滚动条绘制辅助函数
 *
 * 在给定矩形区域内绘制纵向滚动条。被 WidgetContainer::DrawScrollbar
 * 和 Collection 弹窗共用，避免重复实现。
 *
 * @param context       Direct2D 绘制上下文
 * @param body          内容区域矩形（滚动条绘制在此区域右侧）
 * @param contentHeight 内容总高度（像素）
 * @param visibleHeight 可见区域高度（像素）
 * @param scrollOffset  当前滚动偏移量（像素）
 * @param hovered       鼠标是否悬停在滚动条区域
 */
void DrawScrollbarAt(ID2D1DeviceContext* context, RECT body, int contentHeight,
    int visibleHeight, int scrollOffset, bool hovered, bool lightTheme, float cellScale = 1.0f);

void DrawHorizontalScrollbarAt(ID2D1DeviceContext* context, RECT body,
    int contentWidth, int visibleWidth, int scrollOffset, bool hovered,
    bool lightTheme, float cellScale = 1.0f);
