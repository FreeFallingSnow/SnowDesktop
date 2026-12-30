#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/drag_drop/outbound_drag.h"
#include "ui/input/touch_input.h"
#include <filesystem>
#include "app/widgets/native_widget_layer.h"
#include "system/status_bar/status_bar.h"
#include "app/drag_drop/desktop_drop_feedback.h"
#include "dock/dock_desktop_return.h"
#include "dock/dock_window_rules.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "diagnostics/performance_trace.h"
#include "app/dock/persistent_dock_host.h"
#include "drag_drop/drag_visual_rules.h"
#include "layout/page_navigation_rules.h"
#include "ui/render/ui_animation_scheduler.h"
#include "widget/runtime/widget_visibility_rules.h"
#include "widgets/group_tab_drag_preview.h"
#include "widgets/single_cell_widget_rules.h"
#include <algorithm>
#include <unordered_set>

// Drag-scene invalidation, presentation and session teardown.

namespace
{
// The source tab strip and the Dock have their own retained pixels. Only
// consecutive placements on the bare grid can keep those pixels unchanged.
DesktopGrid* WidgetLandingGrid(const DragSession& session)
{
    if (!session.IsActive() || session.TargetRegion() != HitRegion::Empty) return nullptr;
    auto* grid = dynamic_cast<DesktopGrid*>(session.TargetContainer());
    if (!grid) return nullptr;
    const auto& sources = session.SourceList();
    if (dynamic_cast<const DockContainer*>(session.Source()))
        return !sources.Empty() && std::ranges::all_of(sources.entries, [](const auto& entry) {
            return entry.fromDock && entry.kind == DropSourceKind::Widget && IsWidgetDockEntryType(entry.dockEntryType);
        }) ? grid : nullptr;
    if ((sources.hasFileGroupSourceLabels || sources.hasCollectionGroupEntries) &&
        snowdesktop::group_tab_drag_preview::CarriesTabs(sources))
        return grid;
    return nullptr;
}

std::vector<std::wstring> NativeCollectionDragPresentationOwners(
    const std::vector<std::unique_ptr<Container>>& containers)
{
    std::vector<std::wstring> ids;
    for (const auto& container : containers)
    {
        const auto* widget = dynamic_cast<const WidgetContainer*>(container.get());
        if (widget && widget->PrefersNativeDragPresentation() &&
            !IsRectEmptyRect(widget->GetWidgetData()->bounds))
            ids.push_back(widget->GetWidgetData()->id);
    }
    return ids;
}
}

void DesktopApp::ResetPointerInteractionDamage()
{
    presentedPointerInteractionKind_ = PointerInteractionKind::None;
    presentedPointerInteractionBounds_ = {};
    presentedPointerInteractionBoundsReliable_ = false;
    presentedPointerInteractionHidden_ = false;
}

bool DesktopApp::IsDraggingOnGridOutsideSettledPopup() const
{
    return dragSession_.IsActive() && !dragDropController_.IsTransportActive() &&
        snowdesktop::desktop_drop_feedback::Target(dragSession_) &&
        IsCollectionPopupHostedByFloatingWindow() && IsCollectionPopupInteractive() &&
        !popupAnimation_.IsAnimating() && !GetCollectionPopupResizeTransition() &&
        !IsPointOccludedByOpenPopup(lastMousePoint_);
}

