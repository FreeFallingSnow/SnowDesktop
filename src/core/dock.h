#pragma once

#include "container.h"
#include "item.h"
#include "common/types.h"
#include "dock/dock_magnification.h"
#include "dock/dock_layout_settings.h"
#include "dock/dock_running_drag_rules.h"
#include "dock/dock_folder_rules.h"
#include "dock/dock_entry_removal.h"
#include "dock/dock_widget_regions.h"
#include "ui/render/native_tooltip_content.h"

#include <array>
#include <d2d1.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

struct DragSourceList;
struct DropPreviewList;
struct DockRunningAppInfo;

class DesktopApp;
namespace snowdesktop { class NativeTooltip; }

class DockRunningItem final : public Item
{
public:
    DockRunningItem(DesktopApp* app, Container* container, size_t runningIndex);

    std::wstring GetTitle() const override;
    std::wstring GetPath() const override;
    HBITMAP GetIconBitmap() const override;
    RECT GetBounds() const override;
    void SetBounds(RECT bounds) override;
    bool IsSelected() const override;
    void SetSelected(bool selected) override;
    Container* GetContainer() const override;
    void Draw(ID2D1DeviceContext* context, RECT rect, int state) override;
    ComPtr<IDataObject> CreateDataObject() override { return nullptr; }

    size_t GetRunningIndex() const;
    std::wstring GetIdentityKey() const;

private:
    DesktopApp* app_ = nullptr;
    Container* container_ = nullptr;
    size_t runningIndex_ = static_cast<size_t>(-1);
    std::wstring identityKey_;
    RECT bounds_{};
};

class DockFrequentItem final : public Item
{
public:
    DockFrequentItem(DesktopApp* app, Container* container, size_t itemIndex);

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

    size_t GetItemIndex() const { return itemIndex_; }

private:
    DesktopApp* app_ = nullptr;
    Container* container_ = nullptr;
    size_t itemIndex_ = static_cast<size_t>(-1);
    RECT bounds_{};
};

/** Dock 中用于绘制和拖拽的轻量引用项。 */
class DockEntryItem final : public Item
{
public:
    DockEntryItem(DesktopApp* app, Container* container, size_t entryIndex);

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

    size_t GetEntryIndex() const { return entryIndex_; }
    DockEntryType GetEntryType() const;
    std::wstring GetReference() const;
    bool CanStartDrag() const;

private:
    const DockEntry* Entry() const;

    DesktopApp* app_ = nullptr;
    Container* container_ = nullptr;
    size_t entryIndex_ = static_cast<size_t>(-1);
    RECT bounds_{};
};

/** 单台显示器边缘的 Dock 容器；多个实例共享同一份 Dock 数据。 */
class DockContainer final : public Container
{
    struct PresentationMotion;

public:
    DockContainer(DesktopApp* app, std::vector<DockEntry>* entries, RECT area);
    ~DockContainer() override;

