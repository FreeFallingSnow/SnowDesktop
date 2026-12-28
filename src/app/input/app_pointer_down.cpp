#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/app.h"
#include "widgets/single_cell_widget_rules.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_window_transition.h"
#include "layout/collection_popup_layout.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "layout/folder_sort_types.h"
#include "layout/list_detail_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "navigation/quick_navigation_rules.h"
#include "widget/view/widget_scroll_rules.h"
#include "layout/popup_scrollbar_layout.h"
#include "settings/animation_settings.h"
#include "app/popup/categorized_popup_scope.h"
#include "app/layout/interactive_layout_save.h"
#include "widgets/widget_folder_search.h"

// Primary-button press handling and drag-source initialization.

namespace
{
int DetailsFolderSortMode(snowdesktop::list_detail_rules::Column column)
{
    using snowdesktop::list_detail_rules::Column;
    namespace sort = snowdesktop::folder_sort_rules;
    switch (column)
    {
    case Column::Name: return sort::kName;
    case Column::Modified: return sort::kModified;
    case Column::Type: return sort::kType;
    case Column::Size: return sort::kSize;
    default: return sort::kManual;
    }
}

bool NextDetailsSortAscending(
    const DesktopWidget* data, snowdesktop::list_detail_rules::Column column)
{
    if (data && data->dateHeaders) return !data->dateSortAscending;
    return data && data->contentSortColumn == column
        ? !data->contentSortAscending
        : snowdesktop::list_detail_rules::DefaultAscending(column);
}
}

void DesktopApp::DismissExpandedSelectsForPointer(POINT pt)
{
    if (!widgetEngine_) return;
    if (auto* dock = GetDockContainerAtPoint(pt))
    {
        if (const auto hit = dock->WidgetAtPoint(pt))
        {
            const auto index = FindWidgetIndexById(std::wstring(hit->id));
            const auto* active = index < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[index]) : nullptr;
            if (active)
            {
                const bool dockWidget = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
                const POINT screen{pt.x + virtualLeft_, pt.y + virtualTop_};
                widgetEngine_->DismissExpandedSelectsAt(active->id,
                    dockWidget ? "dock" : "statusBar",
                    pt.x - hit->contentBounds.left, pt.y - hit->contentBounds.top, 1,
                    MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST));
                return;
            }
        }
    }
    std::wstring keepWidgetId;
    std::string keepSurface;
    int keepX = 0, keepY = 0;
    if (!luaWidgetPanelRequest_.widgetId.empty() &&
        LuaWidgetPanelContains(GetLuaWidgetPanelRect(), pt))
    {
        keepWidgetId = luaWidgetPanelRequest_.widgetId;
        keepSurface = luaWidgetPanelRequest_.surface.empty()
            ? "panel" : luaWidgetPanelRequest_.surface;
        const RECT content = GetLuaWidgetPanelContentRect();
        keepX = pt.x - content.left;
        keepY = pt.y - content.top;
    }
    else
    {
        for (size_t n = widgets_.size(); n > 0; --n)
        {
            const size_t wi = n - 1;
            if (!IsLuaDesktopSurface(widgets_[wi]) ||
                HitTestStandaloneWidget(wi, pt) != WidgetHit::Content)
                continue;
            if (const auto* content = ResolveLuaWidgetContent(&widgets_[wi]))
            {
                keepWidgetId = content->id;
                keepSurface = "desktop";
                const RECT frame = GetStandaloneWidgetFrameRect(widgets_[wi]);
                keepX = pt.x - frame.left;
                keepY = pt.y - frame.top;
            }
            break;
        }
    }
    if (!keepWidgetId.empty())
        widgetEngine_->DismissExpandedSelectsAt(
            keepWidgetId, keepSurface, keepX, keepY, 1);
    else
        widgetEngine_->DismissExpandedSelects();
}