bool DesktopApp::CollectPointerInteractionBounds(RECT& result)
{
    result = {};
    RECT client{};
    if (!hwnd_ || !GetClientRect(hwnd_, &client)) return false;
    const auto add = [&](RECT bounds, int padding = 4) {
        if (IsRectEmpty(&bounds)) return;
        InflateRect(&bounds, padding, padding);
        if (IsRectEmpty(&result)) result = bounds;
        else UnionRect(&result, &result, &bounds);
    };
    if (!luaWidgetPanelRequest_.widgetId.empty() || largeIconGesture_ || IsUsageGuideVisible())
        return false;
    if (dockBounceAnimationFrameToken_ || dockRunningAnimationFrameToken_ ||
        dockMagnificationAnimationFrameToken_)
    {
        // The Dock may still be shrinking when the first grid marker is
        // painted. A separately hosted animation cannot invalidate that marker.
        // Keep the conservative path if any Dock also paints on the desktop.
        if (!WidgetLandingGrid(dragSession_) || !floatingDockHostActive_ ||
            std::ranges::any_of(containers_, [this](const auto& container) {
                const auto* dock = dynamic_cast<const DockContainer*>(container.get());
                return dock && !IsDockHostedByPersistentHost(dock);
            })) return false;
    }

    const auto* openPopup = GetOpenPopupWidget();
    const bool resizingOverGrid = folderPreviewPopupResize_ && !dragDropController_.IsTransportActive() &&
        IsCollectionPopupHostedByFloatingWindow() && snowdesktop::desktop_drop_feedback::Target(dragSession_);
    if ((openPopup || ShouldShowFloatingPopupWindow()) && !resizingOverGrid && !IsDraggingOnGridOutsideSettledPopup())
    {
        // The floating popup owns both the marker and hover, including
        // during a page resize. Test the visible panel at this pose.
        const auto* target = dynamic_cast<const ScrollingItemWidget*>(dragSession_.TargetContainer());
        return openPopup && target && target->GetWidgetData() == openPopup && dragSession_.IsActive() &&
            widgetAction_ == WidgetAction::None && !marqueeActive_ &&
            widgetPairAction_ == snowdesktop::widget_pair_drop::Action::None &&
            !snowdesktop::group_tab_drag_preview::CarriesTabs(dragSession_.SourceList()) &&
            IsCollectionPopupHostedByFloatingWindow() && IsCollectionPopupInteractive() &&
            !popupAnimation_.IsAnimating() && IsPointOccludedByOpenPopup(lastMousePoint_);
    }

    // A collected item can retain a large-icon style and nonempty member
    // bounds. IsLargeIconVisible never paints its resize handle on the root.
    // Keep all standalone handles, including those the pointer just left.
    if (!dragSession_.IsActive() && CanEditLargeIcons())
        for (const auto& item : items_)
            if (item.largeIcon && !IsRectEmpty(&item.bounds) && !IsItemInAnyWidget(item))
            {
                const int padding = static_cast<int>(std::ceil(
                    8.f * std::max(.5f, GetItemLayoutScale(item.bounds)))) + 2;
                add(GetLargeIconFrameRect(item), padding);
                add(GetLargeIconResizeHandleRect(item), padding);
            }

    const bool widgetPreview = widgetAction_ == WidgetAction::Move ||
        widgetAction_ == WidgetAction::Resize;
    if ((widgetPreview && marqueeActive_) ||
        (widgetPreview && dragSession_.IsActive()) ||
        (marqueeActive_ && dragSession_.IsActive())) return false;
    if (widgetPreview && !barWidgetDrop_)
    {
        if (mouseDownWidgetIndex_ >= widgets_.size()) return false;
        const bool pair = (widgetAction_ == WidgetAction::Move || dragSession_.IsActive()) &&
            widgetPairAction_ !=
            snowdesktop::widget_pair_drop::Action::None &&
            widgetPairTargetIndex_ < widgets_.size();
        const size_t index = pair ? widgetPairTargetIndex_ :
            widgetCollectionGroupTargetIndex_;
        const bool group = widgetAction_ == WidgetAction::Move &&
            index < widgets_.size() &&
            (widgets_[index].type == DesktopWidgetType::CollectionGroup ||
             widgets_[index].type == DesktopWidgetType::FileGroup);
        if (pair || group)
        {
            const RECT target = GetWidgetPlacementTargetRect(widgets_[index]);
            // The renderer inflates group targets before its empty check.
            // Missing owner geometry is unknown rather than an empty overlay.
            if (IsRectEmpty(&target)) return false;
            add(target, ScaleWidgetCu(6.f, widgets_[index].cellScale) + 2);
        }
        else if (widgetDockTarget_)
        {
            // A persistent host owns its insertion marker. The desktop has
            // no new marker here and only needs to erase its old footprint.
            // An embedded Dock can insert at either end of its scrolled run.
            if (widgetDockTargetContainer_ &&
                !IsDockHostedByPersistentHost(widgetDockTargetContainer_))
            {
                const RECT target = widgetDockTargetContainer_->GetInteractiveBounds();
                if (IsRectEmpty(&target)) return false;
                add(target, 8);
            }
        }
        else
        {
            const RECT grid = GetGridRect(gridPages_, widgetPreviewCell_, widgetPreviewSpan_);
            if (!IsRectEmpty(&grid) && IsLuaDesktopSurface(widgets_[mouseDownWidgetIndex_]))
            {
                DesktopWidget destination;
                destination.gridCell = widgetPreviewCell_;
                destination.bounds = grid;
                add(UnionCopy(grid, GetExpandedWidgetFrameRect(destination)));
            }
            else add(grid);
        }
    }
    else if (marqueeActive_)
    {
        if (marqueeDockFolderPopup_ ||
            (marqueeWidgetIndex_ < widgets_.size() &&
             marqueeWidgetIndex_ == popupWidgetIndex_))
            return false;
        if (marqueeWidgetIndex_ < widgets_.size())
        {
            RECT visible{};
            RECT line = marqueeRect_;
            InflateRect(&line, 2, 2);
            const RECT viewport = GetMarqueeViewportRect();
            if (IntersectRect(&visible, &line, &viewport)) add(visible);
        }
        else
        {
            add(marqueeRect_);
            const auto selectedColumn = [&](RECT bounds) {
                const auto metrics = GetItemVisualMetrics(bounds);
                const RECT icon = GetItemIconRect(bounds);
                const RECT title = GetItemTextRect(bounds, true);
                bounds.left = std::min({bounds.left, icon.left, title.left});
                bounds.right = std::max({bounds.right, icon.right, title.right});
                // Selected titles deliberately have no maximum line count.
                // A full-height column covers arbitrary text and its centered
                // newline fallback without a second DirectWrite layout.
                bounds.top = client.top;
                bounds.bottom = client.bottom;
                add(bounds, static_cast<int>(std::ceil(
                    8.f * std::max({.5f, metrics.fontScale, metrics.layoutScale}))) + 2);
            };
            for (const auto& entry : items_oo_)
            {
                const auto* icon = dynamic_cast<const DesktopIcon*>(entry.get());
                const auto* item = icon ? icon->GetDesktopItem() : nullptr;
                if (!item || !item->selected || IsRectEmpty(&item->bounds)) continue;
                // The card renderer can project selected content beyond its
                // static frame. Its existing complete path remains the fallback.
                if (item->largeIcon) return false;
                selectedColumn(item->bounds);
            }
            for (const auto& widget : widgets_)
                if (widget.selected && snowdesktop::single_cell_widget::IsIconMode(widget) &&
                    !IsGroupedWidget(widget) && !IsRectEmpty(&widget.bounds) &&
                    (!desktopIconsHidden_ || widget.keepWhenDesktopHidden))
                    selectedColumn(widget.bounds);
        }
    }
    else if (dragSession_.IsActive())
    {
        auto* desktop = snowdesktop::desktop_drop_feedback::Target(dragSession_);
        if (widgetPairAction_ != snowdesktop::widget_pair_drop::Action::None)
            return false;
        if (auto* grid = WidgetLandingGrid(dragSession_))
        {
            if (dragDropController_.IsTransportActive() || IsPointOverWidgetChrome(lastMousePoint_) ||
                HitTestIcon(lastMousePoint_)) return false;
            // Match DesktopGrid::DrawDropPreview. A displaced landing can be
            // several cells away from the pointer, and can span multiple cells.
            const auto& sources = dragSession_.SourceList();
            const POINT point = dragSession_.CurrentPoint();
            if (dynamic_cast<DockContainer*>(dragSession_.Source()))
            {
                const auto plan = PlanDockDesktopReturn(dragSession_.Items(), ResolveDesktopRequestCell(sources, point));
                for (const auto& landing : plan)
                    add(GetGridRect(gridPages_, landing.cell, landing.span));
                return !IsRectEmpty(&result);
            }
            if (dynamic_cast<FileGroup*>(dragSession_.Source()) && sources.UsesFileGroupSourceInsertion() &&
                sources.hasWidgets)
            {
                const GridCell requested = ResolveDesktopRequestCell(sources, point);
                std::unordered_set<std::wstring> used;
                for (const auto& entry : sources.entries)
                {
                    const size_t index = FindWidgetIndexById(entry.widgetId);
                    if (entry.kind != DropSourceKind::Widget || index >= widgets_.size() ||
                        widgets_[index].type != DesktopWidgetType::FolderMapping)
                        return false;
                    GridSpan span{};
                    const auto cell = FindFileGroupReleaseLanding(index, requested, used, &span);
                    if (!cell) return false; // The blocked marker has its own clamped bounds.
                    add(GetGridRect(gridPages_, *cell, span));
                }
                return !IsRectEmpty(&result);
            }
            // Other group labels use the regular desktop landing list.
            desktop = grid;
        }
        if (!desktop)
        {
            // A native icon drag handed to OLE has no new desktop marker.
            // Retain the last reliable footprint so the caller can erase it.
            if (snowdesktop::desktop_drop_feedback::HasSuspendedDesktopIconPreview(dragSession_))
                return true;
            if (dragDropController_.IsTransportActive()) return false;
            const auto* target = dragSession_.TargetContainer();
            if (const auto* dock = dynamic_cast<const DockContainer*>(target))
            {
                // The persistent host draws the indicator. Keep the desktop's
                // paint path when its own icon or widget hover can change.
                return IsDockHostedByPersistentHost(dock) && GetDockContainerAtPoint(lastMousePoint_) == dock &&
                    (SuppressDesktopWidgetDragTargets() ||
                        (!IsPointOverWidgetChrome(lastMousePoint_) && !HitTestIcon(lastMousePoint_)));
            }
            const auto* widget = dynamic_cast<const ScrollingItemWidget*>(target);
            const auto* data = widget ? widget->GetWidgetData() : nullptr;
            if (!data || widget->IsPopupHosted() ||
                (dynamic_cast<const DockContainer*>(dragSession_.Source()) && dragSession_.SourceList().hasWidgets) ||
                snowdesktop::group_tab_drag_preview::CarriesTabs(dragSession_.SourceList())) return false;
            const RECT frame = widget->GetFrameRect();
            if (!PtInRect(&frame, lastMousePoint_)) return false;
            add(frame, std::max(8, ScaleWidgetCu(8.0f, data->cellScale)));
            return true;
        }
        const auto region = dragSession_.TargetRegion();
        Slot* slot = dragSession_.TargetSlot();
        if (region == HitRegion::Handoff)
        {
            if (!slot) return false;
            add(slot->GetBounds());
            const auto* icon = HitTestIcon(dragSession_.CurrentPoint());
            const auto* item = icon ? icon->GetDesktopItem() : nullptr;
            if (item && item->largeIcon) add(GetLargeIconFrameRect(*item), 8);
        }
        else if (region != HitRegion::None)
        {
            const auto& preview = GetCachedDesktopDropPreview(true,
                dragSession_.SourceList(), desktop, slot, region,
                DropActionToMods(dragSession_.Action()), dragSession_.CurrentPoint());
            if (preview.desktopInsertion) add(preview.desktopInsertion->line, 3);
            // An empty preview can trigger the distinct blocked-large-icon
            // renderer in DesktopGrid. Keep its proven full path.
            if (preview.Empty()) return preview.hideDesktopPlacement &&
                CanAutoArrangeDesktopArrival(dragSession_.SourceList(), preview.action);
            for (const auto& landing : preview.landings)
            {
                if (landing.kind != DropLandingKind::DesktopCell ||
                    (preview.hideDesktopPlacement && !landing.showManualDesktopPlacement)) continue;
                const GridSpan span{std::max(1, landing.span.columns), std::max(1, landing.span.rows)};
                const RECT cell = GetGridRect(gridPages_, landing.cell, span);
                if (IsRectEmpty(&cell)) return false;
                add(cell);
                DesktopWidget geometry;
                geometry.bounds = cell;
                geometry.gridCell = landing.cell;
                if (const auto* page = FindGridPage(gridPages_, landing.cell.pageId))
                    geometry.cellScale = GetGridPageCuScale(*page);
                add(GetStandaloneWidgetFrameRect(geometry), 8);
            }
        }
    }
    return true;
}

