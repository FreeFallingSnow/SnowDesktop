#include "app/app.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/input/grid_preview_shortcut.h"
#include "dock/dock_window_transition.h"
#include "layout/collection_popup_layout.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "layout/popup_drag_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "foreground_paint_region.h"
#include "diagnostics/performance_trace.h"
#include "app/layout/grid_geometry.h"
#include "layout/item_render_layer_rules.h"
#include "layout/grid_occupancy.h"
#include "drag_drop/drag_visual_rules.h"
#include "icons/large_icon_render_rules.h"
#include "icons/large_icon_renderer.h"
#include "icons/large_icon_shape_geometry.h"
#include "ui/render/placement_preview.h"
#include "widget/view/widget_composition_layer_rules.h"
#include "widget/runtime/widget_visibility_rules.h"
#include "widget/runtime/widget_item_layout.h"
#include "widgets/collection_group_rules.h"
#include "drag_drop/desktop_widget_icon_drop_rules.h"

#include <algorithm>
#include <cmath>

// Desktop scene composition: static cache, dynamic overlays and frame orchestration.

bool DesktopApp::ShouldRevealWidgetContents(const DesktopWidget& widget,
    size_t widgetIndex, bool pointerInside, bool additionalRetention) const
{
    const bool popupOpen = (widgetIndex < widgets_.size() && widgetIndex == popupWidgetIndex_) ||
        (dockFolderPopupOpen_ && !dockFolderPopupMappingWidgetId_.empty() &&
            dockFolderPopupMappingWidgetId_ == widget.id && IsCollectionPopupHostedByFloatingWindow());
    const bool interactionRetained = additionalRetention || popupOpen ||
        (!interactionPinnedWidgetId_.empty() && interactionPinnedWidgetId_ == widget.id) ||
        RetainsInlineFolderPreview(widget) ||
        snowdesktop::widget_visibility_rules::ShouldRetainForKeyboardNavigation(
            keyboardNavVisualFocus_, keyboardNavInsideWidget_, keyboardNavWidgetIndex_, widgetIndex);
    return snowdesktop::widget_visibility_rules::ShouldRenderWidget(
        true, dragSession_.HasContext(), dragDropController_.IsExternalDragActive(),
        WidgetPlacementDragActive(),
        widget.selected, false, interactionRetained, pointerInside) ||
        HasSelectedFilesInWidget(widgetIndex);
}

bool DesktopApp::IsWidgetPrivacyActive(
    const DesktopWidget& widget, const RECT& frame, POINT pointer) const
{
    if (!widget.privacyMode) return false;
    const bool pointerInside = (snowdesktop::touch_input::CanHover() || snowdesktop::private_pointer::Active()) &&
        PtInRect(&frame, pointer) != FALSE;
    if (&widget == &dockFolderPopupWidget_ && folderPreview_)
    {
        const auto& ownerId = folderPreview_->hostWidgetId.empty()
            ? folderPreview_->sourceWidgetId : folderPreview_->hostWidgetId;
        const auto ownerIndex = FindWidgetIndexById(ownerId);
        const auto& owner = ownerIndex < widgets_.size() ? widgets_[ownerIndex] : widget;
        const bool previewRetained = folderPreview_->keyboardFocused ||
            std::ranges::any_of(widget.folderEntries, [](const auto& entry) { return entry.selected; });
        return !ShouldRevealWidgetContents(owner, ownerIndex, pointerInside, previewRetained);
    }
    if (widget.type == DesktopWidgetType::FileCategories || widget.type == DesktopWidgetType::FolderMapping)
    {
        const auto groupIndex = FindFileGroupIndexForChild(widget.id);
        if (groupIndex < widgets_.size())
            return !ShouldRevealWidgetContents(widgets_[groupIndex], groupIndex, pointerInside);
    }
    return !ShouldRevealWidgetContents(widget, FindWidgetIndexById(widget.id), pointerInside);
}