void DesktopApp::OnLeftButtonDown(WPARAM wp, LPARAM lp, UINT message)
{
    POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    if (snowdesktop::modern_menu::IsMouseReplayFromMenuTouch(hwnd_, pt)) return;
    const LuaTooltipPressScope tooltipPress(*this);
    selectionController_.BeginInteraction();
    pendingPlainSelectionScope_.clear();
    const bool touchPress = !snowdesktop::private_pointer::Active() && snowdesktop::touch_input::IsCurrentTouchInput();
    desktopCollectionOpenPressHandled_ = false;
    ClearDesktopSurfaceKeyboardFocus();
    luaPanelOutsidePressGeneration_ = 0;
    if (nativeMenuSession_)
        DismissActiveContextMenuForPopupTransition();
    typeToSelectSession_.Reset();
    // Outside presses dismiss the shared menu before dispatch, but its drop
    // context stays alive until the menu loop returns. Do not replace it.
    if (rightButtonItemDrag_ ||
        (HasActiveContextMenuSession() && dragSession_.HasContext()))
    {
        DismissExpandedSelectsForPointer(pt);
        return;
    }
    luaDesktopContentPressed_ = false;
    if (!handlingFloatingPopupInput_ && RouteDockBarWidgetPointer(handlingPersistentDockHost_ ? handlingPersistentDockHost_->hwnd : hwnd_,
        message, wp, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) return;
    DismissExpandedSelectsForPointer(pt);
    CancelPopupHover(true);
    BeginRenameClick(wp, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    dockPressedClosedCollectionPopup_ = false;
    if (middleButtonWidgetMove_) return;
    // Popup/Dock hosts do not activate on clicks, so the EDIT may never
    // receive WM_KILLFOCUS. Finish before hit testing can change its target.
    if (renameController_.IsActive())
        CommitRename(false);
    const bool hadKeyboardVisualFocus = keyboardNavVisualFocus_;
    if (hadKeyboardVisualFocus)
        UpdateWidgetControlSelection(nullptr, [this] { keyboardNavVisualFocus_ = false; });
    ClearPopupMouseDownItem();
    ClearPopupDragTarget();
    pendingWidgetButtonAction_ = WidgetHit::None;
    pendingWidgetButtonClosedPopup_ = false;
    folderPreviewTargetReads_.CancelPreview();
    if (HandleUsageGuidePointerDown(pt)) return;
    {
        snowdesktop::InteractiveLayoutSave save(this);
        if (HandleLargeIconPointerDown(pt)) return;
    }
    if (!luaWidgetPanelRequest_.widgetId.empty() &&
        luaWidgetPanelAnimation_.IsInteractive())
    {
        const RECT panel = GetLuaWidgetPanelRect();
        if (!LuaWidgetPanelContains(panel, pt))
        {
            const bool modal = luaWidgetPanelRequest_.modal;
            if (luaWidgetPanelRequest_.dismissOnOutside)
            {
                const auto index = !modal && !IsPointOccludedByOpenPopup(pt)
                    ? HitTestStandaloneWidgetIndex(pt) : static_cast<size_t>(-1);
                const auto* owner = index < widgets_.size() &&
                    HitTestStandaloneWidget(index, pt) == WidgetHit::Content
                    ? ResolveLuaWidgetContent(&widgets_[index]) : nullptr;
                // The owner can replace the panel from its click action. Give
                // that action a chance before treating the click as dismissal.
                if (owner && owner->id == luaWidgetPanelRequest_.widgetId)
                    luaPanelOutsidePressGeneration_ = floatingPopupMouseHookGeneration_;
                else
                    CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
            }
            if (modal)
                return;
        }
        else
        {
            RestoreInteractionInputFocus(true);
            const RECT closeRect =
                GetLuaWidgetPanelCloseRect();
            if (PtInRect(&closeRect, pt))
            {
                CloseLuaWidgetPanel(
                    luaWidgetPanelRequest_.widgetId,
                    "close");
                return;
            }
            const RECT content =
                GetLuaWidgetPanelContentRect();
            const int localX =
                pt.x - content.left;
            const int localY =
                pt.y - content.top;
            const std::string& surface =
                luaWidgetPanelRequest_.surface;
            // The host track can lie in the gutter outside Lua content bounds.
            const bool onContent = PtInRect(&content, pt) != FALSE;
            const bool gutterHandled = !onContent && widgetEngine_ &&
                widgetEngine_->HandleHostUiPointer(
                    luaWidgetPanelRequest_.widgetId,
                    localX, localY, 0, false, surface);
            // Header and margin presses also commit the active editor.
            if (widgetEngine_ &&
                widgetEngine_->HasFocusedHostInput() &&
                !widgetEngine_->IsFocusedHostInputAt(
                    luaWidgetPanelRequest_.widgetId,
                    localX, localY, surface))
            {
                widgetEngine_->BlurHostInput(false);
            }
            if (!onContent && !gutterHandled)
            {
                if (widgetEngine_)
                {
                    const char* eventName = surface == "dialog"
                        ? "onDialogBackgroundPress"
                        : (surface == "popover"
                            ? "onPopoverBackgroundPress"
                            : "onPanelBackgroundPress");
                    widgetEngine_->InvokeMouseEvent(
                        luaWidgetPanelRequest_.widgetId, eventName,
                        localX, localY, 1, 0);
                }
                return;
            }
            mouseDown_ = true;
            mouseDownPoint_ = pt;
            luaWidgetPanelMouseDown_ = true;
            const HWND panelCaptureHost =
                handlingFloatingPopupInput_ &&
                    floatingPopupHwnd_ &&
                    IsWindow(floatingPopupHwnd_)
                ? floatingPopupHwnd_
                : hwnd_;
            luaWidgetPanelCaptureHwnd_ = nullptr;
            snowdesktop::private_pointer::SetPointerCapture(panelCaptureHost);
            if (snowdesktop::private_pointer::Capture() == panelCaptureHost)
                luaWidgetPanelCaptureHwnd_ = panelCaptureHost;
            if (!gutterHandled && (!widgetEngine_ ||
                !widgetEngine_->HandleHostUiPointer(
                    luaWidgetPanelRequest_.widgetId,
                    localX, localY, 0, false, surface)))
            {
                if (widgetEngine_)
                {
                    const char* eventName = surface == "dialog"
                        ? "onDialogMouseDown"
                        : (surface == "popover"
                            ? "onPopoverMouseDown"
                            : "onPanelMouseDown");
                    widgetEngine_->InvokeMouseEvent(
                        luaWidgetPanelRequest_.widgetId,
                        eventName,
                        localX, localY, 1, 0);
                }
            }
            UpdateHostInputImePosition();
            InvalidateRect(
                hwnd_, &panel, FALSE);
            return;
        }
    }
    if (!quickNavigation_->open)
    {
        if (!(wp & MK_CONTROL)) ClearInlineFolderPreviewSelectionOutside(pt);
        ActivateInlineFolderPreviewAtPoint(pt);
        if (folderPreview_)
        {
            folderPreview_->keyboardFocused = IsPointOccludedByOpenPopup(pt);
            if (ClearFolderPreviewHeaderFocus()) RefreshDockFolderPopupGeometry();
        }
        if (HandleFolderPreviewHeaderPress(pt)) return;
    }
    const bool inlineFolderPreview = folderPreview_ && folderPreview_->inlineBounds;
    const bool inlinePreviewChromePress = inlineFolderPreview &&
        (PtInRect(&folderPreview_->inlineTitleBar, pt) ||
            PtInRect(&folderPreview_->inlineResizeHandle, pt) || PtInRect(&folderPreview_->inlineCollapseButton, pt));
    auto* popupGroup = IsPointOccludedByOpenPopup(pt) ? GetGroupPopupView() : nullptr;
    DockContainer* pointDock = popupGroup ? nullptr : GetDockContainerAtPoint(pt);
    PersistentDockHost* pointDockHost =
        FindPersistentDockHost(pointDock);
    const bool popupOwnedByPointDock =
        collectionPopupDockHost_ == pointDockHost;
    const bool pointInDock = pointDock != nullptr;
    if (touchPress && !IsPointOccludedByOpenPopup(pt) && !quickNavigation_->open)
    {
        size_t hit = widgets_.size();
        if (!pointInDock)
        {
            for (size_t index = widgets_.size(); index > 0; --index)
            {
                const auto& widget = widgets_[index - 1];
                if (IsGroupedWidget(widget) || IsRectEmpty(&widget.bounds) ||
                    (desktopIconsHidden_ && !widget.keepWhenDesktopHidden)) continue;
                const RECT visible = GetStandaloneWidgetFrameRect(widget);
                const RECT frame = widget.ViewHoverOnly() && !widget.selected
                    ? GetDesktopWidgetHoverFrameRect(widget, visible) : visible;
                if (PtInRect(&frame, pt))
                {
                    hit = index - 1;
                    break;
                }
            }
        }
        if (hit < widgets_.size() && widgets_[hit].ViewHoverOnly() && !widgets_[hit].selected &&
            !HasSelectedFilesInWidget(hit))
        {
            RestoreInteractionInputFocus(true);
            SelectWidgetOnly(hit);
            InvalidateRect(hwnd_, nullptr, FALSE);
            PresentDesktopPointerUpdate();
            return;
        }
        const bool clearHiddenSelection = std::ranges::any_of(widgets_, [&](const auto& widget) {
            return widget.ViewHoverOnly() && widget.selected &&
                (hit >= widgets_.size() || &widget != &widgets_[hit]);
        });
        if (clearHiddenSelection && ClearSelection()) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    size_t pressedDockCollectionWidgetIndex =
        static_cast<size_t>(-1);
    bool pressedOpenPopupFolderToggle = false;
    if (pointDock)
    {
        if (DockEntryItem* pressedDockItem =
                pointDock->EntryAtPoint(pt);
            pressedDockItem)
        {
            if (IsLogicalDockEntryType(pressedDockItem->GetEntryType()))
            {
                pressedDockCollectionWidgetIndex =
                    FindWidgetIndexById(
                        pressedDockItem->GetReference());
            }
            if (pressedDockItem->GetEntryIndex() <
                    dockEntries_.size() &&
                IsFolderDockEntry(dockEntries_[
                    pressedDockItem->GetEntryIndex()]))
            {
                const DockEntry& entry = dockEntries_[
                    pressedDockItem->GetEntryIndex()];
                const std::wstring sourceId =
                    std::to_wstring(
                        static_cast<int>(entry.type)) +
                    L":" + ToUpperInvariant(entry.reference);
                pressedOpenPopupFolderToggle =
                    IsCollectionPopupInteractive() &&
                    dockFolderPopupOpen_ &&
                    GetDockFolderPopupEntrySourceId() == sourceId &&
                    popupOwnedByPointDock;
            }
        }
    }
    const bool pressedOpenPopupDockToggle =
        IsCollectionPopupInteractive() &&
        snowdesktop::floating_dock_rules::
            ShouldCloseCollectionPopup(
                popupWidgetIndex_,
                pressedDockCollectionWidgetIndex,
                popupOwnedByPointDock);
    // The renderer distinguishes its icons from its background on click. Let
    // the owner handle that press while the native popup is still open.
    const auto rendererPopupOwner = dockFolderPopupOpen_ ? FindWidgetIndexById(dockFolderPopupMappingWidgetId_) : popupWidgetIndex_;
    const bool pressedOpenPopupRenderer = !pointDock && IsCollectionPopupInteractive() &&
        rendererPopupOwner < widgets_.size() && widgets_[rendererPopupOwner].HasCollectionRenderer() &&
        !IsPointOccludedByOpenPopup(pt) && HitTestStandaloneWidgetIndex(pt) == rendererPopupOwner &&
        HitTestStandaloneWidget(rendererPopupOwner, pt) == WidgetHit::Content;
    bool collectionPopupClosedByPointerDown = false;
    HWND interactionCaptureHwnd = nativeStorageInput_ ? nativeStorageInput_ : hwnd_;
    if (handlingFloatingDockInput_ &&
        handlingPersistentDockHost_ &&
        handlingPersistentDockHost_->hwnd &&
        IsWindow(handlingPersistentDockHost_->hwnd))
        interactionCaptureHwnd =
            handlingPersistentDockHost_->hwnd;
    else if (handlingFloatingPopupInput_ &&
        floatingPopupHwnd_ &&
        IsWindow(floatingPopupHwnd_))
        interactionCaptureHwnd =
            floatingPopupHwnd_;
    if (message == WM_LBUTTONDOWN && !pendingLandingCaches_.empty() && !dragSession_.HasContext() &&
        RouteFileDropPointer(WM_LBUTTONDOWN, pt)) return;
    dockPressedContainer_ = pointDock;
    dockPressedVisualBounds_ = {};
    dockPressedRunningIconSize_ = 0;
    // Dock is an app switcher: do not move focus away from the current app before
    // deciding whether this click should minimize or restore it. The decision
    // itself is captured from the indicator state during hit testing below.
    if (!pointInDock)
        RestoreInteractionInputFocus(true);
    if (widgetEngine_ && widgetEngine_->HasFocusedHostInput())
    {
        bool keepFocusedInput = false;
        for (size_t n = widgets_.size(); n > 0; --n)
        {
            const size_t wi = n - 1;
            if (!IsLuaDesktopSurface(widgets_[wi]) ||
                HitTestStandaloneWidget(wi, pt) != WidgetHit::Content)
                continue;
            const RECT frame =
                GetStandaloneWidgetFrameRect(widgets_[wi]);
            keepFocusedInput =
                widgetEngine_->IsFocusedHostInputAt(
                    ResolveLuaWidgetContent(&widgets_[wi])->id,
                    pt.x - frame.left,
                    pt.y - frame.top);
            break;
        }
        if (!keepFocusedInput)
        {
            widgetEngine_->BlurHostInput(false);
            UpdateHostInputImePosition();
        }
    }
    mouseDown_ = true;
    mouseDownPoint_ = pt;
    marqueeActive_ = false;
    marqueeFullPresentPending_ = false;
    marqueeWidgetIndex_ = static_cast<size_t>(-1);
    marqueeDockFolderPopup_ = false;
    dockFolderPopupMarqueeInitialSelection_.clear();
    marqueeAnchorPoint_ = pt;
    marqueeInitialScrollOffset_ = 0;
    marqueeInitialKeys_.clear();
    pendingCtrlToggleDesktopIndex_ = static_cast<size_t>(-1);
    pendingCtrlToggleWidgetItem_ = nullptr;
    marqueeRect_ = MakeRect(pt.x, pt.y, pt.x, pt.y);

    if (dockFolderPopupContainer_) dockFolderPopupContainer_->ClearLibraryTabFocus();
    for (const auto& container : containers_)
        if (auto* mapping = dynamic_cast<FolderMapping*>(container.get()))
            mapping->ClearLibraryTabFocus();

    const auto blurSearch = [this](ScrollingItemWidget& view) {
        const bool focused = view.IsSearchFocused();
        view.SetSearchFocused(false);
        if (focused) InvalidateWidgetControls(view);
    };
    if (IsCollectionPopupInteractive())
    {
        auto* view = GetCategorizedPopupView();
        if (view && !GetGroupPopupView())
        {
            const RECT popup = GetCollectionPopupRect(*GetOpenPopupWidget());
            const RECT frame = GetCategorizedPopupFrame(popup);
            CategorizedPopupScope scope(view, frame);
            const RECT search = view->GetSearchBoxRect();
            if (!IsRectEmptyRect(search) && PtInRect(&search, pt))
            {
                PrepareWidgetSearchFocus(*view, false);
                view->BeginSearchPointerSelection(pt, (wp & MK_SHIFT) != 0);
                FocusDesktopInputWindow();
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                UpdateHostInputImePosition();
                if (folderPreview_) RefreshDockFolderPopupGeometry();
                if (!inlineFolderPreview) InvalidateWidgetControls(*view);
                return;
            }
            if (auto* mapping = dynamic_cast<FolderMapping*>(view); mapping && mapping->BeginLibraryTabPress(pt))
            {
                mapping->SetSearchFocused(false);
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateWidgetControls(*mapping);
                return;
            }
            if (view->BeginCategoryTabDrag(pt))
            {
                if (touchPress) SelectWidgetInteractionOwner(GetContainerWidgetId(view), true);
                view->SetSearchFocused(false);
                view->GetWidgetData()->activeCategoryId = view->CategoryIdAtPoint(pt);
                popupScrollOffset_ = 0;
                if (auto* categories = dynamic_cast<FileCategories*>(view)) categories->InvalidateCategoryCache();
                else if (auto* folder = dynamic_cast<FolderMapping*>(view)) folder->InvalidateFilterCache();
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                ResetCollectionPopupAnimationCache();
                InvalidateWidgetControls(*view);
                return;
            }
            blurSearch(*view);
        }
    }

    // 外部点击先关闭集合弹窗，但保留本次按下事件，继续命中弹窗下方的真实目标。
    if (!folderPreview_ && IsCollectionPopupInteractive() &&
        popupWidgetIndex_ < widgets_.size())
    {
        RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
        if (!pressedOpenPopupRenderer && snowdesktop::floating_dock_rules::
                ShouldCloseCollectionPopupOnPointerDown(
                    popupWidgetIndex_,
                    pressedDockCollectionWidgetIndex,
                    PtInRect(&popup, pt) != FALSE,
                    popupOwnedByPointDock))
        {
            const RECT ownerFrame = GetStandaloneWidgetFrameRect(widgets_[popupWidgetIndex_]);
            const bool touchingOwner = touchPress && widgets_[popupWidgetIndex_].ViewHoverOnly() &&
                widgets_[popupWidgetIndex_].selected && PtInRect(&ownerFrame, pt);
            CloseCollectionPopup(!touchingOwner);
            collectionPopupClosedByPointerDown = true;
        }
    }
    else if (!inlineFolderPreview && IsCollectionPopupInteractive() &&
        dockFolderPopupOpen_)
    {
        const RECT popup = GetPresentedCollectionPopupGeometry().panel;
        if (!PtInRect(&popup, pt) &&
            !pressedOpenPopupFolderToggle)
        {
            CloseCollectionPopup();
            collectionPopupClosedByPointerDown = true;
        }
    }

    const bool quickNavigationWasOpen =
        quickNavigation_->open;
    if (BeginQuickNavigationItemPress(pt) || HandleQuickNavigationClick(pt))
    {
        mouseDown_ = false;
        return;
    }
    const bool quickNavigationDismissedByThisPress =
        quickNavigationWasOpen &&
        !quickNavigation_->open;

    if (HandlePageNavClick(pt))
    {
        mouseDown_ = false;
        return;
    }

    bool ctrl = (wp & MK_CONTROL) != 0;
    const bool shift = (wp & MK_SHIFT) != 0;
    const bool alt = (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000) != 0;

    if (IsCollectionPopupInteractive() && !inlinePreviewChromePress)
    {
        DesktopWidget* popupWidget = nullptr;
        bool pressedPopupToggle = false;
        if (dockFolderPopupOpen_)
        {
            popupWidget = &dockFolderPopupWidget_;
            pressedPopupToggle = pressedOpenPopupFolderToggle;
        }
        else if (popupWidgetIndex_ < widgets_.size())
        {
            popupWidget = &widgets_[popupWidgetIndex_];
            pressedPopupToggle = pressedOpenPopupDockToggle || pressedOpenPopupRenderer;
        }
        if (popupWidget && !pressedPopupToggle && !GetGroupPopupView())
        {
            const RECT popup = GetCollectionPopupRect(*popupWidget);
            if (UsesCollectionPopupFan(*popupWidget))
            {
                popupFanActionFocused_ = false;
                if (GetPopupItemCount(*popupWidget) > 0 &&
                    snowdesktop::collection_popup_layout::FanItemContains(
                        GetCollectionPopupFanItem(popup, GetPopupItemCount(*popupWidget)), pt))
                {
                    mouseDown_ = false;
                    mouseDownHit_ = nullptr;
                    marqueeActive_ = false;
                    marqueeDockFolderPopup_ = false;
                    ClearPopupMouseDownItem();
                    ShowAllCollectionPopupItems();
                    return;
                }
            }
            const auto [viewport, visible] = GetCollectionPopupScrollbarLayout(popup);
            const float scrollbarScale = GetOpenCollectionPopupLayoutMetrics().scale;
            const int maximum = GetCollectionPopupMaxScrollOffset(
                *popupWidget, popup);
            auto* searchPopup = GetCategorizedPopupView();
            const int scroll = searchPopup && searchPopup->IsSearchActive()
                ? searchPopup->GetScrollOffset() : popupScrollOffset_;
            const auto geometry = snowdesktop::widget_scroll_rules::
                ResolveScrollbarAxisGeometry(
                    viewport.top, viewport.bottom,
                    visible + maximum, visible,
                    scroll, scrollbarScale);
            if (snowdesktop::widget_scroll_rules::ScrollbarThumbHit(
                    geometry, pt.y, pt.x, viewport.right, scrollbarScale))
            {
                popupScrollbarDragging_ = true;
                popupScrollbarDragStartY_ = pt.y;
                popupScrollbarDragStartOffset_ = scroll;
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateCollectionPopupControls();
                return;
            }
        }
    }

    if (IsCollectionPopupInteractive() &&
        dockFolderPopupOpen_ &&
        !inlinePreviewChromePress &&
        !pressedOpenPopupFolderToggle)
    {
        const RECT popup = GetCollectionPopupRect(
            dockFolderPopupWidget_);
        if (PtInRect(&popup, pt))
        {
            const RECT sortButton =
                GetDockFolderPopupSortButtonRect(
                    popup);
            if (PtInRect(&sortButton, pt))
            {
                mouseDown_ = false;
                mouseDownHit_ = nullptr;
                marqueeActive_ = false;
                marqueeDockFolderPopup_ = false;
                POINT screenPoint = pt;
                ClientToScreen(
                    hwnd_, &screenPoint);
                ShowDockFolderPopupSortMenu(
                    screenPoint);
                return;
            }

            const RECT content =
                folderPreview_ ? GetPresentedCollectionPopupGeometry().content : GetCollectionPopupContentRect(popup);
            const RECT detailsHeader =
                GetCollectionPopupDetailsHeaderRect(popup);
            if (!IsRectEmptyRect(detailsHeader) &&
                PtInRect(&detailsHeader, pt))
            {
                mouseDownHit_ = nullptr;
                const auto divider =
                    HitTestCollectionPopupDetailsDivider(
                        pt, popup);
                if (divider != snowdesktop::list_detail_rules::
                        Column::None)
                {
                    detailColumnResizeActive_ = true;
                    detailColumnResizePopup_ = true;
                    detailColumnResizeColumn_ = divider;
                    detailColumnResizeHeaderLeft_ =
                        detailsHeader.left;
                    detailColumnResizeHeaderWidth_ =
                        std::max<int>(
                            1, detailsHeader.right -
                                detailsHeader.left);
                    mouseDownWidgetIndex_ =
                        static_cast<size_t>(-1);
                    snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEWE));
                }
                else
                {
                    mouseDown_ = false;
                    if (dockFolderPopupAvailable_ && dockFolderPopupContainer_)
                    {
                        const auto columns = dockFolderPopupContainer_->GetDetailsColumns(
                            detailsHeader.right - detailsHeader.left);
                        const auto column = snowdesktop::list_detail_rules::HitColumn(
                            columns, pt.x - detailsHeader.left);
                        if (dockFolderPopupWidget_.dateHeaders &&
                            column != snowdesktop::list_detail_rules::Column::Modified) return;
                        SortDockFolderPopupContents(DetailsFolderSortMode(column),
                            NextDetailsSortAscending(&dockFolderPopupWidget_, column));
                    }
                }
                return;
            }
            if (auto* search = dockFolderPopupContainer_.get(); snowdesktop::IsLibraryFolderSearch(search))
            {
                GetHostedFolderMappingPopupView(popup);
                if (auto* hit = snowdesktop::HitFolderSearchItem(*search, pt))
                {
                    auto pressed = ScrollingItemWidget::CopyMemberForPress(*hit);
                    if (!pressed) return;
                    const auto key = GetItemSelectionKey(hit);
                    const auto scope = GetPopupSelectionScope();
                    if (shift) ExtendPointerSelection(scope, GetPopupSelectionTargets(), key, ctrl);
                    else
                    {
                        const bool wasSelected = pressed->IsSelected();
                        if (!ctrl && !wasSelected) ClearSelection();
                        if (!ctrl && wasSelected && !alt) pendingPlainSelectionScope_ = scope;
                        pressed->SetSelected(true);
                        selectionController_.RememberAnchor(scope, key);
                        if (ctrl && wasSelected) pendingCtrlToggleWidgetItem_ = pressed.get();
                    }
                    popupMouseDownItem_ = std::move(pressed);
                    mouseDownHit_ = popupMouseDownItem_.get();
                    snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                }
                else
                {
                    mouseDown_ = false;
                    if (!search->ExpandFolderSearchAtPoint(pt) && !ctrl) ClearSelection();
                }
                InvalidateWidgetControls(*search);
                return;
            }
            bool clickedPopupItem = false;
            for (size_t i = 0;
                 i < GetPopupItemCount(dockFolderPopupWidget_); ++i)
            {
                RECT itemRect =
                    GetCollectionPopupItemRect(popup, i);
                RECT clipped = itemRect;
                clipped.top =
                    std::max(clipped.top, content.top);
                clipped.bottom =
                    std::min(clipped.bottom, content.bottom);
                if (clipped.bottom <= clipped.top ||
                    !HitTestCollectionPopupItem(popup, i, pt))
                    continue;

                auto& entries =
                    dockFolderPopupWidget_.folderEntries;
                const size_t entryIndex = GetPopupFolderEntryIndex(dockFolderPopupWidget_, i);
                const std::wstring selectionScope = GetPopupSelectionScope();
                const std::wstring selectionKey = L"folder:" +
                    dockFolderPopupWidget_.id + L":" +
                    ToUpperInvariant(entries[entryIndex].fullPath);
                const auto clearPreviewFileSelection = [this] {
                    if (const auto* component = GetFolderPreviewComponent(); component && component->selected)
                        SelectWidgetOnly(FindWidgetIndexById(component->id));
                    else ClearSelection();
                };
                bool deferCtrlToggle = false;
                if (shift)
                {
                    if (ctrl) ClearSelectionOutsideWidget(static_cast<size_t>(-1));
                    ExtendPointerSelection(selectionScope,
                        GetPopupSelectionTargets(), selectionKey, ctrl);
                }
                else if (ctrl)
                {
                    clearPreviewFileSelection();
                    deferCtrlToggle = entries[entryIndex].selected;
                    entries[entryIndex].selected = true;
                }
                else if (!entries[entryIndex].selected)
                {
                    clearPreviewFileSelection();
                    for (auto& entry : entries)
                        entry.selected = false;
                    entries[entryIndex].selected = true;
                }
                else
                {
                    clearPreviewFileSelection();
                    if (!alt) pendingPlainSelectionScope_ = selectionScope;
                }
                if (!shift)
                    selectionController_.RememberAnchor(selectionScope, selectionKey);
                popupMouseDownItem_ =
                    std::make_unique<FolderEntryIcon>(
                        &entries[entryIndex],
                        dockFolderPopupContainer_.get(),
                        this);
                popupMouseDownItem_->SetBounds(itemRect);
                mouseDownHit_ =
                    popupMouseDownItem_.get();
                if (deferCtrlToggle) pendingCtrlToggleWidgetItem_ = mouseDownHit_;
                clickedPopupItem = true;
                break;
            }
            const bool startPopupMarquee =
                snowdesktop::
                    collection_popup_layout::
                        AllowsMarqueeStart(
                            !folderPreview_ || PtInRect(&content, pt),
                            clickedPopupItem,
                            false);
            if (!clickedPopupItem && !ctrl)
                for (auto& entry :
                     dockFolderPopupWidget_.folderEntries)
                    entry.selected = false;
            dockFolderPopupMarqueeInitialSelection_.
                clear();
            if (startPopupMarquee)
            {
                dockFolderPopupMarqueeInitialSelection_.
                    reserve(
                        dockFolderPopupWidget_.
                            folderEntries.size());
                for (const auto& entry :
                     dockFolderPopupWidget_.
                        folderEntries)
                {
                    dockFolderPopupMarqueeInitialSelection_.
                        push_back(entry.selected);
                }
                mouseDownHit_ = nullptr;
            }
            marqueeWidgetIndex_ =
                static_cast<size_t>(-1);
            marqueeDockFolderPopup_ =
                startPopupMarquee;
            marqueeInitialScrollOffset_ =
                popupScrollOffset_;
            mouseDownWidgetIndex_ =
                static_cast<size_t>(-1);
            snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
            if (folderPreview_ && folderPreview_->inlineBounds)
                (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
            else
                InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    if (IsCollectionPopupInteractive() &&
        popupWidgetIndex_ < widgets_.size() &&
        !GetGroupPopupView() &&
        !pressedOpenPopupDockToggle && !pressedOpenPopupRenderer)
    {
        RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);

        std::vector<std::wstring> popupKeys = GetPopupItemKeys(widgets_[popupWidgetIndex_]);
        RECT content = GetCollectionPopupContentRect(popup);
        const RECT detailsHeader =
            GetCollectionPopupDetailsHeaderRect(popup);
        if (!IsRectEmptyRect(detailsHeader) &&
            PtInRect(&detailsHeader, pt))
        {
            mouseDownHit_ = nullptr;
            const auto divider =
                HitTestCollectionPopupDetailsDivider(
                    pt, popup);
            if (divider != snowdesktop::list_detail_rules::
                    Column::None)
            {
                detailColumnResizeActive_ = true;
                detailColumnResizePopup_ = true;
                detailColumnResizeColumn_ = divider;
                detailColumnResizeHeaderLeft_ =
                    detailsHeader.left;
                detailColumnResizeHeaderWidth_ =
                    std::max<int>(
                        1, detailsHeader.right -
                            detailsHeader.left);
                mouseDownWidgetIndex_ =
                    static_cast<size_t>(-1);
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEWE));
            }
            else
            {
                mouseDown_ = false;
                if (auto* view = GetCategorizedPopupView(); view && widgets_[popupWidgetIndex_].dateHeaders)
                {
                    const auto columns = view->GetDetailsColumns(detailsHeader.right - detailsHeader.left);
                    const auto column = snowdesktop::list_detail_rules::HitColumn(columns, pt.x - detailsHeader.left);
                    if (column == snowdesktop::list_detail_rules::Column::Modified)
                    {
                        popupScrollOffset_ = 0;
                        SortWidgetContents(popupWidgetIndex_, DetailsFolderSortMode(column),
                            NextDetailsSortAscending(view->GetDetailsSortData(), column));
                        InvalidateCollectionPopupContent();
                    }
                }
            }
            return;
        }
        bool clickedPopupItem = false;
        for (size_t i = 0; i < popupKeys.size(); ++i)
        {
            RECT itemRect = GetCollectionPopupItemRect(popup, i);
            RECT clipped = itemRect;
            clipped.top = std::max(clipped.top, content.top);
            clipped.bottom = std::min(clipped.bottom, content.bottom);
            if (clipped.bottom <= clipped.top || !HitTestCollectionPopupItem(popup, i, pt)) continue;

            size_t itemIndex = FindItemIndexByKey(popupKeys[i]);
            if (itemIndex != static_cast<size_t>(-1))
            {
                const std::wstring selectionScope = GetPopupSelectionScope();
                const std::wstring selectionKey =
                    L"item:" + ToUpperInvariant(items_[itemIndex].layoutKey);
                bool deferCtrlToggle = false;
                if (shift)
                {
                    if (ctrl) ClearSelectionOutsideWidget(popupWidgetIndex_);
                    ExtendPointerSelection(selectionScope,
                        GetPopupSelectionTargets(), selectionKey, ctrl);
                }
                else if (ctrl)
                {
                    ClearSelectionOutsideWidget(popupWidgetIndex_);
                    deferCtrlToggle = items_[itemIndex].selected;
                    if (!deferCtrlToggle) ToggleSelection(static_cast<int>(itemIndex));
                }
                else if (!items_[itemIndex].selected)
                {
                    SelectOnly(static_cast<int>(itemIndex));
                }
                else
                {
                    ClearSelectionOutsideWidget(popupWidgetIndex_);
                    if (!alt) pendingPlainSelectionScope_ = selectionScope;
                }
                if (!shift)
                    selectionController_.RememberAnchor(selectionScope, selectionKey);
                WidgetContainer* wc = nullptr;
                for (auto& c : containers_)
                {
                    wc = dynamic_cast<WidgetContainer*>(c.get());
                    if (wc && wc->GetWidgetData() == &widgets_[popupWidgetIndex_]) break;
                    wc = nullptr;
                }
                popupMouseDownItem_ = std::make_unique<DesktopIcon>(&items_[itemIndex], wc, this);
                popupMouseDownItem_->SetBounds(itemRect);
                mouseDownHit_ = popupMouseDownItem_.get();
                if (deferCtrlToggle) pendingCtrlToggleWidgetItem_ = mouseDownHit_;
                clickedPopupItem = true;
            }
            break;
        }
        if (!clickedPopupItem)
        {
            if (ctrl) RememberMarqueeSelection(GetPopupSelectionTargets());
            else ClearSelection();
            mouseDownHit_ = nullptr;
        }
        marqueeWidgetIndex_ = popupWidgetIndex_;
        marqueeInitialScrollOffset_ = popupScrollOffset_;
        // The popup owns this press. Its item and marquee already carry the
        // collection owner; the desktop renderer must not receive move or up.
        mouseDownWidgetIndex_ = static_cast<size_t>(-1);
        snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
        InvalidateRect(hwnd_, nullptr, FALSE);
        SyncKeyboardNavFromSelection();
        return;
    }

    // ── Dock hit-test（位于普通组件和桌面网格之上）──────────
    dockPressedEntry_ = static_cast<size_t>(-1);
    dockPressedFrequentItem_ = static_cast<size_t>(-1);
    dockPressedRunningAppKey_.clear();
    dockPressedWindowAction_ =
        snowdesktop::dock_window_rules::DockClickAction::None;
    dockPressedTargetWindow_ = nullptr;
    dockPressedTitleWindow_ = nullptr;
    const RECT popupGroupFrame = popupGroup ? popupGroup->GetFrameRect() : RECT{};
    if (popupGroup && !PtInRect(&popupGroupFrame, pt))
    {
        mouseDown_ = false;
        mouseDownHit_ = nullptr;
        return;
    }
    if (DockContainer* dock = pointDock)
    {
        if (dock->ContainsInteractivePoint(pt))
        {
            namespace windowRules = snowdesktop::dock_window_rules;
            using windowRules::DockClickAction;
            const auto rememberWindowAction = [&](DockClickAction idleAction) {
                // The real window can still report the state it had before
                // its current transition. Lock the opposite intent at press.
                if (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(dockPressedTargetWindow_))
                {
                    dockPressedWindowAction_ = windowRules::ResolveDockTransitionClickAction(
                        DockClickAction::None, true,
                        dockWindowTransition_->GetDirection() == DockWindowTransitionDirection::Restore);
                }
                else dockPressedWindowAction_ = idleAction;
            };
            if (const HWND title = dock->WindowTitleAtPoint(pt))
            {
                dockPressedTitleWindow_ = title;
                mouseDownHit_ = nullptr;
                mouseDownWidgetIndex_ = static_cast<size_t>(-1);
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                return;
            }
            if (dock->IsWindowsButtonPoint(pt))
            {
                mouseDown_ = false;
                if (IsOwnedPointerCaptureWindow(snowdesktop::private_pointer::Capture()))
                {
                    WriteDiagnosticLogEntry(L"[DockStartMenu] releasing owned pointer capture before Start action");
                    ReleaseCapturePreservingPointerState();
                }
                ToggleWindowsStartMenu(dock);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            if (dock->IsSearchPoint(pt) &&
                (!dockSettings_.freeItemOrder || quickNavigationDismissedByThisPress))
            {
                mouseDown_ = false;
                if (IsOwnedPointerCaptureWindow(snowdesktop::private_pointer::Capture()))
                    ReleaseCapturePreservingPointerState();
                if (snowdesktop::quick_navigation_rules::
                        ShouldOpenFromDockSearchPress(
                            quickNavigationDismissedByThisPress))
                {
                    OpenQuickNavigation(
                        QuickNavigationInvocationSource::DockSearch);
                }
                return;
            }
            if (DockEntryItem* dockItem = dock->EntryAtPoint(pt))
            {
                const bool keepDockGroup = dockItem->IsSelected() &&
                    std::ranges::count(dockEntries_, true, &DockEntry::selected) > 1;
                const bool selectionCleared = !ctrl && !keepDockGroup && ClearSelection();
                if (keepDockGroup && !ctrl && !shift && !alt) pendingPlainSelectionScope_ = L"dock";
                bool popupEntryOnDockHost = false;
                dockPressedEntry_ = dockItem->GetEntryIndex();
                // Popup toggles and single-click launches are actions, so do
                // not flash a selection indicator while the button is held.
                // The pressed item still seeds dragging without selection.
                if (dockPressedEntry_ < dockEntries_.size())
                {
                    const DockEntry& entry = dockEntries_[dockPressedEntry_];
                    const bool popupEntry = IsLogicalDockEntryType(entry.type) || IsFolderDockEntry(entry);
                    popupEntryOnDockHost = popupEntry && IsDockHostedByPersistentHost(dock);
                    if (ctrl || (!dockSettings_.singleClickLaunchItems && !popupEntry))
                        dockItem->SetSelected(true);
                }
                if (dockPressedEntry_ < dockEntries_.size() &&
                    IsLogicalDockEntryType(dockEntries_[dockPressedEntry_].type))
                {
                    dockPressedClosedCollectionPopup_ =
                        collectionPopupClosedByPointerDown;
                }
                if (dockPressedEntry_ < dockEntries_.size() &&
                    dockEntries_[dockPressedEntry_].type ==
                        DockEntryType::DesktopItem)
                {
                    const size_t itemIndex = FindItemIndexByKey(
                        dockEntries_[dockPressedEntry_].reference);
                    if (itemIndex < items_.size())
                    {
                        const DockWindowVisualState state = GetDockWindowVisualState(itemIndex);
                        const auto running = dockRunningWindows_.find(
                            DockItemWindowKey(items_[itemIndex]));
                        if (running != dockRunningWindows_.end() &&
                            IsWindow(running->second.window))
                            dockPressedTargetWindow_ =
                                running->second.window;
                        rememberWindowAction(windowRules::ResolveDockClickAction(
                            state != DockWindowVisualState::Closed,
                            state == DockWindowVisualState::Minimized,
                            state == DockWindowVisualState::Foreground));
                    }
                }
                mouseDownHit_ = dockItem;
                dockPressedVisualBounds_ = dock->GetElementVisualRect(dockItem->GetBounds(), pt);
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                // The Dock HWND presents its press. Desktop pixels only change if
                // the press also removed a selection or keyboard focus elsewhere.
                if (!popupEntryOnDockHost || selectionCleared || hadKeyboardVisualFocus ||
                    (collectionPopupClosedByPointerDown && desktopBackdropFullCollectionPending_))
                    InvalidateRect(hwnd_, nullptr, FALSE);
                if (popupEntryOnDockHost && (selectionCleared || ctrl))
                    InvalidateFloatingDockWindow(false);
                return;
            }
            if (DockRunningItem* runningItem = dock->RunningItemAtPoint(pt))
            {
                if (!ctrl) ClearSelection();
                runningItem->SetSelected(true);
                dockPressedRunningAppKey_ = runningItem->GetIdentityKey();
                const auto running = std::find_if(
                    dockUnpinnedRunningApps_.begin(),
                    dockUnpinnedRunningApps_.end(),
                    [&](const DockRunningAppInfo& app) {
                        return app.identityKey ==
                            dockPressedRunningAppKey_;
                    });
                if (running != dockUnpinnedRunningApps_.end())
                {
                    const HWND target = dock->RunningWindowForMonitor(*running);
                    const bool hasLiveWindow =
                        IsWindow(target) != FALSE;
                    const bool minimized =
                        hasLiveWindow
                        ? IsIconic(target) != FALSE
                        : running->minimized;
                    if (hasLiveWindow)
                        dockPressedTargetWindow_ = target;
                    const bool foreground = dockSettings_.runningAreaCurrentMonitorOnly
                        ? target && target == ResolveDockSemanticForegroundWindow() : running->foreground;
                    rememberWindowAction(running->minimizedThumbnail
                        ? (minimized ? DockClickAction::Restore : DockClickAction::Activate)
                        : windowRules::ResolveDockClickAction(true, minimized, foreground));
                }
                mouseDownHit_ = runningItem;
                const RECT base = runningItem->GetBounds();
                const RECT visual = dock->GetElementVisualRect(base, pt);
                dockPressedVisualBounds_ = dock->WindowTitleIconRect(base, visual,
                    dock->RunningTitleGroup(runningItem->GetRunningIndex()));
                dockPressedRunningIconSize_ = dock->GetElementIconSize(base, visual);
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            if (DockFrequentItem* frequentItem = dock->FrequentItemAtPoint(pt))
            {
                if (!ctrl) ClearSelection();
                if (ctrl || !dockSettings_.singleClickLaunchItems)
                    frequentItem->SetSelected(true);
                dockPressedFrequentItem_ = frequentItem->GetItemIndex();
                if (dockPressedFrequentItem_ < items_.size())
                {
                    const DockWindowVisualState state = GetDockWindowVisualState(dockPressedFrequentItem_);
                    const auto running = dockRunningWindows_.find(
                        DockItemWindowKey(
                            items_[dockPressedFrequentItem_]));
                    if (running != dockRunningWindows_.end() &&
                        IsWindow(running->second.window))
                        dockPressedTargetWindow_ =
                            running->second.window;
                    rememberWindowAction(windowRules::ResolveDockClickAction(
                        state != DockWindowVisualState::Closed,
                        state == DockWindowVisualState::Minimized,
                        state == DockWindowVisualState::Foreground));
                }
                mouseDownHit_ = frequentItem;
                dockPressedVisualBounds_ = dock->GetElementVisualRect(frequentItem->GetBounds(), pt);
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            if (!ctrl) ClearSelection();
            mouseDown_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    // ── Widget hit-test ─────────────────────────────────────
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    widgetAction_ = WidgetAction::None;
    widgetCollectionGroupTargetIndex_ = static_cast<size_t>(-1);
    widgetCollectionGroupInsertIndex_ = static_cast<size_t>(-1);

    // Defocus search box when clicking outside all search boxes
    {
        bool clickedSearchBox = false;
        for (auto& c : containers_)
        {
            if (desktopIconsHidden_ &&
                !IsRetainedContainer(c.get()))
                continue;
            auto* searchable = dynamic_cast<ScrollingItemWidget*>(c.get());
            if (!searchable) continue;
            if (popupGroup && searchable != popupGroup) continue;
            RECT sr = searchable->GetSearchBoxRect();
            if (!IsRectEmptyRect(sr) && PtInRect(&sr, pt))
            {
                clickedSearchBox = true;
                break;
            }
        }
        if (!clickedSearchBox)
        {
            for (auto& c : containers_)
            {
                auto* searchable = dynamic_cast<ScrollingItemWidget*>(c.get());
                if (searchable && searchable->IsSearchFocused())
                {
                    blurSearch(*searchable);
                }
            }
        }
    }

    const auto beginWidgetGeometryDrag = [&](size_t index, WidgetHit hit) {
        if (hit != WidgetHit::MoveHandle && hit != WidgetHit::ResizeHandle) return false;
        if (IsPresentedStackStorage(widgets_[index]))
            index = snowdesktop::lua_stack::Owner(widgets_, widgets_[index].id);
        const auto& widget = widgets_[index];
        const bool resize = hit == WidgetHit::ResizeHandle;
        if (resize && widget.type == DesktopWidgetType::LuaStack &&
            widget.minGridSpan.columns == widget.maxGridSpan.columns && widget.minGridSpan.rows == widget.maxGridSpan.rows)
            return true;
        const std::wstring ownerId = widget.id;
        SelectWidgetOnly(index);
        index = FindWidgetIndexById(ownerId);
        if (index >= widgets_.size()) return true;
        const auto& owner = widgets_[index];
        widgetAction_ = resize ? WidgetAction::PendingResize : WidgetAction::PendingMove;
        InvalidateDragStaticScene();
        widgetDragOriginalCell_ = owner.gridCell;
        widgetDragOriginalSpan_ = owner.gridSpan;
        widgetPreviewCell_ = widgetDragOriginalCell_;
        widgetPreviewSpan_ = widgetDragOriginalSpan_;
        if (!resize) widgetDragAnchor_ = CaptureGridDragAnchor(owner.bounds, pt);
        mouseDownWidgetIndex_ = index;
        mouseDownHit_ = nullptr;
        snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    };
    for (size_t n = widgets_.size(); n > 0; --n)
    {
        size_t wi = n - 1;
        if (popupGroup) continue;
        WidgetHit wh = HitTestStandaloneWidget(wi, pt);
        if (wh == WidgetHit::None) continue;
        if (beginWidgetGeometryDrag(wi, wh)) return;

        auto* luaContent = ResolveLuaWidgetContent(&widgets_[wi]);
        if (!luaContent) return;
        bool hostInputArea = false;
        RECT luaFrame{};
        if (widgetEngine_ &&
            IsLuaDesktopSurface(widgets_[wi]))
        {
            luaFrame = GetStandaloneWidgetFrameRect(widgets_[wi]);
            widgetEngine_->EnsureWidgetLoaded(
                luaContent->id, luaContent->packageId);
            hostInputArea = widgetEngine_->IsHostInputAt(
                luaContent->id, pt.x - luaFrame.left,
                pt.y - luaFrame.top);
        }

        // An input field owns its pointer interaction and editing focus.
        const bool touch = !snowdesktop::touch_input::CanHover() && !snowdesktop::private_pointer::Active();
        const bool otherSelectionChanged = hostInputArea && !touch
            ? ClearSelection(&ResolveLuaWidgetFrameOwner(widgets_[wi]))
            : SelectWidgetOnly(wi);
        mouseDownWidgetIndex_ = wi;
        mouseDownHit_ = nullptr;
        snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
        if (widgetEngine_ && IsLuaDesktopSurface(widgets_[wi]))
        {
            luaDesktopContentPressed_ = true;
            if (IsRectEmptyRect(luaFrame))
                luaFrame = GetStandaloneWidgetFrameRect(widgets_[wi]);
            int localX = pt.x - luaFrame.left;
            int localY = pt.y - luaFrame.top;
            if (touch) widgetEngine_->SetDesktopTouchHover(luaContent->id, localX, localY);
            if (!widgetEngine_->HandleHostUiPointer(
                    luaContent->id, localX, localY, 0, false))
                widgetEngine_->InvokeMouseEvent(luaContent->id, "onMouseDown",
                    localX, localY, 1, 0);
            else
                UpdateHostInputImePosition();
        }
        if (hadKeyboardVisualFocus || otherSelectionChanged || IsRectEmpty(&luaFrame))
            InvalidateRect(hwnd_, nullptr, FALSE);
        else
        {
            InflateRect(&luaFrame, 4, 4);
            InvalidateRect(hwnd_, &luaFrame, FALSE);
        }
        return;
    }

    for (size_t wi = 0; wi < widgets_.size(); ++wi)
    {
        if (popupGroup && popupGroup->GetWidgetData() != &widgets_[wi]) continue;
        WidgetContainer* wc = nullptr;
        for (auto& c : containers_)
        {
            wc = dynamic_cast<WidgetContainer*>(c.get());
            if (wc && wc->GetWidgetData() == &widgets_[wi]) break;
            wc = nullptr;
        }
        if (!wc || !IsRetainedContainer(wc)) continue;

        WidgetHit wh = wc->HitTestWidget(pt);
        if (wh == WidgetHit::None) continue;

        if (snowdesktop::single_cell_widget::IsIconMode(widgets_[wi]) && wc->IsSingleCellDesktopPoint(pt) &&
            wh != WidgetHit::ResizeHandle)
        {
            auto& widget = widgets_[wi];
            const std::wstring scope = L"desktop:" + widget.gridCell.pageId;
            const std::wstring key = GetItemSelectionKey(wc);
            if (shift)
            {
                if (ctrl) ClearSelectionOutsideDesktop();
                ExtendPointerSelection(scope,
                    GetDesktopSelectionTargets(widget.gridCell.pageId), key, ctrl);
            }
            else if (ctrl)
            {
                ClearSelectionOutsideDesktop();
                if (widget.selected) pendingCtrlToggleWidgetItem_ = wc;
                else widget.selected = true;
            }
            else if (!widget.selected)
            {
                ClearSelection();
                widget.selected = true;
            }
            else
            {
                ClearSelectionOutsideDesktop();
                if (!alt) pendingPlainSelectionScope_ = scope;
            }
            if (!shift) selectionController_.RememberAnchor(scope, key);
            pendingWidgetButtonAction_ = wh == WidgetHit::CollectionOpenBtn &&
                !ctrl && !shift
                ? WidgetHit::CollectionOpenBtn : WidgetHit::None;
            pendingWidgetButtonClosedPopup_ = collectionPopupClosedByPointerDown;
            mouseDownHit_ = wc;
            mouseDownWidgetIndex_ = wi;
            SyncKeyboardNavFromSelection();
            snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        if (!wc->IsCollapsed() && wh != WidgetHit::CollapseToggleBtn &&
            wh != WidgetHit::ResizeHandle &&
            wh != WidgetHit::MoveHandle)
        {
            const int maximum = wc->GetMaxScrollOffset();
            const int visible = wc->GetVisibleContentHeight();
            const RECT viewport = wc->GetScrollbarViewportRect();
            const auto geometry = snowdesktop::widget_scroll_rules::
                ResolveScrollbarAxisGeometry(
                    viewport.top, viewport.bottom,
                    visible + maximum, visible,
                    wc->GetScrollOffset(), wc->GetCellScale());
            if (snowdesktop::widget_scroll_rules::ScrollbarThumbHit(
                    geometry, pt.y, pt.x, viewport.right,
                    wc->GetCellScale()))
            {
                if (touchPress) SelectWidgetInteractionOwner(widgets_[wi].id, true);
                widgetScrollbarDragging_ = true;
                widgetScrollbarDragContainer_ = wc;
                widgetScrollbarDragStartY_ = pt.y;
                widgetScrollbarDragStartOffset_ =
                    wc->GetScrollOffset();
                mouseDownWidgetIndex_ = wi;
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateWidgetControls(*wc);
                return;
            }
        }

        if (beginWidgetGeometryDrag(wi, wh)) return;
        if (wh == WidgetHit::SearchMoreBtn || wh == WidgetHit::CollapseToggleBtn ||
                 wh == WidgetHit::GuideAddWidgetBtn ||
                 wh == WidgetHit::GuideDetailsBtn)
        {
            pendingWidgetButtonAction_ = wh;
            mouseDownWidgetIndex_ = wi;
            mouseDownHit_ = nullptr;
            snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
            InvalidateRect(hwnd_, &widgets_[wi].bounds, FALSE);
            return;
        }
        else if (wh == WidgetHit::DetailsModifiedDivider ||
                 wh == WidgetHit::DetailsTypeDivider ||
                 wh == WidgetHit::DetailsSizeDivider)
        {
            auto* list = dynamic_cast<ScrollingItemWidget*>(wc);
            if (!list) return;
            const RECT header = list->GetDetailsHeaderRectFromViewport(
                list->GetContentViewportRect());
            if (IsRectEmptyRect(header)) return;
            detailColumnResizeActive_ = true;
            detailColumnResizePopup_ = false;
            if (wh == WidgetHit::DetailsModifiedDivider)
            {
                detailColumnResizeColumn_ =
                    snowdesktop::list_detail_rules::Column::Modified;
            }
            else if (wh == WidgetHit::DetailsTypeDivider)
            {
                detailColumnResizeColumn_ =
                    snowdesktop::list_detail_rules::Column::Type;
            }
            else
            {
                detailColumnResizeColumn_ =
                    snowdesktop::list_detail_rules::Column::Size;
            }
            detailColumnResizeHeaderLeft_ = header.left;
            detailColumnResizeHeaderWidth_ = std::max<int>(
                1, header.right - header.left);
            mouseDownWidgetIndex_ = wi;
            mouseDownHit_ = nullptr;
            snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEWE));
            return;
        }
        else if (wh == WidgetHit::DetailsNameHeader ||
                 wh == WidgetHit::DetailsModifiedHeader ||
                 wh == WidgetHit::DetailsTypeHeader ||
                 wh == WidgetHit::DetailsSizeHeader)
        {
            auto* list = dynamic_cast<ScrollingItemWidget*>(wc);
            if (!list) return;
            auto column = snowdesktop::list_detail_rules::Column::Name;
            if (wh == WidgetHit::DetailsModifiedHeader)
                column = snowdesktop::list_detail_rules::Column::Modified;
            else if (wh == WidgetHit::DetailsTypeHeader)
                column = snowdesktop::list_detail_rules::Column::Type;
            else if (wh == WidgetHit::DetailsSizeHeader)
                column = snowdesktop::list_detail_rules::Column::Size;
            if (const auto* data = list->GetDetailsSortData(); data && data->dateHeaders &&
                column != snowdesktop::list_detail_rules::Column::Modified) return;
            SortWidgetContents(wi, DetailsFolderSortMode(column),
                NextDetailsSortAscending(list->GetDetailsSortData(), column));
            return;
        }
        else if (wh == WidgetHit::Content)
        {
            Item* memberItem = nullptr;
            RECT bodyRect = wc->GetBodyRect();
            auto& slots = wc->GetSlots();
            for (auto& slot : slots)
            {
                RECT bounds = slot->GetBounds();
                if (PtInRect(&bounds, pt) && PtInRect(&bodyRect, pt))
                {
                    memberItem = slot->GetItem();
                    break;
                }
            }

            if (memberItem)
            {
                if (popupGroup == wc)
                {
                    // The popup can rebuild the group's slots during this press.
                    popupMouseDownItem_ = ScrollingItemWidget::CopyMemberForPress(*memberItem);
                    if (!popupMouseDownItem_) return;
                    memberItem = popupMouseDownItem_.get();
                }
                const std::wstring selectionScope = GetWidgetSelectionScope(wi);
                const std::wstring selectionKey = GetItemSelectionKey(memberItem);
                if (shift)
                {
                    if (ctrl) ClearSelectionOutsideWidget(wi);
                    ExtendPointerSelection(selectionScope,
                        GetWidgetSelectionTargets(wi), selectionKey, ctrl);
                }
                else if (ctrl)
                {
                    ClearSelectionOutsideWidget(wi);
                    if (memberItem->IsSelected())
                        pendingCtrlToggleWidgetItem_ = memberItem;
                    else
                        memberItem->SetSelected(true);
                }
                else if (!memberItem->IsSelected())
                {
                    ClearSelection();
                    memberItem->SetSelected(true);
                }
                else
                {
                    ClearSelectionOutsideWidget(wi);
                    if (!alt) pendingPlainSelectionScope_ = selectionScope;
                }
                if (!shift)
                    selectionController_.RememberAnchor(selectionScope, selectionKey);
                mouseDownWidgetIndex_ = wi;
                mouseDownHit_ = memberItem;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateRect(hwnd_, nullptr, FALSE);
                SyncKeyboardNavFromSelection();
                return;
            }

            // Preserve the press-time selection for a Ctrl marquee. A plain
            // background click still selects the card itself.
            if (ctrl) RememberMarqueeSelection(GetWidgetSelectionTargets(wi));
            ClearSelection();
            widgets_[wi].selected = true;
            mouseDownWidgetIndex_ = wi;
            marqueeWidgetIndex_ = wi;
            marqueeInitialScrollOffset_ = wc->GetScrollOffset();
            mouseDownHit_ = nullptr;
            snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        else if (wh == WidgetHit::CollectionOpenBtn)
        {
            const bool desktopCollection = !handlingFloatingPopupInput_ && !handlingFloatingDockInput_ &&
                widgets_[wi].type == DesktopWidgetType::Collection &&
                (!IsGroupedWidget(widgets_[wi]) || IsPresentedStackStorage(widgets_[wi])) &&
                !dragSession_.HasContext() && !dragDropController_.IsTransportActive() &&
                widgetAction_ == WidgetAction::None && !marqueeActive_;
            if (desktopCollection)
                UpdateWidgetControlSelection(&widgets_[wi], [&] { SelectWidgetOnly(wi); });
            else
                SelectWidgetOnly(wi);
            OpenCollectionPopupAt(
                wi, pt, L"",
                collectionPopupClosedByPointerDown);
            mouseDown_ = false;
            mouseDownWidgetIndex_ = static_cast<size_t>(-1);
            mouseDownHit_ = nullptr;
            desktopCollectionOpenPressHandled_ =
                desktopCollection && popupWidgetIndex_ == wi && IsCollectionPopupInteractive();
            if (!desktopCollection)
                InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        else if (wh == WidgetHit::ListToggleBtn)
        {
            if (widgets_[wi].type == DesktopWidgetType::FolderMapping ||
                widgets_[wi].type == DesktopWidgetType::FileCategories ||
                widgets_[wi].type == DesktopWidgetType::Collection ||
                widgets_[wi].type == DesktopWidgetType::CollectionGroup ||
                widgets_[wi].type == DesktopWidgetType::FileGroup)
            {
                auto* view = wc->GetContentViewData();
                if (!view) return;
                view->listMode = !view->listMode;
                if (auto* group =
                        dynamic_cast<FileGroup*>(wc))
                    group->InvalidateHostedView();
                else
                    wc->InvalidateSlots();
                SaveLayoutSlots();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
        else if (wh == WidgetHit::DateHeaderToggleBtn)
        {
            if (widgets_[wi].type == DesktopWidgetType::FileCategories ||
                widgets_[wi].type == DesktopWidgetType::FolderMapping ||
                widgets_[wi].type == DesktopWidgetType::FileGroup)
            {
                auto* view = wc->GetContentViewData();
                if (!view) return;
                view->dateHeaders = !view->dateHeaders;
                view->dateSortAscending = false;
                view->scrollOffset = 0;
                widgets_[wi].scrollOffset = 0;
                if (auto* mapping = dynamic_cast<FolderMapping*>(wc))
                    mapping->InvalidateFilterCache();
                else if (auto* group =
                             dynamic_cast<FileGroup*>(wc))
                    group->InvalidateHostedView();
                else
                    RebuildContainersAndItems();
                SaveLayoutSlots();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
        else if (wh == WidgetHit::OpenFolderBtn)
        {
            DesktopWidget* folder = &widgets_[wi];
            if (auto* group = dynamic_cast<FileGroup*>(wc))
            {
                const size_t activeIndex =
                    FindWidgetIndexById(
                        group->GetActiveSourceId());
                folder = activeIndex < widgets_.size()
                    ? &widgets_[activeIndex] : nullptr;
            }
            if (folder &&
                folder->type ==
                    DesktopWidgetType::FolderMapping &&
                !folder->sourceFolderPath.empty())
            {
                shellLaunchWorker_.Enqueue(
                    hwnd_, folder->sourceFolderPath);
            }
            return;
        }
        else if (wh == WidgetHit::SourceTab)
        {
            auto* group = dynamic_cast<FileGroup*>(wc);
            const std::wstring id = group
                ? group->SourceIdAtPoint(pt) : L"";
            if (!id.empty())
            {
                widgets_[wi].activeCategoryId = id;
                if (!group->SetFolderSearchScrollOffset(0)) widgets_[wi].scrollOffset = 0;
                group->InvalidateHostedView();
                const size_t childIndex =
                    FindWidgetIndexById(id);
                UpdateWidgetControlSelection(&widgets_[wi], [&] {
                    if (touchPress) SelectWidgetOnly(wi);
                    else
                    {
                        ClearSelection();
                        if (childIndex < widgets_.size()) widgets_[childIndex].selected = true;
                    }
                });
                mouseDownWidgetIndex_ = wi;
                mouseDownHit_ =
                    group->GetSourceTabItemAtPoint(pt);
                if (mouseDownHit_)
                {
                    snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                    SyncKeyboardNavFromSelection();
                }
                SaveLayoutSlots();
                InvalidateWidgetControls(*wc);
            }
            return;
        }
        else if (wh == WidgetHit::LibraryLocationTab)
        {
            const auto begin = [&](FolderMapping& mapping) {
                if (!mapping.BeginLibraryTabPress(pt)) return false;
                mapping.SetSearchFocused(false);
                return true;
            };
            auto* mapping = dynamic_cast<FolderMapping*>(wc);
            auto* group = dynamic_cast<FileGroup*>(wc);
            if ((mapping && begin(*mapping)) || (group && group->WithHostedLibraryView(begin)))
            {
                if (group)
                {
                    group->SetSearchFocused(false);
                    group->InvalidateHostedView();
                }
                mouseDownWidgetIndex_ = wi;
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                InvalidateWidgetControls(*wc);
            }
            return;
        }
        else if (wh == WidgetHit::CategoryTab)
        {
            if (widgets_[wi].type == DesktopWidgetType::FileCategories ||
                widgets_[wi].type == DesktopWidgetType::FolderMapping ||
                widgets_[wi].type == DesktopWidgetType::CollectionGroup ||
                widgets_[wi].type == DesktopWidgetType::FileGroup)
            {
                auto* categorized = dynamic_cast<ScrollingItemWidget*>(wc);
                std::wstring id = categorized
                    ? categorized->CategoryIdAtPoint(pt)
                    : L"";
                if (!id.empty())
                {
                    if (categorized && categorized->BeginCategoryTabDrag(pt))
                    {
                        mouseDownWidgetIndex_ = wi;
                        mouseDownHit_ = nullptr;
                        snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                    }
                    DesktopWidget* categorizedData =
                        &widgets_[wi];
                    if (auto* fileGroup =
                            dynamic_cast<FileGroup*>(wc))
                    {
                        if (auto* active =
                                fileGroup->
                                    GetActiveSourceContainer())
                            categorizedData =
                                active->GetWidgetData();
                    }
                    if (!categorizedData) return;
                    categorizedData->activeCategoryId = id;
                    widgets_[wi].scrollOffset = 0;
                    if (auto* group =
                        dynamic_cast<CollectionGroup*>(wc))
                    {
                        group->InvalidateFilterCache();
                        const size_t childIndex =
                            FindWidgetIndexById(id);
                        UpdateWidgetControlSelection(&widgets_[wi], [&] {
                            if (touchPress) SelectWidgetOnly(wi);
                            else
                            {
                                ClearSelection();
                                if (childIndex < widgets_.size()) widgets_[childIndex].selected = true;
                            }
                        });
                        mouseDownWidgetIndex_ = wi;
                        mouseDownHit_ =
                            group->GetTabItemAtPoint(pt);
                        if (mouseDownHit_)
                        {
                            snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                            SyncKeyboardNavFromSelection();
                        }
                    }
                    else
                    {
                        if (touchPress) SelectWidgetInteractionOwner(widgets_[wi].id, true);
                        if (auto* fileGroup =
                                dynamic_cast<FileGroup*>(wc))
                            fileGroup->
                                InvalidateHostedView();
                        else
                            wc->InvalidateSlots();
                    }
                    SaveLayoutSlots();
                    InvalidateWidgetControls(*wc);
                    return;
                }
            }
            return;
        }
        else if (wh == WidgetHit::SearchBox)
        {
            auto* searchable = dynamic_cast<ScrollingItemWidget*>(wc);
            if (searchable)
            {
                // Search focus belongs to the widget interaction, not merely
                // to the shared hidden IME input HWND. Keep the owning widget
                // selected so a hover-only widget remains visible while the
                // pointer temporarily enters the IME candidate window.
                PrepareWidgetSearchFocus(*searchable, true);
                searchable->BeginSearchPointerSelection(
                    pt, (wp & MK_SHIFT) != 0);
                mouseDownWidgetIndex_ = wi;
                mouseDownHit_ = nullptr;
                snowdesktop::private_pointer::SetPointerCapture(interactionCaptureHwnd);
                UpdateHostInputImePosition();
                InvalidateWidgetControls(*searchable);
            }
            return;
        }
    }

    // ── Desktop icon hit-test ───────────────────────────────
    DesktopIcon* hit = HitTestIcon(pt);
    mouseDownHit_ = hit;

    // Defocus search when clicking on desktop area
    if (hit || mouseDownWidgetIndex_ == static_cast<size_t>(-1))
    {
        for (auto& c : containers_)
        {
            auto* searchable = dynamic_cast<ScrollingItemWidget*>(c.get());
            if (searchable && searchable->IsSearchFocused())
            {
                blurSearch(*searchable);
            }
        }
    }

    // Clear widget selection when clicking desktop area
    if (!hit && mouseDownWidgetIndex_ == static_cast<size_t>(-1) && !ctrl)
    {
        for (auto& w : widgets_) w.selected = false;
    }

    if (hit)
    {
        DesktopItem* di = hit->GetDesktopItem();
        const std::wstring selectionScope = L"desktop:" + di->gridCell.pageId;
        const std::wstring selectionKey = GetItemSelectionKey(hit);
        if (shift)
        {
            if (ctrl) ClearSelectionOutsideDesktop();
            ExtendPointerSelection(selectionScope,
                GetDesktopSelectionTargets(di->gridCell.pageId), selectionKey, ctrl);
        }
        else if (ctrl)
        {
            ClearSelectionOutsideDesktop();
            size_t hitIndex = (di && !di->layoutKey.empty())
                ? FindItemIndexByKey(di->layoutKey)
                : static_cast<size_t>(-1);
            if (hit->IsSelected())
                pendingCtrlToggleDesktopIndex_ = hitIndex;
            else
                hit->SetSelected(true);
        }
        else if (!di->selected)
        {
            ClearSelection();
            hit->SetSelected(true);
        }
        else
        {
            ClearSelectionOutsideDesktop();
            if (!alt) pendingPlainSelectionScope_ = selectionScope;
        }
        if (!shift)
            selectionController_.RememberAnchor(selectionScope, selectionKey);
    }
    else if (ctrl)
        RememberMarqueeSelection(GetDesktopSelectionTargets({}));
    else
        ClearSelection();

    snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
    SyncKeyboardNavFromSelection();
}