bool DesktopApp::IsPointOverWidgetChrome(POINT pt) const
{
    for (auto& c : containers_)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(c.get()))
            continue;
        auto* wc = dynamic_cast<WidgetContainer*>(c.get());
        if (!wc) continue;
        RECT frame = wc->GetFrameRect();
        if (!IsRectEmptyRect(frame) && PtInRect(&frame, pt))
            return true;
    }
    return HitTestStandaloneWidgetIndex(pt) != static_cast<size_t>(-1);
}

/**
 * @brief 使拖拽静态场景失效（更新拖拽渲染缓存）
 */
void DesktopApp::InvalidateDragStaticScene(bool collectAllDesktopBackdrops)
{
    ResetPointerInteractionDamage();
    dragSession_.InvalidateStaticScene();
    dragRenderCache_.Reset();
    // 原生毛玻璃面板位于独立的 Composition 视觉树中，不包含在 D2D
    // 静态位图里。页面或布局变化时必须在下一帧完整核对一次，否则
    // 交互帧的“保留旧面板”策略会让上一页的玻璃区域残留。
    if (collectAllDesktopBackdrops)
    {
        snowdesktop::performance::Scope trace("desktop", "backdrop.full.request");
        desktopBackdropFullCollectionPending_ = true;
    }
}

/**
 * @brief 同步提交快速拖动帧，避免连续 WM_MOUSEMOVE 让 WM_PAINT 饥饿。
 *
 * 拖拽虚影、组件预览和 marquee 都属于指针反馈，必须在本消息内同步提交。
 * 不要改成 desktopPointerPresentPending_ + EnsureUiAnimationFrame()：
 * f29a882 曾这样改，密集鼠标事件下所有反馈都晚一帧。真实逐帧动画才走
 * UiAnimationScheduler。
 */
void DesktopApp::PresentDesktopPointerUpdate()
{
    if (handlingFloatingDockInput_ ||
        handlingFloatingPopupInput_ ||
        !hwnd_ || !IsWindow(hwnd_))
        return;
    if (!compositionPaintInProgress_)
    {
        UpdateWindow(hwnd_);
        return;
    }

    // A nested paint cannot re-enter D2D/DComp. This is the only pointer path
    // allowed to fall back to the scheduler; the normal path above presents
    // before the current input message returns.
    desktopPointerPresentPending_ = true;
    EnsureUiAnimationFrame();
}

void DesktopApp::PresentOleDragInteractionFrame()
{
    PresentPointerInteractionFrame();

    // A self drag reaches these callbacks from DoDragDrop's nested message
    // loop. The outer application pump therefore cannot perform its normal
    // end-of-message DComp flush until the complete drag has returned. Submit
    // this frame here so leave/re-enter hit feedback never remains frozen at
    // the last frame that was committed before crossing into another app.
    FlushPendingCompositionCommit();
}