void DesktopApp::DrawStaticBackground(
    ID2D1DeviceContext* ctx,
    const RECT* updateRect,
    bool hiddenMode)
{
    snowdesktop::performance::Scope performanceScope("desktop", "background");
    UpdateLargeIconHover();
    // Reconcile retained hover after menus, keyboard focus or capture end,
    // even when those transitions do not deliver another mouse-move sample.
    if (!gameMode_.active) UpdateWidgetHoverExpansion(lastMousePoint_);
    auto intersectsUpdate =
        [&](RECT bounds, int overdraw = 0) {
        if (!updateRect)
            return true;
        if (overdraw > 0)
            InflateRect(
                &bounds, overdraw, overdraw);
        RECT intersection{};
        return IntersectRect(
            &intersection,
            &bounds,
            updateRect) != FALSE;
    };

    const bool suppressDesktopWidgetTargets = SuppressDesktopWidgetDragTargets();
    const POINT interactionMousePoint = lastMousePoint_;
    const bool collectionOccludesPointer = IsPointOccludedByOpenPopup(interactionMousePoint);
    const bool luaPanelOccludesPointer = IsPointOccludedByLuaWidgetPanel(interactionMousePoint);
    const bool maskDesktopPointer = suppressDesktopWidgetTargets ||
        collectionOccludesPointer || luaPanelOccludesPointer;
    // 弹窗内的指针位置留给弹窗绘制悬停反馈，桌面底层视为指针已移出。
    if (maskDesktopPointer)
        lastMousePoint_ = { LONG_MIN, LONG_MIN };

    // Desktop icons
    const bool mouseOverWidget = IsPointOverWidgetChrome(lastMousePoint_);
    {
        struct ForegroundTitle
        {
            DesktopIcon* icon = nullptr;
            RECT bounds{};
        };
        std::vector<ForegroundTitle>
            foregroundTitles;
        const bool desktopMarqueeActive =
            marqueeActive_ &&
            !marqueeDockFolderPopup_ &&
            marqueeWidgetIndex_ >= widgets_.size();
        for (auto& ooItem : items_oo_)
        {
            auto* icon = dynamic_cast<DesktopIcon*>(ooItem.get());
            if (!icon) continue;
            DesktopItem* di = icon->GetDesktopItem();
            if (!di || IsRectEmptyRect(di->bounds)) continue;
            if (IsPendingMovedFile(di->parsingName, di->layoutKey)) continue;
            if (!fileDropDrag_.page.empty() && fileDropDrag_.HidesOutput(di->layoutKey)) continue;
            if (hiddenMode && !IsRetainedLargeIcon(*di)) continue;
            if (di->largeIcon && !IsLargeIconVisible(*di, lastMousePoint_, hiddenMode)) continue;
            if (dragSession_.IsActive() && !dragSession_.Items().empty() &&
                dragSession_.IsMoveAction() && di->selected)
                continue;

            // A widget move updates only the foreground after the initial
            // paint. Don't bake a transient icon hover into the background.
            const bool hovered = (widgetAction_ != WidgetAction::Move || di->largeIcon) &&
                !desktopMarqueeActive && !mouseOverWidget &&
                PtInRect(&di->bounds, lastMousePoint_) != FALSE;
            const bool selected = di->selected && !desktopMarqueeActive;
            const auto titleLayers =
                snowdesktop::item_render_layer_rules::
                    ResolveTitleLayerPlan(selected);
            if (titleLayers.drawInForeground && !di->largeIcon)
            {
                foregroundTitles.push_back(
                    { icon, di->bounds });
            }
            if (updateRect && di->largeIcon)
            {
                const auto& config = EffectiveLargeIconConfig(*di);
                const auto runtime = largeIconRuntime_.find(di->layoutKey);
                const auto* motion = config.effect == 1 && runtime != largeIconRuntime_.end()
                    ? &runtime->second.motion : nullptr;
                const RECT paintBounds = snowdesktop::large_icon_renderer::PaintBounds(
                    GetLargeIconFrameRect(*di), config, motion ? motion->tiltX : 0.f, motion ? motion->tiltY : 0.f);
                if (!intersectsUpdate(paintBounds)) continue;
            }
            else if (!intersectsUpdate(di->bounds, 8))
                continue;
            int state = selected ? 2 : (hovered ? 1 : 0);
            snowdesktop::SystemIconPlaceholderDemand::Paint placeholderPaint(systemIconDemand_,
                snowdesktop::SystemIconPlaceholderDemand::Host::DesktopItem, di, di->layoutKey, iconLoadSerial_);
            icon->Draw(
                ctx, di->bounds, state,
                false,
                titleLayers.drawWithItem);
        }

        // Expanded selected titles may cross into lower grid cells. Draw them
        // only after every desktop icon so later cells cannot cover the text.
        for (const auto& title : foregroundTitles)
        {
            title.icon->DrawTitle(
                ctx, title.bounds, true);
        }
    }

    // Widgets
    const bool fadeOnHover = DesktopWidgetHoverFadeEnabled() &&
        !dragSession_.HasContext() && !dragDropController_.IsExternalDragActive() &&
        widgetAction_ == WidgetAction::None;
    const bool draggingDesktopContent = dragSession_.IsActive() ||
        dragDropController_.IsExternalDragActive() || widgetAction_ == WidgetAction::Move || barWidgetPointer_.dragging;
    const bool stackIndicatorVisible = IsLuaStackIndicatorVisible();
    const size_t luaPopupIndex = luaWidgetPanelRequest_.widgetId.empty()
        ? widgets_.size() : FindWidgetIndexById(luaWidgetPanelRequest_.widgetId);
    const auto* luaPopupOwner = luaPopupIndex < widgets_.size()
        ? &ResolveLuaWidgetFrameOwner(widgets_[luaPopupIndex]) : nullptr;
    for (size_t widgetIndex = 0;
         widgetIndex < widgets_.size();
         ++widgetIndex)
    {
        auto& widgetData = widgets_[widgetIndex];
        if (widgetData.barPlacement.Native()) continue;
        const auto stackOwner = SupportsStorageRenderer(widgetData.type)
            ? snowdesktop::lua_stack::Owner(widgets_, widgetData.id) : widgets_.size();
        const auto& surfaceOwner = stackOwner < widgets_.size() ? widgets_[stackOwner] : widgetData;
        const auto* stackMember = ResolveDesktopStackMember(widgetData);
        const bool storageOwnsSurface = stackMember && SupportsStorageRenderer(stackMember->type);
        const bool presentsStackStorage = stackOwner < widgets_.size() && !IsRectEmpty(&widgetData.bounds);
        const bool hasDesktopBounds =
            !IsRectEmptyRect(widgetData.bounds);
        // Dock-exclusive and grouped collections deliberately keep an empty
        // desktop rectangle while retaining a runtime WidgetContainer for
        // popup interaction. Never let an empty rectangle reach widget
        // drawing: rounded geometry APIs can turn it into a visible 1x1
        // artifact at the desktop origin.
        const RECT widgetFrame =
            GetStandaloneWidgetFrameRect(widgetData);
        bool interactionVisible = true;
        if (surfaceOwner.ViewHoverOnly())
        {
            const bool rollAnimating = IsWidgetHoverExpansionAnimating(widgetData);
            const bool additionalRetention = &widgetData == luaPopupOwner ||
                (stackIndicatorVisible && luaStackIndicator_.stackId == surfaceOwner.id) ||
                (presentsStackStorage && (surfaceOwner.selected || revealDesktopStackStorage_)) ||
                (rollAnimating && !fadeOnHover);
            const RECT hoverFrame = rollAnimating && fadeOnHover
                ? GetExpandedWidgetFrameRect(widgetData)
                : GetDesktopWidgetHoverFrameRect(widgetData, widgetFrame);
            const bool pointerInHoverFrame = !suppressDesktopWidgetTargets && !luaPanelOccludesPointer &&
                (!collectionOccludesPointer || GetInlineFolderPreviewData(widgetData)) &&
                (snowdesktop::touch_input::CanHover() || snowdesktop::private_pointer::Active()) &&
                PtInRect(&hoverFrame, interactionMousePoint) != FALSE;
            interactionVisible = ShouldRevealWidgetContents(
                widgetData, widgetIndex, pointerInHoverFrame, additionalRetention);
        }
        const bool surfaceAvailable =
            !desktopPassthroughActive_ && !storageOwnsSurface &&
            !(widgetData.type == DesktopWidgetType::Guide &&
                (draggingDesktopContent || temporaryDragPageGuides_.contains(widgetData.id))) &&
            snowdesktop::widget_visibility_rules::IsDesktopSurfaceVisible(
                hiddenMode, surfaceOwner.keepWhenDesktopHidden,
                hasDesktopBounds, true);
        const bool desktopSurfaceVisible = surfaceAvailable && interactionVisible && !gameMode_.active;
        const bool pageUnavailable =
            !widgetData.gridCell.pageId.empty() &&
            FindGridPage(gridPages_, widgetData.gridCell.pageId) == nullptr;
        const bool keepTopologyHiddenPageRuntimeActive = !gameMode_.active &&
            snowdesktop::widget_visibility_rules::
                ShouldKeepTopologyHiddenPageRuntimeActive(
                    hiddenMode, desktopSurfaceVisible, pageUnavailable,
                    displayTopologyHiddenPageIds_.contains(
                        widgetData.gridCell.pageId));
        // Runtime visibility is semantic state, not a paint-frequency signal.
        // Synchronize it before dirty-region culling because DirectComposition
        // may retain a visible widget without asking the host to redraw it.
        if (widgetEngine_ && widgetData.HasLuaRenderer() &&
            (widgetData.HasCollectionRenderer() || !IsGroupedWidget(widgetData)))
        {
            const auto& id = widgetData.HasCollectionRenderer() ? widgetData.collectionRendererId : widgetData.id;
            if (!widgetData.barPlacement.OnBar())
                widgetEngine_->SetWidgetSamplingPaused(id, gameMode_.active);
            widgetEngine_->SetWidgetDesktopVisible(id, desktopSurfaceVisible,
                keepTopologyHiddenPageRuntimeActive);
        }
        else if (widgetEngine_ && widgetData.type == DesktopWidgetType::LuaStack &&
            !widgetData.barPlacement.ReplacesDesktop())
        {
            // A Dock stack may reference the same instance as a desktop card.
            // SyncBarWidgetRuntime hides Dock-only members. Only the desktop
            // stack owns its members' desktop visibility and image demand.
            const auto* active = ResolveLuaWidgetContent(&widgetData);
            const std::wstring activeId = active ? active->id : L"";
            const auto members = widgetData.childWidgetIds;
            for (const auto& id : members)
                widgetEngine_->SetWidgetDesktopVisible(id,
                    id == activeId && desktopSurfaceVisible,
                    id == activeId && keepTopologyHiddenPageRuntimeActive);
        }
        if (gameMode_.active)
        {
            SetDesktopWidgetCompositionVisible(widgetData.id, false, widgetFrame);
            continue;
        }
        const bool isPreviewSource =
            mouseDownWidgetIndex_ < widgets_.size() &&
            &surfaceOwner == &widgets_[mouseDownWidgetIndex_];
        const bool previewSourceHidden =
            !(isPreviewSource && luaStackMemberDrag_.Armed()) &&
            snowdesktop::widget_visibility_rules::
                ShouldHideWidgetPreviewSource(
                    widgetAction_ == WidgetAction::Move,
                    widgetAction_ == WidgetAction::Resize,
                    isPreviewSource);
        const bool iconEntranceDragged = dragSession_.IsActive() &&
            std::any_of(dragSession_.SourceList().entries.begin(),
                dragSession_.SourceList().entries.end(), [&](const DragSourceEntry& entry) {
                    return entry.desktopWidgetIcon && entry.widgetId == widgetData.id;
                });
        const bool canPresentWidget =
            snowdesktop::widget_composition_layer_rules::
                ShouldPresentWidgetSurface(
                    surfaceAvailable, previewSourceHidden || iconEntranceDragged);
        const bool wantsWidgetSurface = canPresentWidget && interactionVisible;
        const bool presentWidgetSurface = SyncDesktopWidgetPresentationVisibility(
            widgetData, widgetFrame, wantsWidgetSurface,
            canPresentWidget && fadeOnHover && surfaceOwner.ViewHoverOnly());
        if (presentWidgetSurface && (presentsStackStorage || !IsGroupedWidget(widgetData)) &&
            SyncDesktopWidgetOcclusion(widgetData, widgetFrame))
            continue;
        if (!wantsWidgetSurface)
            continue;

        // A standalone widget is never painted into the root surface. Create
        // a missing child even when the current root dirty rectangle is
        // elsewhere; existing children redraw only when their own bounds are
        // dirty. Any failure is recovered as one composition transaction.
        if (!HasDesktopWidgetComposition(widgetData.id) ||
            intersectsUpdate(widgetFrame, 2))
        {
            (void)QueueDesktopWidgetComposition(widgetData.id, std::nullopt, WidgetCompositionRequest::Present);
        }
    }

    if (gameMode_.active)
    {
        const int contentTheme = CurrentPersonalization().contentTheme;
        for (const auto& page : gridPages_)
            if (!IsRectEmpty(&page.bounds) && intersectsUpdate(page.bounds))
                DrawGameModeMask(ctx, page.bounds, page.dpiX, contentTheme, true);
    }

    if (maskDesktopPointer)
        lastMousePoint_ = interactionMousePoint;
}

