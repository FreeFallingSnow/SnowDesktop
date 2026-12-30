#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/app.h"
#include "diagnostics/performance_trace.h"
#include "app/drag_drop/outbound_drag.h"
#include "app/widgets/native_widget_layer.h"
#include "system/status_bar/status_bar.h"
#include "app/drag_drop/desktop_drop_feedback.h"
#include "app/drag_drop/file_drag_data.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "layout/collection_popup_layout.h"
#include "layout/list_detail_rules.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "desktop/desktop_hover_rules.h"
#include "layout/collection_titleless_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_magnification.h"
#include "dock/dock_drop_rules.h"
#include "dock/dock_pin_cleanup.h"
#include "widget/view/widget_composition_layer_rules.h"
#include "widget/runtime/widget_visibility_rules.h"
#include "widget/view/widget_scroll_rules.h"
#include "widget/view/widget_surface_host.h"
#include "layout/popup_scrollbar_layout.h"
#include "drag_drop/ole_drag_rules.h"
#include "drag_drop/drag_input_rules.h"
#include "layout/page_navigation_rules.h"
#include "app/popup/categorized_popup_scope.h"
#include "native_item_drag_source.h"
#include "widgets/group_tab_drag_preview.h"
#include "widgets/lua_stack.h"

#include <algorithm>
#include <filesystem>
#include <utility>

// Middle-button behavior and pointer-move drag updates.

namespace {
constexpr int kWidgetDragThreshold = 3;

bool ShellRequestsSourceRemoval(IDataObject* data)
{
    const auto format = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT));
    FORMATETC request{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (!format || FAILED(data->GetData(&request, &medium))) return false;
    bool remove = false;
    if (medium.tymed == TYMED_HGLOBAL && GlobalSize(medium.hGlobal) >= sizeof(DWORD))
    {
        if (const auto* value = static_cast<const DWORD*>(GlobalLock(medium.hGlobal)))
        {
            remove = *value == DROPEFFECT_MOVE;
            GlobalUnlock(medium.hGlobal);
        }
    }
    ReleaseStgMedium(&medium);
    return remove;
}
}

void DesktopApp::ShowBarWidgetDropHint(POINT point)
{
    std::wstring hint;
    bool highlighted = barWidgetRevealHidden_;
    const bool memberOnly = barWidgetDrop_ && !barWidgetDrop_->memberOwnerId.empty();
    if (barWidgetDrop_)
    {
        hint = snowdesktop::IsDockWidgetPosition(barWidgetDrop_->position)
            ? _LW("settings.nav.dock") : _LW("settings.nav.statusBar");
        if (memberOnly)
        {
            hint += L" · ";
            hint += _LW("core.drag.bar_active_only");
        }
        if (!barWidgetDrop_->stackTarget.empty())
        {
            hint += L" · ";
            hint += _LW("core.drag.create_lua_stack");
        }
        hint += L" · ";
        hint += _LW("core.drag.bar_show_hidden_hint");
    }
    else if (!barWidgetDesktopStackTarget_.empty())
    {
        hint = _LW("core.drag.create_lua_stack");
        highlighted = true;
    }
    else if (barWidgetDesktopDropCell_)
    {
        const auto index = FindWidgetIndexById(barWidgetPointer_.DesktopDraggedId());
        const bool removeShortcut = index < widgets_.size() && (barWidgetPointer_.DesktopMember()
            ? widgets_[index].barPlacement.DockReference()
            : widgets_[index].barPlacement.shortcut || widgets_[index].barPlacement.dockPrimary ||
                (widgets_[index].type == DesktopWidgetType::LuaStack &&
                    snowdesktop::lua_stack::ReturningMembers(widgets_, widgets_[index]).empty()));
        if (removeShortcut)
            hint = barWidgetPointer_.DesktopMember() || snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position)
                ? _LW("core.drag.remove_dock_map") : _LW("core.drag.remove_status_map");
        else hint = _LW("core.drag.move_widget");
    }
    else { HideDragHintWindow(); return; }

    const auto source = barWidgetPointer_.dragging ? FindWidgetIndexById(barWidgetPointer_.id) : mouseDownWidgetIndex_;
    if (!memberOnly && !rightButtonItemDrag_ && source < widgets_.size() &&
        widgets_[source].type == DesktopWidgetType::LuaStack)
    {
        hint += L" · ";
        hint += _LW("core.drag.lua_stack_detach_hint");
    }
    ShowDragHintWindow(point, hint, highlighted);
}

void DesktopApp::OnMiddleButtonDown(WPARAM wp, LPARAM lp)
{
    const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    auto* dock = GetDockContainerAtPoint(pt);
    DismissExpandedSelectsForPointer(pt);
    ClearDesktopSurfaceKeyboardFocus();
    typeToSelectSession_.Reset();
    if (rightButtonItemDrag_ ||
        (HasActiveContextMenuSession() && dragSession_.HasContext())) return;
    CancelPopupHover(true);
    CancelRenameClick();
    if (renameController_.IsActive())
        CommitRename(false);
    if (!luaWidgetPanelRequest_.widgetId.empty() &&
        luaWidgetPanelRequest_.modal)
        return;
    if (mouseDown_ || middleButtonWidgetMove_ || dragSession_.IsActive() ||
        widgetAction_ != WidgetAction::None || largeIconGesture_)
        return;

    if (quickNavigation_->open && !dock) return;
    if (RouteDockBarWidgetPointer(hwnd_, WM_MBUTTONDOWN, wp, pt)) return;
    if (dock)
    {
        BeginDockMiddleClick(*dock, pt, wp);
        return;
    }
    if (IsCollectionPopupInteractive() &&
        popupWidgetIndex_ < widgets_.size() &&
        !(folderPreview_ && folderPreview_->inlineBounds && PtInRect(&*folderPreview_->inlineBounds, pt)))
    {
        RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
        if (PtInRect(&popup, pt)) return;
        CloseCollectionPopup();
    }

    size_t widgetIndex = static_cast<size_t>(-1);
    for (size_t n = widgets_.size(); n > 0; --n)
    {
        const size_t candidate = n - 1;
        if (desktopIconsHidden_ &&
            !widgets_[candidate].keepWhenDesktopHidden && !IsPresentedStackStorage(widgets_[candidate]))
            continue;
        bool hit = HitTestStandaloneWidget(candidate, pt) != WidgetHit::None;
        if (!hit && !IsLuaDesktopSurface(widgets_[candidate]))
        {
            for (auto& container : containers_)
            {
                if (desktopIconsHidden_ &&
                    !IsRetainedContainer(container.get()))
                    continue;
                auto* widgetContainer = dynamic_cast<WidgetContainer*>(container.get());
                if (!widgetContainer ||
                    widgetContainer->GetWidgetData() != &widgets_[candidate])
                    continue;
                hit = widgetContainer->HitTestWidget(pt) != WidgetHit::None;
                break;
            }
        }
        if (hit)
        {
            widgetIndex = IsPresentedStackStorage(widgets_[candidate])
                ? snowdesktop::lua_stack::Owner(widgets_, widgets_[candidate].id) : candidate;
            break;
        }
    }
    if (widgetIndex >= widgets_.size())
    {
        if (IsPointOccludedByOpenPopup(pt)) return;
        auto* hit = HitTestIcon(pt);
        auto* item = hit ? hit->GetDesktopItem() : nullptr;
        if (!item || !item->largeIcon || hit->GetContainer() != GetDesktopGrid()) return;
        RestoreInteractionInputFocus();
        keyboardNavVisualFocus_ = false;
        if (!hit->IsSelected()) { ClearSelection(); hit->SetSelected(true); }
        else ClearSelectionOutsideDesktop();
        mouseDown_ = true;
        mouseDownPoint_ = lastMousePoint_ = pt;
        mouseDownHit_ = hit;
        mouseDownWidgetIndex_ = static_cast<size_t>(-1);
        marqueeActive_ = false;
        marqueeWidgetIndex_ = static_cast<size_t>(-1);
        marqueeDockFolderPopup_ = false;
        pendingCtrlToggleDesktopIndex_ = static_cast<size_t>(-1);
        pendingCtrlToggleWidgetItem_ = nullptr;
        // Reuse the existing middle-button ownership and cancellation path;
        // pointer movement starts the ordinary desktop drag after its threshold.
        middleButtonWidgetMove_ = true;
        snowdesktop::private_pointer::SetPointerCapture(hwnd_);
        SyncKeyboardNavFromSelection();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    RestoreInteractionInputFocus();
    SelectWidgetOnly(widgetIndex);
    mouseDown_ = true;
    mouseDownPoint_ = pt;
    mouseDownHit_ = nullptr;
    mouseDownWidgetIndex_ = widgetIndex;
    marqueeActive_ = false;
    marqueeWidgetIndex_ = static_cast<size_t>(-1);
    marqueeDockFolderPopup_ = false;
    pendingCtrlToggleDesktopIndex_ = static_cast<size_t>(-1);
    pendingCtrlToggleWidgetItem_ = nullptr;
    widgetAction_ = WidgetAction::PendingMove;
    middleButtonWidgetMove_ = true;
    InvalidateDragStaticScene();
    widgetDragOriginalCell_ = widgets_[widgetIndex].gridCell;
    widgetDragOriginalSpan_ = widgets_[widgetIndex].gridSpan;
    widgetPreviewCell_ = widgetDragOriginalCell_;
    widgetPreviewSpan_ = widgetDragOriginalSpan_;
    widgetDragAnchor_ = CaptureGridDragAnchor(widgets_[widgetIndex].bounds, pt);
    snowdesktop::private_pointer::SetPointerCapture(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::OnMiddleButtonUpAt(WPARAM wp, POINT point)
{
    if (barWidgetPointer_.window == hwnd_ && RouteDockBarWidgetPointer(hwnd_, WM_MBUTTONUP, wp, point)) return;
    if (!middleButtonWidgetMove_) return;
    if (dockPressedContainer_ && !mouseDown_)
    {
        FinishDockMiddleClick(point, wp);
        return;
    }
    if (!dragSession_.IsActive() && widgetAction_ == WidgetAction::None)
    {
        // A middle click selects the large icon without entering any launch,
        // primary-click or resize path.
        CancelPointerPressWithoutCaptureRelease();
        snowdesktop::private_pointer::ReleasePointerCapture();
        UpdateLargeIconHover();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    std::wstring popupSourceId;
    if (widgetEngine_ && !dragSession_.IsActive() && widgetAction_ == WidgetAction::PendingMove &&
        !snowdesktop::touch_input::IsCurrentTouchInput() && !(wp & (MK_CONTROL | MK_SHIFT)) &&
        mouseDownWidgetIndex_ < widgets_.size() &&
        std::abs(point.x - mouseDownPoint_.x) <= kWidgetDragThreshold &&
        std::abs(point.y - mouseDownPoint_.y) <= kWidgetDragThreshold)
    {
        const auto& pressed = widgets_[mouseDownWidgetIndex_];
        const auto* source = pressed.type == DesktopWidgetType::LuaStack
            ? ResolveDesktopStackMember(pressed) : &pressed;
        if (source && source->HasCollectionRenderer() &&
            HitTestStandaloneWidget(FindWidgetIndexById(source->id), point) != WidgetHit::None)
        {
            const auto& runtimes = widgetEngine_->GetWidgets();
            const auto runtime = std::ranges::find(runtimes, source->collectionRendererId, &LuaWidget::widgetId);
            if (runtime != runtimes.end() && runtime->valid && !runtime->preview &&
                WidgetDeclaresFeature(*runtime, "collection.renderer.openOnMiddleClick"))
                popupSourceId = source->id;
        }
    }
    middleButtonWidgetMove_ = false;
    OnLeftButtonUpAt(wp, point);
    if (!popupSourceId.empty())
        OpenCollectionPopupAt(FindWidgetIndexById(popupSourceId), point);
}

void DesktopApp::UpdateWidgetDragPageNavigation(POINT clientPoint, bool dwell)
{
    lastMousePoint_ = clientPoint;
    int navSide = 0;
    if (!desktopIconsHidden_ && !gridPages_.empty())
    {
        RECT previousEdge{};
        RECT nextEdge{};
        GetNavHotEdgeRects(previousEdge, nextEdge);
        const auto target = snowdesktop::page_navigation_rules::
            HitTestPointerTarget(
                clientPoint, previousEdge, nextEdge);
        navSide = snowdesktop::page_navigation_rules::
            PointerTargetDirection(target);
        if (navSide != 0)
        {
            const bool directionAvailable =
                (navSide == -1 && pageOffset_ > 0) ||
                (navSide == 1 && pageOffset_ < MaxPageOffset());
            if (!directionAvailable)
                navSide = 0;
        }
    }
    SetPageNavHotEdgeHover(navSide);

    if (navSide == 0)
    {
        navAutoFlipDir_ = 0;
        navAutoFlipTick_ = 0;
        return;
    }

    const DWORD now = GetTickCount();
    if (navAutoFlipDir_ != navSide)
    {
        navAutoFlipDir_ = navSide;
        navAutoFlipTick_ = now;
        return;
    }
    if (!dwell && (navHotEdgeHintToken_ ||
        now - navAutoFlipTick_ < snowdesktop::page_navigation_rules::kHotEdgeHintDelayMs))
        return;

    const int newOffset =
        NextNonEmptyOffset(pageOffset_, navSide);
    navAutoFlipTick_ = now;
    if (newOffset == pageOffset_)
        return;

    pageOffset_ = newOffset;
    ApplyPageMapping();
    LayoutItems();
    SetPageNavHotEdgeHover(0);
    RefreshPageNavHotEdgeHoverAt(clientPoint);
    // The source page may now be hidden. Keep the original grab offset;
    // empty/rebuilt model bounds are not a new pointer coordinate system.
    InvalidateDragStaticScene();
    InvalidateRect(hwnd_, nullptr, TRUE);
    PresentDesktopPointerUpdate();
}

bool DesktopApp::OnNativeMouseMoveAt(
    WPARAM wp, POINT current,
    bool* dragPreviewSynced)
{
    if (dragPreviewSynced)
        *dragPreviewSynced = false;
    if (!barWidgetPointer_.id.empty() && (barWidgetPointer_.window == hwnd_ || handlingFloatingDockInput_) &&
        RouteDockBarWidgetPointer(barWidgetPointer_.window, WM_MOUSEMOVE, wp, current)) return true;
    constexpr WPARAM mouseButtons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON |
        MK_XBUTTON1 | MK_XBUTTON2;
    const HWND captured = snowdesktop::private_pointer::Capture();
    if (!(wp & mouseButtons) && IsOwnedPointerCaptureWindow(captured) &&
        CanCancelPointerPressAfterCaptureLoss() &&
        !(HIWORD(GetQueueStatus(QS_MOUSEBUTTON)) & QS_MOUSEBUTTON) &&
        ((snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) | snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON) |
            snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON) | snowdesktop::private_pointer::AsyncKeyState(VK_XBUTTON1) |
            snowdesktop::private_pointer::AsyncKeyState(VK_XBUTTON2)) & 0x8000) == 0)
    {
        // Device/connection changes can lose the matching button-up. Require
        // both a button-free pointer message and no physically held button:
        // a queued move alone must not cancel a live drag (including swapped
        // buttons/chords). Drain already queued native button messages first;
        // their real release must retain click/drop semantics. Native OLE and
        // retained commits are excluded above.
        CancelPointerPressWithoutCaptureRelease();
        if (snowdesktop::private_pointer::Capture() == captured)
            ReleaseCapturePreservingPointerState();
        wchar_t recovery[192]{};
        swprintf_s(recovery, L"Pointer input recovered reason=button-free-return oldCapture=%p newCapture=%p messageButtons=0x%llX physicalButtons=0 queuedButtons=0",
            static_cast<void*>(captured), static_cast<void*>(snowdesktop::private_pointer::Capture()),
            static_cast<unsigned long long>(wp & mouseButtons));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, recovery);
        return true;
    }
    // Physical release can precede its queued button-up by many old moves.
    // Component handles use WidgetAction rather than DragSession; include
    // pending gestures so an old move cannot start one after release. Keep
    // real button-up authoritative and lost-release recovery above active.
    const bool nativeWidgetGesture = widgetAction_ != WidgetAction::None &&
        mouseDownWidgetIndex_ < widgets_.size() &&
        !dragDropController_.IsTransportActive();
    if ((snowdesktop::drag_input_rules::IsNativeDragActive(
            dragSession_.IsActive(), dragDropController_.IsTransportActive()) ||
            nativeWidgetGesture) &&
        (snowdesktop::private_pointer::AsyncKeyState(PointerGestureVirtualKey()) & 0x8000) == 0)
        return false;
    OnMouseMoveAt(wp, current, dragPreviewSynced);
    return true;
}