void DesktopApp::PresentPointerInteractionFrame(
    bool dragPreviewAlreadySynced)
{
    const bool previousPointerFrame = presentingPointerInteractionFrame_;
    presentingPointerInteractionFrame_ = true;
    struct PointerFrameScope final
    {
        bool& active;
        bool previous;
        ~PointerFrameScope() { active = previous; }
    } pointerFrameScope{presentingPointerInteractionFrame_, previousPointerFrame};
    if (NativeStorageActive() && dragSession_.IsActive())
    {
        if (nativeWidgets_) nativeWidgets_->InvalidateStorageDragPaint();
        InvalidateNativeStorageAt(dragSession_.CurrentPoint());
        if (nativeWidgets_ && !dragSession_.SourceList().originWidgetId.empty())
            nativeWidgets_->Invalidate(dragSession_.SourceList().originWidgetId, std::nullopt);
    }

    if (folderPreview_ && marqueeActive_ && marqueeDockFolderPopup_)
    {
        if (folderPreview_->inlineBounds)
            (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
        else if (ShouldShowFloatingPopupWindow())
            InvalidateFloatingPopupWindow(true);
        else
        {
            InvalidateRect(hwnd_, &popupRect_, FALSE);
            PresentDesktopPointerUpdate();
        }
        return;
    }

    // Move the cached compact drag surface before any desktop or Dock paint.
    // This keeps the ghost attached to the input message even when the
    // larger feedback surfaces need more time to redraw.
    if (snowdesktop::drag_visual_rules::
            ShouldSyncPreviewBeforePresentation(
                dragPreviewAlreadySynced))
        SyncDragPreviewWindow();
    RefreshDragPresentationAnchor();
    const bool widgetPreviewActive =
        widgetAction_ == WidgetAction::Move ||
        widgetAction_ == WidgetAction::Resize;
    const bool itemDragActive = dragSession_.IsActive();
    const bool pageNavDragActive = IsPageNavDragActive();
    const int pageNavDragHintSide =
        pageNavDragActive && navHotEdgeHover_ &&
            (navHoverSide_ == -1 || navHoverSide_ == 1)
        ? navHoverSide_
        : 0;
    RECT pageNavDragHintBounds{};
    if (pageNavDragHintSide != 0)
    {
        pageNavDragHintBounds = GetPageNavHotEdgeHintBounds(
            pageNavDragHintSide, lastMousePoint_);
    }
    const bool pageNavDragHintChanged =
        snowdesktop::page_navigation_rules::NeedsDragHintPresent(
            pageNavDragActive,
            pageNavDragHintSide,
            pageNavDragHintBounds,
            presentedDragNavHintSide_,
            presentedDragNavHintBounds_);
    const std::uint64_t feedbackRevision =
        itemDragActive
            ? dragSession_.PresentationRevision()
            : 0;
    const bool itemDragFeedbackChanged =
        itemDragActive &&
        (feedbackRevision !=
             presentedDragFeedbackRevision_ ||
         navHoverSide_ !=
              presentedDragNavHoverSide_);
    const bool firstItemDragFeedback =
        itemDragActive && presentedDragFeedbackRevision_ == 0;
    if (itemDragActive)
    {
        presentedDragFeedbackRevision_ =
            feedbackRevision;
        presentedDragNavHoverSide_ = navHoverSide_;
    }
    else
    {
        presentedDragFeedbackRevision_ = 0;
        presentedDragNavHoverSide_ = 0;
    }
    snowdesktop::widget_composition_layer_rules::
        WidgetDragFeedbackState widgetDragFeedback{};
    widgetDragFeedback.active = widgetPreviewActive;
    // A bar target owns the marker. Compare against an empty desktop
    // preview so the previous grid or stack highlight is cleared on entry.
    if (widgetPreviewActive && !barWidgetDrop_)
    {
        widgetDragFeedback.resize = widgetAction_ == WidgetAction::Resize;
        widgetDragFeedback.pageId = widgetPreviewCell_.pageId;
        widgetDragFeedback.column = widgetPreviewCell_.column;
        widgetDragFeedback.row = widgetPreviewCell_.row;
        widgetDragFeedback.columns = widgetPreviewSpan_.columns;
        widgetDragFeedback.rows = widgetPreviewSpan_.rows;
        widgetDragFeedback.dockTarget = widgetDockTarget_;
        widgetDragFeedback.dockOwner = reinterpret_cast<std::uintptr_t>(widgetDockTargetContainer_);
        widgetDragFeedback.dockInsertIndex = widgetDockInsertIndex_;
        widgetDragFeedback.groupTargetIndex = widgetCollectionGroupTargetIndex_;
        widgetDragFeedback.groupInsertIndex = widgetCollectionGroupInsertIndex_;
        widgetDragFeedback.pairActive = (widgetAction_ == WidgetAction::Move || itemDragActive) &&
            widgetPairAction_ != snowdesktop::widget_pair_drop::Action::None &&
            widgetPairTargetIndex_ < widgets_.size();
        if (widgetDragFeedback.pairActive)
            widgetDragFeedback.pairTargetIndex = widgetPairTargetIndex_;
    }
    widgetDragFeedback.navigationSide = navHoverSide_;
    const bool widgetDragFeedbackChanged =
        snowdesktop::widget_composition_layer_rules::
            NeedsWidgetDragFeedbackPresent(
                presentedWidgetDragFeedback_,
                widgetDragFeedback);
    // The initial widget drag frame can change Dock hover visuals. After
    // that, a desktop-only placement change has no Dock insertion to paint.
    const bool widgetDockFeedbackChanged = widgetDragFeedbackChanged &&
        (!presentedWidgetDragFeedback_.active ||
         presentedWidgetDragFeedback_.dockTarget || widgetDragFeedback.dockTarget);
    if (!widgetPreviewActive)
        presentedWidgetDragFeedback_ = {};
    const bool immediateDesktopPresent =
        snowdesktop::floating_dock_rules::
            NeedsImmediatePointerPresent(
                itemDragFeedbackChanged,
                widgetPreviewActive,
                marqueeActive_);
    const auto pointerInteractionKind = [&] {
        if (widgetAction_ == WidgetAction::Move || widgetAction_ == WidgetAction::Resize)
            return PointerInteractionKind::Widget;
        if (marqueeActive_) return PointerInteractionKind::Marquee;
        if (dragSession_.IsActive()) return PointerInteractionKind::Item;
        return PointerInteractionKind::None;
    };
    RECT currentInteractionBounds{};
    PointerInteractionKind currentInteractionKind = PointerInteractionKind::None;
    bool currentInteractionBoundsReliable = false;
    bool currentInteractionBoundsCollected = false;
    bool currentInteractionHidden = false;
    bool interactionForegroundNarrowed = false;
    const auto collectInteractionBounds = [&] {
        currentInteractionKind = pointerInteractionKind();
        currentInteractionHidden = desktopIconsHidden_;
        currentInteractionBoundsReliable = currentInteractionKind != PointerInteractionKind::None &&
            CollectPointerInteractionBounds(currentInteractionBounds);
        if (!currentInteractionBoundsReliable) currentInteractionBounds = {};
        currentInteractionBoundsCollected = true;
    };
    const auto presentInteractionForeground = [&](bool requireLocal = false) {
        // Called after the existing synchronous background update, if any.
        // Pending model/hover paints may have changed geometry or invalidated the
        // previous footprint. No normal pointer work moves to a later timer.
        collectInteractionBounds();
        RECT client{};
        if (!GetClientRect(hwnd_, &client)) return false;
        RECT dirty = client;
        const bool widgetLayerChanged = currentInteractionKind == PointerInteractionKind::Widget &&
            presentedWidgetDragFeedback_.resize != (widgetAction_ == WidgetAction::Resize);
        const bool canNarrow =
            currentInteractionKind != PointerInteractionKind::None &&
            currentInteractionKind == pointerInteractionKind() &&
            currentInteractionKind == presentedPointerInteractionKind_ &&
            currentInteractionHidden == desktopIconsHidden_ &&
            currentInteractionHidden == presentedPointerInteractionHidden_ &&
            currentInteractionBoundsReliable && presentedPointerInteractionBoundsReliable_ &&
            !widgetLayerChanged && startupInitializationComplete_ &&
            !compositionPaintInProgress_ && !desktopPointerPresentPending_ &&
            !graphicsDeviceRecovery_.Pending() && !compositionRenderRecoveryPending_ &&
            !desktopBackdropFullCollectionPending_ && !desktopOutputCompositions_.empty() &&
            EqualRect(&desktopOutputClientBounds_, &client) &&
            std::all_of(desktopOutputCompositions_.begin(), desktopOutputCompositions_.end(),
                [](const auto& output) { return output.foreground.initialized; });
        interactionForegroundNarrowed = canNarrow;
        if (requireLocal && !canNarrow) return false;
        if (canNarrow)
        {
            dirty = {};
            const auto addDirty = [&](RECT bounds, int padding = 0) {
                if (IsRectEmpty(&bounds)) return;
                InflateRect(&bounds, padding, padding);
                if (IsRectEmpty(&dirty)) dirty = bounds;
                else UnionRect(&dirty, &dirty, &bounds);
            };
            addDirty(presentedPointerInteractionBounds_);
            addDirty(currentInteractionBounds);
            addDirty(presentedDragNavHintBounds_, 4);
            addDirty(pageNavDragHintBounds, 4);
        }
        // A known empty old/new footprint needs no surface update. Unknown old
        // pixels always keep client above, including initialization and recovery.
        return IsRectEmpty(&dirty) || PresentDesktopForegroundComposition(dirty);
    };

    const bool canUpdateItemFeedback = itemDragFeedbackChanged && !firstItemDragFeedback &&
        !desktopBackdropFullCollectionPending_ && !desktopIconsHidden_ &&
        !widgetPreviewActive && !marqueeActive_ && navHoverSide_ == 0 &&
        hwnd_ && IsWindow(hwnd_);
    const bool desktopGridFeedback = canUpdateItemFeedback &&
        snowdesktop::desktop_drop_feedback::Target(dragSession_);
    // Invalidate the old popup marker on handoff once. Subsequent cell changes
    // belong to the desktop foreground until the pointer enters another surface.
    const bool gridOutsidePopup = IsDraggingOnGridOutsideSettledPopup() ||
        (folderPreviewPopupResize_ && itemDragActive && !dragDropController_.IsTransportActive() &&
            snowdesktop::desktop_drop_feedback::Target(dragSession_) &&
            IsCollectionPopupHostedByFloatingWindow() && !IsPointOccludedByOpenPopup(lastMousePoint_));
    const bool continuingOnGrid = gridOutsidePopup && presentedGridOutsidePopup_ && !firstItemDragFeedback;
    const bool returningFromGrid = presentedGridOutsidePopup_ && !gridOutsidePopup;
    presentedGridOutsidePopup_ = gridOutsidePopup;
    // The pointer can leave a folder either by moving or by the panel
    // shrinking under it. Clear the popup marker once on both paths.
    const bool folderToGrid = desktopGridFeedback &&
        (folderPreviewPopupResize_ || (dockFolderPopupOpen_ && gridOutsidePopup)) &&
        !dragDropController_.IsTransportActive() && !floatingDockHoverTargetOwner_ &&
        IsCollectionPopupHostedByFloatingWindow() &&
        presentedPointerInteractionKind_ == PointerInteractionKind::Item &&
        presentedPointerInteractionBoundsReliable_ && IsRectEmpty(&presentedPointerInteractionBounds_);
    const bool canPresentLocalItem = canUpdateItemFeedback && !desktopGridFeedback &&
        !pageNavDragHintChanged && startupInitializationComplete_ &&
        !compositionPaintInProgress_ && !desktopPointerPresentPending_ && !desktopWidgetCompositionFailurePending_ &&
        !graphicsDeviceRecovery_.Pending() && !compositionRenderRecoveryPending_ &&
        !handlingFloatingDockInput_ && !handlingFloatingPopupInput_;
    const bool localFolderFeedback = canPresentLocalItem &&
        (folderPreviewPopupResize_ || folderPreview_ || dockFolderPopupDragSourceContainer_ || returningFromGrid) &&
        dockFolderPopupContainer_ && dragSession_.TargetContainer() == dockFolderPopupContainer_.get() &&
        !dockRunningDrag_ && !floatingDockHoverTargetOwner_ &&
        widgetPairAction_ == snowdesktop::widget_pair_drop::Action::None &&
        !snowdesktop::group_tab_drag_preview::CarriesTabs(dragSession_.SourceList()) &&
        IsCollectionPopupHostedByFloatingWindow() && IsCollectionPopupInteractive() &&
        !popupAnimation_.IsAnimating() && IsPointOccludedByOpenPopup(lastMousePoint_);
    bool itemInteractionPresented = false;
    bool gridFeedbackPresentedLocally = false;
    bool localDockFeedback = false;
    const bool suspendedDesktopIconPreview =
        snowdesktop::desktop_drop_feedback::HasSuspendedDesktopIconPreview(dragSession_);
    if (suspendedDesktopIconPreview && (!itemDragFeedbackChanged || canUpdateItemFeedback))
    {
        // Flush pending hover/source damage, then retire the old marker on
        // the foreground before the nested OLE loop takes over feedback.
        PresentDesktopPointerUpdate();
        if (itemDragFeedbackChanged)
            itemInteractionPresented = presentInteractionForeground();
    }
    else if (localFolderFeedback)
    {
        // A folder delivery can replace the target before the next WM_MOUSEMOVE.
        // The marker lives in the popup. Retire any previous desktop marker on
        // the foreground even if its bounds were lost during the handoff.
        snowdesktop::performance::Scope trace("popup", "folder.drag_feedback");
        PresentDesktopPointerUpdate();
        itemInteractionPresented = presentInteractionForeground();
        localDockFeedback = itemInteractionPresented;
    }
    else if (desktopGridFeedback && (continuingOnGrid || folderToGrid ||
        (!GetOpenPopupWidget() && !ShouldShowFloatingPopupWindow())))
    {
        // Keep pending hover/model invalidations synchronous, then update the
        // transparent drop-feedback layer without repainting every icon.
        // Initial/source-state changes, popup/Dock handoffs and recovery retain
        // the complete background path below. No pointer work is deferred.
        PresentDesktopPointerUpdate();
        itemInteractionPresented =
            presentInteractionForeground();
        // A persistent Dock marker has an empty or unknown desktop footprint.
        // Preserve synchronous handoff out of that surface. Between desktop
        // placements, only the participating Dock hover surfaces can change.
        gridFeedbackPresentedLocally = itemInteractionPresented &&
            interactionForegroundNarrowed && !dragDropController_.IsTransportActive() &&
            dragSession_.Source() == GetDesktopGrid() &&
            !IsRectEmpty(&presentedPointerInteractionBounds_) && !IsRectEmpty(&currentInteractionBounds);
    }
    else if (canUpdateItemFeedback && WidgetLandingGrid(dragSession_) &&
        !pageNavDragHintChanged && !GetOpenPopupWidget() && !ShouldShowFloatingPopupWindow() &&
        !dragDropController_.IsTransportActive() && !desktopWidgetCompositionFailurePending_ &&
        presentedPointerInteractionKind_ == PointerInteractionKind::Item &&
        presentedPointerInteractionBoundsReliable_ && !IsRectEmpty(&presentedPointerInteractionBounds_))
    {
        // The first grid frame after a tab/Dock handoff still takes the
        // full path below. Thereafter only erase the old marker and draw
        // the new one. The floating drag image already moved independently.
        snowdesktop::performance::Scope trace("desktop", "widget.landing.preview");
        PresentDesktopPointerUpdate();
        itemInteractionPresented = presentInteractionForeground(true);
        gridFeedbackPresentedLocally = itemInteractionPresented;
    }
    else if (canPresentLocalItem &&
        presentedPointerInteractionKind_ == PointerInteractionKind::Item &&
        presentedPointerInteractionBoundsReliable_ && !presentedPointerInteractionHidden_)
    {
        collectInteractionBounds();
        if (currentInteractionBoundsReliable &&
            EqualRect(&currentInteractionBounds, &presentedPointerInteractionBounds_))
        {
            // On the same surface, repaint only the widget and its indicator.
            // Independent Dock/popup surfaces leave no desktop damage here.
            if (!IsRectEmpty(&currentInteractionBounds))
                InvalidateRect(hwnd_, &currentInteractionBounds, FALSE);
            PresentDesktopPointerUpdate();
            itemInteractionPresented = true;
            localDockFeedback = IsRectEmpty(&currentInteractionBounds) &&
                (dynamic_cast<const DockContainer*>(dragSession_.TargetContainer()) ||
                    IsCollectionPopupHostedByFloatingWindow());
        }
        else currentInteractionBoundsCollected = false;
    }
    bool widgetInteractionPresented = false;
    if (widgetPreviewActive && hwnd_ && IsWindow(hwnd_))
    {
        if (widgetDragFeedbackChanged)
        {
            // Tab insertion changes the retained group surface as well as the
            // shared overlay. Repaint both the old and new owner on handoff.
            bool groupQueued = false;
            const bool previousBatch = desktopWidgetPointerBatchActive_;
            desktopWidgetPointerBatchActive_ = true;
            const auto updateGroup = [&](size_t index, size_t insertion) {
                if (insertion == static_cast<size_t>(-1) || index >= widgets_.size() || !IsGroupWidgetType(widgets_[index].type) ||
                    GetOpenPopupWidget() == &widgets_[index]) return;
                groupQueued = QueueDesktopWidgetComposition(widgets_[index].id) || groupQueued;
            };
            updateGroup(presentedWidgetDragFeedback_.groupTargetIndex, presentedWidgetDragFeedback_.groupInsertIndex);
            updateGroup(widgetDragFeedback.groupTargetIndex, widgetDragFeedback.groupInsertIndex);
            desktopWidgetPointerBatchActive_ = previousBatch;
            // Draw child updates now, then let the foreground/end-of-message
            // boundary commit them together. Grid/body feedback has no child
            // update and must keep its existing single-commit presentation.
            if (groupQueued) (void)FlushPendingDesktopWidgetComposition();
            widgetInteractionPresented =
                presentInteractionForeground();
        }
        else
        {
            widgetInteractionPresented = true;
        }
    }
    bool marqueeInteractionPresented = false;
    if (marqueeActive_ && !marqueeFullPresentPending_ &&
        hwnd_ && IsWindow(hwnd_))
    {
        // The first marquee frame still repaints the complete desktop so
        // selected icon pixels move from the background to the interaction
        // layer. Later frames change only that layer (and, when applicable,
        // the one widget surface queued by OnMouseMoveAt).
        marqueeInteractionPresented =
            presentInteractionForeground();
    }
    bool desktopFallbackPresented = false;
    if (immediateDesktopPresent &&
        !itemInteractionPresented &&
        !marqueeInteractionPresented &&
        (!widgetPreviewActive || !widgetInteractionPresented) &&
        hwnd_ && IsWindow(hwnd_))
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        PresentDesktopPointerUpdate();
        desktopFallbackPresented = true;
    }
    if (marqueeActive_ && marqueeFullPresentPending_ &&
        desktopFallbackPresented)
    {
        marqueeFullPresentPending_ = false;
    }
    bool pageNavDragHintPresented =
        pageNavDragHintChanged &&
         ((widgetPreviewActive && widgetDragFeedbackChanged &&
              widgetInteractionPresented) ||
            itemInteractionPresented ||
            desktopFallbackPresented);
    if (pageNavDragHintChanged &&
        !pageNavDragHintPresented &&
        hwnd_ && IsWindow(hwnd_))
    {
        RECT dirty{};
        bool hasDirty = false;
        const auto addDirty = [&](const RECT& bounds) {
            if (IsRectEmptyRect(bounds))
                return;
            if (!hasDirty)
            {
                dirty = bounds;
                hasDirty = true;
            }
            else
            {
                RECT merged{};
                UnionRect(&merged, &dirty, &bounds);
                dirty = merged;
            }
        };
        addDirty(presentedDragNavHintBounds_);
        addDirty(pageNavDragHintBounds);
        if (hasDirty)
        {
            InflateRect(&dirty, 4, 4);
            pageNavDragHintPresented =
                PresentDesktopForegroundComposition(dirty);
            if (!pageNavDragHintPresented)
            {
                InvalidateRect(hwnd_, &dirty, FALSE);
                PresentDesktopPointerUpdate();
                pageNavDragHintPresented = true;
                desktopFallbackPresented = true;
            }
        }
        else
        {
            pageNavDragHintPresented = true;
        }
    }
    if (pageNavDragHintChanged && pageNavDragHintPresented)
    {
        presentedDragNavHintSide_ = pageNavDragHintSide;
        presentedDragNavHintBounds_ = pageNavDragHintBounds;
    }
    if (widgetPreviewActive && widgetDragFeedbackChanged &&
        (widgetInteractionPresented || desktopFallbackPresented))
    {
        presentedWidgetDragFeedback_ =
            std::move(widgetDragFeedback);
    }
    const bool acceptedBodyDraw = itemInteractionPresented || marqueeInteractionPresented ||
        (widgetDragFeedbackChanged && widgetInteractionPresented) || desktopFallbackPresented;
    if (pointerInteractionKind() == PointerInteractionKind::None)
    {
        ResetPointerInteractionDamage();
    }
    else if (acceptedBodyDraw && startupInitializationComplete_ &&
        !compositionPaintInProgress_ && !desktopPointerPresentPending_ &&
        !graphicsDeviceRecovery_.Pending() && !compositionRenderRecoveryPending_ &&
        !desktopBackdropFullCollectionPending_)
    {
        // The first marquee/item migration uses the complete background route,
        // so its footprint is discovered only after that draw has completed.
        if (!currentInteractionBoundsCollected) collectInteractionBounds();
        if (currentInteractionKind == pointerInteractionKind() && currentInteractionHidden == desktopIconsHidden_)
        {
            presentedPointerInteractionKind_ = currentInteractionKind;
            presentedPointerInteractionBounds_ = currentInteractionBounds;
            presentedPointerInteractionBoundsReliable_ = currentInteractionBoundsReliable;
            presentedPointerInteractionHidden_ = currentInteractionHidden;
        }
        else ResetPointerInteractionDamage();
    }

    const bool immediateFloatingDockPresent =
        immediateDesktopPresent && !continuingOnGrid &&
        !gridFeedbackPresentedLocally &&
        (!widgetPreviewActive || widgetDockFeedbackChanged);
    if (floatingDockHostActive_)
    {
        const void* hoverOwner = nullptr;
        size_t hoverIndex = 0;
        int hoverKind = 0;
        if (DockContainer* dock = GetDockContainerAtPoint(lastMousePoint_))
        {
            hoverOwner = dock;
            if (DockEntryItem* entry =
                    dock->EntryAtPoint(lastMousePoint_))
            {
                hoverKind = 1;
                hoverIndex = entry->GetEntryIndex();
            }
            else if (DockRunningItem* running =
                    dock->RunningItemAtPoint(lastMousePoint_))
            {
                hoverKind = 2;
                hoverIndex = running->GetRunningIndex();
            }
            else if (DockFrequentItem* frequent =
                    dock->FrequentItemAtPoint(lastMousePoint_))
            {
                hoverKind = 3;
                hoverIndex = frequent->GetItemIndex();
            }
            else if (dock->IsWindowsButtonPoint(lastMousePoint_))
                hoverKind = 4;
            else if (dock->IsSearchPoint(lastMousePoint_))
                hoverKind = 5;
            else
                hoverKind = 6;
        }
        const void* previousHoverOwner = floatingDockHoverTargetOwner_;
        const bool hoverOwnerChanged = hoverOwner != previousHoverOwner;
        const bool hoverTargetChanged =
            hoverOwner != floatingDockHoverTargetOwner_ ||
            hoverIndex != floatingDockHoverTargetIndex_ ||
            hoverKind != floatingDockHoverTargetKind_;
        floatingDockHoverTargetOwner_ = hoverOwner;
        floatingDockHoverTargetIndex_ = hoverIndex;
        floatingDockHoverTargetKind_ = hoverKind;

        const bool pointerMoved =
            lastMousePoint_.x != floatingDockLastPointerPresentPoint_.x ||
            lastMousePoint_.y != floatingDockLastPointerPresentPoint_.y;
        const bool runningDockPointerFrame = dockRunningDrag_ && (hoverOwner || previousHoverOwner);
        const bool immediateDockFrame = immediateFloatingDockPresent || runningDockPointerFrame;
        const bool needsPointerFrame = immediateDockFrame ||
            hoverTargetChanged ||
            (hoverOwner && pointerMoved);
        // Use the same monotonic clock as the scheduled tail frame. The
        // system tick can advance in steps larger than the hover budget.
        const auto now = static_cast<ULONGLONG>(
            snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
        const bool presentNow = needsPointerFrame &&
            snowdesktop::floating_dock_rules::
                ShouldPresentDockPointerFrame(
                    now,
                    floatingDockLastPointerPresentTick_,
                    immediateDockFrame,
                    hoverOwnerChanged);
        if (presentNow)
        {
            if (floatingDockHoverTailToken_)
            {
                uiAnimationScheduler_.Cancel(
                    floatingDockHoverTailToken_);
                floatingDockHoverTailToken_ = 0;
            }
            floatingDockLastPointerPresentTick_ = now;
            floatingDockLastPointerPresentPoint_ = lastMousePoint_;
            PresentFloatingDockPointerHosts(
                previousHoverOwner, immediateFloatingDockPresent && !localDockFeedback &&
                    !folderToGrid && !dockRunningDrag_);
        }
        else if (needsPointerFrame && !floatingDockHoverTailToken_)
        {
            const UINT delay = std::max<UINT>(
                1,
                snowdesktop::floating_dock_rules::
                    RemainingPointerFrameDelay(
                        now,
                        floatingDockLastPointerPresentTick_));
            floatingDockHoverTailToken_ =
                uiAnimationScheduler_.ScheduleOnce(
                    delay,
                    [this](snowdesktop::UiScheduleToken token) {
                        if (floatingDockHoverTailToken_ != token)
                            return;
                        floatingDockHoverTailToken_ = 0;
                        if (!floatingDockHostActive_)
                            return;
                        floatingDockLastPointerPresentTick_ =
                            static_cast<ULONGLONG>(
                                snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
                        floatingDockLastPointerPresentPoint_ = lastMousePoint_;
                        PresentFloatingDockPointerHosts(nullptr, false);
                    });
        }
    }
    if (!continuingOnGrid && ShouldShowFloatingPopupWindow() &&
        (!itemDragActive ||
         itemDragFeedbackChanged) &&
        (!widgetPreviewActive ||
         widgetDragFeedbackChanged))
    {
        if (auto* view = GetCategorizedPopupView();
            !itemDragActive && !dragDropController_.IsTransportActive() &&
            !widgetPreviewActive && !marqueeActive_ && view &&
            (view->HasCategoryTabPress() || view->IsSearchPointerSelecting()))
        {
            // Categorized input invalidates only on a visual change. Preserve
            // this synchronous boundary without creating another dirty frame.
            if (floatingPopupHwnd_ && !floatingPopupCompositionPaintInProgress_)
                UpdateWindow(floatingPopupHwnd_);
        }
        else
            InvalidateFloatingPopupWindow(true);
    }
}

void DesktopApp::PresentFloatingDockPointerHosts(
    const void* previousHoverOwner, bool presentAll)
{
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || !snowdesktop::floating_dock_rules::
                ShouldPresentPointerHost(
                    presentAll, host->container,
                    previousHoverOwner, floatingDockHoverTargetOwner_))
            continue;
        // Geometry and pixels share the rate-limited endpoint. Invalidating
        // bounds on every move would let WM_PAINT bypass the hover deadline.
        UpdateFloatingDockWindowBounds(*host, true);
    }
}