void DesktopApp::DrawDesktopForeground(
    ID2D1DeviceContext* ctx,
    bool hiddenMode,
    const RECT* updateRect)
{
    snowdesktop::performance::Scope performanceScope("dock", "desktop.foreground");
    if (!hiddenMode && generalSettings_.gridPreviewHotkeyEnabled &&
        snowdesktop::grid_preview_shortcut::IsActive(hwnd_))
    {
        using namespace snowdesktop::grid_occupancy;
        Slots occupied;
        for (const auto& item : items_)
            if (!item.name.empty() && FindGridPage(gridPages_, item.gridCell.pageId) &&
                !IsItemInAnyWidget(item))
                Mark(occupied, item.gridCell, item.gridSpan);
        for (const auto& widget : widgets_)
            if (FindGridPage(gridPages_, widget.gridCell.pageId) &&
                !IsGroupedWidget(widget) && !IsDockExclusiveWidgetId(widget.id))
                MarkWidget(occupied, widget);

        ComPtr<ID2D1SolidColorBrush> fill;
        ComPtr<ID2D1SolidColorBrush> border;
        const bool brushesReady = SUCCEEDED(ctx->CreateSolidColorBrush(
            D2D1::ColorF(0x000000, 0.16f), &fill)) &&
            SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0xffffff, 0.65f), &border));
        for (const auto& page : gridPages_)
        {
            if (!brushesReady) break;
            if (!snowdesktop::foreground_paint_region::Intersects(updateRect, page.workArea)) continue;
            constexpr float kPreviewRadiusDip = 6.0f;
            const float pageRadius = kPreviewRadiusDip * static_cast<float>(page.dpiX) /
                USER_DEFAULT_SCREEN_DPI;
            GridCell cell{page.id, 0, 0};
            for (cell.column = 0; cell.column < page.columns; ++cell.column)
            {
                for (cell.row = 0; cell.row < page.rows; ++cell.row)
                {
                    if (Occupied(occupied, cell, {})) continue;
                    RECT bounds = GetGridRect(gridPages_, cell);
                    // Inset the strokes so adjacent cells remain distinguishable at zero gap.
                    InflateRect(&bounds, -1, -1);
                    if (IsRectEmpty(&bounds)) continue;
                    if (!snowdesktop::foreground_paint_region::Intersects(updateRect, bounds, 1)) continue;
                    const float radius = std::min(pageRadius, 0.25f *
                        static_cast<float>(std::min(bounds.right - bounds.left, bounds.bottom - bounds.top)));
                    const auto rounded = D2D1::RoundedRect(ToD2DRect(bounds), radius, radius);
                    ctx->FillRoundedRectangle(rounded, fill.Get());
                    ctx->DrawRoundedRectangle(rounded, border.Get());
                }
            }
        }
    }
    for (const auto& container : containers_)
    {
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock ||
            (hiddenMode && !dock->MonitorLayout().keepWhenDesktopHidden) ||
            IsDockHostedByPersistentHost(dock))
        {
            continue;
        }
        if (updateRect && !dock->IsMagnificationAnimating())
        {
            // Keep focused/animating Docks on their original reconciliation
            // order; the culling discovery below is only for resting owners.
            const RECT focus = dock->CapturePresentationState().focusRect;
            // Icon attention dots can extend outside the icon's nominal frame.
            // Half the Dock thickness conservatively covers their configurable
            // size/offset at every Dock scale, in addition to launch/hover bounds.
            const RECT dockBounds = dock->GetBounds();
            const int overdraw = static_cast<int>(std::max<LONG>(8,
                std::min(dockBounds.right - dockBounds.left,
                    dockBounds.bottom - dockBounds.top) / 2));
            const RECT visual = dock->GetAnimationVisualBounds();
            RECT pointerEnvelope = visual;
            InflateRect(&pointerEnvelope, overdraw, overdraw);
            if (IsRectEmpty(&focus) && !PtInRect(&pointerEnvelope, lastMousePoint_) &&
                !snowdesktop::foreground_paint_region::Intersects(updateRect, visual, overdraw))
            {
                const RECT panel = dock->GetVisualIslandBounds(lastMousePoint_);
                if (!snowdesktop::foreground_paint_region::Intersects(updateRect, panel, overdraw))
                {
                    // Reconcile the same stable owner/material as DrawChrome.
                    // AddPanel restores a missing target, while retaining only by
                    // rectangle could keep a retired Container's glass owner.
                    if (!dock->SharesStatusBarAppearance())
                    {
                        const auto appearance = CurrentDockAppearance(dock->GetMonitor());
                        if (appearance.glassEnabled)
                            (void)desktopBackdropCompositor_.AddPanel(panel,
                                dock->MonitorLayout().edgeAttached && !dock->MonitorLayout().edgeCentered ? 0.0f : appearance.cornerRadius,
                                appearance.glassBlurRadius, reinterpret_cast<std::uintptr_t>(dock), true);
                    }
                    continue;
                }
            }
        }
        dock->DrawChrome(ctx, lastMousePoint_);
        dock->DrawContents(ctx);
    }

    DrawDynamicOverlays(ctx, hiddenMode, updateRect);
    DrawLargeIconInteractionOverlay(ctx, updateRect);
    DrawUsageGuideHintOverlay(ctx, updateRect);
    // Independent Dock content and backdrop HWNDs must expose the guide's
    // desktop hit area as well as its pixels. Native menus stay above both.
    for (const auto& host : persistentDockHosts_)
        if (host && !EqualRect(&host->guideOcclusionRect, &usageGuideFrame_))
            UpdateFloatingDockWindowBounds(*host, false, true);
    if (dockWindowTransition_ && dockWindowTransition_->GetPresentationWindow())
        dockWindowTransition_->RefreshOcclusion();
}