    std::wstring GetTitle() const override { return L"Dock"; }
    snowdesktop::slot_contract::SlotSurfaceKind
        GetSlotSurfaceKind() const override
    {
        return snowdesktop::slot_contract::
            SlotSurfaceKind::Dock;
    }
    std::vector<std::unique_ptr<Slot>> BuildSlots() override;
    DropReceipt OnItemsDropped(const ItemDrop& drop) override;
    void DrawChrome(ID2D1DeviceContext* context, POINT mousePt) override;
    void DrawContents(ID2D1DeviceContext* context) override;
    void DrawContents(ID2D1DeviceContext* context, const RECT* damage);
    void DrawMainPreview(ID2D1DeviceContext* context, RECT destination, bool trailing);
    RECT GetBounds() const override;
    BarStyle GetInsertionStyle() const override;
    std::vector<Item*> GetSelectedItems() const override;
    HitRegion HitTestDrag(POINT pt, Slot*& outSlot) override;
    std::wstring GetDragHint(Slot* slot, HitRegion region,
        const std::vector<Item*>& sourceItems, Container* origin, int mods) const override;
    void DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region) override;

    static bool PreviewFreeOrderForDrag(DesktopApp& app);
    static void FinishFreeOrderForDrag(DesktopApp& app, bool dropped);
    HitRegion ResolveFreeOrderPreviewTarget(POINT point, Slot*& slot, HitRegion region);

    size_t Capacity() const;
    bool HasCapacity(size_t additional) const;
    bool ScrollByWheelDelta(POINT pointer, int wheelDelta);
    // A consumed event returns the changed region, or an empty rectangle when nothing moved.
    std::optional<RECT> RouteWidgetRegionWheel(POINT pointer, int wheelDelta,
        const std::function<bool()>& routeStack);
    bool CanScrollAt(POINT pointer) const;
    struct KeyboardTarget
    {
        enum class Kind { Start, Search, Entry, Running, Frequent, WindowTitle, WidgetRegion };
        Kind kind;
        size_t index;
        std::wstring key;
        RECT bounds;
        bool focused;
        bool scrollable;
        std::wstring widgetId;
        std::string regionKey;
    };
    std::vector<KeyboardTarget> KeyboardTargets(bool alongDock = false);
    std::optional<KeyboardTarget> FocusedKeyboardTarget();
    void SetKeyboardFocus(const KeyboardTarget& target);
    bool ClearKeyboardFocus();
    bool IsWindowsButtonPoint(POINT pt) const;
    bool IsSearchPoint(POINT pt) const;
    DockEntryItem* EntryAtPoint(POINT pt) const;
    DockRunningItem* RunningItemAtPoint(POINT pt) const;
    DockFrequentItem* FrequentItemAtPoint(POINT pt) const;
    RECT GetWindowsButtonRect() const;
    RECT GetSearchRect() const;
    RECT GetInteractiveBounds() const;
    std::optional<snowdesktop::DockWidgetPlacementHit> WidgetDropTarget(
        POINT point,
        const std::function<int(HMONITOR, int, unsigned, bool)>& measure) const;
    std::vector<snowdesktop::DockWidgetItemHit> VisibleWidgetItems() const;
    std::optional<snowdesktop::DockWidgetItemHit> WidgetAtPoint(POINT point) const;
    bool GameModeMaskContains(POINT point) const;
    struct WidgetRefreshDamage
    {
        RECT bounds{};
        bool layoutChanged = false;
    };
    std::optional<RECT> ProjectWidgetDamage(const std::wstring& id, RECT local) const;
    WidgetRefreshDamage MeasureWidgetRefreshDamage(const DesktopWidget& widget, bool contentChanged) const;
    RECT GetMinimizedThumbnailAnchor(HWND window, POINT pointer, bool restoring) const;
    HMONITOR GetMonitor() const;
    RECT GetAnimationVisualBounds(bool reserveForLaunch = false) const;
    struct VisualFootprint
    {
        std::array<RECT, 3> panels{}; // Main, leading and trailing.
        float panelRadius = 0.f;
        std::vector<RECT> overflowIcons;
        std::vector<std::array<POINT, 4>> hoverBridges;
        std::vector<RECT> visualOverdraw;

        bool ContainsPoint(POINT point) const;
        bool ContainsHoverBridge(POINT point) const;
        bool ContainsPaintedInputPoint(POINT point) const;
        bool operator==(const VisualFootprint& other) const;
    };
    VisualFootprint GetVisualFootprint(POINT pointer) const;
    bool ContainsInteractivePoint(POINT pt) const;
    RECT GetElementVisualRect(RECT baseRect, POINT pointer) const;
    // A null item denotes the implicit search slot.
    RECT GetSlotInteractionClip(RECT frame, POINT pointer, const Item* item) const;
    int GetElementIconSize(const RECT& baseRect, const RECT& visualRect) const;
    RECT GetVisualPanelBounds(POINT pointer) const;
    RECT GetVisualIslandBounds(POINT pointer) const;
    RECT RestingIslandBounds() const;
    RECT AdjoiningStatusBarBounds(const RECT& dockBounds, const PersonalizationSettings& appearance) const;
    bool UsesSingleIsland() const;
    void ShowHoveredTitle(POINT pointer, HWND owner, snowdesktop::NativeTooltip& tooltip) const;
    RECT GetDesktopItemVisualRect(
        size_t itemIndex, POINT pointer) const;
    void SetReservedArea(RECT area);
    DockMonitorLayout MonitorLayout() const;
    DockPosition Position() const;
    bool ShowsRunningArea() const;
    HWND RunningWindowForMonitor(const DockRunningAppInfo& running) const;
    float RunningItemPresence(const DockRunningAppInfo& running) const;
    void AnimateRunningMonitorChange(const DockRunningAppInfo& previous,
        const DockRunningAppInfo& current, double nowMilliseconds);
    struct WindowTitleGroup
    {
        std::span<const HWND> windows;
        float amount = 0.f;
        float itemPresence = 1.f;
        bool interactive = false;
        bool Visible() const { return !windows.empty() && amount > 0.f; }
    };
    WindowTitleGroup EntryTitleGroup(size_t index) const;
    WindowTitleGroup RunningTitleGroup(size_t index) const;
    RECT DrawWindowTitleGroup(ID2D1DeviceContext* context, RECT base, RECT visual, WindowTitleGroup group) const;
    RECT WindowTitleIconRect(RECT base, RECT visual, WindowTitleGroup group) const;
    RECT WindowTitlePreviewAnchor(RECT base, WindowTitleGroup group) const;
    HWND WindowTitleAtPoint(POINT point, RECT* titleRect = nullptr) const;
    // Stable layout relationship, including while the bar is fullscreen-hidden.
    bool IsMergedWithStatusBar() const;
    // Shared chrome is a layout relationship, independent of animation/input.
    bool SharesStatusBarAppearance() const;
    bool IsMagnificationAnimating() const;
    bool IsTitleTransitioning() const;
    bool IsRunningMonitorTransitioning() const;
    bool AdvanceMagnificationAnimation(double nowMilliseconds);
    void PrepareEntryRemoval(size_t entryIndex);
    void CancelEntryRemoval(const DockEntry& entry);
    bool IsEntryRemovalAnimating() const;
    bool AdvanceEntryRemovalAnimation(double nowMilliseconds);
    using EntryRemovalTimeline = snowdesktop::dock_entry_removal::Timeline<ComPtr<ID2D1Bitmap1>>;
    // Host runtime-tree rebuilds replace item wrappers, but a stationary
    // pointer must keep its presentation timeline. This snapshot owns no
    // Container, Item or Slot pointers.
    struct PresentationState
    {
        RECT reservedArea{};
        RECT focusRect{};
        int scrollOffset = 0;
        snowdesktop::dock_magnification::HoverEntryAnimation entry;
        snowdesktop::dock_magnification::SingleFocusAnimation single;
        std::shared_ptr<EntryRemovalTimeline> removals;
        std::shared_ptr<PresentationMotion> motion;
        std::wstring keyboardFocusKey;
        std::array<int, 2> widgetScrollOffsets{};
    };
    PresentationState CapturePresentationState() const;
    bool RestorePresentationState(const PresentationState& state);
    DropPreviewList FilePinPreview(const DragSourceList& sources, size_t insertIndex, POINT point) const;
    size_t GetDropInsertIndex(Slot* slot, HitRegion region) const
    { return InsertIndexFor(slot, region); }
    // A delayed external producer has not supplied its item types yet. Keep
    // the hit boundary until materialization can split the actual batch.
    size_t GetExternalDropInsertIndex(Slot* slot, HitRegion region) const;
    size_t GetInsertIndexAtPoint(POINT pt) const;
    const FolderEntry* PendingFileAt(POINT point, RECT& hitBounds);
    size_t PendingFileBoundary(POINT point, bool folders) const;
    std::optional<size_t> GetSeparatorInsertIndex(POINT point) const;
    DockEntrySection GetSectionAtPoint(POINT point) const;
    snowdesktop::dock_running_drag::Target GetRunningDragTarget(POINT pt) const;
    void DrawInsertionPreview(ID2D1DeviceContext* context, size_t insertIndex) const;