/**
 * @brief 停止 Dock 驻留计时并清空当前驻留目标。
 */
void DesktopApp::ResetDockHandoffDwell()
{
    if (snowdesktop::dock_drop_rules::IsDockHandoffDwellIdle(
            dockHandoffDwellIndex_,
            dockHandoffDwellStartTick_,
            dockHandoffDwellReady_))
        return;
    if (hwnd_)
        KillTimer(hwnd_, kDockHandoffDwellTimerId);
    dockHandoffDwellIndex_ = static_cast<size_t>(-1);
    dockHandoffDwellStartTick_ = 0;
    dockHandoffDwellReady_ = false;
}

void DesktopApp::ResetCompactCollectionHandoffDwell()
{
    if (compactCollectionHandoffWidgetId_.empty() &&
        compactCollectionHandoffIndex_ == static_cast<size_t>(-1) &&
        compactCollectionHandoffStartTick_ == 0 &&
        !compactCollectionHandoffReady_)
        return;
    if (hwnd_)
        KillTimer(hwnd_, kCompactCollectionHandoffDwellTimerId);
    compactCollectionHandoffWidgetId_.clear();
    compactCollectionHandoffIndex_ = static_cast<size_t>(-1);
    compactCollectionHandoffStartTick_ = 0;
    compactCollectionHandoffReady_ = false;
}

