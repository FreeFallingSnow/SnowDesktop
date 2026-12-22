#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "app/dock/persistent_dock_host.h"
#include "app/navigation/quick_navigation_state.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "app/popup/categorized_popup_scope.h"
#include "navigation/quick_navigation_rules.h"
#include "widgets/single_cell_widget_rules.h"

#include <functional>

// Mouse-wheel routing across active drag, popup and widget containers.

void DesktopApp::InvalidateCollectionPopupControls(bool immediate)
{
    if (!GetOpenPopupWidget()) return;
    if (folderPreview_ && folderPreview_->inlineBounds)
    {
        if (dcompDevice_ && dcompVisual_ && !desktopBackdropFullCollectionPending_)
            (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
        else if (hwnd_)
            InvalidateRect(hwnd_, &*folderPreview_->inlineBounds, FALSE);
        return;
    }
    InvalidateCollectionPopupContent();
    if (IsCollectionPopupHostedByFloatingWindow())
        InvalidateFloatingPopupWindow(immediate);
    else
        InvalidateCollectionPopupAnimation(false);
}

void DesktopApp::InvalidateWidgetControls(const WidgetContainer& owner, bool immediate)
{
    const auto* data = owner.GetWidgetData();
    if (!data) return;
    const bool popupOwner = data == GetOpenPopupWidget();
    if (data->IsProjectedStorage() && NativeStorageActive() && nativeWidgets_)
    {
        nativeWidgets_->Invalidate(data->id, std::nullopt);
        if (popupOwner) InvalidateCollectionPopupControls(immediate);
        return;
    }
    const auto index = FindWidgetIndexById(data->id);
    if (index < widgets_.size() && &widgets_[index] == data &&
        (!IsGroupedWidget(*data) || IsPresentedStackStorage(*data)) && !IsRectEmpty(&data->bounds) &&
        !snowdesktop::single_cell_widget::IsDesktopSingleCell(*data))
    {
        // A shared popup view can temporarily be laid out in popup coordinates.
        // Let the desktop restore its own geometry before it draws that owner.
        if (popupOwner || data->ViewHoverOnly() || desktopBackdropFullCollectionPending_ ||
            !dcompDevice_ || !dcompVisual_)
        {
            RECT bounds = GetStandaloneWidgetFrameRect(*data);
            InflateRect(&bounds, 4, 4);
            if (hwnd_) InvalidateRect(hwnd_, &bounds, FALSE);
        }
        else
            (void)QueueDesktopWidgetComposition(data->id);
    }
    if (popupOwner) InvalidateCollectionPopupControls(immediate);
}

void DesktopApp::OnMouseWheel(WPARAM wp, LPARAM lp, std::optional<bool> touchFanTarget)
{
    CancelRenameClick();
    if (renameController_.BlocksScrolling())
        return;

    POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    ScreenToClient(hwnd_, &pt);
    int currentMods = 0;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000) currentMods |= MK_CONTROL;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000)    currentMods |= MK_ALT;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) & 0x8000)   currentMods |= MK_SHIFT;
    if (dragSession_.IsActive())
        dragSession_.UpdateActionFromMods(
            currentMods,
            dragDropController_.IsExternalDragActive()
                ? DropAction::Copy : DropAction::Move);

    const bool overStackIndicator = IsLuaStackIndicatorVisible() &&
        PtInRect(&luaStackIndicator_.bounds, pt);
    if (!overStackIndicator && IsPointOccludedByLuaWidgetPanel(pt))
    {
        if (!luaWidgetPanelAnimation_.IsInteractive()) return;
        const RECT panel = GetLuaWidgetPanelRect();
        if (!LuaWidgetPanelContains(panel, pt)) return;
        const RECT content =
            GetLuaWidgetPanelContentRect();
        if (!PtInRect(&content, pt))
        {
            if (widgetEngine_ && widgetEngine_->HandleHostUiPointer(
                    luaWidgetPanelRequest_.widgetId,
                    pt.x - content.left, pt.y - content.top,
                    GET_WHEEL_DELTA_WPARAM(wp), true,
                    luaWidgetPanelRequest_.surface, snowdesktop::touch_input::panHorizontal))
                (void)PresentDesktopForegroundComposition(
                    GetLuaWidgetPanelRect());
            return;
        }
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        const int localX = pt.x - content.left;
        const int localY = pt.y - content.top;
        const std::string& surface = luaWidgetPanelRequest_.surface;
        if (widgetEngine_ &&
            !widgetEngine_->HandleHostUiPointer(
                luaWidgetPanelRequest_.widgetId,
                localX, localY, delta, true, surface, snowdesktop::touch_input::panHorizontal) &&
            !snowdesktop::touch_input::panHorizontal.value_or(false))
        {
            const char* eventName = surface == "dialog"
                ? "onDialogWheel"
                : (surface == "popover" ? "onPopoverWheel" : "onPanelWheel");
            widgetEngine_->InvokeMouseEvent(
                luaWidgetPanelRequest_.widgetId, eventName, localX, localY, 0, delta);
        }
        UpdateHostInputImePosition();
        (void)PresentDesktopForegroundComposition(GetLuaWidgetPanelRect());
        return;
    }

    if (quickNavigation_->open)
    {
        RECT overlay = quickNavigation_->rect;
        if (PtInRect(&overlay, pt))
        {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (quickNavigation_->initialJumpOpen)
            {
                InvalidateQuickNavigationWindow(true);
                return;
            }
            RECT tabs = GetQuickNavigationTabsRect(overlay);
            if (GetQuickNavigationEffectiveSearchText().empty() &&
                PtInRect(&tabs, pt))
            {
                if (pt.x >=
                    GetQuickNavigationTabsStart(
                        overlay))
                {
                    int maxTabScroll =
                        GetQuickNavigationMaxTabScrollOffset(
                            overlay);
                    snowdesktop::quick_navigation_rules::SetTabScrollOffset(
                        std::clamp(
                            quickNavigation_->tabScrollOffset -
                                delta / 2,
                            0, maxTabScroll),
                        quickNavigation_->tabScrollOffset,
                        quickNavigation_->tabDragIndex != static_cast<size_t>(-1),
                        quickNavigation_->tabDragStartPoint,
                        quickNavigation_->tabDragDeltaX);
                }
            }
            else
            {
                int maxScroll = GetQuickNavigationMaxScrollOffset(overlay);
                quickNavigation_->scrollOffset = std::clamp(quickNavigation_->scrollOffset - delta / 2, 0, maxScroll);
            }
            InvalidateQuickNavigationWindow(true);
            return;
        }
    }

    if (!IsPointOccludedByOpenPopup(pt))
        ActivateInlineFolderPreviewAtPoint(pt);
    const auto refreshDragAfterScroll = [&]() -> bool
    {
        if (!dragSession_.IsActive()) return false;
        RefreshDragTargetAt(pt, currentMods);
        InvalidateDragStaticScene();
        return true;
    };
    const auto routeStorageWheel = [&](const DesktopWidget* storage, bool canScroll, int delta) {
        if (!storage || !IsPresentedStackStorage(*storage) || !delta ||
            snowdesktop::touch_input::panHorizontal.value_or(false))
            return false;
        const auto owner = snowdesktop::lua_stack::Owner(widgets_, storage->id);
        const auto& stackId = widgets_[owner].id;
        const bool interactionBlocksPaging = dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
            mouseDown_ || widgetAction_ != WidgetAction::None;
        if (canScroll || interactionBlocksPaging)
        {
            luaStackWheel_.Hold(stackId, GetTickCount64());
            return false;
        }
        (void)ScrollLuaWidgetStack(stackId, delta);
        return true;
    };
    const auto routeStorageEdge = [&](const DesktopWidget* storage, int offset, int maximum, int delta) {
        return routeStorageWheel(storage, delta > 0 ? offset > 0 : offset < maximum, delta);
    };
    using GridTitleSurface = snowdesktop::ItemTitleRenderer::GridTitleSurface;
    const int titleWheelDelta = GET_WHEEL_DELTA_WPARAM(wp);
    const bool canScrollTitle = !snowdesktop::touch_input::panHorizontal.value_or(false) &&
        !dragSession_.HasContext() && !dragDropController_.IsTransportActive() &&
        !mouseDown_ && widgetAction_ == WidgetAction::None;
    auto* popupWidget = GetOpenPopupWidget();
    const auto popupStorage = [&]() -> const DesktopWidget* {
        if (popupAnchoredToDock_) return nullptr;
        if (!dockFolderPopupOpen_) return popupWidget;
        if (const auto* component = GetFolderPreviewComponent()) return component;
        const size_t mapping = FindWidgetIndexById(dockFolderPopupMappingWidgetId_);
        return mapping < widgets_.size() ? &widgets_[mapping] : nullptr;
    };
    const bool popupInteractive = popupWidget && IsCollectionPopupInteractive() &&
        (!desktopIconsHidden_ || IsOpenPopupRetained());
    const bool fan = popupInteractive && UsesCollectionPopupFan(*popupWidget);
    // The fan owns its layout rectangle, including the space between items.
    if (touchFanTarget.value_or(false) || (fan && !touchFanTarget.has_value() &&
            HitTestCollectionPopupFanScroll(GetCollectionPopupRect(*popupWidget), pt)))
    {
        if (fan)
        {
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const double steps = static_cast<double>(delta) / WHEEL_DELTA;
            const double previous = popupFanScroll_.target;
            ScrollCollectionPopupFan(snowdesktop::touch_input::routingTouch ? steps : -steps);
            if (routeStorageWheel(popupStorage(), popupFanScroll_.target != previous, delta)) return;
            (void)refreshDragAfterScroll();
        }
        return;
    }

    if (popupInteractive && !fan && !touchFanTarget.has_value())
    {
        RECT popup =
            GetCollectionPopupRect(*popupWidget);
        const auto presented = GetPresentedCollectionPopupGeometry();
        if (PtInRect(&presented.panel, pt))
        {
            RECT titleDamage{};
            if (canScrollTitle && itemTitleRenderer_.TryScrollGridTitle(
                    popupWidget->id, GridTitleSurface::Popup, pt, titleWheelDelta, titleDamage))
            {
                if (folderPreview_ && folderPreview_->inlineBounds && dcompDevice_ && dcompVisual_ &&
                    !desktopBackdropFullCollectionPending_)
                    (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId, titleDamage);
                else
                    InvalidateCollectionPopupControls(true);
                return;
            }
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const auto* storage = popupStorage();
            if (auto* group = GetGroupPopupView())
            {
                const RECT frame = GetCategorizedPopupFrame(popup);
                group->SetPopupFrame(&frame);
                bool tabsChanged = false;
                if (group->TryScrollTabs(pt, delta, &tabsChanged))
                {
                    if (tabsChanged)
                    {
                        if (refreshDragAfterScroll()) (void)PresentDesktopForegroundComposition(presented.panel);
                        else InvalidateWidgetControls(*group, true);
                    }
                    return;
                }
                const int offset = group->GetScrollOffset();
                const int maximum = group->GetMaxScrollOffset();
                if (routeStorageEdge(storage, offset, maximum, delta)) return;
                const int next = std::clamp(offset - delta / 2, 0, maximum);
                group->SetContentScrollOffset(next);
                if (auto* files = dynamic_cast<FileGroup*>(group)) files->InvalidateHostedView();
                else group->InvalidateSlots();
                (void)refreshDragAfterScroll();
                (void)PresentDesktopForegroundComposition(presented.panel);
                return;
            }
            std::optional<std::pair<int, int>> searchScroll;
            bool appliedSearchScroll = false;
            if (auto* view = GetCategorizedPopupView())
            {
                CategorizedPopupScope scope(view, GetCategorizedPopupFrame(popup));
                if (bool tabsChanged = false; view->TryScrollTabs(pt, delta, &tabsChanged))
                {
                    if (tabsChanged) InvalidateWidgetControls(*view, true);
                    return;
                }
                const int offset = view->GetScrollOffset();
                const int maximum = view->GetMaxScrollOffset();
                const bool searchAtStackEdge = view->UsesFolderSearch() && storage &&
                    IsPresentedStackStorage(*storage) && (delta > 0 ? offset <= 0 : offset >= maximum);
                appliedSearchScroll = !searchAtStackEdge && view->IsSearchActive() &&
                    view->SetFolderSearchScrollOffset(offset - delta / 2);
                if (searchAtStackEdge || appliedSearchScroll)
                    searchScroll.emplace(offset, maximum);
            }
            if (searchScroll)
            {
                // A page switch can replace the popup container. Release its
                // temporary geometry before handing the wheel to the stack.
                if (!routeStorageEdge(storage, searchScroll->first, searchScroll->second, delta) && appliedSearchScroll)
                {
                    (void)refreshDragAfterScroll();
                    (void)PresentDesktopForegroundComposition(presented.panel);
                }
                return;
            }
            int maxScroll =
                GetCollectionPopupMaxScrollOffset(
                    *popupWidget, popup);
            if (routeStorageEdge(storage, popupScrollOffset_, maxScroll, delta)) return;
            popupScrollOffset_ = std::clamp(popupScrollOffset_ - delta / 2, 0, maxScroll);
            if (marqueeActive_ &&
                ((dockFolderPopupOpen_ &&
                  marqueeDockFolderPopup_) ||
                 (!dockFolderPopupOpen_ &&
                  marqueeWidgetIndex_ ==
                    popupWidgetIndex_)))
                UpdateMarqueeSelection(pt);
            (void)refreshDragAfterScroll();
            if (folderPreview_ && folderPreview_->inlineBounds)
                (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
            else
                (void)PresentDesktopForegroundComposition(presented.panel);
            return;
        }
    }

    // The visible popup owns this point even while it cannot scroll.
    if (IsPointOccludedByOpenPopup(pt)) return;

    if (overStackIndicator)
    {
        (void)ScrollLuaWidgetStack(luaStackIndicator_.stackId, GET_WHEEL_DELTA_WPARAM(wp));
        return;
    }

    if (DockContainer* dock = GetDockContainerAtPoint(pt))
    {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        const HWND owner = handlingPersistentDockHost_ ? handlingPersistentDockHost_->hwnd : hwnd_;
        const auto routeStack = [&] {
            return RouteDockBarWidgetPointer(owner, WM_MOUSEWHEEL, wp, pt);
        };
        const auto refreshStackIndicator = [&] {
            if (luaStackIndicator_.dockAnchor && luaStackIndicator_.dockAnchor->owner == owner)
                RouteDockBarWidgetPointer(owner, WM_MOUSEMOVE, GET_KEYSTATE_WPARAM(wp), pt);
        };
        if (const auto dirty = dock->RouteWidgetRegionWheel(pt, delta, std::cref(routeStack)))
        {
            if (!IsRectEmpty(&*dirty))
            {
                refreshStackIndicator();
                (void)refreshDragAfterScroll();
                (void)PresentDesktopForegroundComposition(*dirty);
            }
            return;
        }
        if (dock->ScrollByWheelDelta(pt, delta))
        {
            refreshStackIndicator();
            (void)refreshDragAfterScroll();
            RECT dirty = dock->GetVisualPanelBounds(pt);
            InflateRect(&dirty, 4, 4);
            (void)PresentDesktopForegroundComposition(dirty);
            return;
        }
    }
    const size_t luaWidget = HitTestStandaloneWidgetIndex(pt);
    if (luaWidget < widgets_.size() &&
        IsLuaDesktopSurface(widgets_[luaWidget]) &&
        HitTestStandaloneWidget(luaWidget, pt) == WidgetHit::Content &&
        widgetEngine_)
    {
        auto* luaContent = ResolveLuaWidgetContent(&widgets_[luaWidget]);
        if (!luaContent) return;
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (delta != 0 && !snowdesktop::touch_input::panHorizontal.value_or(false) &&
            !dragSession_.HasContext() && !dragDropController_.IsTransportActive() &&
            IsCollectionPopupForRenderer(widgets_[luaWidget]))
            CloseCollectionPopup(false);
        RECT frame = GetStandaloneWidgetFrameRect(widgets_[luaWidget]);
        widgetEngine_->EnsureWidgetLoaded(luaContent->id, luaContent->packageId);
        int localX = pt.x - frame.left;
        int localY = pt.y - frame.top;
        const auto stack = widgets_[luaWidget].type == DesktopWidgetType::LuaStack ? luaWidget :
            snowdesktop::lua_stack::Owner(widgets_, widgets_[luaWidget].id);
        if (stack < widgets_.size())
        {
            const std::wstring stackId = widgets_[stack].id;
            const bool storage = luaContent->collectionRenderer;
            if (!widgetEngine_->OwnsSurfaceWheel(luaContent->id, localX, localY, delta,
                    "desktop", snowdesktop::touch_input::panHorizontal))
            {
                if (!snowdesktop::touch_input::panHorizontal ||
                    (storage && !snowdesktop::touch_input::panHorizontal.value_or(false)))
                    (void)ScrollLuaWidgetStack(stackId, delta);
                return;
            }
            if (storage && !snowdesktop::touch_input::panHorizontal.value_or(false))
                luaStackWheel_.StorageScrolled(stackId, GetTickCount64());
            else if (!snowdesktop::touch_input::panHorizontal)
                (void)luaStackWheel_.Consume(stackId, delta, GetTickCount64(), true);
        }
        if (!widgetEngine_->HandleHostUiPointer(
                luaContent->id, localX, localY,
                delta, true, "desktop", snowdesktop::touch_input::panHorizontal))
        {
            if (!snowdesktop::touch_input::panHorizontal.value_or(false))
                widgetEngine_->InvokeMouseEvent(luaContent->id, "onWheel", localX, localY, 0, delta);
        }
        else
            UpdateHostInputImePosition();
        (void)QueueDesktopWidgetComposition(luaContent->id);
        return;
    }

    // Scroll widgets with overflow content
    for (auto& c : containers_)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(c.get()))
            continue;
        auto* wc = dynamic_cast<WidgetContainer*>(c.get());
        if (!wc || !wc->GetWidgetData()) continue;
        RECT frame = wc->GetFrameRect();
        if (!PtInRect(&frame, pt)) continue;

        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        DesktopWidget* data = wc->GetWidgetData();
        if (wc->IsCollapsed())
        {
            (void)routeStorageEdge(data, 0, 0, delta);
            return;
        }
        RECT titleDamage{};
        if (canScrollTitle && itemTitleRenderer_.TryScrollGridTitle(
                data->id, GridTitleSurface::Widget, pt, titleWheelDelta, titleDamage))
        {
            if (dcompDevice_ && dcompVisual_ && !desktopBackdropFullCollectionPending_ &&
                !data->ViewHoverOnly())
                (void)QueueDesktopWidgetComposition(data->id, titleDamage);
            else if (hwnd_)
                InvalidateRect(hwnd_, &titleDamage, FALSE);
            return;
        }

        // File category tabs use horizontal wheel scrolling.
        if (data->type == DesktopWidgetType::FileCategories ||
            data->type == DesktopWidgetType::FolderMapping ||
            data->type == DesktopWidgetType::CollectionGroup ||
            data->type == DesktopWidgetType::FileGroup)
        {
            auto* categorized = dynamic_cast<ScrollingItemWidget*>(wc);
            bool tabsChanged = false;
            if (categorized && categorized->TryScrollTabs(pt, delta, &tabsChanged))
            {
                if (!tabsChanged) return;
                const bool dragRefreshed = refreshDragAfterScroll();
                DeferScrollLayoutSave();
                InvalidateWidgetControls(*categorized);
                if (dragRefreshed)
                {
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    PresentDesktopPointerUpdate();
                }
                return;
            }
        }

        const int offset = wc->GetScrollOffset();
        const int maxScroll = wc->GetMaxScrollOffset();
        if (routeStorageEdge(data, offset, maxScroll, delta)) return;
        if (maxScroll <= 0) continue;

        auto* collection = dynamic_cast<Collection*>(wc);
        const int distance = collection ? collection->WheelScrollDistance(delta) : delta / 2;
        const int nextScroll = std::clamp(offset - distance, 0, maxScroll);
        if (nextScroll == offset) return;
        auto* search = dynamic_cast<ScrollingItemWidget*>(wc);
        if (search) search->SetContentScrollOffset(nextScroll);
        else data->scrollOffset = nextScroll;
        if (auto* group =
                dynamic_cast<FileGroup*>(wc))
            group->InvalidateHostedView();
        else
            wc->InvalidateSlots();
        if (marqueeActive_ && marqueeWidgetIndex_ < widgets_.size() &&
            &widgets_[marqueeWidgetIndex_] == data)
        {
            UpdateMarqueeSelection(pt);
        }
        if (mouseDownHit_ && mouseDownHit_->GetContainer() == wc)
            mouseDownHit_ = nullptr;
        const bool dragRefreshed = refreshDragAfterScroll();
        DeferScrollLayoutSave();
        (void)QueueDesktopWidgetComposition(data->id);
        if (dragRefreshed)
        {
            InvalidateRect(hwnd_, nullptr, FALSE);
            PresentDesktopPointerUpdate();
        }
        return;
    }
}

// ── Lua inline editing ──────────────────────────────────────