// ── Dynamic overlays (drag preview, dragged items, marquee, nav) ──

void DesktopApp::DrawDynamicOverlays(
    ID2D1DeviceContext* ctx,
    bool hiddenMode,
    const RECT* updateRect,
    snowdesktop::CollectionPopupIconMaterials::PaintResult* popupIcons)
{
    snowdesktop::performance::Scope performanceScope("desktop", "overlays");
    auto beginPopupAnimationTransform =
        [&](const RECT& popup,
            D2D1_MATRIX_3X2_F& previousTransform) {
        const auto animation =
            popupAnimation_.GetVisual();
        if (!animation.visible ||
            animation.progress >= 1.0f)
            return false;

        ctx->GetTransform(&previousTransform);
        D2D1_POINT_2F origin =
            D2D1::Point2F(
                static_cast<float>(
                    popup.left + popup.right) * 0.5f,
                static_cast<float>(
                    popup.top + popup.bottom) * 0.5f);
        if (popupHasAnchor_)
        {
            origin.x = std::clamp(
                static_cast<float>(
                    popupAnchorPoint_.x),
                static_cast<float>(popup.left),
                static_cast<float>(popup.right));
            origin.y = std::clamp(
                static_cast<float>(
                    popupAnchorPoint_.y),
                static_cast<float>(popup.top),
                static_cast<float>(popup.bottom));
        }
        ctx->SetTransform(
            D2D1::Matrix3x2F::Scale(
                animation.scale,
                animation.scale,
                origin) *
            previousTransform);
        return true;
    };
    auto endPopupAnimationTransform =
        [&](bool applied,
            const D2D1_MATRIX_3X2_F&
                previousTransform) {
        if (!applied)
            return;
        ctx->SetTransform(previousTransform);
    };
    auto dockPreviewBelongsToCurrentSurface =
        [&](const DockContainer* targetDock) {
        const bool targetHostedByDockHost =
            targetDock && IsDockHostedByPersistentHost(targetDock);
        const bool targetIsCurrentDock =
            targetHostedByDockHost &&
            (!renderingFloatingDock_ ||
                (renderingPersistentDockHost_ &&
                    targetDock == renderingPersistentDockHost_->container));
        // Drawing hosted Dock guidance on the desktop as well leaves a
        // duplicate under the glass, where it is sampled into a blue halo.
        return snowdesktop::drag_visual_rules::
            DropPreviewBelongsToRenderSurface(
                renderingFloatingDock_, targetHostedByDockHost,
                targetIsCurrentDock);
    };

    // Both handle drags and Dock item drags share the pair target overlay.
    const bool pairActive = (widgetAction_ == WidgetAction::Move || dragSession_.IsActive()) &&
        widgetPairAction_ != snowdesktop::widget_pair_drop::Action::None &&
        widgetPairTargetIndex_ < widgets_.size();
    const auto barSource = barWidgetDesktopDropCell_ ? FindWidgetIndexById(barWidgetPointer_.DesktopDraggedId()) : widgets_.size();
    const DesktopWidget* barFrameOwner = barSource < widgets_.size() ? &widgets_[barSource] : nullptr;
    if (barFrameOwner && barFrameOwner->barPlacement.shortcut)
        barFrameOwner = &ResolveLuaWidgetFrameOwner(*barFrameOwner);
    const auto barDesktopSpan = barFrameOwner ? ResolveBarWidgetDesktopSpan(*barFrameOwner,
        FindGridPage(gridPages_, barWidgetDesktopDropCell_->pageId)) : std::nullopt;
    const bool barDesktopDrop = barDesktopSpan.has_value();
    const auto barStackTargetIndex = barWidgetDesktopStackTarget_.empty()
        ? widgets_.size() : FindWidgetIndexById(barWidgetDesktopStackTarget_);
    const bool barStackTarget = barStackTargetIndex < widgets_.size();
    // Widget drag/resize preview
    if (!renderingFloatingPopup_ && !barWidgetDrop_ &&
        (barDesktopDrop || barStackTarget || pairActive ||
         (widgetDockTarget_ && !nativeStorageDragId_.empty()) || ((widgetAction_ == WidgetAction::Move ||
         widgetAction_ == WidgetAction::Resize) &&
        mouseDownWidgetIndex_ < widgets_.size())))
    {
        const size_t highlightedTarget = barStackTarget ? barStackTargetIndex : pairActive
            ? widgetPairTargetIndex_ : widgetCollectionGroupTargetIndex_;
        if (barStackTarget || (!barDesktopDrop && (pairActive || (widgetAction_ == WidgetAction::Move &&
            widgetCollectionGroupTargetIndex_ <
                widgets_.size() &&
            (widgets_[widgetCollectionGroupTargetIndex_].type ==
                 DesktopWidgetType::CollectionGroup ||
             widgets_[widgetCollectionGroupTargetIndex_].type ==
                 DesktopWidgetType::FileGroup)))))
        {
            RECT target = GetWidgetPlacementTargetRect(widgets_[highlightedTarget]);
            if (IsRectEmpty(&target)) target = widgets_[highlightedTarget].bounds;
            const float cellScale =
                widgets_[highlightedTarget]
                    .cellScale;
            const int targetPadding =
                ScaleWidgetCu(3.0f, cellScale);
            InflateRect(
                &target, targetPadding, targetPadding);
            const int strokePadding = ScaleWidgetCu(2.5f, cellScale) + 2;
            if (barStackTarget && !renderingFloatingDock_)
            {
                RECT painted = target;
                InflateRect(&painted, strokePadding, strokePadding);
                desktopForegroundTooltipDamage_.Record(painted);
            }
            if (!renderingFloatingDock_ &&
                (barStackTarget || pairActive || widgetCollectionGroupInsertIndex_ == static_cast<size_t>(-1)) &&
                snowdesktop::foreground_paint_region::Intersects(updateRect, target, strokePadding))
                DrawD2DRoundedRectangle(
                ctx, target,
                static_cast<float>(
                    ScaleWidgetCu(10.0f, cellScale)),
                snowdesktop::kWidgetStackPlacementFill,
                snowdesktop::kWidgetStackPlacementStroke,
                static_cast<float>(
                    ScaleWidgetCu(2.5f, cellScale)));
        }
        else if (!barDesktopDrop && widgetDockTarget_)
        {
            if (widgetDockTargetContainer_ &&
                dockPreviewBelongsToCurrentSurface(widgetDockTargetContainer_))
                widgetDockTargetContainer_->DrawInsertionPreview(
                    ctx, widgetDockInsertIndex_);
        }
        else if (!renderingFloatingDock_)
        {
            const GridCell& cell = barDesktopDrop ? *barWidgetDesktopDropCell_ : widgetPreviewCell_;
            const GridSpan span = barDesktopDrop ? *barDesktopSpan : widgetPreviewSpan_;
            const RECT previewBounds = GetGridRect(gridPages_, cell, span);

            bool widgetConflict = false;
            for (size_t i = 0; i < widgets_.size(); ++i)
            {
                if (i == barSource || (i == mouseDownWidgetIndex_ && !luaStackMemberDrag_.Armed())) continue;
                const auto& ow = widgets_[i];
                if (&ow == barFrameOwner || !snowdesktop::grid_occupancy::ReservesCells(ow)) continue;
                if (ow.barPlacement.ReplacesDesktop() || ow.gridCell.pageId != cell.pageId) continue;
                if (cell.column + span.columns <= ow.gridCell.column) continue;
                if (ow.gridCell.column + ow.gridSpan.columns <= cell.column) continue;
                if (cell.row + span.rows <= ow.gridCell.row) continue;
                if (ow.gridCell.row + ow.gridSpan.rows <= cell.row) continue;
                if (!snowdesktop::collection_group_rules::ShouldOccupyDesktopGrid(IsGroupedWidget(ow))) continue;
                widgetConflict = true;
                break;
            }

            const bool ok = !widgetConflict && !cell.pageId.empty();
            const size_t sourceIndex = luaStackMemberDrag_.Armed()
                ? luaStackMemberDrag_.MemberIndex(widgets_) : mouseDownWidgetIndex_;
            const auto* previewSource = barFrameOwner ? barFrameOwner :
                sourceIndex < widgets_.size() ? &widgets_[sourceIndex] : nullptr;
            // A shortcut can borrow its stack's frame without moving the stack.
            const auto* moving = barDesktopDrop ? &widgets_[barSource] :
                widgetAction_ == WidgetAction::Move ? previewSource : nullptr;
            const bool wholeStack = moving && moving->type == DesktopWidgetType::LuaStack;
            const auto* content = ResolveLuaWidgetContent(previewSource);
            snowdesktop::widget_runtime::WidgetOutlineGeometry outline;
            RECT envelope = previewBounds;
            if (widgetEngine_ && content && !IsRectEmpty(&previewBounds))
            {
                DesktopWidget destination;
                destination.gridCell = cell;
                destination.bounds = previewBounds;
                const RECT frame = GetExpandedWidgetFrameRect(destination);
                Microsoft::WRL::ComPtr<ID2D1Factory> factory;
                ctx->GetFactory(&factory);
                outline = widgetEngine_->ResolveWidgetOutline(
                    content->id, factory.Get(), ToD2DRect(frame));
                if (outline.positioned)
                {
                    envelope = UnionCopy(previewBounds, frame);
                    D2D1_RECT_F ink{};
                    if (barDesktopDrop && SUCCEEDED(outline.positioned->GetBounds(nullptr, &ink)) &&
                        ink.left < ink.right && ink.top < ink.bottom)
                        envelope = {static_cast<LONG>(std::floor(ink.left)), static_cast<LONG>(std::floor(ink.top)),
                            static_cast<LONG>(std::ceil(ink.right)), static_cast<LONG>(std::ceil(ink.bottom))};
                }
            }
            if (barDesktopDrop && !IsRectEmpty(&envelope))
            {
                RECT painted = envelope;
                InflateRect(&painted, 4, 4);
                desktopForegroundTooltipDamage_.Record(painted);
            }

            if (snowdesktop::foreground_paint_region::Intersects(updateRect, envelope, 2))
            {
                if (outline.positioned)
                {
                    snowdesktop::DrawPlacementPreview(ctx, outline.positioned.Get(),
                        GetItemLayoutScale(previewBounds), ok, barDesktopDrop ? nullptr : &previewBounds, wholeStack);
                }
                else
                {
                    const auto validColor = [wholeStack](float opacity) {
                        return wholeStack ? D2D1::ColorF(snowdesktop::kWholeStackMoveColor, opacity)
                                          : D2D1::ColorF(0.39f, 0.66f, 1.0f, opacity);
                    };
                    const D2D1::ColorF fill = ok ? validColor(.15f)
                                                : D2D1::ColorF(1.0f, 0.30f, 0.30f, 0.18f);
                    const D2D1::ColorF border = ok ? validColor(.75f)
                                                  : D2D1::ColorF(1.0f, 0.25f, 0.25f, 0.85f);
                    DrawD2DRoundedRectangle(ctx, previewBounds, 8.0f, fill, border, 2.0f);
                }
            }
        }
    }

    // Drop previews are split around the popup draw. Desktop/widget targets
    // belong below foreground popups; only a popup's own target indicator is
    // allowed above its contents.
    auto drawDropPreviewLayer = [&](bool popupLayer) {
        Container* targetContainer =
            dragSession_.TargetContainer();
        Slot* targetSlot =
            dragSession_.TargetSlot();
        HitRegion targetRegion =
            dragSession_.TargetRegion();
        if (!(dragSession_.IsActive() ||
                dragDropController_.IsExternalDragActive()) ||
            !targetContainer ||
            (hiddenMode &&
                !IsRetainedContainer(targetContainer)) ||
            targetRegion == HitRegion::None)
            return;

        if (!popupLayer)
        {
            const auto* targetDock =
                dynamic_cast<const DockContainer*>(
                    targetContainer);
            if (!dockPreviewBelongsToCurrentSurface(targetDock))
            {
                return;
            }
        }

        RECT clipViewport{};
        RECT popupTargetRect{};
        RECT popupContent{};
        float popupInsertionPad = 0.0f;
        auto* wc = dynamic_cast<WidgetContainer*>(targetContainer);
        const DesktopWidget* openPopupWidget =
            GetOpenPopupWidget();
        const bool popupTarget = wc && openPopupWidget &&
            wc->GetWidgetData() == openPopupWidget &&
            IsPointOccludedByOpenPopup(dragSession_.CurrentPoint()) &&
            (wc == GetGroupPopupView() || targetSlot == popupDragTarget_.Get());
        // These popup views draw their feedback with their own content clip
        // and animation. A generic pass would blend the same indicator again.
        if (popupTarget &&
            ((folderPreview_ && targetSlot && dynamic_cast<const ExternalFileItem*>(targetSlot->GetItem())) ||
                wc == GetGroupPopupView() ||
                wc == GetHostedFolderMappingPopupView(GetCollectionPopupRect(*openPopupWidget))))
            return;
        const bool targetUsesPopupLayer =
            snowdesktop::popup_drag_rules::
                ResolveDropPreviewLayer(popupTarget) ==
            snowdesktop::popup_drag_rules::
                DropPreviewLayer::Popup;
        if (targetUsesPopupLayer != popupLayer)
            return;
        const bool collectionAppend = !popupTarget && !targetSlot && targetRegion == HitRegion::SortAfter &&
            dynamic_cast<const Collection*>(wc) && dragDropController_.IsExternalDragActive() &&
            dragDropController_.ExternalSummary().applicationShortcut;
        const bool groupEntryTarget =
            wc &&
            ((wc->GetWidgetData() && snowdesktop::desktop_widget_icon_drop::HasGroupMembers(
                    dragSession_.SourceList(), wc->GetWidgetData()->type,
                    DropActionToMods(dragSession_.Action()))) ||
             (dragSession_.SourceList().
                    hasCollectionGroupEntries &&
                dynamic_cast<CollectionGroup*>(wc)) ||
             (dragSession_.SourceList().SlotPayloadKind() == snowdesktop::slot_contract::DragPayloadKind::CollectionWidget &&
                dynamic_cast<CollectionGroup*>(wc)) ||
             (dragSession_.SourceList().
                    UsesFileGroupSourceInsertion() &&
                dynamic_cast<FileGroup*>(wc)));
        if (wc && !groupEntryTarget && !collectionAppend)
        {
            RECT bodyRect = wc->GetBodyRect();
            if (popupTarget)
            {
                RECT popup =
                    GetCollectionPopupRect(
                        *openPopupWidget);
                popupTargetRect = popup;
                const RECT content =
                    GetCollectionPopupContentRect(popup);
                popupContent = content;
                const auto metrics = GetOpenCollectionPopupLayoutMetrics();
                const bool listMode = UsesCollectionPopupList(*openPopupWidget) && GetCollectionPopupColumnCount(popup) == 1;
                const bool fanMode = UsesCollectionPopupFan(*openPopupWidget);
                // List rows use their own font/spacing-dependent geometry.
                // Both sides of a boundary must meet halfway across that gap.
                popupInsertionPad = folderPreview_ && targetSlot
                    ? GetFolderPreviewInsertionPad(popup, targetSlot->GetIndex(), targetRegion == HitRegion::SortAfter)
                    : UsesCollectionPopupList(*openPopupWidget) && !fanMode
                    ? snowdesktop::widget_item_layout::InsertionBoundaryPad(
                        GetCollectionPopupItemRect(popup, 0),
                        GetCollectionPopupItemRect(popup, 1), !listMode)
                    : static_cast<float>(fanMode ? metrics.gapY : metrics.gapX) * 0.5f;
                const long insertionGutter =
                    static_cast<long>(std::ceil(popupInsertionPad)) + 2;
                clipViewport = (listMode || fanMode)
                    ? snowdesktop::popup_drag_rules::
                        ExpandInsertionClipVertically(
                            content, popup, insertionGutter)
                    : snowdesktop::popup_drag_rules::
                        ExpandInsertionClipHorizontally(
                            content, popup, insertionGutter);
            }
            else
            {
                DesktopWidget* wd = wc->GetWidgetData();
                if (wd && wd->type == DesktopWidgetType::Collection && !wd->scrollContainerMode)
                {
                }
                else
                {
                    clipViewport = wc->GetContentViewportRect();
                    clipViewport.left = bodyRect.left;
                    clipViewport.right = bodyRect.right;
                }
            }
        }
        D2D1_MATRIX_3X2_F
            popupTargetPreviousTransform{};
        const bool popupTargetAnimationApplied =
            popupTarget &&
            beginPopupAnimationTransform(
                popupTargetRect,
                popupTargetPreviousTransform);
        bool clipped = false;
        if (!IsRectEmptyRect(clipViewport))
        {
            ctx->PushAxisAlignedClip(ToD2DRect(clipViewport), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            clipped = true;
        }
        if (targetRegion == HitRegion::Handoff && targetSlot &&
            dynamic_cast<DockContainer*>(targetContainer))
        {
            // Dock targets share the exact hover geometry used by their icons.
            // The generic slot frame remains at the unanimated layout cell.
            targetContainer->DrawDropPreview(ctx, targetSlot, targetRegion);
        }
        else if ((targetRegion == HitRegion::Handoff && targetSlot) || collectionAppend)
        {
            RECT bounds = collectionAppend ? wc->GetFrameRect() : targetSlot->GetBounds();
            float radius = 6.f;
            ComPtr<ID2D1Geometry> largeIconOutline;
            D2D1_MATRIX_3X2_F handoffTransform{};
            ctx->GetTransform(&handoffTransform);
            if (popupTarget && UsesCollectionPopupFan(*openPopupWidget))
            {
                const auto pose = GetCollectionPopupFanItem(popupTargetRect, targetSlot->GetIndex());
                const auto metrics = GetOpenCollectionPopupLayoutMetrics();
                bounds = snowdesktop::collection_popup_layout::FanHandoffBounds(pose, metrics);
                radius *= metrics.scale;
                ctx->SetTransform(D2D1::Matrix3x2F::Rotation(pose.angle,
                    D2D1::Point2F(pose.center.x, pose.center.y)) * handoffTransform);
            }
            else if (dynamic_cast<DesktopGrid*>(targetContainer))
            {
                // The pointer may be in a covered cell whose Slot is empty.
                // Resolve the same actual item used by Shell handoff hit testing.
                const auto* icon = HitTestIcon(dragSession_.CurrentPoint());
                const auto* item = icon ? icon->GetDesktopItem() : nullptr;
                if (item && item->largeIcon)
                {
                    bounds = GetLargeIconFrameRect(*item);
                    const auto config = snowdesktop::large_icon_render_rules::ResolveComponentRadius(
                        EffectiveLargeIconConfig(*item), CurrentPersonalization().cornerRadius);
                    bounds = snowdesktop::large_icon_shape::Frame(config, bounds);
                    radius = static_cast<float>(snowdesktop::large_icon_render_rules::Radius(config,
                        bounds.right - bounds.left, bounds.bottom - bounds.top, GetItemLayoutScale(item->bounds)));
                    if (config.shape >= 2)
                        largeIconOutline = snowdesktop::large_icon_shape::Geometry(d2dFactory_.Get(), config.shape, ToD2DRect(bounds), radius, config.flagDirection);
                }
            }
            if (largeIconOutline)
            {
                ComPtr<ID2D1SolidColorBrush> brush;
                if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0.20f, 0.80f, 0.40f, 0.15f), &brush)))
                {
                    ctx->FillGeometry(largeIconOutline.Get(), brush.Get());
                    brush->SetOpacity(.60f);
                    ctx->DrawGeometry(largeIconOutline.Get(), brush.Get(), 2.f);
                }
            }
            else DrawD2DRoundedRectangle(ctx, bounds, radius,
                D2D1::ColorF(0.20f, 0.80f, 0.40f, 0.15f),
                D2D1::ColorF(0.20f, 0.80f, 0.40f, 0.60f), 2.0f);
            ctx->SetTransform(handoffTransform);
        }
        else if (!wc || groupEntryTarget || !wc->DrawDateGroupDropPreview(ctx, targetSlot, targetRegion,
                     popupTarget ? &popupContent : nullptr))
        {
            // Group labels own their tab displacement/placeholder feedback.
            // The generic popup insertion bar would draw a second blue line
            // over that live layout (including the group's content-area hit).
            if (popupTarget && !groupEntryTarget && targetSlot &&
                (targetRegion == HitRegion::SortBefore ||
                 targetRegion == HitRegion::SortAfter))
            {
                if (UsesCollectionPopupFan(*openPopupWidget))
                {
                    const auto pose = GetCollectionPopupFanItem(popupTargetRect, targetSlot->GetIndex());
                    const auto metrics = GetOpenCollectionPopupLayoutMetrics();
                    const auto line = snowdesktop::collection_popup_layout::FanInsertionLine(
                        pose, popupTargetRect, metrics, CollectionPopupFanRootAbove(), targetRegion == HitRegion::SortAfter);
                    ComPtr<ID2D1SolidColorBrush> brush;
                    if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.92f), &brush)))
                        ctx->DrawLine(D2D1::Point2F(line.start.x, line.start.y),
                            D2D1::Point2F(line.end.x, line.end.y), brush.Get(), 3.0f * metrics.scale);
                }
                else
                    targetSlot->DrawDropIndicatorWithStyle(ctx, targetRegion,
                        UsesCollectionPopupList(*openPopupWidget) && GetCollectionPopupColumnCount(popupTargetRect) == 1 ? BarStyle::HBar : BarStyle::VBar,
                        popupInsertionPad);
            }
            else
            {
                targetContainer->DrawDropPreview(ctx, targetSlot, targetRegion);
            }
        }
        if (clipped) ctx->PopAxisAlignedClip();
        endPopupAnimationTransform(
            popupTargetAnimationApplied,
            popupTargetPreviousTransform);
    };

    // Blue insertion bars and green handoff boxes for the desktop, widgets and
    // Dock are part of the background interaction layer.
    if (!renderingFloatingPopup_)
    {
        if (!renderingFloatingDock_ && !hiddenMode) DrawFileDropPlaceholders(ctx);
        drawDropPreviewLayer(false);
    }

    const bool collectionHostedByFloatingPopup =
        IsCollectionPopupHostedByFloatingWindow();
    const bool popupBelongsToCurrentSurface =
        renderingFloatingPopup_
            ? collectionHostedByFloatingPopup
            : renderingFloatingDock_
            ? !collectionHostedByFloatingPopup &&
                popupAnchoredToDock_ &&
                renderingPersistentDockHost_ &&
                IsPersistentDockHostEffectivelyFloating(
                    *renderingPersistentDockHost_)
            : !collectionHostedByFloatingPopup &&
                !(popupAnchoredToDock_ &&
                    persistentDockHostOwnsVisual_);
    if (popupBelongsToCurrentSurface &&
        !(folderPreview_ && folderPreview_->inlineBounds) &&
        (!hiddenMode || IsOpenPopupRetained()) &&
        GetOpenPopupWidget())
    {
        const bool suppressPopupHover =
            SuppressDesktopWidgetDragTargets();
        const POINT interactionPoint =
            lastMousePoint_;
        if (suppressPopupHover)
            lastMousePoint_ = {
                LONG_MIN, LONG_MIN };
        DrawCollectionPopup(ctx, true, nullptr, popupIcons);
        if (suppressPopupHover)
            lastMousePoint_ =
                interactionPoint;
    }

    // A target resolved inside the open popup must remain visible on top of
    // that popup, while every other target stays covered by it.
    if (popupBelongsToCurrentSurface)
        drawDropPreviewLayer(true);

    const bool luaPanelBelongsToCurrentSurface =
        renderingFloatingPopup_
            ? IsLuaPanelHostedByFloatingWindow()
            : !renderingFloatingDock_ &&
                !IsLuaPanelHostedByFloatingWindow();
    if (luaPanelBelongsToCurrentSurface &&
        !luaWidgetPanelRequest_.widgetId.empty())
    {
        bool renderLuaPanel = !hiddenMode;
        if (hiddenMode)
        {
            const auto source = std::find_if(
                widgets_.begin(), widgets_.end(),
                [&](const DesktopWidget& widget) {
                    return widget.id ==
                        luaWidgetPanelRequest_.widgetId;
                });
            renderLuaPanel = source != widgets_.end() &&
                source->keepWhenDesktopHidden;
        }
        if (renderLuaPanel)
        {
            if (luaWidgetPanelRequest_.modal)
            {
                RECT scrim{};
                GetClientRect(hwnd_, &scrim);
                DrawD2DSeparator(ctx, scrim,
                    D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.38f));
            }
            DrawLuaWidgetPanel(ctx);
        }
    }

    const bool popupMarquee = marqueeDockFolderPopup_ ||
        (marqueeWidgetIndex_ < widgets_.size() &&
         marqueeWidgetIndex_ == popupWidgetIndex_);
    const bool marqueeBelongsToCurrentSurface =
        snowdesktop::widget_composition_layer_rules::MarqueeBelongsToSurface(
            popupMarquee, popupBelongsToCurrentSurface,
            renderingFloatingDock_, renderingFloatingPopup_);
    if (marqueeActive_ && marqueeBelongsToCurrentSurface && !(folderPreview_ && marqueeDockFolderPopup_))
    {
        if (!marqueeDockFolderPopup_ &&
            marqueeWidgetIndex_ >= widgets_.size())
        {
            for (auto& ooItem : items_oo_)
            {
                auto* icon = dynamic_cast<DesktopIcon*>(ooItem.get());
                if (!icon) continue;
                DesktopItem* item = icon->GetDesktopItem();
                if (!item || !item->selected || IsRectEmptyRect(item->bounds)) continue;
                if (IsPendingMovedFile(item->parsingName, item->layoutKey)) continue;
                if (!fileDropDrag_.page.empty() && fileDropDrag_.HidesOutput(item->layoutKey)) continue;
                icon->Draw(ctx, item->bounds, 2);
            }
            // Component entrances have retained child surfaces. Their live
            // marquee state belongs to this foreground pass just like icons;
            // repainting only the marquee must also clear a departed entrance.
            for (auto& widget : widgets_)
            {
                if (!widget.selected || !snowdesktop::single_cell_widget::IsIconMode(widget) ||
                    IsGroupedWidget(widget) || IsRectEmptyRect(widget.bounds) ||
                    (hiddenMode && !widget.keepWhenDesktopHidden))
                    continue;
                Widget entrance(&widget, this);
                entrance.Draw(ctx, widget.bounds, 2);
            }
        }
        if (marqueeDockFolderPopup_ ||
            marqueeWidgetIndex_ < widgets_.size())
        {
            RECT viewport = GetMarqueeViewportRect();
            D2D1_MATRIX_3X2_F
                marqueePreviousTransform{};
            const bool marqueeAnimationApplied =
                popupMarquee &&
                beginPopupAnimationTransform(
                    popupRect_,
                    marqueePreviousTransform);
            ctx->PushAxisAlignedClip(ToD2DRect(viewport),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (popupMarquee || snowdesktop::foreground_paint_region::Intersects(updateRect, marqueeRect_))
                DrawD2DFilledRectangle(ctx, marqueeRect_,
                D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.20f),
                D2D1::ColorF(0.25f, 0.55f, 0.95f, 0.75f));
            ctx->PopAxisAlignedClip();
            endPopupAnimationTransform(
                marqueeAnimationApplied,
                marqueePreviousTransform);
        }
        else
        {
            if (snowdesktop::foreground_paint_region::Intersects(updateRect, marqueeRect_))
                DrawD2DFilledRectangle(ctx, marqueeRect_,
                D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.20f),
                D2D1::ColorF(0.25f, 0.55f, 0.95f, 0.75f));
        }
    }

    if (!hiddenMode && !renderingFloatingDock_ &&
        !renderingFloatingPopup_)
    {
        DrawPageNavHotEdgeHint(ctx, updateRect);
    }
}

void DesktopApp::RenderFrame(
    ID2D1DeviceContext* ctx,
    const RECT* updateRect,
    bool hiddenMode)
{
    drawing_.PrepareTarget(ctx);
    // The root surface is the stable desktop background. Widgets and all
    // foreground interaction content are owned by higher DComp layers.
    DrawStaticBackground(ctx, updateRect, hiddenMode);
}