/**
 * @brief 解除会话对弹窗临时目标的引用并释放其成员包装对象。
 *
 * DeactivateForDrop 会保留目标用于同步提交，因此这里不能只检查活动态。
 */
void DesktopApp::ClearPopupDragTarget()
{
    Slot* popupTarget = popupDragTarget_.Get();
    // The back/home buttons hit the folder view without an insertion slot.
    // Detach that view before navigation destroys it. The drag image queries
    // the current container before the next hit test resolves a new one.
    if ((dockFolderPopupContainer_ && dragSession_.TargetContainer() == dockFolderPopupContainer_.get()) ||
        (popupTarget && dragSession_.TargetSlot() == popupTarget))
    {
        dragSession_.UpdateTarget(
            nullptr, nullptr, HitRegion::None);
    }
    popupDragTarget_.Reset();
}

void DesktopApp::BeginDragSession(Container* source, std::vector<Item*> items, DragSourceList sourceList,
    POINT mouseDown, POINT current)
{
    const bool starting = !dragSession_.HasContext();
    PrepareDockBackdropForDragTransition();
    dragSession_.Begin(source, std::move(items), std::move(sourceList), mouseDown, current);
    if (starting && !dragDropController_.IsTransportActive() &&
        !snowdesktop::private_pointer::Active() && !snowdesktop::touch_input::routingTouch)
    {
        auto& outbound = snowdesktop::outbound_drag::gesture;
        outbound = {};
        const auto& list = dragSession_.SourceList();
        if (list.hasDesktopIcons)
        {
            outbound.id = GetTickCount64();
            outbound.recoverable = !list.hasOriginWidget && !list.entries.empty() &&
                std::ranges::all_of(list.entries, [](const auto& entry) {
                    return entry.kind == DropSourceKind::DesktopIcon && !entry.fromDock &&
                        !entry.desktopWidgetIcon && std::filesystem::path(entry.filePath).is_absolute();
                });
            outbound.Log(L"begin", static_cast<DWORD>(list.entries.size()));
        }
    }
    RevealDesktopIconsForDrag();
    UpdateDesktopStackStorageDrag();
    if (starting)
        for (const auto& id : NativeCollectionDragPresentationOwners(containers_))
            (void)QueueDesktopWidgetComposition(id);
}