private:
    RECT GetMainInteractiveBounds(bool withInsertion = true) const;
    void DrawContents(ID2D1DeviceContext* context, const RECT* damage, bool preview);
    unsigned WidgetDpi() const;
    int WidgetPadding() const;
    int WidgetGap() const;
    std::vector<snowdesktop::DockWidgetItem> GetWidgetItems(int thickness, unsigned dpi, bool vertical,
        bool withInsertion) const;
    struct WidgetLayoutFrame
    {
        struct Item
        {
            int length = 0;
            RECT visibleBounds{};
            RECT contentBounds{};
        };
        int thickness = 0;
        unsigned dpi = 0;
        bool vertical = false;
        std::unordered_map<std::wstring, Item> items;
    };
    std::array<snowdesktop::DockWidgetRegion, 2> LayoutWidgetRegions(bool withInsertion = true,
        const RECT* visualPanel = nullptr, WidgetLayoutFrame* frame = nullptr,
        bool forWheel = false) const;
    RECT WidgetDropZone(const snowdesktop::DockWidgetRegion& region, RECT panel, bool trailing) const;
    void DrawWidgetRegions(ID2D1DeviceContext* context, const RECT* damage);

    enum class MagnificationZone
    {
        None,
        Leading,
        Trailing,
    };

    struct MagnificationLayout;

    bool IsMagnificationSuppressed() const;
    bool UsesSpreadEdge() const;
    struct WindowTitleLayout;
    WindowTitleLayout* MeasureWindowTitle(HWND window, int icon) const;
    WindowTitleGroup ResolveTitleGroup(const std::wstring& key, std::span<const HWND> windows,
        float itemPresence = 1.f) const;
    int WindowTitlePadding() const;
    float WindowTitleWidthLimit() const;
    float WindowTitleExtent(HWND window) const;
    float WindowTitleSlotUnits(WindowTitleGroup group) const;
    struct WindowTitleGeometry
    {
        RECT plate{}, icon{}, titles{};
    };
    WindowTitleGeometry LayoutWindowTitleGroup(RECT base, RECT visual, WindowTitleGroup group) const;
    std::vector<RECT> WindowTitleSegments(const WindowTitleGeometry& geometry, WindowTitleGroup group) const;
    RECT EdgeChromeBounds(RECT bounds) const;
    float GetMaximumMagnificationScale() const;
    float GetCurrentMagnificationScale() const;
    int GetLaunchAnimationPadding(bool reserveForLaunch = false) const;
    bool IsVertical() const;
    bool IsEdgeAttached() const;
    void RefreshEntryGroupCounts() const;
    float FixedEntryUnits() const;
    float FolderEntryUnits() const;
    float SeparatorSlotUnits() const;
    size_t ModelEntryCount() const;
    bool HasImplicitSearchSlot() const;
    RECT FirstVisibleFileSlot() const;
    LONG FileSectionStartAtPoint(POINT point) const;
    size_t SortableEntryCount() const;
    size_t FolderEntryCount() const;
    size_t FolderEntryBegin() const;
    float EmptyRunningDragFixedUnits() const;
    bool IsRecycleBinDrag() const;
    bool HasOnlyFolderDragSource() const;
    bool IsFolderDragSource(Item* source) const;
    bool HasMixedFolderDragSource() const;
    snowdesktop::dock_folder_rules::InsertRange GetDragInsertRange(POINT point) const;
    size_t GetInsertIndexAtPoint(POINT point, snowdesktop::dock_folder_rules::InsertRange range) const;
    std::optional<size_t> InsertionPreviewIndex(Slot* slot, HitRegion region) const;
    std::vector<D2D1_ROUNDED_RECT> ResolveInsertionPreview(size_t insertIndex) const;
    D2D1_ROUNDED_RECT ResolvePartitionInsertionPreview(size_t insertIndex,
        snowdesktop::dock_folder_rules::InsertRange range, bool folderSource) const;
    RECT InsertionBodyBounds(const Slot& slot, RECT visual) const;
    int ItemIconSize() const;
    int ItemPitch() const;
    size_t PendingFileCount(bool folders) const;
    float AdditionalSlotUnits(bool folders) const;
    std::array<std::vector<std::pair<RECT, std::shared_ptr<FolderEntry>>>, 2> pendingFileCells_;
    int ScaledSpacing() const;
    int ScaledSeparatorGap() const;
    float RunningSlotUnits() const;
    float RunningDividerAmount() const;
    auto RunningAppIndices() const;
    bool RunningAppMatchesMonitor(const DockRunningAppInfo& running, HMONITOR monitor) const;
    bool RunningItemInteractive(size_t index) const;
    RECT BoundsForRunningUnits(float runningUnits, bool withInsertion = true) const;
    std::vector<std::wstring> EntryRemovalKeys() const;
    void ReconcileEntryRemovals() const;
    float EntryRemovalUnits(bool folder) const;
    void DrawEntryRemovals(ID2D1DeviceContext* context, bool fixedFolders) const;
    int EdgeMargin() const;
    const MagnificationLayout& GetMagnificationLayout() const;
    RECT GetWindowsButtonRect(const RECT& bounds) const;
    RECT ResolveMagnificationFocusRect(POINT pointer, const MagnificationLayout& layout) const;
    snowdesktop::dock_magnification::SingleFocusGeometry GetSingleMagnificationGeometry(
        const RECT& baseRect, const MagnificationLayout& layout) const;
    RECT MagnifyElementRect(const RECT& baseRect, const RECT& focusRect,
        POINT pointer, const MagnificationLayout& layout) const;
    RECT GetVisualPanelBounds(POINT pointer, const MagnificationLayout& layout, const RECT& focus) const;
    RECT GetHoveredTitleBounds(POINT pointer, std::wstring& stackId) const;
    float TitleTooltipScale() const;
    RECT CalculateTitleTooltipBounds(
        const std::wstring& title,
        const std::wstring& body,
        const RECT& hoveredBounds,
        const RECT& placementArea) const;
    RECT PositionTitleTooltipBounds(
        const RECT& hoveredBounds,
        int tooltipWidth,
        int tooltipHeight,
        const RECT& placementArea) const;
    bool IsFocusedElementRect(const RECT& baseRect, POINT pointer) const;
    bool IsFocusedElementRect(const RECT& baseRect, POINT pointer,
        const MagnificationLayout& layout, const RECT& focus) const;
    struct ScrollLayout
    {
        RECT viewport{};
        int maxOffset = 0;
        bool includesFiles = false;
    };
    ScrollLayout ResolveScrollLayout(const RECT& bounds, float runningUnits) const;
    RECT GetScrollViewport(const RECT& bounds) const;
    RECT GetVisualScrollViewport(POINT pointer) const;
    RECT GetVisualScrollViewport(POINT pointer, const MagnificationLayout& layout, const RECT& focus) const;
    int GetMaxScrollOffset(const RECT& bounds) const;
    bool IsPointInScrollViewport(POINT point) const;
    RECT ScrollInteractionBounds(RECT viewport) const;
    bool IsPointInScrollViewport(POINT point, RECT viewport) const;
    size_t InsertIndexFor(Slot* slot, HitRegion region) const;
    HitRegion RedirectDragToNearestInsertion(
        POINT point, Slot*& outSlot);

    DesktopApp* app_ = nullptr;
    std::vector<DockEntry>* entries_ = nullptr;
    RECT area_{};
    mutable std::vector<std::unique_ptr<DockEntryItem>> entryItems_;
    mutable std::vector<std::unique_ptr<DockRunningItem>> runningItems_;
    mutable std::vector<std::unique_ptr<DockFrequentItem>> frequentItems_;
    std::shared_ptr<EntryRemovalTimeline> entryRemovals_ = std::make_shared<EntryRemovalTimeline>();
    std::vector<std::pair<size_t, RECT>> entryRemovalCells_;
    mutable std::uint64_t entryGroupCountGeneration_ = 0;
    mutable size_t mainEntryCount_ = 0;
    mutable size_t folderEntryCount_ = 0;
    mutable size_t separatorEntryCount_ = 0;
    mutable size_t folderSeparatorCount_ = 0;
    mutable std::vector<size_t> hiddenSystemPins_;
    mutable size_t hiddenMainPinCount_ = 0;
    mutable size_t quickSearchEntryIndex_ = static_cast<size_t>(-1);
    mutable int scrollOffset_ = 0;
    mutable std::array<int, 2> widgetScrollOffsets_{};
    WidgetLayoutFrame widgetLayoutFrame_;
    std::wstring keyboardFocusKey_;
    // Cache the measured tooltip size separately from its visual anchor so
    // pointer-driven magnification can move the chip without rebuilding a
    // DirectWrite layout for every WM_MOUSEMOVE.
    mutable std::wstring hoveredTitleBoundsCacheText_;
    mutable std::wstring hoveredTitleBoundsCacheBody_;
    mutable RECT hoveredTitleBoundsCacheAnchor_{};
    mutable RECT hoveredTitleBoundsCacheArea_{};
    mutable RECT hoveredTitleBoundsCache_{};
    mutable int hoveredTitleBoundsCachePosition_ = -1;
    mutable bool hoveredTitleBoundsCacheLightTheme_ = false;
    mutable float hoveredTitleBoundsCacheFontSize_ = 0;
    mutable snowdesktop::NativeTooltipTextLayout hoveredTitleLayout_;
    mutable HWND titleMarqueeWindow_ = nullptr;
    mutable ULONGLONG titleMarqueeStart_ = 0;
    mutable bool titleMarqueeAnimating_ = false;
    struct WindowTitleLayout
    {
        std::wstring title;
        std::uint64_t fontRevision = 0;
        float fontSize = 0, fullWidth = 0;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> full;
    };
    mutable std::unordered_map<HWND, WindowTitleLayout> windowTitleLayouts_;
    std::shared_ptr<PresentationMotion> presentationMotion_;
    mutable std::unique_ptr<MagnificationLayout> magnificationLayout_;
    // Magnification is a continuous pointer-distance field, but the semantic
    // hover owner needs spatial hysteresis at item and Dock boundaries.
    mutable RECT magnificationFocusRect_{};
    mutable snowdesktop::dock_magnification::HoverEntryAnimation
        magnificationEntry_;
    mutable snowdesktop::dock_magnification::SingleFocusAnimation
        singleMagnification_;
};