void DesktopApp::OnMouseMoveAt(
    WPARAM wp, POINT current,
    bool* dragPreviewSynced, WidgetDragSample widgetSample)
{
    if (dragPreviewSynced)
        *dragPreviewSynced = false;
    if (dockPressedTitleWindow_)
    {
        lastMousePoint_ = current;
        return;
    }
    // This updater is also called after button-up was dequeued and by keyboard,
    // dwell and OLE resampling. Only the native move entry above can infer a
    // missing release; doing so here discards the gesture before its commit.
    // Lua hover invalidations and native chrome can request the same child
    // several times in one move. Merge their final state and subsequent
    // passive samples within a bounded presentation interval.
    struct WidgetPointerBatch
    {
        DesktopApp& app;
        bool previous;
        bool passive = false;
        ~WidgetPointerBatch()
        {
            app.desktopWidgetPointerBatchActive_ = previous;
            if (!previous)
            {
                if (!app.pendingDesktopWidgetCompositions_.empty())
                    (void)app.PresentQueuedDesktopWidgetComposition(passive);
                else
                    app.ScheduleDeferredDesktopWidgetPresentation();
            }
        }
    } widgetPointerBatch{ *this, desktopWidgetPointerBatchActive_ };
    // Only passive hover is a short transaction. A pressed move may enter
    // DoDragDrop and pump nested messages until release; holding the batch
    // across that loop would suppress component drawing for the whole drag.
    const bool activeWidgetGesture =
        (widgetAction_ == WidgetAction::Move ||
         widgetAction_ == WidgetAction::Resize) &&
        mouseDownWidgetIndex_ < widgets_.size();
    const bool passivePointerMove = !activeWidgetGesture && snowdesktop::desktop_hover_rules::
        CanCoalescePassiveMouseMoves(
            snowdesktop::desktop_hover_rules::ShouldResamplePassiveMouseMove(
                mouseDown_, dragSession_.IsActive(),
                widgetAction_ != WidgetAction::None || middleButtonWidgetMove_ ||
                    detailColumnResizeActive_ || luaWidgetPanelMouseDown_),
            (wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON |
                MK_XBUTTON1 | MK_XBUTTON2)) != 0,
            dragDropController_.IsTransportActive(), snowdesktop::private_pointer::Capture() != nullptr);
    desktopWidgetPointerBatchActive_ =
        desktopWidgetPointerBatchActive_ || passivePointerMove;
    widgetPointerBatch.passive = passivePointerMove;
    const bool repeatRelease = widgetSample == WidgetDragSample::Release &&
        widgetAction_ == WidgetAction::Move && mouseDownWidgetIndex_ < widgets_.size() &&
        lastMousePoint_.x == current.x && lastMousePoint_.y == current.y;
    if (!activeWidgetGesture)
        renameClickController_.Move(current, GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG));
    const POINT tracePoint = current;
    // The captured component owns the gesture. Pending presses must still
    // route to their original tab or search control before capture.
    if (!activeWidgetGesture)
    {
        if (TryStartWidgetContentDrag(current, wp)) return;
        if (auto* view = GetCategorizedPopupView(); view &&
            (view->HasCategoryTabPress() || view->IsSearchPointerSelecting()))
        {
            bool changed = false;
            const bool tabPress = view->HasCategoryTabPress();
            {
                const RECT popup = GetCollectionPopupRect(*GetOpenPopupWidget());
                CategorizedPopupScope scope(view, GetCategorizedPopupFrame(popup));
                if (tabPress) view->UpdateCategoryTabDrag(current, &changed);
                else changed = view->UpdateSearchPointerSelection(current);
            }
            if (changed) InvalidateWidgetControls(*view);
            return;
        }
        for (auto& container : containers_)
            if (auto* categorized = dynamic_cast<ScrollingItemWidget*>(container.get());
                categorized && categorized->HasCategoryTabPress())
            {
                bool changed = false;
                categorized->UpdateCategoryTabDrag(current, &changed);
                if (changed) InvalidateWidgetControls(*categorized);
                return;
            }
    }
    RecordShellHoverTrace(
        ShellHoverTraceEvent::MouseMoveBegin,
        tracePoint);
    // The native card already tracks its own client area. Asking for a
    // leave on the hidden desktop here posts WM_MOUSELEAVE immediately and
    // clears the hover that this very move is about to establish.
    if (!repeatRelease && !handlingFloatingDockInput_ &&
        !handlingFloatingPopupInput_ && !nativeStorageInput_)
    {
        TRACKMOUSEEVENT mouseTrack{};
        mouseTrack.cbSize = sizeof(mouseTrack);
        mouseTrack.dwFlags = TME_LEAVE;
        mouseTrack.hwndTrack = hwnd_;
        snowdesktop::private_pointer::TrackLeave(&mouseTrack);
    }

    POINT oldMouse = lastMousePoint_;
    lastMousePoint_ = current;
    UpdateLuaStackIndicator(current);
    if (IsLuaStackIndicatorVisible() && PtInRect(&luaStackIndicator_.bounds, current))
    {
        snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
        return;
    }
    const bool canHover = snowdesktop::touch_input::CanHover() ||
        snowdesktop::private_pointer::Active();
    // Keep sampling the final modifiers, grid and Dock even at the same point.
    if (canHover && !repeatRelease)
    {
        UpdateListTitleHover();
        UpdatePopupHover(current);
        // Let the pointer batch finish before painting the new widget frame.
        UpdateWidgetHoverExpansion(current);
    }
    if (HandleUsageGuidePointerMove(current)) return;
    if (IsUsageGuideVisible())
        for (const auto bounds : {usageGuidePauseRect_, usageGuideSettingsRect_,
                usageGuideOpenSettingsRect_})
            if (PtInRect(&bounds, oldMouse) != PtInRect(&bounds, current))
                InvalidateRect(hwnd_, &bounds, FALSE);
    if (IsPointInUsageGuide(current) && !mouseDown_ && widgetAction_ == WidgetAction::None &&
        !dragSession_.HasContext() && !dragDropController_.IsTransportActive()) return;
    if (HandleLargeIconPointerMove(current)) return;
    if (canHover) UpdateLargeIconHover();
    const auto rejectLockedDrag = [&] {
        POINT screen = mouseDownPoint_;
        ClientToScreen(hwnd_, &screen);
        if (rightButtonItemDrag_) suppressRightButtonUp_ = true;
        CancelPointerPressWithoutCaptureRelease();
        snowdesktop::private_pointer::ReleasePointerCapture();
        ShowOperationHint(OperationHint::ActionResult, _LW("app.overlay.widget_locked"), screen);
    };

    const bool marqueePointerGesture =
        IsMarqueePointerGesturePendingOrActive();
    if (!activeWidgetGesture && !marqueePointerGesture)
    {
        // Once a component owns the captured pointer, Dock previews, Lua
        // hover routing and popup dwell state cannot consume this sample.
        // Keep them out of the per-pixel component drag path; the transition
        // into Move/Resize clears their last visible state once below.
        if (canHover) UpdateDockWindowPreview(current);

        if (widgetEngine_ && canHover)
        {
            bool interactionHoverRouted = false;
            const bool luaPanelInteractive = !luaWidgetPanelRequest_.widgetId.empty() &&
                luaWidgetPanelAnimation_.IsInteractive();
            const bool luaPanelOccludesPoint = IsPointOccludedByLuaWidgetPanel(current);
            const bool popupOccludesPoint = luaPanelOccludesPoint || IsPointOccludedByOpenPopup(current);
            if (!handlingFloatingPopupInput_ && passivePointerMove)
            {
                const HWND source = handlingPersistentDockHost_ ? handlingPersistentDockHost_->hwnd : hwnd_;
                if (popupOccludesPoint)
                    widgetEngine_->UpdateBarInteractionHover(source);
                else
                    RouteDockBarWidgetPointer(source, WM_MOUSEMOVE, wp, current);
            }
            if (luaPanelInteractive && luaPanelOccludesPoint)
            {
                widgetEngine_->ClearInteractionHover("desktop");
                const RECT content = GetLuaWidgetPanelContentRect();
                const std::string& surface =
                    luaWidgetPanelRequest_.surface;
                if (PtInRect(&content, current) && LuaWidgetPanelContains(GetLuaWidgetPanelRect(), current))
                {
                    widgetEngine_->UpdateInteractionHover(
                        luaWidgetPanelRequest_.widgetId,
                        current.x - content.left,
                        current.y - content.top, surface);
                    interactionHoverRouted = true;
                }
                else
                    widgetEngine_->ClearInteractionHover(surface);
            }
            else if (!popupOccludesPoint)
            {
                if (luaPanelInteractive)
                    widgetEngine_->ClearInteractionHover(luaWidgetPanelRequest_.surface);
                const size_t interactionWidget =
                    HitTestStandaloneWidgetIndex(current);
                if (interactionWidget < widgets_.size() &&
                    IsLuaDesktopSurface(widgets_[interactionWidget]) &&
                    HitTestStandaloneWidget(interactionWidget, current) ==
                        WidgetHit::Content)
                {
                    const auto* luaContent = ResolveLuaWidgetContent(&widgets_[interactionWidget]);
                    if (!luaContent) return;
                    const RECT frame = GetStandaloneWidgetFrameRect(
                        widgets_[interactionWidget]);
                    widgetEngine_->EnsureWidgetLoaded(
                        luaContent->id,
                        luaContent->packageId);
                    widgetEngine_->UpdateInteractionHover(
                        luaContent->id,
                        current.x - frame.left,
                        current.y - frame.top);
                    interactionHoverRouted = true;
                }
            }
            if (!interactionHoverRouted)
                widgetEngine_->ClearInteractionHover();
        }

        if (luaWidgetPanelMouseDown_ &&
            !luaWidgetPanelRequest_.widgetId.empty() &&
            widgetEngine_)
        {
            const RECT content =
                GetLuaWidgetPanelContentRect();
            const int localX =
                current.x - content.left;
            const int localY =
                current.y - content.top;
            const std::string& surface =
                luaWidgetPanelRequest_.surface;
            const bool handled =
                widgetEngine_->HandleHostInputPointerMove(
                    luaWidgetPanelRequest_.widgetId,
                    localX, localY, surface);
            const bool pointerCaptured =
                widgetEngine_->HasInteractionPointerCapture(
                    luaWidgetPanelRequest_.widgetId, surface);
            if (!handled &&
                (pointerCaptured || (PtInRect(&content, current) && LuaWidgetPanelContains(GetLuaWidgetPanelRect(), current))))
            {
                const char* eventName = surface == "dialog"
                    ? "onDialogMouseMove"
                    : (surface == "popover"
                        ? "onPopoverMouseMove"
                        : "onPanelMouseMove");
                widgetEngine_->InvokeMouseEvent(
                    luaWidgetPanelRequest_.widgetId,
                    eventName,
                    localX, localY, 1, 0);
            }
            UpdateHostInputImePosition();
            (void)PresentDesktopForegroundComposition(GetLuaWidgetPanelRect());
            return;
        }

        if (!luaWidgetPanelRequest_.widgetId.empty() &&
            luaWidgetPanelRequest_.modal)
        {
            PresentDesktopPointerUpdate();
            return;
        }

    if (popupScrollbarDragging_ && IsCollectionPopupInteractive())
    {
        DesktopWidget* popupWidget = dockFolderPopupOpen_
            ? &dockFolderPopupWidget_
            : (popupWidgetIndex_ < widgets_.size()
                ? &widgets_[popupWidgetIndex_] : nullptr);
        if (popupWidget)
        {
            const RECT popup = GetCollectionPopupRect(*popupWidget);
            const auto [viewport, visible] = GetCollectionPopupScrollbarLayout(popup);
            const int maximum = GetCollectionPopupMaxScrollOffset(
                *popupWidget, popup);
            const auto geometry = snowdesktop::widget_scroll_rules::
                ResolveScrollbarAxisGeometry(
                    viewport.top, viewport.bottom,
                    visible + maximum, visible,
                    popupScrollbarDragStartOffset_, GetOpenCollectionPopupLayoutMetrics().scale);
            const int scroll = snowdesktop::widget_scroll_rules::
                ApplyScrollbarThumbDrag(
                    popupScrollbarDragStartOffset_,
                    current.y - popupScrollbarDragStartY_, geometry);
            auto* search = GetCategorizedPopupView();
            if (!search || !search->SetFolderSearchScrollOffset(scroll)) popupScrollOffset_ = scroll;
            InvalidateCollectionPopupControls(true);
        }
        return;
    }

    if (widgetScrollbarDragging_ && widgetScrollbarDragContainer_)
    {
        auto* container = widgetScrollbarDragContainer_;
        auto* data = container->GetWidgetData();
        const int maximum = container->GetMaxScrollOffset();
        const int visible = container->GetVisibleContentHeight();
        const RECT viewport = container->GetScrollbarViewportRect();
        const auto geometry = snowdesktop::widget_scroll_rules::
            ResolveScrollbarAxisGeometry(
                viewport.top, viewport.bottom,
                visible + maximum, visible,
                widgetScrollbarDragStartOffset_,
                container->GetCellScale());
        if (data)
        {
            const int next = snowdesktop::widget_scroll_rules::ApplyScrollbarThumbDrag(
                widgetScrollbarDragStartOffset_, current.y - widgetScrollbarDragStartY_, geometry);
            auto* search = dynamic_cast<ScrollingItemWidget*>(container);
            if (search) search->SetContentScrollOffset(next);
            else data->scrollOffset = next;
            if (auto* group = dynamic_cast<FileGroup*>(container))
                group->InvalidateHostedView();
            else
                container->InvalidateSlots();
            InvalidateWidgetControls(*container, true);
        }
        return;
    }

    if (!activeWidgetGesture)
    {
        for (auto& container : containers_)
        {
            auto* searchable =
                dynamic_cast<ScrollingItemWidget*>(container.get());
            if (!searchable ||
                !searchable->IsSearchPointerSelecting())
                continue;
            const bool changed = searchable->UpdateSearchPointerSelection(current);
            UpdateHostInputImePosition();
            if (changed) InvalidateWidgetControls(*searchable);
            return;
        }
    }

    if (detailColumnResizeActive_)
    {
        snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEWE));
        DesktopWidget* resizedWidget =
            detailColumnResizePopup_
            ? GetOpenPopupWidget()
            : (mouseDownWidgetIndex_ < widgets_.size()
                ? &widgets_[mouseDownWidgetIndex_]
                : nullptr);
        if (resizedWidget)
        {
            auto& widget = *ResolveWidgetContentViewData(resizedWidget);
            const float proposed = static_cast<float>(
                current.x - detailColumnResizeHeaderLeft_) /
                static_cast<float>(detailColumnResizeHeaderWidth_);
            const snowdesktop::list_detail_rules::DividerPositions positions{
                widget.detailModifiedPosition,
                widget.detailTypePosition,
                widget.detailSizePosition };
            const float position = snowdesktop::list_detail_rules::
                ClampDraggedPosition(
                    detailColumnResizeColumn_, proposed,
                    widget.detailShowModified,
                    widget.detailShowType,
                    widget.detailShowSize,
                    positions);
            float* dividerPosition = nullptr;
            switch (detailColumnResizeColumn_)
            {
            case snowdesktop::list_detail_rules::Column::Modified:
                dividerPosition = &widget.detailModifiedPosition;
                break;
            case snowdesktop::list_detail_rules::Column::Type:
                dividerPosition = &widget.detailTypePosition;
                break;
            case snowdesktop::list_detail_rules::Column::Size:
                dividerPosition = &widget.detailSizePosition;
                break;
            default:
                break;
            }
            if (!dividerPosition || *dividerPosition == position) return;
            *dividerPosition = position;
            if (detailColumnResizePopup_ && folderPreview_ && folderPreview_->inlineBounds)
            {
                (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
            }
            else if (detailColumnResizePopup_)
            {
                const RECT popup =
                    GetCollectionPopupRect(*resizedWidget);
                (void)PresentDesktopForegroundComposition(
                    popup);
            }
            else
            {
                (void)QueueDesktopWidgetComposition(resizedWidget->id);
            }
        }
        return;
    }

    if (widgetAction_ != WidgetAction::None && widgetSample != WidgetDragSample::Release)
        UpdateWidgetHandleCursor(current);

    if (luaDesktopContentPressed_ && !dragSession_.IsActive() && widgetAction_ == WidgetAction::None &&
        mouseDownWidgetIndex_ < widgets_.size() &&
        IsLuaDesktopSurface(widgets_[mouseDownWidgetIndex_]) &&
        widgetEngine_)
    {
        auto* luaContent = ResolveLuaWidgetContent(&widgets_[mouseDownWidgetIndex_]);
        if (!luaContent) return;
        WidgetHit hit = HitTestStandaloneWidget(mouseDownWidgetIndex_, current);
        RECT frame =
            GetStandaloneWidgetFrameRect(
                widgets_[mouseDownWidgetIndex_]);
        widgetEngine_->EnsureWidgetLoaded(
            luaContent->id,
            luaContent->packageId);
        const bool hostInputHandled =
            widgetEngine_->HandleHostInputPointerMove(
                luaContent->id,
                current.x - frame.left,
                current.y - frame.top);
        if (hostInputHandled)
            UpdateHostInputImePosition();
        const bool pointerCaptured =
            widgetEngine_->HasInteractionPointerCapture(
                luaContent->id);
        if (!hostInputHandled &&
            (hit == WidgetHit::Content || pointerCaptured))
        {
            widgetEngine_->InvokeMouseEvent(luaContent->id, "onMouseMove",
                current.x - frame.left, current.y - frame.top,
                (snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000) ? 1 : 0, 0);
        }

        // Lua content owns the pointer interaction. Do not fall through to
        // the desktop marquee-selection state machine: a drag inside a Lua
        // widget has meaning only to the widget or its host input control.
        (void)QueueDesktopWidgetComposition(
            luaContent->id);
        return;
    }

    if (!dragSession_.IsActive() && mouseDown_ && mouseDownHit_ &&
        dynamic_cast<DockRunningItem*>(mouseDownHit_) && !rightButtonItemDrag_ &&
        (std::abs(current.x - mouseDownPoint_.x) > std::max(8, GetSystemMetrics(SM_CXDRAG)) ||
         std::abs(current.y - mouseDownPoint_.y) > std::max(8, GetSystemMetrics(SM_CYDRAG))))
    {
        (void)BeginDockRunningDrag(current);
    }

    const bool pressedDockItemWithoutSelection =
        (dynamic_cast<DockEntryItem*>(mouseDownHit_) && dockPressedEntry_ < dockEntries_.size()) ||
        (dynamic_cast<DockFrequentItem*>(mouseDownHit_) && dockPressedFrequentItem_ < items_.size());
    // Touch selects the group so a hover-only widget stays visible. The
    // pressed tab still supplies the drag source independently of selection.
    const bool pressedTouchGroupTab = mouseDown_ &&
        (dynamic_cast<CollectionGroupEntryItem*>(mouseDownHit_) ||
         dynamic_cast<FileGroupEntryItem*>(mouseDownHit_)) &&
        !snowdesktop::private_pointer::Active() && snowdesktop::touch_input::IsCurrentTouchInput();
    if (!dragSession_.IsActive() && mouseDown_ && mouseDownHit_ &&
        (mouseDownHit_->IsSelected() || pressedDockItemWithoutSelection || pressedTouchGroupTab))
    {
        if (!snowdesktop::native_item_drag_source::CanStart(mouseDownHit_))
            return;
        const bool dockItem = dynamic_cast<DockContainer*>(
            mouseDownHit_->GetContainer()) != nullptr;
        const int thresholdX = dockItem
            ? std::max(8, GetSystemMetrics(SM_CXDRAG)) : snowdesktop::drag_input_rules::kDesktopItemDragThreshold;
        const int thresholdY = dockItem
            ? std::max(8, GetSystemMetrics(SM_CYDRAG)) : snowdesktop::drag_input_rules::kDesktopItemDragThreshold;
        if (std::abs(current.x - mouseDownPoint_.x) > thresholdX ||
            std::abs(current.y - mouseDownPoint_.y) > thresholdY)
        {
            if (pendingWidgetButtonAction_ == WidgetHit::CollectionOpenBtn)
                pendingWidgetButtonAction_ = WidgetHit::None;
            auto capturedSource = snowdesktop::native_item_drag_source::Capture(mouseDownHit_,
                pressedDockItemWithoutSelection, [this, pressedTouchGroupTab](Container* source) {
                    if (pressedTouchGroupTab) return std::vector<Item*>{mouseDownHit_};
                    return source == dockFolderPopupContainer_.get() ? GetDockFolderPopupSelectedItems()
                        : source ? source->GetSelectedItems() : std::vector<Item*>{};
                });
            Container* source = capturedSource.source;
            auto sourceItems = std::move(capturedSource.items);
            // One-cell widgets are desktop items here. Keep the selection together.
            if (source == GetDesktopGrid() && std::ranges::any_of(sourceItems, [this](const Item* item) {
                const auto* widget = dynamic_cast<const WidgetContainer*>(item);
                return widget && widget->GetWidgetData() &&
                    snowdesktop::lua_stack::PositionLocked(widgets_, *widget->GetWidgetData());
            }))
            {
                rejectLockedDrag();
                return;
            }
            DragSourceList sourceList = BuildDragSourceList(sourceItems, source);
            if (sourceItems.empty())
            {
                return;
            }
            std::vector<RECT> visualItemBounds;
            visualItemBounds.reserve(sourceItems.size());
            const RECT fanPressedIcon = GetCollectionPopupFanDragBounds(mouseDownHit_);
            const bool fanDrag = !IsRectEmptyRect(fanPressedIcon);
            // Desktop icon drawing normally resolves its in-cell icon geometry
            // from the page currently beneath it. Retain the actual icon square
            // so paging to another grid cannot move the image inside its ghost.
            dragIconsOnly_ = fanDrag || (source == GetDesktopGrid() &&
                std::all_of(sourceItems.begin(), sourceItems.end(), [](Item* item) {
                    const auto* icon = dynamic_cast<const DesktopIcon*>(item);
                    const auto* data = icon ? icon->GetDesktopItem() : nullptr;
                    const auto* widget = dynamic_cast<const WidgetContainer*>(item);
                    return (data && !data->largeIcon) ||
                        (widget && widget->IsSingleCellIconMode());
                }));
            for (Item* item : sourceItems)
            {
                RECT bounds = fanDrag ? GetCollectionPopupFanDragBounds(item) :
                    (item ? item->GetBounds() : RECT{});
                // Keep the point grabbed on the animated Dock cell when the
                // drag crosses its threshold and the Dock changes layout.
                if (dockItem && item == mouseDownHit_ && !IsRectEmptyRect(dockPressedVisualBounds_))
                    bounds = dockPressedVisualBounds_;
                if (dragIconsOnly_ && !fanDrag && !IsRectEmptyRect(bounds))
                    bounds = GetItemIconRect(bounds);
                // Previously selected offscreen members still belong to the
                // payload; compact them at the grabbed icon instead of using
                // an unrelated desktop cell as a visual fallback.
                if (fanDrag && IsRectEmptyRect(bounds)) bounds = fanPressedIcon;
                visualItemBounds.push_back(bounds);
            }
            const size_t primaryVisualIndex = static_cast<size_t>(std::distance(
                sourceItems.begin(), std::find(sourceItems.begin(), sourceItems.end(), mouseDownHit_)));
            BeginDragSession(source, std::move(sourceItems), std::move(sourceList),
                mouseDownPoint_, current);
            if (rightButtonItemDrag_)
                suppressRightButtonUp_ = true;
            if (hwnd_ && IsWindow(hwnd_))
            {
                SetTimer(
                    hwnd_, kNativeDragHoverRecoveryTimerId,
                    kNativeDragHoverRecoveryIntervalMs,
                    nullptr);
            }
            dragSession_.SetVisualItemBounds(
                std::move(visualItemBounds), primaryVisualIndex);
            auto* listSource =
                dynamic_cast<ListContainer*>(source);
            const auto* popupWidget = GetOpenPopupWidget();
            const bool fromPopup = mouseDownHit_ == popupMouseDownItem_.get() && popupWidget;
            // Collection::SingleColumn describes its inline layout. A popup
            // row must use the popup's view even in large-folder mode.
            const bool sourceUsesList =
                fromPopup
                    ? UsesCollectionPopupList(*popupWidget)
                    : listSource && listSource->SingleColumn();
            const bool listIconDrag =
                sourceUsesList &&
                (dynamic_cast<DesktopIcon*>(mouseDownHit_) ||
                 dynamic_cast<FolderEntryIcon*>(mouseDownHit_));
            if (fanDrag)
            {
                // The fan label and its rotated AABB are not an icon grid cell.
                // Keep the icon-sized snapshot and desktop landing at the pointer.
                dragSession_.AnchorToPointer({
                    (fanPressedIcon.left + fanPressedIcon.right) / 2,
                    (fanPressedIcon.top + fanPressedIcon.bottom) / 2});
            }
            else if (listIconDrag)
            {
                const RECT pressedBounds =
                    mouseDownHit_->GetBounds();
                const RECT iconBounds =
                    GetItemIconRect(pressedBounds);
                if (!IsRectEmptyRect(iconBounds))
                {
                    dragSession_.AnchorToPointer({
                        iconBounds.left +
                            (iconBounds.right -
                                iconBounds.left) / 2,
                        iconBounds.top +
                            (iconBounds.bottom -
                                iconBounds.top) / 2
                    });
                }
            }
            // From this point the drag session owns the logical interaction.
            // Do not retain the original wrapper pointer across object rebuilds.
            mouseDownHit_ = nullptr;
            pendingPlainSelectionScope_.clear();
            ClearDockPressedState();
            pendingCtrlToggleDesktopIndex_ = static_cast<size_t>(-1);
            pendingCtrlToggleWidgetItem_ = nullptr;
            marqueeActive_ = false;
            marqueeWidgetIndex_ = static_cast<size_t>(-1);
            marqueeDockFolderPopup_ = false;
            // Classify the press, not the current pointer or the payload.
            // A member dragged out of a popup still belongs to that popup.
            if (!fromPopup && (dockItem || source == GetDesktopGrid() ||
                dragSession_.SourceList().hasWidgets))
            {
                DismissPopupsForDrag();
                if (!dragSession_.IsActive()) return;
            }
            if (source == GetDesktopGrid())
            {
                UpdateDragGroupOrigin();
            }
            else
            {
                RECT groupBounds{};
                bool hasBounds = false;
                for (auto* item : dragSession_.Items())
                {
                    if (!item) continue;
                    RECT bounds = item->GetBounds();
                    if (IsRectEmptyRect(bounds)) continue;
                    groupBounds = hasBounds ? UnionCopy(groupBounds, bounds) : bounds;
                    hasBounds = true;
                }
                if (hasBounds)
                {
                    dragGroupOriginX_ = groupBounds.left;
                    dragGroupOriginY_ = groupBounds.top;
                }
            }
        }
    }

        UpdateCollectionPopupDwell(current);
        UpdateCollectionGroupTabDwell(current);
    }

    bool memberDragModeChanged = false;
    const auto syncMemberDragMode = [&]() {
        memberDragModeChanged = false;
        if (mouseDownWidgetIndex_ >= widgets_.size()) return false;
        if (widgets_[mouseDownWidgetIndex_].type != DesktopWidgetType::LuaStack) return true;
        const bool detach = WantsLuaStackMemberDrag();
        if (detach == luaStackMemberDrag_.Armed()) return true;
        const std::wstring sourceId = widgets_[mouseDownWidgetIndex_].id;
        const auto* previous = ResolveLuaWidgetContent(&widgets_[mouseDownWidgetIndex_]);
        const std::wstring previousId = previous ? previous->id : L"";
        if (detach)
        {
            if (!luaStackMemberDrag_.Begin(widgets_, mouseDownWidgetIndex_))
            {
                CancelPointerPressWithoutCaptureRelease();
                snowdesktop::private_pointer::ReleasePointerCapture();
                return false;
            }
        }
        else luaStackMemberDrag_.Reset();
        RefreshDesktopStackStorageProjection();
        if (widgetEngine_)
        {
            widgetEngine_->BlurHostInput(false);
            UpdateHostInputImePosition();
            widgetEngine_->CancelInteractionPointerPress("desktop");
            if (!previousId.empty()) widgetEngine_->SetWidgetDesktopVisible(previousId, false);
        }
        if (!previousId.empty() && !luaWidgetPanelRequest_.modal && luaWidgetPanelRequest_.widgetId == previousId)
            CloseLuaWidgetPanel(previousId, "host");
        const size_t source = FindWidgetIndexById(sourceId);
        if (source >= widgets_.size() || widgets_[source].type != DesktopWidgetType::LuaStack ||
            widgetAction_ != WidgetAction::Move || luaWidgetPanelRequest_.modal)
        {
            CancelPointerPressWithoutCaptureRelease();
            snowdesktop::private_pointer::ReleasePointerCapture();
            return false;
        }
        mouseDownWidgetIndex_ = source;
        memberDragModeChanged = true;
        InvalidateDragStaticScene();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    };

    if (mouseDown_ && !dragSession_.IsActive()
        && (widgetAction_ == WidgetAction::PendingMove || widgetAction_ == WidgetAction::PendingResize)
        && mouseDownWidgetIndex_ < widgets_.size()
        && (std::abs(current.x - mouseDownPoint_.x) > kWidgetDragThreshold ||
            std::abs(current.y - mouseDownPoint_.y) > kWidgetDragThreshold))
    {
        if (snowdesktop::lua_stack::PositionLocked(widgets_, widgets_[mouseDownWidgetIndex_]))
        {
            rejectLockedDrag();
            return;
        }
        if (widgetAction_ == WidgetAction::PendingMove)
        {
            widgetAction_ = WidgetAction::Move;
            DismissPopupsForDrag();
            if (!mouseDown_ || widgetAction_ != WidgetAction::Move ||
                mouseDownWidgetIndex_ >= widgets_.size()) return;
            RevealDesktopIconsForDrag();
            UpdateDesktopStackStorageDrag();
            if (rightButtonItemDrag_) suppressRightButtonUp_ = true;
            if (pendingWidgetButtonAction_ == WidgetHit::CollectionOpenBtn)
                pendingWidgetButtonAction_ = WidgetHit::None;
        }
        else if (widgetAction_ == WidgetAction::PendingResize)
            widgetAction_ = WidgetAction::Resize;
        if (widgetAction_ == WidgetAction::Move)
            SetTimer(hwnd_, kNativeDragHoverRecoveryTimerId,
                kNativeDragHoverRecoveryIntervalMs, nullptr);
        UpdateWidgetHandleCursor(current);
        if (widgetEngine_)
            widgetEngine_->ClearInteractionHover();
        if (widgetAction_ == WidgetAction::Move && !syncMemberDragMode()) return;
        if (widgetAction_ == WidgetAction::Resize) HideDockWindowPreview();
        InvalidateRect(hwnd_, nullptr, FALSE);
        // The transition paint establishes source visibility (including a
        // stack's remaining member) and the initial overlay. Later samples update the
        // foreground composition without walking the complete desktop scene.
        PresentDesktopPointerUpdate();
    }

    // Widget resize preview
    if (widgetAction_ == WidgetAction::Resize && mouseDownWidgetIndex_ < widgets_.size())
    {
        extern inline const GridPage* FindGridPage(const std::vector<GridPage>&, const std::wstring&);
        const auto& widget = widgets_[mouseDownWidgetIndex_];
        const GridPage* page = FindGridPage(gridPages_, widget.gridCell.pageId);
        if (page)
        {
            int stepX = std::max(1, page->itemPitchWidth);
            int stepY = std::max(1, page->itemPitchHeight);
            int dCol = static_cast<int>(std::round(static_cast<double>(current.x - mouseDownPoint_.x) / static_cast<double>(stepX)));
            int dRow = static_cast<int>(std::round(static_cast<double>(current.y - mouseDownPoint_.y) / static_cast<double>(stepY)));

            GridCell cell = widgetDragOriginalCell_;
            GridSpan span = widgetDragOriginalSpan_;
            span.columns += dCol;
            span.rows += dRow;
            span = ClampWidgetGridSpan(widget, span,
                page->columns - cell.column, page->rows - cell.row);

            widgetPreviewCell_ = cell;
            widgetPreviewSpan_ = span;
        }
        ShowDragHintWindow(current, _LW("core.drag.resize_widget"));
        return;
    }

    // Widget drag preview
    if (widgetAction_ == WidgetAction::Move && mouseDownWidgetIndex_ < widgets_.size())
    {
        extern inline int SlotFromCell(const std::vector<GridPage>&, const GridCell&);
        extern inline const GridPage* FindGridPage(const std::vector<GridPage>&, const std::wstring&);

        const DesktopWidgetType movingType =
            widgets_[mouseDownWidgetIndex_].type;
        // Hovering a stack target must not resize the source preview, including
        // the next sample after leaving that target or changing modifiers.
        widgetPreviewSpan_ = widgetDragOriginalSpan_;
        namespace pair = snowdesktop::widget_pair_drop;
        widgetPairTargetIndex_ = static_cast<size_t>(-1);
        widgetPairAction_ = pair::Action::None;
        if (!syncMemberDragMode()) return;
        // A drop target at the edge still owns its preview and release, while
        // the edge tracks a held pointer independently of that target.
        const bool overPageCreationEdge = UpdateDragPageCreationHover(current);
        if (memberDragModeChanged)
        {
            const std::wstring sourceId = widgets_[mouseDownWidgetIndex_].id;
            PresentDesktopPointerUpdate();
            mouseDownWidgetIndex_ = FindWidgetIndexById(sourceId);
            if (mouseDownWidgetIndex_ >= widgets_.size() || widgets_[mouseDownWidgetIndex_].type != DesktopWidgetType::LuaStack)
            {
                CancelPointerPressWithoutCaptureRelease();
                snowdesktop::private_pointer::ReleasePointerCapture();
                return;
            }
        }
        if (luaStackMemberDrag_.Armed())
        {
            const size_t owner = luaStackMemberDrag_.OwnerIndex(widgets_);
            const size_t member = luaStackMemberDrag_.MemberIndex(widgets_);
            if (owner >= widgets_.size() || member >= widgets_.size())
            {
                CancelPointerPressWithoutCaptureRelease();
                snowdesktop::private_pointer::ReleasePointerCapture();
                return;
            }
            mouseDownWidgetIndex_ = owner;
            widgetCollectionGroupTargetIndex_ = static_cast<size_t>(-1);
            widgetCollectionGroupInsertIndex_ = static_cast<size_t>(-1);
            widgetDockTarget_ = false;
            widgetDockTargetContainer_ = nullptr;
            widgetPreviewSpan_ = widgetDragOriginalSpan_;
            if (PreviewDesktopBarWidgetDrop(widgets_[member].id, current, &luaStackMemberDrag_)) return;
            widgetPairTargetIndex_ = HitTestWidgetPairTarget(current, owner, {}, &luaStackMemberDrag_);
            const bool overStackTarget = widgetPairTargetIndex_ < widgets_.size();
            if (!overPageCreationEdge && overStackTarget)
            {
                SetPageNavHotEdgeHover(0);
                navAutoFlipDir_ = 0;
                navAutoFlipTick_ = 0;
            }
            else if (!overPageCreationEdge) UpdateWidgetDragPageNavigation(current);
            widgetPreviewCell_ = ResolveGridSpanDragCell(gridPages_, current,
                widgetDragAnchor_, widgetDragOriginalSpan_, GetFirstPageGridPage());
            if (!overStackTarget)
            {
                if (widgetSample == WidgetDragSample::Tracking)
                    ShowDragHintWindow(current, _LW("app.lua_stack.release"));
            }
            else if (CanStackLuaWidgets(owner, widgetPairTargetIndex_, &luaStackMemberDrag_))
            {
                widgetPairAction_ = pair::Action::CreateLuaStack;
                if (widgetSample == WidgetDragSample::Tracking)
                    ShowDragHintWindow(current, _LW("core.drag.create_lua_stack"), true);
            }
            else HideDragHintWindow();
            return;
        }
        bool dockEligibilityConfirmed = false;
        if (IsLuaDesktopSurface(widgets_[mouseDownWidgetIndex_]) &&
            IsBarWidgetPlacementDrag(dockEligibilityConfirmed))
        {
            if (PreviewDesktopBarWidgetDrop(widgets_[mouseDownWidgetIndex_].id, current, nullptr,
                dockEligibilityConfirmed)) return;
        }
        else if (std::exchange(barWidgetDesktopPreview_, false))
        {
            SetBarWidgetDropTarget({});
            if (StopBarWidgetRevealTracking()) RefreshBarWidgetPresentation();
        }
        const auto movingPayload = snowdesktop::slot_contract::
            PayloadForWidgetType(movingType);
        const bool movingCollection =
            snowdesktop::slot_contract::AcceptsSlotDrop(
                snowdesktop::slot_contract::
                    SlotSurfaceKind::Desktop,
                movingPayload,
                snowdesktop::slot_contract::
                    SlotSurfaceKind::CollectionGroup,
                snowdesktop::slot_contract::
                    DragRelation::CrossSurface);
        const bool movingFileSource =
            snowdesktop::slot_contract::AcceptsSlotDrop(
                snowdesktop::slot_contract::
                    SlotSurfaceKind::Desktop,
                movingPayload,
                snowdesktop::slot_contract::
                    SlotSurfaceKind::FileGroup,
                snowdesktop::slot_contract::
                    DragRelation::CrossSurface);
        const size_t groupTarget = movingCollection
            ? HitTestCollectionGroupIndex(
                current, mouseDownWidgetIndex_)
            : (movingFileSource
                ? HitTestFileGroupIndex(
                    current, mouseDownWidgetIndex_)
                : static_cast<size_t>(-1));
        UpdateWidgetGroupPlacement(groupTarget, current);
        if (groupTarget < widgets_.size())
        {
            SetWidgetDockPlacement(nullptr);
            if (widgetSample == WidgetDragSample::Tracking &&
                widgetCollectionGroupInsertIndex_ == static_cast<size_t>(-1))
                ShowDragHintWindow(current, _LW(movingCollection
                    ? "core.drag.move_collection_group" : "core.drag.move_file_group"));
            else HideDragHintWindow();
            return;
        }
        if (IsPointOccludedByOpenPopup(current))
        {
            widgetDockTarget_ = false;
            widgetDockTargetContainer_ = nullptr;
            widgetPreviewCell_ = widgetDragOriginalCell_;
            widgetPreviewSpan_ = widgetDragOriginalSpan_;
            ShowDragHintWindow(current, L"");
            return;
        }

        {
            snowdesktop::performance::Scope hit("input", "widget.pair.hit_test");
            widgetPairTargetIndex_ = HitTestWidgetPairTarget(current, mouseDownWidgetIndex_);
        }
        std::wstring pairHint;
        if (widgetPairTargetIndex_ < widgets_.size())
        {
            const int pairMods = rightButtonItemDrag_ ? MK_ALT :
                (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) < 0 ? MK_CONTROL : 0) |
                (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) < 0 ? MK_SHIFT : 0) |
                (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) < 0 ? MK_ALT : 0);
            widgetPairAction_ = ResolveWidgetPairAction(
                {mouseDownWidgetIndex_, {}}, widgetPairTargetIndex_, pairMods, pairHint);
            if (widgetPairAction_ != pair::Action::None)
            {
                widgetDockTarget_ = false;
                widgetDockTargetContainer_ = nullptr;
                if (!overPageCreationEdge)
                {
                    SetPageNavHotEdgeHover(0);
                    navAutoFlipDir_ = 0;
                    navAutoFlipTick_ = 0;
                }
                if (widgetSample == WidgetDragSample::Tracking)
                    ShowDragHintWindow(current, pairHint, true);
                return;
            }
        }

        DockContainer* dock = GetDockContainerAtPoint(current);
        const bool canDock = dock &&
            snowdesktop::slot_contract::AcceptsSlotDrop(
                snowdesktop::slot_contract::
                    SlotSurfaceKind::Desktop,
                movingPayload,
                snowdesktop::slot_contract::
                    SlotSurfaceKind::Dock,
                snowdesktop::slot_contract::
                    DragRelation::CrossSurface);
        if (canDock)
        {
            SetWidgetDockPlacement(dock, dock->GetInsertIndexAtPoint(current));
            if (widgetSample == WidgetDragSample::Tracking)
                ShowDragHintWindow(current, _LW("core.drag.move_widget_dock"));
            return;
        }
        widgetDockTarget_ = false;
        widgetDockTargetContainer_ = nullptr;
        widgetDockInsertIndex_ = 0;

        if (!overPageCreationEdge) UpdateWidgetDragPageNavigation(current);

        // Preview and button-up sampling share this target-sized grab anchor.
        GridCell cell = ResolveGridSpanDragCell(gridPages_, current,
            widgetDragAnchor_, widgetDragOriginalSpan_, GetFirstPageGridPage());
        if (!cell.pageId.empty())
        {
            widgetPreviewCell_ = cell;
        }
        if (widgetSample == WidgetDragSample::Release) return;
        std::wstring moveHint = pairHint.empty() ? _LW("core.drag.move_widget") : pairHint;
        if (movingType == DesktopWidgetType::LuaStack && !rightButtonItemDrag_)
            moveHint += std::wstring(L" · ") + _LW("core.drag.lua_stack_detach_hint");
        ShowDragHintWindow(current, moveHint);
        return;
    }

    if (dockRunningDrag_ && dragSession_.IsActive())
    {
        UpdateDockRunningDrag(current);
        SyncDragPreviewWindow();
        if (dragPreviewSynced) *dragPreviewSynced = true;
        return;
    }

    if (dragSession_.IsActive() && !dragSession_.Items().empty())
    {
        snowdesktop::outbound_drag::gesture.lastMove = GetTickCount64();
        dragSession_.UpdatePoint(current);
        int currentMods = 0;
        if (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000) currentMods |= MK_CONTROL;
        if (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000)    currentMods |= MK_ALT;
        if (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) & 0x8000)   currentMods |= MK_SHIFT;
        if (dragSession_.UpdateActionFromMods(currentMods))
        {
            // Move/copy changes whether the source icons belong to the
            // retained background. Repaint that transition before using a
            // foreground-only drop-feedback update.
            InvalidateRect(hwnd_, nullptr, FALSE);
        }

        if (IsNativeDockDropAt(current, dragSession_.SourceList()))
        {
            dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
            SyncDragPreviewWindow();
            if (dragPreviewSynced) *dragPreviewSynced = true;
            const auto hint = NativeDockDropHint(current, currentMods);
            if (hint.empty()) HideDragHintWindow();
            else ShowDragHintWindow(current, hint);
            return;
        }
        RevealSoftwareDesktopForDockDrag(current);
        // Tab landings replace the floating block. Resolve this sample's
        // landing first so the end-of-input presentation switches atomically.
        if (!snowdesktop::group_tab_drag_preview::CarriesTabs(dragSession_.SourceList()))
        {
            SyncDragPreviewWindow();
            if (dragPreviewSynced) *dragPreviewSynced = true;
        }
        // OLE uses the native mouse stream. The desktop gesture dispatcher
        // keeps ownership of touch contacts it handles directly.
        const bool overExternal = !snowdesktop::touch_input::routingTouch &&
            IsExternalDropWindowAt(current);

        if (overExternal)
        {
            if (snowdesktop::outbound_drag::entering) return;
            snowdesktop::outbound_drag::EntryScope entryScope;
            auto& outbound = snowdesktop::outbound_drag::gesture;
            DropPayload payload = DropPayload::From(dragSession_.Items());
            ComPtr<IDataObject> dataObj = CreateDataObjectForItems(dragSession_.Items());
            if (!dataObj && !outbound.dataFailed)
            {
                outbound.dataFailed = true;
                outbound.Log(L"data-unavailable", static_cast<DWORD>(payload.filePaths.size()));
            }
            if (dataObj)
            {
                const auto& sources = dragSession_.SourceList();
                const bool storedDockDrag = IsDockFileDrag(sources) &&
                    std::ranges::any_of(sources.entries, [&](const auto& entry) {
                        return IsStoredDesktopContentPath(entry.filePath);
                    });
                // Only actual files can outlive this gesture. Namespace items
                // retain their Shell-specific interfaces and synchronous rules.
                const bool filesOnly = !payload.filePaths.empty() && payload.filePaths.size() == payload.items.size() &&
                    std::ranges::all_of(payload.filePaths, [](const auto& path) {
                        return std::filesystem::path(path).is_absolute();
                    });
                const auto transfer = filesOnly ? snowdesktop::file_drag::OfferAsync(dataObj) : nullptr;
                DragSourceList dockFiles;
                std::vector<std::wstring> desktopFiles;
                if (storedDockDrag)
                {
                    // Only stable keys and paths are used by CompleteDockFileMove.
                    for (const auto& entry : sources.entries)
                        dockFiles.entries.push_back({.desktopKey = entry.desktopKey, .filePath = entry.filePath,
                            .dockReference = entry.dockReference, .fromDock = entry.fromDock});
                }
                else if (payload.hasDesktopIcons)
                {
                    for (const auto* source : payload.items)
                    {
                        const auto* icon = dynamic_cast<const DesktopIcon*>(source);
                        const auto* item = icon ? icon->GetDesktopItem() : nullptr;
                        if (item && item->selected && item->desktopIconClsid.empty() &&
                            std::filesystem::path(item->parsingName).is_absolute())
                            desktopFiles.push_back(item->parsingName);
                    }
                }
                auto removal = snowdesktop::CaptureDragSourceRemoval(
                    storedDockDrag ? dockFiles.FilePaths() : std::move(desktopFiles));
                const HWND nativeCaptureHwnd = snowdesktop::private_pointer::Capture();

                HideDragHintWindow();
                // Crossing into another process proves that this is a drag,
                // not a Dock click. Do not carry raw pressed-container
                // pointers through DoDragDrop's rebuilding message loop.
                ClearDockPressedState();
                ReleaseCapturePreservingPointerState();
                mouseDown_ = false;
                mouseDownHit_ = nullptr;
                SetPageNavHotEdgeHover(0);
                navAutoFlipDir_ = 0;
                navAutoFlipTick_ = 0;
                ResetDockHandoffDwell();
                CancelCollectionPopupDwell();
                CancelCollectionGroupTabDwell();

                // OLE now owns feedback while the pointer is over another
                // application. Clear both the custom ghost and the last
                // SnowDesktop drop indicator before entering its nested loop;
                // native feedback is restored only after DoDragDrop returns.
                dragSession_.SetVisualVisible(false);
                dragSession_.UpdateTarget(
                    nullptr, nullptr, HitRegion::None);
                if (snowdesktop::desktop_drop_feedback::HasSuspendedDesktopIconPreview(dragSession_))
                {
                    for (POINT hoverPoint : {oldMouse, current})
                    {
                        const RECT dirty = GetDesktopHoverDamage(hoverPoint, GetDockContainerAtPoint(hoverPoint));
                        if (!IsRectEmpty(&dirty)) InvalidateRect(hwnd_, &dirty, FALSE);
                    }
                }
                PresentOleDragInteractionFrame();

                bool oleUiPumpStarted =
                    hwnd_ && IsWindow(hwnd_) &&
                    SetTimer(
                        hwnd_, kOleDragUiPumpTimerId,
                        kOleDragUiPumpIntervalMs,
                        nullptr) != 0;

                OleDragDropAdapter* oleAdapter =
                    EnsureOleDragDropAdapter();
                DWORD oleEffect = DROPEFFECT_NONE;
                HRESULT hr = E_OUTOFMEMORY;
                bool nativeDragResumed = false;
                for (;;)
                {
                    dragDropController_.BeginSelfDrag();
                    oleEffect = DROPEFFECT_COPY |
                        DROPEFFECT_MOVE | DROPEFFECT_LINK;
                    ++outbound.calls;
                    outbound.feedback = MAXDWORD;
                    const auto call = outbound;
                    call.Log(L"ole-enter", oleEffect);
                    hr = oleAdapter
                        ? DoDragDrop(dataObj.Get(),
                            static_cast<IDropSource*>(oleAdapter),
                            oleEffect, &oleEffect)
                        : E_OUTOFMEMORY;
                    const bool nativeResumeRequested =
                        dragDropController_.
                            SelfDragNativeResumeRequested();
                    call.Log(nativeResumeRequested ? L"ole-return-desktop" : L"ole-exit", oleEffect, hr);
                    if (nativeResumeRequested) outbound.attempted = false;
                    dragDropController_.EndSelfDrag();
                    POINT resumePoint{};
                    const bool overDesktopSurface =
                        nativeResumeRequested &&
                        TryGetNativeDragResumePointFromCursor(
                            resumePoint);
                    const bool primaryButtonDown =
                        nativeResumeRequested &&
                        (snowdesktop::private_pointer::AsyncKeyState(PointerGestureVirtualKey()) &
                            0x8000) != 0;
                    const auto unwindAction =
                        snowdesktop::ole_drag_rules::
                            SelectSelfOleUnwindAction(
                                nativeResumeRequested,
                                overDesktopSurface,
                                primaryButtonDown,
                                dragSession_.IsActive() &&
                                    !dragSession_.Items().empty());
                    if (unwindAction == snowdesktop::
                            ole_drag_rules::SelfOleUnwindAction::
                                RestartOle)
                    {
                        // The pointer can cross the boundary again while OLE
                        // is unwinding. If the initiating button is still
                        // held, immediately give ownership back to a fresh OLE
                        // loop so an external release cannot be lost.
                        continue;
                    }
                    if (unwindAction == snowdesktop::
                            ole_drag_rules::SelfOleUnwindAction::
                                FinishOle)
                        break;

                    // DoDragDrop has fully unwound at this point. Release its
                    // data object and reset the Shell effect cursor before the
                    // custom ghost becomes visible again.
                    if (oleUiPumpStarted && hwnd_ &&
                        IsWindow(hwnd_))
                    {
                        KillTimer(hwnd_, kOleDragUiPumpTimerId);
                        oleUiPumpStarted = false;
                    }
                    dataObj.Reset();
                    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
                    if (unwindAction == snowdesktop::
                            ole_drag_rules::SelfOleUnwindAction::
                                ResumeNativeHeld)
                    {
                        const bool restoreFloatingDockCapture =
                            IsPersistentDockHostWindow(
                                nativeCaptureHwnd) &&
                            IsWindow(nativeCaptureHwnd) &&
                            IsWindowVisible(nativeCaptureHwnd);
                        const bool restoreFloatingPopupCapture =
                            nativeCaptureHwnd ==
                                floatingPopupHwnd_ &&
                            IsWindow(nativeCaptureHwnd) &&
                            IsWindowVisible(nativeCaptureHwnd);
                        const bool restoreNativeWidgetCapture =
                            NativeStorageActive() && nativeWidgets_ &&
                            nativeWidgets_->Owns(nativeCaptureHwnd) &&
                            IsWindowVisible(nativeCaptureHwnd);
                        HWND restoreCapture =
                            restoreFloatingDockCapture ||
                                restoreFloatingPopupCapture || restoreNativeWidgetCapture
                            ? nativeCaptureHwnd : hwnd_;
                        snowdesktop::private_pointer::SetPointerCapture(restoreCapture);
                        if (snowdesktop::private_pointer::Capture() != restoreCapture &&
                            restoreCapture != hwnd_)
                        {
                            restoreCapture = hwnd_;
                            snowdesktop::private_pointer::SetPointerCapture(restoreCapture);
                        }
                        if (snowdesktop::private_pointer::Capture() == restoreCapture)
                        {
                            mouseDown_ = true;
                            mouseDownHit_ = nullptr;
                            dragSession_.SetVisualVisible(true);
                            OnMouseMoveAt(0, resumePoint);
                            if (NativeStorageActive() && dragSession_.IsActive() &&
                                !IsWindowVisible(dragPreviewHwnd_))
                                SyncDragPreviewWindow();
                        }
                        else
                        {
                            CancelActiveItemDrag();
                        }
                    }
                    else
                    {
                        // The button may be released in the short interval
                        // between QueryContinueDrag and DoDragDrop returning.
                        // Commit exactly once at the live native point without
                        // reacquiring capture or flashing the custom ghost.
                        if (middleButtonWidgetMove_) OnMiddleButtonUpAt(0, resumePoint);
                        else if (rightButtonItemDrag_)
                            OnRightButtonUp(MAKELPARAM(resumePoint.x, resumePoint.y));
                        else OnLeftButtonUpAt(0, resumePoint);
                    }
                    PresentPointerInteractionFrame();
                    nativeDragResumed = true;
                    break;
                }
                if (oleUiPumpStarted && hwnd_ && IsWindow(hwnd_))
                    KillTimer(hwnd_, kOleDragUiPumpTimerId);
                if (nativeDragResumed)
                    return;

                // Ordinary completion, Escape and failure paths do not resume
                // the custom ghost, but they must still release objects that
                // can retain Shell drag UI before any reload or layout work.
                const bool confirmedExternalDrop = hr == DRAGDROP_S_DROP && !dragDropController_.SelfDragReturned();
                const bool move = confirmedExternalDrop && oleEffect == DROPEFFECT_MOVE;
                const auto settle = [this, storedDockDrag, dockFiles = std::move(dockFiles),
                    removal = std::move(removal)](bool removeSources) {
                    // The user can change selection while Explorer is working.
                    // Never use the live selection to finish an earlier move.
                    if (!storedDockDrag)
                    {
                        if (removeSources && !removal.sources.empty())
                        {
                            QueueShellFileOperation(std::vector<snowdesktop::ShellFileOperationStep>{removal},
                                [this](bool) { RequestShellRefresh(); });
                            RequestLayoutSave();
                        }
                        return;
                    }
                    const auto reconcile = [this, dockFiles](bool) {
                        shellModelWork_.Submit(L"dock-drag-out:" + std::to_wstring(++nativeDesktopDropSerial_),
                            [paths = dockFiles.FilePaths()]() mutable {
                                std::erase_if(paths, [](const auto& path) {
                                    return !snowdesktop::dock_pin_cleanup::IsMissingLocalFile(path);
                                });
                                return std::move(paths);
                            }, [this, dockFiles](const auto& removed) {
                                if (!removed.empty()) CompleteDockFileMove(dockFiles, removed);
                            }, controlHwnd_ ? controlHwnd_ : hwnd_, kBackgroundShellReadyMessage);
                    };
                    if (!removeSources) return reconcile(true);
                    QueueShellFileOperation(std::vector<snowdesktop::ShellFileOperationStep>{removal}, reconcile);
                };
                // StopShellFileOperationWorker cancels this token before draining
                // the completion window. An optimized move returns NONE even if
                // the later Shell notification says MOVE. Do not delete twice.
                const bool asynchronous = confirmedExternalDrop && snowdesktop::file_drag::PostWhenComplete(
                    transfer, controlHwnd_ ? controlHwnd_ : hwnd_, externalSlotReadStopSource_.get_token(),
                    [this, move, settle](bool performedMove) {
                        settle(move && performedMove);
                        RequestShellRefresh();
                    });
                const bool removeNow = !asynchronous && move &&
                    (!storedDockDrag || ShellRequestsSourceRemoval(dataObj.Get()));
                dataObj.Reset();
                if (confirmedExternalDrop && !asynchronous)
                {
                    settle(removeNow);
                }
                POINT finishedOlePoint{};
                if (dragDropController_.SelfDragReturned() ||
                    TryGetNativeDragResumePointFromCursor(
                        finishedOlePoint))
                {
                    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
                }

                if (!dragDropController_.SelfDragReturned())
                {
                    ClearSelection();
                    CancelActiveItemDrag();
                    if (!asynchronous) RequestShellRefresh();
                }
                else
                {
                    RequestLayoutSave();
                    CancelActiveItemDrag();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                // A self-drop can remove a Dock mapping while OLE still owns
                // the source wrappers. Discovery is safe after full unwind.
                if (generalSettings_.dockEnabled && !reloading_ &&
                    dockRunningWindowsRefreshTick_ == 0)
                    RefreshDockRunningWindows(false);
                return;
            }
        }

        const bool suppressDesktopWidgetTargets =
            SuppressDesktopWidgetDragTargets();
        if (suppressDesktopWidgetTargets)
        {
            SetPageNavHotEdgeHover(0);
            navAutoFlipDir_ = 0;
            navAutoFlipTick_ = 0;
        }
        else if (!UpdateDragPageNavigation(current))
            return;

        ResolveCurrentDragTargetAt(current);
        if (snowdesktop::desktop_drop_feedback::Target(dragSession_))
        {
            // Drop feedback lives on the foreground surface, but icon hover
            // pixels still belong to the background. Retire both hover states
            // before presenting the new feedback, including large-icon bounds.
            if (presentedDragFeedbackRevision_ == 0 ||
                desktopBackdropFullCollectionPending_ ||
                desktopWidgetCompositionFailurePending_)
            {
                // Keep first-layer migration and recovery in the original
                // root paint transaction, without an earlier child commit.
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            else
            {
                const bool oldMouseOverWidget = IsPointOverWidgetChrome(oldMouse);
                const bool newMouseOverWidget = IsPointOverWidgetChrome(current);
                // This branch is past the nested OLE loop. Merge old/new child
                // requests in the existing message-local batch and flush before
                // returning, including continuously varying chrome/content hover.
                desktopWidgetPointerBatchActive_ = true;
                for (const auto& widget : widgets_)
                {
                    if (desktopIconsHidden_ && !widget.keepWhenDesktopHidden)
                        continue;
                    const RECT frame = GetStandaloneWidgetFrameRect(widget);
                    if (IsRectEmptyRect(frame) ||
                        (!PtInRect(&frame, oldMouse) && !PtInRect(&frame, current)))
                        continue;
                    if (!QueueDesktopWidgetComposition(widget.id))
                        InvalidateRect(hwnd_, nullptr, FALSE);
                }

                // Background hover uses the complete cell, with widget occlusion
                // applied before comparing states. Crossing a widget edge inside
                // the same cell must erase its previous icon highlight too.
                for (const auto& entry : items_oo_)
                {
                    const auto* icon = dynamic_cast<const DesktopIcon*>(entry.get());
                    const auto* item = icon ? icon->GetDesktopItem() : nullptr;
                    if (!item || IsRectEmptyRect(item->bounds)) continue;
                    const bool oldHovered = !oldMouseOverWidget &&
                        PtInRect(&item->bounds, oldMouse);
                    const bool newHovered = !newMouseOverWidget &&
                        PtInRect(&item->bounds, current);
                    if (oldHovered == newHovered) continue;
                    RECT dirty = item->largeIcon
                        ? GetLargeIconFrameRect(*item) : item->bounds;
                    if (IsRectEmptyRect(dirty)) continue;
                    InflateRect(&dirty, 8, 8);
                    InvalidateRect(hwnd_, &dirty, FALSE);
                }
            }
        }

        std::wstring hint;
        if (const std::wstring removalHint = GetDockDragOutRemovalHint(current);
            !removalHint.empty())
            hint = removalHint;
        else if (generalSettings_.UsesContentStorage() &&
            snowdesktop::dock_drop_rules::WantsDesktopMapping(static_cast<DWORD>(currentMods)) &&
            dragSession_.Source() == GetDesktopGrid() &&
            dynamic_cast<DockContainer*>(dragSession_.TargetContainer()) &&
            dragSession_.TargetRegion() != HitRegion::Handoff && dragSession_.TargetRegion() != HitRegion::Blocked &&
            AreDesktopContentPaths(dragSession_.SourceList().FilePaths()))
            hint = _LW("core.dock.release_dock_map_full");
        else hint = GetCurrentDragTargetHint(currentMods);

        if (!UpdateWidgetPairDragHint(current, currentMods))
            ShowDragHintWindow(current, hint);
        return;
    }

    if (mouseDown_ && !mouseDownHit_ &&
        pendingWidgetButtonAction_ == WidgetHit::None)
    {
        if (std::abs(current.x - mouseDownPoint_.x) > 3 ||
            std::abs(current.y - mouseDownPoint_.y) > 3)
        {
            const bool startingMarquee = !marqueeActive_;
            const bool previewMarquee = folderPreview_ && marqueeDockFolderPopup_;
            if (startingMarquee && !previewMarquee)
            {
                dragRenderCache_.Reset();
                marqueeFullPresentPending_ = true;
            }
            marqueeActive_ = true;
            UpdateMarqueeSelection(current);
            if (previewMarquee) return;
            if (!startingMarquee &&
                marqueeWidgetIndex_ < widgets_.size() &&
                popupWidgetIndex_ != marqueeWidgetIndex_)
            {
                (void)QueueDesktopWidgetComposition(
                    widgets_[marqueeWidgetIndex_].id);
            }
            if (startingMarquee)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    {
        int oldHover = navHoverSide_;
        const bool oldHotEdge = navHotEdgeHover_;
        const bool oldHintVisible = navHotEdgeHintVisible_;
        RefreshPageNavHotEdgeHoverAt(current);
        const bool movingHotEdgeHint =
            navHotEdgeHintVisible_ && oldHintVisible &&
            navHotEdgeHover_ && oldHotEdge &&
            navHoverSide_ == oldHover &&
            oldMouse.y != current.y;
        if (navHoverSide_ != oldHover ||
            navHotEdgeHover_ != oldHotEdge ||
            movingHotEdgeHint)
        {
            RECT prevEdge{};
            RECT nextEdge{};
            GetNavHotEdgeRects(prevEdge, nextEdge);
            RECT dirty{};
            auto addDirty = [&](RECT value) {
                if (IsRectEmptyRect(value)) return;
                if (IsRectEmptyRect(dirty)) dirty = value;
                else UnionRect(&dirty, &dirty, &value);
            };
            if (oldHotEdge)
            {
                addDirty(oldHover < 0 ? prevEdge : nextEdge);
                if (oldHintVisible)
                    addDirty(GetPageNavHotEdgeHintBounds(
                        oldHover, oldMouse));
            }
            if (navHotEdgeHover_)
            {
                addDirty(navHoverSide_ < 0 ? prevEdge : nextEdge);
                if (navHotEdgeHintVisible_)
                    addDirty(GetPageNavHotEdgeHintBounds(
                        navHoverSide_, current));
            }
            InflateRect(&dirty, 4, 4);
            if (!IsRectEmptyRect(dirty))
                (void)PresentDesktopForegroundComposition(dirty);
        }
    }

    // Floating surfaces have their own hover presentation. Skip the desktop
    // hit tests before they walk the old and new points.
    if ((oldMouse.x != current.x || oldMouse.y != current.y) &&
        snowdesktop::floating_dock_rules::ShouldInvalidateDesktopHover(
            handlingFloatingDockInput_ || handlingFloatingPopupInput_))
    {
        struct MouseHoverVisual
        {
            const void* owner = nullptr;
            const void* target = nullptr;
            int kind = 0;
            size_t index = 0;
            bool continuous = false;
            const DesktopWidget* widget = nullptr;
            RECT bounds{};
            snowdesktop::widget_composition_layer_rules::
                PointerVisualLayer layer =
                    snowdesktop::widget_composition_layer_rules::
                        PointerVisualLayer::None;
        };
        auto sameHoverVisual = [](const MouseHoverVisual& a,
            const MouseHoverVisual& b) {
            return a.owner == b.owner &&
                a.target == b.target &&
                a.kind == b.kind &&
                a.index == b.index;
        };
        auto findHoverVisual = [&](POINT point) -> MouseHoverVisual {
            if (IsPointOccludedByLuaWidgetPanel(point)) return {};
            const bool collectionOccludesPoint = IsPointOccludedByOpenPopup(point);
            const auto* inactiveHost = collectionOccludesPoint ? nullptr : FindInactiveInlineFolderPreviewHostAtPoint(point);
            const InlineFolderPreviewProjection projection(inactiveHost ? this : nullptr,
                inactiveHost ? inactiveHost->id : std::wstring{});
            if (const DesktopWidget* popupWidget =
                    GetOpenPopupWidget();
                (inactiveHost || IsCollectionPopupInteractive()) &&
                (inactiveHost || !desktopIconsHidden_ || IsOpenPopupRetained()) &&
                popupWidget &&
                !IsRectEmptyRect(popupRect_) &&
                PtInRect(&popupRect_, point))
            {
                using snowdesktop::widget_composition_layer_rules::PointerVisualLayer;
                const DesktopWidget* previewHost = nullptr;
                if (folderPreview_ && folderPreview_->inlineBounds)
                {
                    const size_t host = FindWidgetIndexById(folderPreview_->hostWidgetId);
                    if (host < widgets_.size()) previewHost = &widgets_[host];
                }
                const auto layer = previewHost ? PointerVisualLayer::Widget : PointerVisualLayer::Foreground;
                const auto* hoverOwner = previewHost ? previewHost : popupWidget;
                RECT content = GetCollectionPopupContentRect(popupRect_);
                if (PtInRect(&content, point))
                {
                    const size_t popupItemCount =
                        GetPopupItemCount(*popupWidget);
                    for (size_t i = 0;
                         i < popupItemCount; ++i)
                    {
                        RECT itemRect = GetCollectionPopupItemRect(popupRect_, i);
                        if (itemRect.bottom <= content.top || itemRect.top >= content.bottom)
                            continue;
                        if (HitTestCollectionPopupItem(popupRect_, i, point))
                            return {
                                hoverOwner, hoverOwner, 1, i, false,
                                previewHost, popupRect_, layer };
                    }
                }
                if (UsesCollectionPopupFan(*popupWidget) &&
                    GetPopupItemCount(*popupWidget) > 0 &&
                    snowdesktop::collection_popup_layout::FanItemContains(
                        GetCollectionPopupFanItem(popupRect_, GetPopupItemCount(*popupWidget)), point))
                    return {popupWidget, popupWidget, 3, 0, true, nullptr, popupRect_,
                        snowdesktop::widget_composition_layer_rules::PointerVisualLayer::Foreground};
                return {
                    hoverOwner, hoverOwner, 2, 0, true, previewHost, popupRect_, layer };
            }

            if (collectionOccludesPoint) return {};

            if (DockContainer* dock = GetDockContainerAtPoint(point))
            {
                if (dock->ContainsInteractivePoint(point))
                {
                    const auto dockLayer =
                        IsDockHostedByPersistentHost(dock) ||
                            (desktopIconsHidden_ && !IsRetainedContainer(dock))
                        ? snowdesktop::widget_composition_layer_rules::PointerVisualLayer::None
                        : snowdesktop::widget_composition_layer_rules::PointerVisualLayer::Foreground;
                    if (DockEntryItem* entry = dock->EntryAtPoint(point))
                        return {
                            dock, entry, 8, entry->GetEntryIndex(), true,
                            nullptr, {},
                            dockLayer };
                    if (DockRunningItem* item = dock->RunningItemAtPoint(point))
                        return {
                            dock, item, 12, item->GetRunningIndex(), true,
                            nullptr, {},
                            dockLayer };
                    if (DockFrequentItem* item = dock->FrequentItemAtPoint(point))
                        return {
                            dock, item, 11, item->GetItemIndex(), true,
                            nullptr, {},
                            dockLayer };
                    if (dock->IsWindowsButtonPoint(point))
                        return {
                            dock, dock, 13, 0, true, nullptr, {},
                            dockLayer };
                    if (dock->IsSearchPoint(point))
                        return {
                            dock, dock, 9, 0, true, nullptr, {},
                            dockLayer };
                    return {
                        dock, dock, 10, 0, true, nullptr, {},
                        dockLayer };
                }
            }

            for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
            {
                if (desktopIconsHidden_ &&
                    !IsRetainedContainer(it->get()))
                    continue;
                auto* widget = dynamic_cast<WidgetContainer*>(it->get());
                if (!widget)
                    continue;
                DesktopWidget* widgetData = widget->GetWidgetData();
                RECT frame = widgetData && widget->IsSingleCellIconMode()
                    ? GetStandaloneWidgetFrameRect(*widgetData)
                    : widget->GetFrameRect();
                if (IsRectEmptyRect(frame) || !PtInRect(&frame, point))
                    continue;

                const WidgetHit hit = widget->HitTestWidget(point);
                if (hit == WidgetHit::Content)
                {
                    RECT content = widget->GetContentViewportRect();
                    if (!IsRectEmptyRect(content) && PtInRect(&content, point))
                    {
                        const auto& slots = widget->GetSlots();
                        for (const auto& slot : slots)
                        {
                            if (!slot)
                                continue;
                            RECT slotRect = slot->GetBounds();
                            if (IsRectEmptyRect(slotRect) || !PtInRect(&slotRect, point))
                                continue;
                            RECT visible{};
                            if (!IntersectRect(&visible, &slotRect, &content))
                                continue;
                            Item* item = slot->GetItem();
                            const bool selectedNeedsHover =
                                widgetData &&
                                widgetData->type ==
                                    DesktopWidgetType::Collection &&
                                snowdesktop::collection_titleless_rules::
                                    IsActive(
                                        widgetData->largeFolderTitleless,
                                        widgetData->gridSpan.columns,
                                        widgetData->gridSpan.rows);
                            if (item &&
                                (!item->IsSelected() ||
                                    selectedNeedsHover))
                                return {
                                    widgetData, slot.get(), 3,
                                    slot->GetIndex(), false,
                                    widgetData, frame,
                                    snowdesktop::widget_composition_layer_rules::
                                        PointerVisualLayer::Widget };
                            break;
                        }
                    }
                    return {
                        widgetData, widgetData, 4, 0, false,
                        widgetData, frame,
                        snowdesktop::widget_composition_layer_rules::
                            PointerVisualLayer::Widget };
                }

                return {
                    widgetData,
                    widgetData,
                    5,
                    static_cast<size_t>(hit),
                    hit != WidgetHit::None,
                    widgetData,
                    frame,
                    snowdesktop::widget_composition_layer_rules::
                        PointerVisualLayer::Widget
                };
            }

            const size_t standalone = HitTestStandaloneWidgetIndex(point);
            if (standalone < widgets_.size())
            {
                const WidgetHit hit = HitTestStandaloneWidget(standalone, point);
                return {
                    &widgets_[standalone],
                    &widgets_[standalone],
                    6,
                    static_cast<size_t>(hit),
                    hit != WidgetHit::Content && hit != WidgetHit::None,
                    &widgets_[standalone],
                    GetStandaloneWidgetFrameRect(widgets_[standalone]),
                    snowdesktop::widget_composition_layer_rules::
                        PointerVisualLayer::Widget
                };
            }

            for (int i = static_cast<int>(items_oo_.size()) - 1; i >= 0; --i)
            {
                auto* icon = dynamic_cast<DesktopIcon*>(items_oo_[i].get());
                if (!icon)
                    continue;
                DesktopItem* item = icon->GetDesktopItem();
                if (!item || item->selected || IsRectEmptyRect(item->bounds))
                    continue;
                if (desktopIconsHidden_ && !IsRetainedLargeIcon(*item)) continue;
                if (!item->layoutKey.empty() &&
                    collectedKeysCache_.count(ToUpperInvariant(item->layoutKey)))
                    continue;
                if (PtInRect(&item->bounds, point))
                {
                    RECT paintBounds = item->bounds;
                    // The centered hover stroke reaches one pixel outside the cell.
                    InflateRect(&paintBounds, 1, 1);
                    return {
                        item, item, 7, 0, false, nullptr, paintBounds,
                        snowdesktop::widget_composition_layer_rules::
                            PointerVisualLayer::Background };
                }
            }

            return {};
        };

        const MouseHoverVisual oldVisual = findHoverVisual(oldMouse);
        const MouseHoverVisual newVisual = findHoverVisual(current);
        bool dockHoverPresentationTracked = false;
        for (const auto& container : containers_)
        {
            auto* dock = dynamic_cast<DockContainer*>(
                container.get());
            if (!dock ||
                IsDockHostedByPersistentHost(dock) ||
                (desktopIconsHidden_ &&
                    !IsRetainedContainer(dock)))
            {
                continue;
            }
            if (snowdesktop::dock_magnification::
                    ShouldTrackHoverPresentation(
                        dock->GetInteractiveBounds(),
                        oldMouse, current))
            {
                dockHoverPresentationTracked = true;
                break;
            }
        }
        const bool hoverChanged = !sameHoverVisual(oldVisual, newVisual);
        const bool needsContinuousHoverPaint =
            (oldVisual.owner && oldVisual.continuous) ||
            (newVisual.owner && newVisual.continuous) ||
            dockHoverPresentationTracked;
        const auto isDesktopDockVisual = [](const MouseHoverVisual& visual) {
            return visual.kind >= 8 && visual.kind <= 13 &&
                snowdesktop::widget_composition_layer_rules::
                    NeedsForegroundPaint(visual.layer);
        };
        const bool dockHoverActive =
            isDesktopDockVisual(oldVisual) ||
            isDesktopDockVisual(newVisual) ||
            dockHoverPresentationTracked;
        if (marqueeActive_ || hoverChanged || needsContinuousHoverPaint)
        {
            auto refreshWidgetVisual = [&](
                    const MouseHoverVisual& visual) {
                using namespace
                    snowdesktop::widget_composition_layer_rules;
                if (!NeedsWidgetSurfaceRefresh(visual.layer) ||
                    !visual.widget)
                {
                    return;
                }
                (void)QueueDesktopWidgetComposition(visual.widget->id);
            };
            refreshWidgetVisual(oldVisual);
            if (newVisual.widget != oldVisual.widget)
                refreshWidgetVisual(newVisual);

            RECT backgroundDirty{};
            RECT foregroundDirty{};
            auto includeDesktopVisual = [&](
                    const MouseHoverVisual& visual) {
                using namespace
                    snowdesktop::widget_composition_layer_rules;
                RECT* dirty = nullptr;
                if (NeedsBackgroundPaint(visual.layer))
                    dirty = &backgroundDirty;
                else if (NeedsForegroundPaint(visual.layer))
                    dirty = &foregroundDirty;
                if (!dirty || IsRectEmptyRect(visual.bounds))
                {
                    return;
                }
                if (IsRectEmptyRect(*dirty))
                    *dirty = visual.bounds;
                else
                    UnionRect(dirty, dirty, &visual.bounds);
            };
            includeDesktopVisual(oldVisual);
            includeDesktopVisual(newVisual);
            if (dockHoverActive && !marqueeActive_)
            {
                for (const auto& container : containers_)
                {
                    auto* dock = dynamic_cast<DockContainer*>(
                        container.get());
                    if (!dock || IsDockHostedByPersistentHost(dock) ||
                        (desktopIconsHidden_ && !IsRetainedContainer(dock)))
                        continue;
                    // The old/current owner and the focus-retention strip can
                    // need clearing even after the latest hit test moved focus.
                    // Other live magnification tracks still own their exit pixels.
                    if (dock != oldVisual.owner && dock != newVisual.owner &&
                        !dock->IsMagnificationAnimating() &&
                        !snowdesktop::dock_magnification::ShouldTrackHoverPresentation(
                            dock->GetInteractiveBounds(), oldMouse, current))
                        continue;
                    // Dock hit-testing updates a hysteresis-backed focus
                    // rect. Reconstructing the old title/panel after resolving
                    // the current point can therefore miss pixels from the
                    // last presented frame. Redraw one bounded, focus-neutral
                    // envelope that covers every magnified icon and every
                    // possible title position.
                    const RECT hoverEnvelope =
                        snowdesktop::floating_dock_rules::
                            ExpandHostForTitleLayer(
                                dock->GetInteractiveBounds(),
                                dock->Position());
                    if (IsRectEmptyRect(foregroundDirty))
                        foregroundDirty = hoverEnvelope;
                    else
                        UnionRect(
                            &foregroundDirty,
                            &foregroundDirty,
                            &hoverEnvelope);
                }
                if (!IsRectEmptyRect(foregroundDirty))
                    InflateRect(&foregroundDirty, 4, 4);
            }
            using namespace
                snowdesktop::widget_composition_layer_rules;
            const bool needsBackgroundPaint = marqueeActive_ ||
                NeedsBackgroundPaint(oldVisual.layer) ||
                NeedsBackgroundPaint(newVisual.layer);
            const bool needsForegroundPaint =
                NeedsForegroundPaint(oldVisual.layer) ||
                NeedsForegroundPaint(newVisual.layer) ||
                dockHoverActive;
            if (needsForegroundPaint && !marqueeActive_)
            {
                if (!IsRectEmptyRect(foregroundDirty))
                {
                    (void)PresentDesktopForegroundComposition(
                        foregroundDirty);
                }
                else
                {
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            if (needsBackgroundPaint)
            {
                InvalidateRect(
                    hwnd_,
                    IsRectEmptyRect(backgroundDirty)
                        ? nullptr : &backgroundDirty,
                    FALSE);
            }
            if (needsBackgroundPaint && !marqueeActive_ &&
                snowdesktop::desktop_hover_rules::
                    ShouldPresentSynchronously(
                        hoverChanged,
                        dockHoverActive))
            {
                // Hover state is pointer feedback, not an animation frame.
                // WM_PAINT has lower queue priority than pointer and animated
                // window traffic, so a plain invalidation can remain pending
                // until Quick Navigation finishes and then replay stale
                // transitions. Present each target change in this input
                // message; Dock additionally needs continuous movement.
                PresentDesktopPointerUpdate();
            }
        }

        {
            bool hoverOnlyVisibilityChanged = false;
            for (size_t widgetIndex = 0;
                 widgetIndex < widgets_.size();
                 ++widgetIndex)
            {
                const auto& w = widgets_[widgetIndex];
                if (!w.ViewHoverOnly())
                    continue;
                const RECT frame = GetDesktopWidgetHoverFrameRect(
                    w, GetStandaloneWidgetFrameRect(w));
                const bool ownsInlinePreview = GetInlineFolderPreviewData(w) != nullptr;
                const auto pointerInFrame = [&](POINT point) {
                    return PtInRect(&frame, point) != FALSE &&
                        !IsPointOccludedByLuaWidgetPanel(point) &&
                        (ownsInlinePreview || !IsPointOccludedByOpenPopup(point));
                };
                const bool interactionRetained =
                    popupWidgetIndex_ == widgetIndex ||
                    RetainsInlineFolderPreview(w) ||
                    (!interactionPinnedWidgetId_.empty() &&
                        interactionPinnedWidgetId_ == w.id) ||
                    snowdesktop::widget_visibility_rules::
                        ShouldRetainForKeyboardNavigation(
                            keyboardNavVisualFocus_,
                            keyboardNavInsideWidget_,
                            keyboardNavWidgetIndex_,
                            widgetIndex);
                const auto shouldRender = [&](bool pointerInside) {
                    return snowdesktop::widget_visibility_rules::
                        ShouldRenderWidget(
                            w.ViewHoverOnly(),
                            dragSession_.IsActive(),
                            dragDropController_.IsExternalDragActive(),
                            widgetAction_ == WidgetAction::Move,
                            w.selected,
                            HasSelectedFilesInWidget(widgetIndex),
                            interactionRetained,
                            pointerInside);
                };
                if (shouldRender(pointerInFrame(oldMouse)) ==
                    shouldRender(pointerInFrame(current)))
                    continue;
                hoverOnlyVisibilityChanged = true;
                break;
            }
            if (hoverOnlyVisibilityChanged)
                PresentPassiveHoverVisualChange(oldMouse);
        }
    }
    RecordShellHoverTrace(
        ShellHoverTraceEvent::MouseMoveEnd,
        current);
}