void DesktopApp::UpdateDesktopStackStorageDrag()
{
    const bool external = dragDropController_.IsExternalDragActive();
    const auto& sources = dragSession_.SourceList();
    const bool componentDrag = widgetAction_ == WidgetAction::Move || barWidgetPointer_.dragging ||
        (!external && dragSession_.HasContext() && (sources.hasWidgets || sources.hasCollectionGroupEntries ||
            sources.hasFileGroupEntries || sources.hasFileGroupSourceLabels));
    const bool eligible = external
        ? (sources.hasDesktopIcons || externalLuaFileDropAvailable_ || dragDropController_.ExternalSummary().applicationShortcut)
        : !SuppressDesktopWidgetDragTargets() && std::ranges::any_of(sources.entries, [](const auto& source) {
            return !source.desktopWidgetIcon &&
                (source.kind == DropSourceKind::DesktopIcon || source.kind == DropSourceKind::FolderEntry ||
                 source.kind == DropSourceKind::ExternalFile || source.kind == DropSourceKind::SearchResult);
        });
    SetDesktopStackStorageDrag(componentDrag || (dragSession_.HasContext() && eligible), componentDrag);
}

/**
 * @brief 结束当前拖拽会话，重置拖拽渲染缓存
 */
void DesktopApp::EndDragSession(bool publishDragResult)
{
    auto& outbound = snowdesktop::outbound_drag::gesture;
    outbound.Log(L"end");
    outbound = {};
    const bool hadDrag = dragSession_.HasContext();
    ResetPointerInteractionDamage();
    externalFileDropPaths_.clear();
    searchDropHandoffPaths_.clear();
    searchDropDirectoryIds_.clear();
    externalOwnedContent_ = false;
    externalWidgetTextAvailable_ = false;
    ClearWidgetTextDropPreview();
    HideDragHintWindow();
    rightButtonItemDrag_ = false;
    widgetPairTargetIndex_ = static_cast<size_t>(-1);
    widgetPairAction_ = snowdesktop::widget_pair_drop::Action::None;
    if (hwnd_ && IsWindow(hwnd_))
        KillTimer(hwnd_, kNativeDragHoverRecoveryTimerId);
    ResetDockHandoffDwell();
    ResetCompactCollectionHandoffDwell();
    CancelCollectionPopupDwell();
    CancelCollectionGroupTabDwell();
    CancelFolderPreviewDragDwell();
    if (dockFolderPopupContainer_) dockFolderPopupContainer_->RestoreLibraryLocationAfterDrag();
    for (const auto& container : containers_)
    {
        if (auto* mapping = dynamic_cast<FolderMapping*>(container.get()))
            mapping->RestoreLibraryLocationAfterDrag();
        else if (auto* group = dynamic_cast<FileGroup*>(container.get()); group && group->RestoreLibraryLocationsAfterDrag())
            InvalidateWidgetControls(*group);
    }
    for (const auto& source : dragSession_.SourceList().entries)
        if (source.retainedItem)
            if (HBITMAP bitmap = source.retainedItem->GetIconBitmap()) EraseD2DIconCacheForBitmap(bitmap);
    DockContainer::FinishFreeOrderForDrag(*this, false);
    dragSession_.End();
    if (hadDrag && nativeWidgets_)
        nativeWidgets_->InvalidateStorageDragPaint();
    SetDesktopStackStorageDrag(false);
    if (!releasingFileSources_.empty())
        FinishFileRemovalVisibility(std::exchange(releasingFileSources_, {}), {});
    for (const auto& request : pendingLandingCaches_)
        if (request.visualId) InvalidateFileDropVisual(request, true);
    ResetDockRunningDrag();
    dragIconsOnly_ = false;
    ClearPopupDragTarget();
    presentedDragFeedbackRevision_ = 0;
    presentedGridOutsidePopup_ = false;
    presentedDragNavHoverSide_ = 0;
    HideDragPreviewWindow();
    const bool hadPreviewSurface = !!dragPreviewDcompSurface_;
    ResetDragPreviewCompositionResources();
    if (hadPreviewSurface) CommitCompositionAnimationFrame();
    ClearDockFolderPopupDragSourceSnapshot();
    dragRenderCache_.Reset();
    // 清除拖放预览缓存
    cachedDropPreview_ = {};
    cachedDropPreviewPoint_ = { -1, -1 };
    cachedDropPreviewTarget_ = nullptr;
    cachedDropPreviewSlot_ = nullptr;
    if (hadDrag)
    {
        RestoreDesktopIconsAfterDrag();
        for (const auto& id : NativeCollectionDragPresentationOwners(containers_))
            (void)QueueDesktopWidgetComposition(id);
    }
    RestoreDesktopAfterDockDrag();
    QueueDragPageCleanup();
    if (!publishDragResult) return;
    // Publish the committed Dock geometry/pixels after all source wrappers
    // have been released, including drops outside every Dock host window.
    if (generalSettings_.dockEnabled)
        UpdateFloatingDockWindowBounds(true);
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::ClearDockPressedState()
{
    dockPressedEntry_ = static_cast<size_t>(-1);
    dockPressedFrequentItem_ = static_cast<size_t>(-1);
    dockPressedRunningAppKey_.clear();
    dockPressedMiddleClickEntry_.reset();
    dockPressedWindowAction_ =
        snowdesktop::dock_window_rules::DockClickAction::None;
    dockPressedTargetWindow_ = nullptr;
    dockPressedTitleWindow_ = nullptr;
    dockPressedContainer_ = nullptr;
    dockPressedVisualBounds_ = {};
    dockPressedRunningIconSize_ = 0;
    dockPressedClosedCollectionPopup_ = false;
}

bool DesktopApp::HasCancelablePointerPressState() const
{
    return usageGuidePressedButton_ != 0 || mouseDown_ || mouseDownHit_ != nullptr ||
        dragSession_.IsActive() ||
        dockPressedEntry_ != static_cast<size_t>(-1) ||
        dockPressedFrequentItem_ != static_cast<size_t>(-1) ||
        !dockPressedRunningAppKey_.empty() ||
        dockPressedWindowAction_ !=
            snowdesktop::dock_window_rules::DockClickAction::None ||
        dockPressedTargetWindow_ != nullptr ||
        dockPressedContainer_ != nullptr ||
        dockPressedClosedCollectionPopup_ ||
        pendingWidgetButtonAction_ != WidgetHit::None ||
        marqueeActive_ ||
        widgetAction_ != WidgetAction::None ||
        middleButtonWidgetMove_ ||
        detailColumnResizeActive_ ||
        widgetScrollbarDragging_ ||
        popupScrollbarDragging_ ||
        luaWidgetPanelMouseDown_ ||
        popupMouseDownItem_ != nullptr;
}

bool DesktopApp::IsOwnedPointerCaptureWindow(HWND window) const
{
    return window &&
        (window == hwnd_ ||
         IsPersistentDockHostWindow(window) ||
         (nativeWidgets_ && nativeWidgets_->Owns(window)) ||
         window == floatingPopupHwnd_);
}

bool DesktopApp::CanCancelPointerPressAfterCaptureLoss() const
{
    const bool retainedDropCommit =
        dragSession_.HasContext() &&
        !dragSession_.IsActive();
    return expectedCaptureReleaseDepth_ == 0 &&
        !dragDropController_.IsTransportActive() &&
        !retainedDropCommit &&
        (HasCancelablePointerPressState() || !barWidgetPointer_.id.empty());
}

void DesktopApp::CancelPointerPressWithoutCaptureRelease()
{
    const bool cancelBarWidgetDrag = barWidgetPointer_.dragging;
    SetNativeWidgetDropPreview();
    const bool revealedBarWidgets = StopBarWidgetRevealTracking();
    SetBarWidgetDesktopDropPreview({});
    PreviewDockStackMemberRemoval(nullptr);
    barWidgetPointer_ = {};
    if (cancelBarWidgetDrag)
    {
        SetBarWidgetDropTarget({});
        HideDragHintWindow();
        if (revealedBarWidgets) RefreshBarWidgetPresentation();
    }
    desktopCollectionOpenPressHandled_ = false;
    luaDesktopContentPressed_ = false;
    const bool inlinePreviewMarquee = folderPreview_ && folderPreview_->inlineBounds &&
        marqueeActive_ && marqueeDockFolderPopup_;
    luaPanelOutsidePressGeneration_ = 0;
    rightButtonItemDrag_ = false;
    if (auto* view = GetCategorizedPopupView())
    {
        view->EndCategoryTabDrag(false);
        view->EndSearchPointerSelection();
    }
    CancelRenameClick();
    usageGuidePressedButton_ = 0;
    usageGuidePlacement_.EndDrag();
    const bool layoutNeedsSave =
        widgetScrollbarDragging_ ||
        detailColumnResizeActive_;
    const bool commitDockFolderPopupResize =
        detailColumnResizeActive_ &&
        detailColumnResizePopup_ &&
        dockFolderPopupOpen_;
    const bool dockItemPressed = dockPressedContainer_ &&
        (dockPressedEntry_ != static_cast<size_t>(-1) ||
         dockPressedFrequentItem_ != static_cast<size_t>(-1) ||
         !dockPressedRunningAppKey_.empty());
    Item* const pressedDockItem =
        dockItemPressed ? mouseDownHit_ : nullptr;
    HideDragHintWindow();
    SetPageNavHotEdgeHover(0);
    navAutoFlipDir_ = 0;
    navAutoFlipTick_ = 0;
    ResetDockHandoffDwell();
    ResetCompactCollectionHandoffDwell();
    CancelCollectionPopupDwell();
    CancelCollectionGroupTabDwell();
    mouseDown_ = false;
    mouseDownHit_ = nullptr;
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    pendingCtrlToggleDesktopIndex_ =
        static_cast<size_t>(-1);
    pendingCtrlToggleWidgetIndex_ =
        static_cast<size_t>(-1);
    pendingCtrlToggleWidgetItem_ = nullptr;
    pendingWidgetButtonAction_ = WidgetHit::None;
    if (pressedDockItem)
        pressedDockItem->SetSelected(false);
    ClearDockPressedState();
    marqueeActive_ = false;
    marqueeWidgetIndex_ = static_cast<size_t>(-1);
    marqueeDockFolderPopup_ = false;
    for (auto& container : containers_)
    {
        if (auto* categorized = dynamic_cast<ScrollingItemWidget*>(container.get()))
            categorized->EndCategoryTabDrag(false);
        if (auto* searchable =
                dynamic_cast<ScrollingItemWidget*>(container.get());
            searchable && searchable->IsSearchPointerSelecting())
        {
            searchable->EndSearchPointerSelection();
        }
    }
    widgetAction_ = WidgetAction::None;
    if (std::exchange(barWidgetDesktopPreview_, false))
    {
        SetBarWidgetDropTarget({});
        if (revealedBarWidgets) RefreshBarWidgetPresentation();
    }
    luaStackMemberDrag_.Reset();
    SetDesktopStackStorageDrag(false);
    RefreshDesktopStackStorageProjection();
    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
    middleButtonWidgetMove_ = false;
    detailColumnResizeActive_ = false;
    detailColumnResizePopup_ = false;
    detailColumnResizeColumn_ =
        snowdesktop::list_detail_rules::Column::None;
    detailColumnResizeHeaderLeft_ = 0;
    detailColumnResizeHeaderWidth_ = 1;
    widgetScrollbarDragging_ = false;
    widgetScrollbarDragContainer_ = nullptr;
    popupScrollbarDragging_ = false;
    luaWidgetPanelMouseDown_ = false;
    widgetDockTarget_ = false;
    widgetDockTargetContainer_ = nullptr;
    widgetDockInsertIndex_ = 0;
    widgetCollectionGroupTargetIndex_ =
        static_cast<size_t>(-1);
    widgetCollectionGroupInsertIndex_ =
        static_cast<size_t>(-1);
    widgetPairTargetIndex_ = static_cast<size_t>(-1);
    widgetPairAction_ = snowdesktop::widget_pair_drop::Action::None;
    KillTimer(hwnd_, kNativeDragHoverRecoveryTimerId);
    if (dragSession_.IsActive())
        EndDragSession();
    else if (cancelBarWidgetDrag)
        RestoreDesktopAfterBarWidgetDrag();
    else if (!dragSession_.HasContext())
        RestoreDesktopIconsAfterDrag();
    QueueDragPageCleanup();
    // End the session before destroying popup-owned Item/Slot wrappers that
    // may still be referenced by its source or target lists.
    ClearPopupMouseDownItem();
    dockFolderPopupDragItems_.clear();
    dockFolderPopupMarqueeInitialSelection_.clear();
    if (widgetEngine_)
        widgetEngine_->CancelInteractionPointerPress();
    if (commitDockFolderPopupResize && folderPreview_)
        CommitFolderPreviewDisplaySettings();
    else if (commitDockFolderPopupResize)
        CommitDockFolderPopupStateToSource();
    else if (layoutNeedsSave)
        RequestLayoutSave();
    InvalidateDragStaticScene();
    if (hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, FALSE);
    InvalidateFloatingDockWindow();
    InvalidateFloatingPopupWindow();
    if (inlinePreviewMarquee && folderPreview_)
        (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
}

void DesktopApp::ReleaseCapturePreservingPointerState()
{
    ++expectedCaptureReleaseDepth_;
    snowdesktop::private_pointer::ReleasePointerCapture();
    --expectedCaptureReleaseDepth_;
}

void DesktopApp::CancelActiveItemDrag()
{
    CancelPointerPressWithoutCaptureRelease();
    snowdesktop::private_pointer::ReleasePointerCapture();
}

void DesktopApp::CommitDragVisualEndBeforeShellOperation()
{
    HideDragPreviewWindow();
    dragRenderCache_.Reset();
    // A completed drop can change membership and geometry beyond the pointer.
    // Publish the entire settled scene before handing the operation to Shell.
    UpdateWidgetHoverExpansion(lastMousePoint_);
    desktopBackdropFullCollectionPending_ = true;
    if (hwnd_ && IsWindow(hwnd_))
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (!compositionPaintInProgress_)
            UpdateWindow(hwnd_);
    }
    InvalidateFloatingDockWindow(true);
    InvalidateFloatingPopupWindow(true);
    FlushPendingCompositionCommit();
}

/**
 * @brief 显示设置窗口
 */
