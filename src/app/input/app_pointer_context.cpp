#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "app/popup/categorized_popup_scope.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "app/dock/persistent_dock_host.h"
#include "widget_search_context_menu.h"
#include "widgets/widget_folder_search.h"
#include "ui/input/text_input_window.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/keyboard_context_menu.h"
#include "layout/page_navigation_rules.h"
#include "ui/menu/right_click_contract.h"
#include "widgets/lua_logical_slot.h"
#include "widgets/lua_stack.h"
#include "dock/dock_drop_rules.h"
#include "dock/dock_widget_regions.h"
#include "app/widgets/widget_right_drag_actions.h"
#include "drag_drop/right_drag_actions.h"

#include <imm.h>
#include <utility>

// Page-navigation clicks and right-button context dispatch.

void DesktopApp::ClearPopupMouseDownItem()
{
    Item* const popupItem = popupMouseDownItem_.get();
    if (mouseDownHit_ == popupItem)
        mouseDownHit_ = nullptr;
    if (pendingCtrlToggleWidgetItem_ == popupItem)
        pendingCtrlToggleWidgetItem_ = nullptr;
    popupMouseDownItem_.reset();
}

bool DesktopApp::HandlePageNavClick(POINT point)
{
    if (gridPages_.empty()) return false;

    const int maxOffset = MaxPageOffset();
    const bool hasPrev = pageOffset_ > 0;
    const bool hasNext = pageOffset_ < maxOffset;

    RECT prevEdge{};
    RECT nextEdge{};
    GetNavHotEdgeRects(prevEdge, nextEdge);
    const auto target = snowdesktop::page_navigation_rules::
        HitTestPointerTarget(point, prevEdge, nextEdge);
    const int delta = snowdesktop::page_navigation_rules::
        PointerTargetDirection(target);
    if (delta == 0) return false;

    const bool directionAvailable =
        (delta == -1 && hasPrev) ||
        (delta == 1 && hasNext);
    if (!directionAvailable)
        return false;

    // The current page can lose its last item before page mapping catches up.
    // The left rail can still return to a valid page in that interval.
    if (pageOffset_ <= maxOffset && NextNonEmptyOffset(pageOffset_, delta) == pageOffset_)
        return false;

    NavigatePageOffset(delta);
    RefreshPageNavHotEdgeHoverAt(point);
    // Page navigation never commits a dragged source's placement.
    cachedDropPreview_ = {};
    cachedDropPreviewPoint_ = { -1, -1 };
    return true;
}

bool DesktopApp::ShowHostInputContextMenu(
    POINT screenPoint, const std::wstring& widgetId,
    POINT localPoint, std::string_view surface)
{
    if (!widgetEngine_)
        return false;

    snowdesktop::widget_runtime::HostInputContextMenuState state;
    if (!widgetEngine_->PrepareHostInputContextMenu(
            widgetId, localPoint.x, localPoint.y, surface,
            IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE,
            state))
        return false;

    const std::wstring previousPinnedWidgetId =
        interactionPinnedWidgetId_;
    interactionPinnedWidgetId_ = widgetId;
    ClearSelection();
    InvalidateRect(hwnd_, nullptr, FALSE);

    namespace text = snowdesktop::text_input;
    RestoreInteractionInputFocus();
    const auto command = text::ShowEditingMenu(hwnd_, screenPoint,
        {false, false, state.canCut, state.canCopy, state.canPaste, state.canSelectAll},
        text::MenuKind::LuaComponent);
    RestoreDesktopWindowLayer();

    if (command == text::MenuCommand::OpenComponentPanel)
    {
        const size_t widgetIndex = FindWidgetIndexById(widgetId);
        if (widgetIndex < widgets_.size())
        {
            ShowWidgetContextMenu(screenPoint, widgetIndex,
                std::nullopt, localPoint, surface, true);
        }
        else
        {
            RestoreInteractionInputFocus();
        }
        interactionPinnedWidgetId_ = previousPinnedWidgetId;
        UpdateHostInputImePosition();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }

    RestoreInteractionInputFocus();

    using snowdesktop::widget_runtime::HostInputEditCommand;
    switch (command)
    {
    case text::MenuCommand::SelectAll:
        widgetEngine_->ExecuteHostInputEditCommand(
            HostInputEditCommand::SelectAll);
        break;
    case text::MenuCommand::Cut:
        widgetEngine_->ExecuteHostInputEditCommand(
            HostInputEditCommand::Cut);
        break;
    case text::MenuCommand::Copy:
        widgetEngine_->ExecuteHostInputEditCommand(
            HostInputEditCommand::Copy);
        break;
    case text::MenuCommand::Paste:
        widgetEngine_->ExecuteHostInputEditCommand(
            HostInputEditCommand::Paste);
        break;
    default:
        break;
    }

    interactionPinnedWidgetId_ = previousPinnedWidgetId;
    UpdateHostInputImePosition();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

/**
 * @brief 记录鼠标右键按下所属的输入表面。
 * @param dockHost 按下发生于 Dock 时为对应 Host，否则为空。
 */
void DesktopApp::OnRightButtonDown(
    PersistentDockHost* dockHost, POINT point)
{
    if (point.x != LONG_MIN && point.y != LONG_MIN)
    {
        bool barHit = false;
        if (dockHost || !IsPointOccludedByOpenPopup(point))
            barHit = !handlingFloatingPopupInput_ &&
                RouteDockBarWidgetPointer(dockHost ? dockHost->hwnd : hwnd_,
                    WM_RBUTTONDOWN, 0, point);
        if (!barHit) DismissExpandedSelectsForPointer(point);
    }
    else if (widgetEngine_)
        widgetEngine_->DismissExpandedSelects();
    selectionController_.BeginInteraction();
    pendingPlainSelectionScope_.clear();
    ClearDesktopSurfaceKeyboardFocus();
    if (folderPreview_ && point.x != LONG_MIN && point.y != LONG_MIN)
    {
        folderPreview_->keyboardFocused = IsPointOccludedByOpenPopup(point);
        if (ClearFolderPreviewHeaderFocus()) RefreshDockFolderPopupGeometry();
    }
    typeToSelectSession_.Reset();
    // Nonactivating Dock Hosts do not dismiss another menu on their own.
    // Unwind that session before release starts an asynchronous running-app
    // lookup: its delivery is fenced while a menu is active, and otherwise
    // captures the old menu HWND as a foreground that cannot survive teardown.
    DismissActiveContextMenuForPopupTransition();
    POINT cursor{};
    if (quickNavigation_->open && snowdesktop::private_pointer::CursorPosition(&cursor))
    {
        const POINT quickNavigationPoint{cursor.x - virtualLeft_, cursor.y - virtualTop_};
        if (!PtInRect(&quickNavigation_->rect, quickNavigationPoint)) CloseQuickNavigation(false);
    }
    CancelPopupHover(true);
    CancelRenameClick();
    if (renameController_.IsActive())
        CommitRename(false);
    rightButtonDownDockHost_ = dockHost;
    // Right-click menu interaction is never an edge-swipe gesture. Cancel an
    // already armed stroke synchronously instead of waiting for the sampler.
    floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
    suppressRightButtonUp_ = false;
    // Tray and quick-navigation menus also use this preparation hook, without
    // a native item press. Only routed pointer coordinates may start a drag.
    if (point.x == LONG_MIN || point.y == LONG_MIN) return;
    if (HasLargeIconInteraction() || mouseDown_ || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() || middleButtonWidgetMove_ ||
        widgetAction_ != WidgetAction::None ||
        IsPointInUsageGuide(point))
        return;
    dockPressedVisualBounds_ = {};
    if (!luaWidgetPanelRequest_.widgetId.empty() &&
        luaWidgetPanelAnimation_.IsInteractive())
    {
        const RECT panel = GetLuaWidgetPanelRect();
        if (luaWidgetPanelRequest_.modal || LuaWidgetPanelContains(panel, point))
            return;
    }

    if (!(snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000))
        ClearInlineFolderPreviewSelectionOutside(point);
    ActivateInlineFolderPreviewAtPoint(point);
    ClearPopupMouseDownItem();
    if (HandleFolderPreviewBreadcrumbContextMenu(point, false)) return;
    Item* pressed = nullptr;
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    const auto beginWidgetMove = [&](size_t index) {
        if (nativeStorageInput_) return;
        if (index < widgets_.size() && IsPresentedStackStorage(widgets_[index]))
            index = snowdesktop::lua_stack::Owner(widgets_, widgets_[index].id);
        if (index >= widgets_.size() || IsGroupedWidget(widgets_[index])) return;
        SelectWidgetOnly(index);
        mouseDown_ = true;
        mouseDownPoint_ = point;
        mouseDownHit_ = nullptr;
        mouseDownWidgetIndex_ = index;
        pendingWidgetButtonAction_ = WidgetHit::None;
        widgetAction_ = WidgetAction::PendingMove;
        rightButtonItemDrag_ = true;
        InvalidateDragStaticScene();
        widgetDragOriginalCell_ = widgets_[index].gridCell;
        widgetDragOriginalSpan_ = widgets_[index].gridSpan;
        widgetPreviewCell_ = widgetDragOriginalCell_;
        widgetPreviewSpan_ = widgetDragOriginalSpan_;
        widgetDragAnchor_ = CaptureGridDragAnchor(widgets_[index].bounds, point);
        snowdesktop::private_pointer::SetPointerCapture(nativeStorageInput_ ? nativeStorageInput_ : hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    };
    auto* popupGroup = IsPointOccludedByOpenPopup(point) ? GetGroupPopupView() : nullptr;
    const DesktopWidget* popupWidget = GetOpenPopupWidget();
    if (popupWidget && IsCollectionPopupInteractive() &&
        !GetGroupPopupView() &&
        (!desktopIconsHidden_ || IsOpenPopupRetained()))
    {
        const RECT popup = GetCollectionPopupRect(*popupWidget);
        if (PtInRect(&popup, point))
        {
            const RECT content = GetCollectionPopupContentRect(popup);
            if (!PtInRect(&content, point)) return;
            for (size_t i = 0; i < GetPopupItemCount(*popupWidget); ++i)
            {
                if (!HitTestCollectionPopupItem(popup, i, point)) continue;
                if (dockFolderPopupOpen_)
                {
                    const size_t index = GetPopupFolderEntryIndex(*popupWidget, i);
                    if (index >= dockFolderPopupWidget_.folderEntries.size()) return;
                    popupMouseDownItem_ = std::make_unique<FolderEntryIcon>(
                        &dockFolderPopupWidget_.folderEntries[index],
                        dockFolderPopupContainer_.get(), this);
                }
                else
                {
                    const auto keys = GetPopupItemKeys(*popupWidget);
                    if (i >= keys.size()) return;
                    const size_t index = FindItemIndexByKey(keys[i]);
                    if (index >= items_.size()) return;
                    for (auto& container : containers_)
                    {
                        auto* widget = dynamic_cast<WidgetContainer*>(container.get());
                        if (!widget || widget->GetWidgetData() != popupWidget) continue;
                        popupMouseDownItem_ = std::make_unique<DesktopIcon>(
                            &items_[index], widget, this);
                        break;
                    }
                }
                if (!popupMouseDownItem_) return;
                popupMouseDownItem_->SetBounds(GetCollectionPopupItemRect(popup, i));
                pressed = popupMouseDownItem_.get();
                break;
            }
            if (!pressed) return; // Popup gaps must not reach covered icons.
        }
    }
    if (!pressed)
    {
        if (auto* dock = popupGroup ? nullptr : GetDockContainerAtPoint(point))
        {
            pressed = dock->EntryAtPoint(point);
            if (!pressed) return; // Running-app and search buttons are actions.
            dockPressedVisualBounds_ = dock->GetElementVisualRect(pressed->GetBounds(), point);
        }
    }
    if (!pressed)
    {
        for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(it->get());
            if (popupGroup && widget != popupGroup) continue;
            if (!widget ||
                (desktopIconsHidden_ && !IsRetainedContainer(widget))) continue;
            const WidgetHit hit = widget->HitTestWidget(point);
            if (hit == WidgetHit::None) continue;
            const auto* data = widget->GetWidgetData();
            if (data && snowdesktop::single_cell_widget::IsIconMode(*data) &&
                widget->IsSingleCellDesktopPoint(point) &&
                hit != WidgetHit::ResizeHandle)
                pressed = widget;
            else if (data && !popupGroup && !IsPointOccludedByOpenPopup(point) &&
                (hit == WidgetHit::MoveHandle || hit == WidgetHit::CollectionOpenBtn))
            {
                beginWidgetMove(FindWidgetIndexById(widget->GetWidgetData()->id));
                return;
            }
            // The Lua face owns this press. Native member slots are drag
            // sources only when the collection is open as a native popup.
            else if (data && data->HasCollectionRenderer() && !popupGroup)
                return;
            else if (auto* group = dynamic_cast<FileGroup*>(widget);
                group && hit == WidgetHit::SourceTab)
                pressed = group->GetSourceTabItemAtPoint(point);
            else if (auto* collectionGroup = dynamic_cast<CollectionGroup*>(widget);
                collectionGroup && hit == WidgetHit::CategoryTab)
                pressed = collectionGroup->GetTabItemAtPoint(point);
            else if (hit == WidgetHit::Content)
            {
                const RECT body = widget->GetBodyRect();
                for (auto& slot : widget->GetSlots())
                {
                    const RECT bounds = slot->GetBounds();
                    if (PtInRect(&body, point) && PtInRect(&bounds, point))
                    {
                        pressed = slot->GetItem();
                        break;
                    }
                }
                if (pressed && popupGroup == widget)
                {
                    popupMouseDownItem_ = ScrollingItemWidget::CopyMemberForPress(*pressed);
                    pressed = popupMouseDownItem_.get();
                }
            }
            if (widget->GetWidgetData())
                mouseDownWidgetIndex_ = FindWidgetIndexById(widget->GetWidgetData()->id);
            if (!pressed) return; // Chrome and empty content keep their context menu.
            break;
        }
    }
    if (!pressed && !popupGroup && !IsPointOccludedByOpenPopup(point))
    {
        const size_t index = HitTestStandaloneWidgetIndex(point);
        if (index < widgets_.size() && HitTestStandaloneWidget(index, point) == WidgetHit::MoveHandle)
        {
            beginWidgetMove(index);
            return;
        }
    }
    if (!pressed && !popupGroup && !IsPointOverWidgetChrome(point))
        pressed = HitTestIcon(point);
    if (!pressed || !pressed->GetContainer()) return;
    if (!pressed->IsSelected())
    {
        ClearSelection();
        if (dockFolderPopupOpen_ &&
            pressed->GetContainer() == dockFolderPopupContainer_.get())
            for (auto& entry : dockFolderPopupWidget_.folderEntries)
                entry.selected = false;
        pressed->SetSelected(true);
    }
    mouseDown_ = true;
    pendingWidgetButtonAction_ = WidgetHit::None;
    mouseDownHit_ = pressed;
    mouseDownPoint_ = point;
    luaDesktopContentPressed_ = false;
    rightButtonItemDrag_ = true;
    const HWND capture = dockHost ? dockHost->hwnd :
        handlingFloatingPopupInput_ ? floatingPopupHwnd_ : nativeStorageInput_ ? nativeStorageInput_ : hwnd_;
    snowdesktop::private_pointer::SetPointerCapture(capture);
    SyncKeyboardNavFromSelection();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

int DesktopApp::PointerGestureVirtualKey() const
{
    if (middleButtonWidgetMove_) return VK_MBUTTON;
    // Mouse messages name logical buttons; GetAsyncKeyState reads physical
    // buttons even when the system's primary/secondary mapping is swapped.
    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    return rightButtonItemDrag_ != swapped ? VK_RBUTTON : VK_LBUTTON;
}

UINT DesktopApp::ShowRightDragChoices(std::span<const snowdesktop::right_drag_actions::Choice> choices,
    DesktopWidgetType sourceType, POINT screenPoint, bool externalMapping,
    const RightDragMenuPresenter& presentMenu)
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    for (const auto& choice : choices)
        AppendMenuW(menu, MF_STRING, choice.command, _LW(choice.label));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 4, _LW("app.settings.cancel"));

    PrepareMenuIconsForPoint(screenPoint);
    SetMenuItemIcon(menu, 1, L"\uF0B2");
    SetMenuItemIcon(menu, 2, snowdesktop::menu_fluent_glyphs::kCopy,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, 3, snowdesktop::menu_fluent_glyphs::kLinkAdd,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, 5, L"\uF066");
    SetMenuItemIcon(menu, 6, sourceType == DesktopWidgetType::Collection
        ? snowdesktop::menu_fluent_glyphs::kCollectionGroup : snowdesktop::menu_fluent_glyphs::kFileGroup,
        MenuIconFont::FluentRegular);
    if (externalMapping)
    {
        // Dock ingress maps a reference even when the source only offers copy.
        for (const auto& choice : choices)
            SetMenuItemIcon(menu, choice.command,
                snowdesktop::menu_fluent_glyphs::kLinkAdd,
                MenuIconFont::FluentRegular);
    }
    SetMenuItemIcon(menu, 4, L"\uF00D");

    const UINT command = presentMenu ? presentMenu(menu, screenPoint, hwnd_)
        : ShowModernMenu(menu, screenPoint, hwnd_);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();
    return command;
}

bool DesktopApp::DropDesktopWidgetOnBar(const snowdesktop::BarWidgetDropTarget& target, POINT screen,
    const snowdesktop::lua_stack::MemberDrag* memberDrag, bool fromBar)
{
    const auto id = target.draggedId;
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size() || !widgetEngine_) return false;
    snowdesktop::lua_stack::MemberDrag implicit;
    if (!target.memberOwnerId.empty())
    {
        if (memberDrag || !implicit.Begin(widgets_, FindWidgetIndexById(target.memberOwnerId)) ||
            implicit.MemberIndex(widgets_) != index) return false;
        memberDrag = &implicit;
    }
    const auto presentation = widgetEngine_->GetBarPresentation(id);
    const bool dock = snowdesktop::IsDockWidgetPosition(target.position);
    const auto source = widgets_[index].barPlacement;
    if (fromBar && (dock ? source.shortcut || source.dockPrimary : source.DockReference()))
    {
        // Cross-bar drags of an existing reference transfer just that reference.
        // A body, or another reference already in the destination, stays put.
        if (!presentation || (dock ? !presentation->OffersModeChoice(true) ||
                snowdesktop::lua_stack::DockOwner(widgets_, id) < widgets_.size() :
                !presentation->KeepsDesktopByDefault() || source.OnStatus()))
            return false;
        return CommitBarWidgetDrop(id, target, memberDrag, false, true);
    }
    if (!presentation || !presentation->OffersModeChoice(dock))
    {
        const bool placed = CommitBarWidgetDrop(id, target, memberDrag, {}, fromBar);
        if (!placed && widgetAction_ == WidgetAction::Move) MessageBeep(MB_ICONWARNING);
        return placed;
    }

    // The menu pumps messages. Keep only stable identities and finish the
    // gesture before showing it. Native desktop drops already released capture.
    const auto cell = widgets_[index].gridCell;
    const auto package = widgets_[index].packageId;
    const auto member = memberDrag ? std::optional{*memberDrag} : std::nullopt;
    HideDragHintWindow();
    if (widgetAction_ == WidgetAction::Move)
    {
        widgetAction_ = WidgetAction::None;
        mouseDown_ = false;
        mouseDownHit_ = nullptr;
        ReleaseCapturePreservingPointerState();
        CommitDragVisualEndBeforeShellOperation();
    }
    const std::vector<snowdesktop::right_drag_actions::Choice> choices{
        {1, DROPEFFECT_MOVE, 0, dock ? L10N_KEY("app.widget.dock_move") : L10N_KEY("app.widget.status_move")},
        {3, DROPEFFECT_LINK, 0, fromBar ? L10N_KEY("app.dock.create_mapping_action") :
            dock ? L10N_KEY("app.widget.dock_map") : L10N_KEY("app.widget.status_map")},
    };
    // Use the existing drop slot for the duration of the menu. Nothing in
    // the persisted layout changes until the selection has been revalidated.
    auto preview = target;
    const auto monitor = target.dockMonitor ? target.dockMonitor : target.statusMonitor;
    preview.renderMapping = [this, id, dock, monitor](ID2D1DeviceContext* context, RECT bounds, UINT dpi, bool vertical) {
        if (!widgetEngine_ || exitRequested_) return;
        if (dock)
            DrawDockWidgetItem(context, snowdesktop::DockWidgetItem{id}, bounds, monitor, dpi, vertical);
        else if (statusBar_)
            widgetEngine_->RenderWidgetStatusBar(id, context, bounds, monitor, dpi,
                statusBar_->AppearanceForMonitor(monitor).contentTheme, statusBar_->MergesDock(monitor));
    };
    SetBarWidgetDropTarget(std::move(preview));
    const auto selected = snowdesktop::right_drag_actions::Select(choices,
        ShowRightDragChoices(choices, DesktopWidgetType::LuaScript, screen, false));
    if (barWidgetDrop_ && barWidgetDrop_->renderMapping && barWidgetDrop_->draggedId == id)
        SetBarWidgetDropTarget({});
    if (!selected || !widgetEngine_ || exitRequested_) return false;
    const auto rebound = FindWidgetIndexById(id);
    if (rebound >= widgets_.size()) return false;
    if (!target.memberOwnerId.empty() &&
        snowdesktop::lua_stack::Active(widgets_, implicit.OwnerIndex(widgets_)) != rebound) return false;
    const auto& current = widgets_[rebound];
    if (current.packageId != package || current.barPlacement != source ||
        current.gridCell.pageId != cell.pageId || current.gridCell.column != cell.column ||
        current.gridCell.row != cell.row || (!fromBar && !member && IsGroupedWidget(current))) return false;
    const auto active = widgetEngine_->GetBarPresentation(id);
    if (!active || !active->OffersModeChoice(dock)) return false;
    return CommitBarWidgetDrop(id, target, member ? &*member : nullptr, selected->effect == DROPEFFECT_LINK, fromBar);
}

bool DesktopApp::RouteNativeStorageRightDrop(size_t index, POINT screen)
{
    // The layer saves the free placement only when we return false. All other
    // outcomes (including cancel and a stale menu) discard its transient preview.
    namespace pair = snowdesktop::widget_pair_drop;
    namespace actions = snowdesktop::right_drag_actions;
    if (!NativeStorageActive() || index >= widgets_.size()) return true;
    const POINT point{screen.x - virtualLeft_, screen.y - virtualTop_};
    const auto id = widgets_[index].id;
    const auto type = widgets_[index].type;
    const auto target = HitTestWidgetPairTarget(point, index);
    const auto targetId = target < widgets_.size() ? widgets_[target].id : std::wstring{};
    const auto options = target < widgets_.size()
        ? snowdesktop::widget_right_drag::PairChoices(type, pair::GetOptions(widgets_, index, target),
            GetWidgetPairGroupSpan(index, target).has_value())
        : std::vector<snowdesktop::widget_right_drag::PairChoice>{};
    actions::Context context;
    context.allowedEffects = DROPEFFECT_MOVE;
    context.handleDrag = context.nativeMove = true;
    context.displayDockTarget = GetDockContainerAtPoint(point) != nullptr;
    const auto choices = actions::Build(context, options);
    SetNativeWidgetDropPreview();
    HideDragHintWindow();
    const auto* choice = actions::Select(choices, ShowRightDragChoices(choices, type, screen, false));
    const auto source = FindWidgetIndexById(id);
    if (!choice || !NativeStorageActive() || source >= widgets_.size() || widgets_[source].type != type ||
        !widgets_[source].IsProjectedStorage() || widgets_[source].nativeStorageLocked) return true;
    const auto rebound = HitTestWidgetPairTarget(point, source);
    if ((rebound < widgets_.size() ? widgets_[rebound].id : std::wstring{}) != targetId ||
        (GetDockContainerAtPoint(point) != nullptr) != context.displayDockTarget) return true;
    if (choice->pairAction == pair::Action::None)
        return RouteNativeStoragePlacement(source, screen, true, true);
    if (rebound < widgets_.size() && !CommitWidgetPairDrop(source, rebound, choice->pairAction))
        MessageBeep(MB_ICONWARNING);
    return true;
}

bool DesktopApp::ChooseRightDragDropAction(POINT point, DWORD& keyState,
    DWORD allowedEffects, bool externalSource,
    const RightDragMenuPresenter& presentMenu, bool externalContent)
{
    namespace pair = snowdesktop::widget_pair_drop;
    const bool handleDrag = !externalSource && widgetAction_ == WidgetAction::Move &&
        mouseDownWidgetIndex_ < widgets_.size();
    const bool nativeIconDrag = !externalSource && !handleDrag &&
        dragSession_.SourceList().HasDesktopWidgetIcons();
    const auto source = handleDrag
        ? snowdesktop::widget_pair_drag::Source{mouseDownWidgetIndex_, {}}
        : !externalSource ? GetWidgetPairDragSource() : snowdesktop::widget_pair_drag::Source{};
    const size_t pairTarget = HitTestWidgetPairTarget(point, source.widgetIndex, source.groupId);
    const std::wstring sourceId = source.widgetIndex < widgets_.size()
        ? widgets_[source.widgetIndex].id : L"";
    const std::wstring pairTargetId = pairTarget < widgets_.size() ? widgets_[pairTarget].id : L"";
    const DesktopWidgetType sourceType = source.widgetIndex < widgets_.size()
        ? widgets_[source.widgetIndex].type : DesktopWidgetType::Collection;
    const GridCell sourceCell = handleDrag ? widgets_[source.widgetIndex].gridCell : GridCell{};
    const GridSpan sourceSpan = handleDrag ? widgets_[source.widgetIndex].gridSpan : GridSpan{};
    const std::wstring nativeGroupId = handleDrag && widgetCollectionGroupTargetIndex_ < widgets_.size()
        ? widgets_[widgetCollectionGroupTargetIndex_].id : L"";
    const auto* nativeDock = handleDrag ? widgetDockTargetContainer_ : nullptr;
    const auto pairChoices = pairTarget < widgets_.size() && (allowedEffects & DROPEFFECT_MOVE)
        ? snowdesktop::widget_right_drag::PairChoices(sourceType,
            pair::GetOptions(widgets_, source.widgetIndex, pairTarget, source.groupId),
            GetWidgetPairGroupSpan(source.widgetIndex, pairTarget, source.groupId).has_value())
        : std::vector<snowdesktop::widget_right_drag::PairChoice>{};
    widgetPairAction_ = pair::Action::None;
    widgetPairTargetIndex_ = static_cast<size_t>(-1);
    const bool luaFileDrop = HitTestLuaFileDropTarget(point) < widgets_.size();
    Container* target = dragSession_.TargetContainer();
    Slot* slot = dragSession_.TargetSlot();
    const HitRegion region = dragSession_.TargetRegion();
    const bool dockRemoval = !externalSource && !GetDockDragOutRemovalHint(point).empty();
    const bool nativeDockDrop = !externalSource && !dockRemoval && IsNativeDockDropAt(point, dragSession_.SourceList());
    if (nativeDockDrop && !IsDockFileDrag(dragSession_.SourceList()))
    {
        if (!CanReturnDesktopIcons(dragSession_.SourceList()) &&
            (!NativeStorageActive() || GetWidgetPairDragSource().widgetIndex >= widgets_.size())) return false;
        allowedEffects &= DROPEFFECT_MOVE;
    }
    if (nativeDockDrop && IsAutoCollectFileCategorySource(dragSession_.SourceList()))
        allowedEffects &= ~DROPEFFECT_MOVE;
    const bool nativeGridClear = handleDrag && std::none_of(widgets_.begin(), widgets_.end(),
        [&](const auto& widget) {
            if (widget.id == sourceId || IsGroupedWidget(widget) ||
                widget.gridCell.pageId != widgetPreviewCell_.pageId) return false;
            return widgetPreviewCell_.column < widget.gridCell.column + widget.gridSpan.columns &&
                widget.gridCell.column < widgetPreviewCell_.column + widgetPreviewSpan_.columns &&
                widgetPreviewCell_.row < widget.gridCell.row + widget.gridSpan.rows &&
                widget.gridCell.row < widgetPreviewCell_.row + widgetPreviewSpan_.rows;
        });
    const bool nativeMove = handleDrag && !IsExternalDropWindowAt(point) &&
        (widgetCollectionGroupTargetIndex_ < widgets_.size() ||
            (!IsPointOccludedByOpenPopup(point) &&
                (widgetDockTarget_ || (GridPageFromPoint(point) && nativeGridClear))));
    const bool itemTarget = !handleDrag &&
        (luaFileDrop || dockRemoval || nativeDockDrop ||
            (target && region != HitRegion::None && region != HitRegion::Blocked));
    if (!nativeMove && !itemTarget && pairChoices.empty())
        return false;

    if (region == HitRegion::Handoff && slot && slot->GetItem())
    {
        const std::wstring path = slot->GetItem()->GetPath();
        const DWORD attributes = path.empty() ? INVALID_FILE_ATTRIBUTES :
            GetFileAttributesW(path.c_str());
        // Application and namespace targets own their native right-drag verbs.
        // Folder handoffs use our materialization pipeline and need a choice
        // before it starts. Folder shortcuts still delegate to the Shell.
        if ((attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (!externalSource && dragSession_.SourceList().FilePaths().empty())) &&
            !dragSession_.SourceList().hasWidgets)
            return true;
    }

    snowdesktop::right_drag_actions::Context menuContext;
    menuContext.allowedEffects = allowedEffects;
    menuContext.handleDrag = handleDrag; menuContext.nativeMove = nativeMove;
    menuContext.itemTarget = itemTarget; menuContext.luaFileDrop = luaFileDrop;
    menuContext.dockRemoval = dockRemoval; menuContext.externalSource = externalSource;
    menuContext.externalContent = externalContent;
    menuContext.targetDock = dynamic_cast<DockContainer*>(target) != nullptr;
    menuContext.sourceDock = !nativeDockDrop && dynamic_cast<DockContainer*>(dragSession_.Source()) != nullptr;
    menuContext.displayDockTarget = handleDrag ? widgetDockTarget_ : menuContext.targetDock;
    menuContext.sourceWidgets = dragSession_.SourceList().hasWidgets;
    menuContext.sourceDesktopIcons = dragSession_.SourceList().hasDesktopIcons;
    menuContext.sourceFolderEntries = dragSession_.SourceList().hasFolderEntries;
    menuContext.desktopWidgetIcons = dragSession_.SourceList().HasDesktopWidgetIcons();
    menuContext.handoff = nativeDockDrop || region == HitRegion::Handoff;
    menuContext.sourceHasPaths = !dragSession_.SourceList().FilePaths().empty();
    menuContext.externalFileCount = dragDropController_.ExternalSummary().fileCount;
    menuContext.dockStorageTarget = menuContext.targetDock && generalSettings_.UsesContentStorage() && !externalContent;
    menuContext.desktopFilesToDock = menuContext.dockStorageTarget && !menuContext.sourceDock && region != HitRegion::Handoff &&
        AreDesktopContentPaths(externalSource ? externalFileDropPaths_ : dragSession_.SourceList().FilePaths());
    if (menuContext.dockStorageTarget && externalSource && menuContext.externalFileCount > 0)
        menuContext.sourceHasPaths = true;
    menuContext.preview = [&](DWORD modifiers) {
        return BuildDropPreviewList(dragSession_.SourceList(), target, slot, region,
            static_cast<int>(modifiers), point);
    };
    const auto choices = snowdesktop::right_drag_actions::Build(menuContext, pairChoices);
    if (choices.empty()) return false;
    // Retain source/target bindings while the menu pumps messages, with no
    // active pointer gesture that could update the destination or commit twice.
    dragSession_.DeactivateForDrop();
    if (handleDrag) widgetAction_ = WidgetAction::None;
    mouseDown_ = false;
    mouseDownHit_ = nullptr;
    ReleaseCapturePreservingPointerState();
    CommitDragVisualEndBeforeShellOperation();
    POINT screenPoint = point;
    ClientToScreen(hwnd_, &screenPoint);
    const UINT command = ShowRightDragChoices(choices, sourceType, screenPoint,
        externalSource && !externalContent && menuContext.targetDock, presentMenu);
    const auto* selected = snowdesktop::right_drag_actions::Select(choices, command);
    if (!selected) return false;
    {
        const auto& choice = *selected;
        if (handleDrag)
        {
            const size_t rebound = FindWidgetIndexById(sourceId);
            if (rebound >= widgets_.size() || widgets_[rebound].type != sourceType ||
                IsGroupedWidget(widgets_[rebound]) ||
                widgets_[rebound].gridCell.pageId != sourceCell.pageId ||
                widgets_[rebound].gridCell.column != sourceCell.column ||
                widgets_[rebound].gridCell.row != sourceCell.row ||
                widgets_[rebound].gridSpan.columns != sourceSpan.columns ||
                widgets_[rebound].gridSpan.rows != sourceSpan.rows)
                return false;
            mouseDownWidgetIndex_ = rebound;
            if (choice.pairAction == pair::Action::None)
            {
                if (!nativeGroupId.empty())
                {
                    const size_t group = widgets_[rebound].type == DesktopWidgetType::Collection
                        ? HitTestCollectionGroupIndex(point, rebound) : HitTestFileGroupIndex(point, rebound);
                    if (group >= widgets_.size() || widgets_[group].id != nativeGroupId) return false;
                }
                else if (nativeDock && GetDockContainerAtPoint(point) != nativeDock)
                    return false;
            }
        }
        else
        {
            if (nativeIconDrag && !snowdesktop::widget_right_drag::CapturedIconsCurrent(
                    dragSession_.SourceList(), widgets_)) return false;
            if (!dragSession_.ResumeAfterDropDecision()) return false;
            // The menu deactivated the session while pumping messages. A
            // rebuild can therefore replace any internal source wrappers,
            // including ordinary Dock files. Restore all captured internal
            // sources by identity before returning to the release handler.
            if (!externalSource)
            {
                RebindDragSourceAfterRebuild();
                if (!dragSession_.IsActive()) return false;
            }
            if (nativeIconDrag) ResolveCurrentDragTargetAt(point);
        }
        if (choice.pairAction != pair::Action::None)
        {
            const auto rebound = handleDrag
                ? snowdesktop::widget_pair_drag::Source{mouseDownWidgetIndex_, {}}
                : GetWidgetPairDragSource();
            const size_t reboundTarget = HitTestWidgetPairTarget(point, rebound.widgetIndex, rebound.groupId);
            if (rebound.widgetIndex >= widgets_.size() || widgets_[rebound.widgetIndex].id != sourceId ||
                reboundTarget >= widgets_.size() || widgets_[reboundTarget].id != pairTargetId ||
                pair::ResolveAction(pair::GetOptions(widgets_, rebound.widgetIndex,
                        reboundTarget, rebound.groupId), (choice.modifiers & MK_CONTROL) != 0,
                    (choice.modifiers & MK_SHIFT) != 0, false) != choice.pairAction ||
                (choice.pairAction != pair::Action::Merge &&
                    !GetWidgetPairGroupSpan(rebound.widgetIndex, reboundTarget, rebound.groupId)))
                return false;
            widgetPairTargetIndex_ = reboundTarget;
            widgetPairAction_ = choice.pairAction;
        }
        // The user already selected a verb. Use a left-button Shell handoff so
        // the native target does not show a second right-drag action menu.
        keyState = snowdesktop::right_drag_actions::SelectedKeys(choice);
        if (!handleDrag) dragSession_.UpdateActionFromMods(static_cast<int>(choice.modifiers));
        return true;
    }
}

/**
 * @brief 处理鼠标右键释放事件（显示上下文菜单）
 * @param lp LPARAM（含鼠标坐标）
 */
void DesktopApp::OnRightButtonUp(LPARAM lp)
{
    const bool keyboard = snowdesktop::modern_menu::KeyboardContextMenu::Pending();
    PersistentDockHost* rightButtonPressDockHost = nullptr;
    const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (!keyboard)
    {
        rightButtonPressDockHost = std::exchange(rightButtonDownDockHost_, nullptr);
        const bool consumeRelease = std::exchange(suppressRightButtonUp_, false);
        if (rightButtonItemDrag_)
        {
            if (dragSession_.IsActive() || widgetAction_ == WidgetAction::Move)
            {
                OnLeftButtonUpAt(MK_RBUTTON, pt, true);
                return;
            }
            CancelPointerPressWithoutCaptureRelease();
            ReleaseCapturePreservingPointerState();
        }
        if (consumeRelease) return;
    }
    else if (auto* dock = GetDockContainerAtPoint(pt))
    {
        rightButtonPressDockHost = FindPersistentDockHost(dock);
    }
    if (!handlingFloatingPopupInput_ && RouteDockBarWidgetPointer(rightButtonPressDockHost ? rightButtonPressDockHost->hwnd : hwnd_,
        WM_RBUTTONUP, 0, pt)) return;
    // A right click cancels placement as one complete press/release gesture.
    // Preserve surface ownership on press, then consume release without a menu.
    if (HasLargeIconInteraction()) { CancelLargeIconGesture(); return; }
    if (renameController_.IsActive()) return;
    if (!keyboard && std::exchange(keyboardNavVisualFocus_, false) && !keyboardNavInsideWidget_)
        InvalidateRect(hwnd_, nullptr, FALSE);
    if (!keyboard) ActivateInlineFolderPreviewAtPoint(pt);
    auto* popupGroup = IsPointOccludedByOpenPopup(pt) ? GetGroupPopupView() : nullptr;
    POINT screenPt = pt;
    ClientToScreen(hwnd_, &screenPt);

    if (!luaWidgetPanelRequest_.widgetId.empty() &&
        luaWidgetPanelAnimation_.IsInteractive())
    {
        const RECT panel = GetLuaWidgetPanelRect();
        if (LuaWidgetPanelContains(panel, pt))
        {
            const RECT content = GetLuaWidgetPanelContentRect();
            if (PtInRect(&content, pt))
            {
                const size_t widgetIndex = FindWidgetIndexById(
                    luaWidgetPanelRequest_.widgetId);
                if (widgetIndex < widgets_.size())
                {
                    const POINT localPoint{
                        pt.x - content.left,
                        pt.y - content.top };
                    if (!ShowHostInputContextMenu(
                            screenPt, widgets_[widgetIndex].id,
                            localPoint,
                            luaWidgetPanelRequest_.surface))
                    {
                        ShowWidgetContextMenu(screenPt, widgetIndex,
                            std::nullopt, localPoint,
                            luaWidgetPanelRequest_.surface);
                    }
                }
            }
            return;
        }
        if (luaWidgetPanelRequest_.modal)
            return;
    }

    DockContainer* dock = popupGroup ? nullptr : GetDockContainerAtPoint(pt);
    PersistentDockHost* contextDockHost = dock
        ? FindPersistentDockHost(dock)
        : nullptr;
    // A menu can dismiss between button-down and button-up, allowing the up
    // message to land on an overlapping desktop-band DockHost. Only a press
    // that began on the matching Host may claim that Dock's context menu and
    // promote it to the floating band.
    const bool dockOwnsContextInput =
        dock &&
        snowdesktop::floating_dock_rules::
            ShouldDispatchDockContextMenu(
                contextDockHost && contextDockHost->active,
                keyboard || (contextDockHost &&
                    rightButtonPressDockHost ==
                        contextDockHost));
    if (dock && contextDockHost && contextDockHost->active &&
        !dockOwnsContextInput)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
            L"Floating Dock context summon ignored: right-button press did not begin on matching DockHost");
        // The release belongs to a press handled by another surface (most
        // commonly a menu that disappeared after button-down). Do not let it
        // fall through to an unrelated desktop or widget context menu.
        return;
    }
    if (dockOwnsContextInput)
    {
        EnsureFloatingDockVisibleForAssociatedSurface(
            screenPt);
        const auto clearSelection = [this, keyboard] {
            if (keyboard) ClearSelectionModel();
            else ClearSelection();
        };

        if (dock->GetSeparatorInsertIndex(pt))
        {
            clearSelection();
            InvalidateRect(hwnd_, nullptr, FALSE);
            ShowDockContextMenu(screenPt);
            return;
        }
        if (DockEntryItem* dockItem = dock->EntryAtPoint(pt))
        {
            const size_t entryIndex = dockItem->GetEntryIndex();
            if (entryIndex < dockEntries_.size())
            {
                clearSelection();
                if (IsDockLayoutEntry(dockItem->GetEntryType()))
                {
                    ShowDockContextMenu(screenPt);
                    return;
                }
                dockItem->SetSelected(true);
                const RECT dockItemBounds = dock->GetElementVisualRect(
                    dockItem->GetBounds(), pt);
                if (dockItem->GetEntryType() == DockEntryType::DesktopItem)
                {
                    size_t itemIndex = FindItemIndexByKey(dockItem->GetReference());
                    if (itemIndex < items_.size())
                    {
                        // Menu commands need the launcher as their target even
                        // when its running indicator suppresses Dock selection.
                        items_[itemIndex].selected = true;
                        // The source can remain visible on the desktop. Pass
                        // its Dock anchor separately without moving that view.
                        InvalidateRect(hwnd_, nullptr, FALSE);
                        ShowItemContextMenu(
                                screenPt,
                                static_cast<int>(itemIndex),
                                false, false, dockItemBounds,
                                dockEntries_[entryIndex].
                                        keepOnDesktop
                                    ? std::optional<size_t>(
                                          entryIndex)
                                    : std::nullopt,
                                true,
                                entryIndex);
                    }
                }
                else
                {
                    size_t widgetIndex = FindWidgetIndexById(dockItem->GetReference());
                    if (widgetIndex < widgets_.size())
                    {
                        widgets_[widgetIndex].selected =
                            dockItem->IsSelected();
                        InvalidateRect(hwnd_, nullptr, FALSE);
                        ShowWidgetContextMenu(
                            screenPt, widgetIndex,
                            dockItemBounds);
                    }
                }
                return;
            }
        }

        if (DockFrequentItem* frequentItem = dock->FrequentItemAtPoint(pt))
        {
            const size_t itemIndex = frequentItem->GetItemIndex();
            if (itemIndex < items_.size())
            {
                clearSelection();
                frequentItem->SetSelected(true);
                items_[itemIndex].selected = true;
                InvalidateRect(hwnd_, nullptr, FALSE);
                ShowItemContextMenu(
                        screenPt,
                        static_cast<int>(itemIndex),
                        true, false,
                        dock->GetElementVisualRect(
                            frequentItem->GetBounds(), pt),
                        std::nullopt, true);
                return;
            }
        }

        if (DockRunningItem* runningItem =
                dock->RunningItemAtPoint(pt))
        {
            const size_t runningIndex =
                runningItem->GetRunningIndex();
            if (runningIndex <
                dockUnpinnedRunningApps_.size())
            {
                if (dockUnpinnedRunningApps_[runningIndex].minimizedThumbnail) return;
                clearSelection();
                DismissDockWindowPreviewUntilLeave();
                InvalidateRect(
                    hwnd_, nullptr, FALSE);
                ShowDockRunningAppContextMenu(screenPt, runningIndex);
                return;
            }
        }

        if (dock->ContainsInteractivePoint(pt))
        {
            clearSelection();
            InvalidateRect(hwnd_, nullptr, FALSE);
            if (dock->IsWindowsButtonPoint(pt) && !dock->IsMergedWithStatusBar())
            {
                ShowDockContextMenu(screenPt, true);
                return;
            }
            ShowDockContextMenu(screenPt);
            return;
        }
    }

    const size_t standaloneInputWidget =
        popupGroup ? static_cast<size_t>(-1) : HitTestStandaloneWidgetIndex(pt);
    if (standaloneInputWidget < widgets_.size() &&
        IsLuaDesktopSurface(widgets_[standaloneInputWidget]))
    {
        const RECT frame = GetStandaloneWidgetFrameRect(
            widgets_[standaloneInputWidget]);
        if (ShowHostInputContextMenu(
                screenPt, ResolveLuaWidgetContent(&widgets_[standaloneInputWidget])->id,
                POINT{ pt.x - frame.left, pt.y - frame.top }))
            return;
    }

    if (HandleFolderPreviewBreadcrumbContextMenu(pt, true)) return;

    // A hover-only widget must remain visible while any context menu opened
    // from its frame, contents, tabs, or collection popup is active.  The
    // guard deliberately keeps the pin when the selected command starts an
    // inline rename editor; CommitRename releases it when editing ends.
    const bool popupOccludesPoint =
        IsPointOccludedByOpenPopup(pt);
    size_t contextWidgetIndex = static_cast<size_t>(-1);
    if (!dockFolderPopupOpen_ &&
        popupWidgetIndex_ < widgets_.size() &&
        popupOccludesPoint)
    {
        contextWidgetIndex = popupWidgetIndex_;
    }
    if (contextWidgetIndex >= widgets_.size())
    {
        for (auto it = containers_.rbegin();
            it != containers_.rend(); ++it)
        {
            auto* container =
                dynamic_cast<WidgetContainer*>(it->get());
            if (!container)
                continue;
            const RECT frame = container->GetFrameRect();
            if (IsRectEmptyRect(frame) || !PtInRect(&frame, pt))
                continue;
            DesktopWidget* data = container->GetWidgetData();
            if (!data)
                continue;
            for (size_t i = 0; i < widgets_.size(); ++i)
            {
                if (&widgets_[i] == data)
                {
                    contextWidgetIndex = i;
                    break;
                }
            }
            if (contextWidgetIndex < widgets_.size())
                break;
        }
    }
    if (contextWidgetIndex >= widgets_.size())
        contextWidgetIndex = HitTestStandaloneWidgetIndex(pt);

    struct ContextWidgetVisibilityGuard
    {
        std::wstring& pinnedId;
        HWND owner;
        HWND& renameEdit;
        HWND& luaInlineEdit;
        std::wstring previousId;
        bool active = false;

        ~ContextWidgetVisibilityGuard()
        {
            if (!active || renameEdit || luaInlineEdit)
                return;
            pinnedId = std::move(previousId);
            InvalidateRect(owner, nullptr, FALSE);
        }
    } visibilityGuard{
        interactionPinnedWidgetId_, hwnd_, renameInputWindow_, luaInlineEdit_,
        interactionPinnedWidgetId_
    };
    if (contextWidgetIndex < widgets_.size())
    {
        visibilityGuard.active = true;
        interactionPinnedWidgetId_ = widgets_[contextWidgetIndex].id;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    if (popupOccludesPoint)
        popupFanActionFocused_ = false;
    else if (standaloneInputWidget < widgets_.size() && widgets_[standaloneInputWidget].HasCollectionRenderer())
    {
        if (IsCollectionPopupForRenderer(widgets_[standaloneInputWidget]))
            CloseCollectionPopup(false);
        const RECT frame = GetStandaloneWidgetFrameRect(widgets_[standaloneInputWidget]);
        SelectWidgetOnly(standaloneInputWidget);
        const bool chrome = HitTestStandaloneWidget(standaloneInputWidget, pt) != WidgetHit::Content;
        ShowWidgetContextMenu(screenPt, standaloneInputWidget, {}, POINT{pt.x-frame.left, pt.y-frame.top}, "desktop", chrome);
        return;
    }

    const auto showLibraryTabMenu = [&](ScrollingItemWidget& view) {
        const auto& ownerId = view.GetWidgetData()->id;
        if (auto* mapping = dynamic_cast<FolderMapping*>(&view))
            return mapping->OpenLibraryTabContextMenu(pt, screenPt, ownerId);
        if (auto* group = dynamic_cast<FileGroup*>(&view))
            return group->WithHostedLibraryView([&](FolderMapping& mapping) {
                return mapping.OpenLibraryTabContextMenu(pt, screenPt, ownerId);
            });
        return false;
    };
    if (popupOccludesPoint && IsCollectionPopupInteractive())
    {
        if (const auto* open = GetOpenPopupWidget())
        {
            const RECT panel = GetCollectionPopupRect(*open);
            if (auto* mapping = GetHostedFolderMappingPopupView(panel); mapping && showLibraryTabMenu(*mapping)) return;
            if (auto* group = GetGroupPopupView())
            {
                const CategorizedPopupScope layout(group, GetCategorizedPopupFrame(panel));
                if (showLibraryTabMenu(*group)) return;
            }
        }
    }
    else if (!popupOccludesPoint)
    {
        for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(it->get());
            if (!widget || !widget->GetWidgetData() || (desktopIconsHidden_ && !IsRetainedContainer(widget))) continue;
            const auto hit = widget->HitTestWidget(pt);
            if (hit == WidgetHit::None) continue;
            if (hit == WidgetHit::LibraryLocationTab)
                if (auto* view = dynamic_cast<ScrollingItemWidget*>(widget); view && showLibraryTabMenu(*view)) return;
            break;
        }
    }

    const auto findSearchInput = [&]() -> ScrollingItemWidget* {
        if (IsPointOccludedByOpenPopup(pt))
        {
            const auto* popup = GetOpenPopupWidget();
            if (!popup || !IsCollectionPopupInteractive()) return nullptr;
            auto* view = GetCategorizedPopupView();
            if (!view) return nullptr;
            const CategorizedPopupScope layout(view, GetCategorizedPopupFrame(GetCollectionPopupRect(*popup)));
            const RECT search = view->GetSearchBoxRect();
            return PtInRect(&search, pt) ? view : nullptr;
        }
        for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(it->get());
            if (!widget || (desktopIconsHidden_ && !IsRetainedContainer(widget))) continue;
            const auto hit = widget->HitTestWidget(pt);
            if (hit != WidgetHit::None)
                return hit == WidgetHit::SearchBox ? dynamic_cast<ScrollingItemWidget*>(widget) : nullptr;
        }
        return nullptr;
    };
    if (auto* view = findSearchInput())
    {
        namespace text = snowdesktop::text_input;
        const std::wstring widgetId = view->GetWidgetData()->id;
        const bool dockFolder = view == dockFolderPopupContainer_.get();
        const std::wstring folderPath = dockFolder ? dockFolderPopupWidget_.sourceFolderPath : std::wstring{};
        if (widgetEngine_ && widgetEngine_->HasFocusedHostInput())
            widgetEngine_->BlurHostInput(false);
        PrepareWidgetSearchFocus(*view, !popupOccludesPoint && !view->GetWidgetData()->selected);
        view->SetSearchFocused(true);
        RestoreInteractionInputFocus(true);
        UpdateHostInputImePosition();
        HWND owner = snowdesktop::private_pointer::FocusWindow();
        if (!owner || (owner != inputHwnd_ && owner != floatingDockInputHwnd_))
            owner = hwnd_;
        if (view->IsSearchComposing())
        {
            if (const auto ime = ImmGetContext(owner))
            {
                ImmNotifyIME(ime, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
                ImmReleaseContext(owner, ime);
            }
        }
        InvalidateWidgetControls(*view);

        const auto command = text::ShowEditingMenu(owner, screenPt,
            view->GetSearchMenuState(), text::MenuKind::ComponentSearch);
        RestoreDesktopWindowLayer();
        if (command == text::MenuCommand::None) return;

        // The menu pumps messages, so resolve the visible input again.
        view = findSearchInput();
        if (!view || view->GetWidgetData()->id != widgetId || !view->IsSearchFocused() ||
            popupOccludesPoint != IsPointOccludedByOpenPopup(pt) ||
            (dockFolder && dockFolderPopupWidget_.sourceFolderPath != folderPath))
            return;
        if (command == text::MenuCommand::OpenComponentPanel)
        {
            if (dockFolder)
                ShowDockFolderPopupContextMenu(screenPt);
            else if (const size_t index = FindWidgetIndexById(widgetId); index < widgets_.size())
            {
                UpdateWidgetControlSelection(&widgets_[index], [&] { SelectWidgetOnly(index); });
                ShowWidgetContextMenu(screenPt, index);
            }
            return;
        }
        view->ExecuteSearchEditCommand(command);
        if (popupOccludesPoint)
        {
            popupScrollOffset_ = 0;
            if (folderPreview_) RefreshDockFolderPopupGeometry();
        }
        UpdateHostInputImePosition();
        if (!(popupOccludesPoint && folderPreview_ && folderPreview_->inlineBounds))
            InvalidateWidgetControls(*view);
        return;
    }

    if (dockFolderPopupOpen_ &&
        popupOccludesPoint)
    {
        RECT popup = GetCollectionPopupRect(
            dockFolderPopupWidget_);
        if (PtInRect(&popup, pt))
        {
            if (auto* search = dockFolderPopupContainer_.get(); snowdesktop::IsLibraryFolderSearch(search))
            {
                GetHostedFolderMappingPopupView(popup);
                const auto paths = snowdesktop::widget_search_context_menu::Prepare(*search, pt,
                    [this] { ClearSelection(); }, [] {}, [](Item*) { return true; });
                if (paths)
                {
                    InvalidateWidgetControls(*search);
                    ShowFolderEntryContextMenu(screenPt, static_cast<size_t>(-1), static_cast<size_t>(-1));
                    return;
                }
            }
            RECT content =
                GetCollectionPopupContentRect(popup);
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
                ClearSelection();
                if (!dockFolderPopupWidget_.folderEntries[GetPopupFolderEntryIndex(dockFolderPopupWidget_, i)].selected)
                {
                    for (auto& entry :
                         dockFolderPopupWidget_.
                            folderEntries)
                        entry.selected = false;
                    dockFolderPopupWidget_.folderEntries[GetPopupFolderEntryIndex(dockFolderPopupWidget_, i)].
                            selected = true;
                }
                InvalidateRect(
                    hwnd_, nullptr, FALSE);
                ShowDockFolderPopupContextMenu(
                    screenPt, GetPopupFolderEntryIndex(dockFolderPopupWidget_, i));
                return;
            }
            ShowDockFolderPopupContextMenu(
                screenPt);
            return;
        }
    }
    else if (popupWidgetIndex_ < widgets_.size() &&
        !GetGroupPopupView() &&
        popupOccludesPoint)
    {
        RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
        if (PtInRect(&popup, pt))
        {
            std::vector<std::wstring> popupKeys = GetPopupItemKeys(widgets_[popupWidgetIndex_]);
            RECT content = GetCollectionPopupContentRect(popup);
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
                    if (!items_[itemIndex].selected)
                        SelectOnly(static_cast<int>(itemIndex));
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    ShowItemContextMenu(screenPt, static_cast<int>(itemIndex));
                    return;
                }
            }
            // 弹窗背景（标题栏/内边距/item 间隙）的右键归属弹窗所属组件，
            // 不得穿透到被遮挡的下层元素。与 Dock 文件夹弹窗的背景菜单行为对齐。
            ShowWidgetContextMenu(
                screenPt, popupWidgetIndex_);
            return;
        }
    }

    // File-group source tabs own their context menu; do not let the
    // surrounding widget frame consume a tab right-click.
    for (auto it = containers_.rbegin();
        it != containers_.rend(); ++it)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(it->get()))
            continue;
        auto* group =
            dynamic_cast<FileGroup*>(it->get());
        if (!group) continue;
        if (popupGroup && group != popupGroup) continue;
        const std::wstring childId =
            group->SourceIdAtPoint(pt);
        if (childId.empty()) continue;
        DesktopWidget* groupData = group->GetWidgetData();
        const size_t groupIndex = groupData
            ? FindWidgetIndexById(groupData->id)
            : static_cast<size_t>(-1);
        const size_t childIndex =
            FindWidgetIndexById(childId);
        if (groupIndex >= widgets_.size() ||
            childIndex >= widgets_.size())
            break;

        const auto childIds =
            group->GetVisibleSourceIds();
        const auto childIt = std::find(
            childIds.begin(), childIds.end(), childId);
        const size_t tabIndex =
            childIt == childIds.end()
                ? 0
                : static_cast<size_t>(
                    std::distance(
                        childIds.begin(), childIt));
        ClearSelection();
        widgets_[groupIndex].activeCategoryId = childId;
        if (!group->SetFolderSearchScrollOffset(0)) widgets_[groupIndex].scrollOffset = 0;
        widgets_[childIndex].selected = true;
        group->InvalidateHostedView();
        group->EnsureSourceTabVisible(tabIndex);
        keyboardNavInsideWidget_ = true;
        keyboardNavWidgetIndex_ = groupIndex;
        keyboardNavMemberIndex_ =
            static_cast<int>(tabIndex);
        keyboardNavCollectionGroupTabs_ = true;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowFileGroupSourceTabContextMenu(
            screenPt, groupIndex, childId);
        return;
    }

    // Collection-group tabs own their context menu.
    for (auto it = containers_.rbegin();
        it != containers_.rend(); ++it)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(it->get()))
            continue;
        auto* group =
            dynamic_cast<CollectionGroup*>(it->get());
        if (!group) continue;
        if (popupGroup && group != popupGroup) continue;
        const std::wstring collectionId =
            group->CategoryIdAtPoint(pt);
        if (collectionId.empty()) continue;

        DesktopWidget* groupData =
            group->GetWidgetData();
        size_t groupIndex =
            static_cast<size_t>(-1);
        for (size_t i = 0; i < widgets_.size(); ++i)
        {
            if (&widgets_[i] == groupData)
            {
                groupIndex = i;
                break;
            }
        }
        const size_t childIndex =
            FindWidgetIndexById(collectionId);
        if (groupIndex >= widgets_.size() ||
            childIndex >= widgets_.size())
            break;

        const auto& childIds =
            group->GetVisibleCollectionIds();
        auto childIt = std::find(
            childIds.begin(), childIds.end(),
            collectionId);
        const size_t tabIndex =
            childIt == childIds.end()
                ? 0
                : static_cast<size_t>(
                    std::distance(
                        childIds.begin(), childIt));
        ClearSelection();
        widgets_[groupIndex].activeCategoryId =
            collectionId;
        widgets_[groupIndex].scrollOffset = 0;
        widgets_[childIndex].selected = true;
        group->InvalidateFilterCache();
        group->EnsureTabVisible(tabIndex);
        keyboardNavInsideWidget_ = true;
        keyboardNavWidgetIndex_ = groupIndex;
        keyboardNavMemberIndex_ =
            static_cast<int>(tabIndex);
        keyboardNavCollectionGroupTabs_ = true;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowCollectionGroupTabContextMenu(
            screenPt, groupIndex, collectionId);
        return;
    }

    // A logical slot item owns an element-only host menu. Resolve it before
    // ordinary widget members and the surrounding Lua widget frame.
    for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
    {
        if (desktopIconsHidden_ && !IsRetainedContainer(it->get()))
            continue;
        auto* logicalSlot =
            dynamic_cast<LuaLogicalSlotContainer*>(it->get());
        if (!logicalSlot) continue;
        if (popupGroup) continue;
        const auto itemHit = logicalSlot->ItemAtPoint(pt);
        if (!itemHit) continue;
        if (snowdesktop::right_click_contract::ResolveSlotItemMenu(
                logicalSlot->GetSlotSurfaceKind(),
                snowdesktop::right_click_contract::
                    SlotItemKind::LogicalSlotItem,
                false) != snowdesktop::right_click_contract::
                    ContextMenuKind::LogicalSlotItem)
            break;
        const size_t widgetIndex =
            FindWidgetIndexById(logicalSlot->WidgetId());
        if (widgetIndex >= widgets_.size()) break;
        SelectWidgetOnly(widgetIndex);
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowLuaLogicalSlotItemContextMenu(screenPt,
            logicalSlot->WidgetId(), logicalSlot->SlotId(),
            itemHit->itemId,
            itemHit->kind == snowdesktop::widget_runtime::
                LogicalSlotKind::Collection,
            itemHit->index, itemHit->itemCount,
            itemHit->canRemove);
        return;
    }

    // Check widget member items first; otherwise the widget frame menu steals member right-clicks.
    for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
    {
        if (desktopIconsHidden_ &&
            !IsRetainedContainer(it->get()))
            continue;
        auto* wc = dynamic_cast<WidgetContainer*>(it->get());
        if (!wc || wc->IsCollapsed()) continue;
        if (popupGroup && wc != popupGroup) continue;

        WidgetHit wh = wc->HitTestWidget(pt);
        if (wh == WidgetHit::MoveHandle || wh == WidgetHit::ResizeHandle)
            continue;

        RECT bodyRect = wc->GetBodyRect();

        auto& slots = wc->GetSlots();
        for (auto& slot : slots)
        {
            if (!slot) continue;
            RECT bounds = slot->GetBounds();
            if (!PtInRect(&bounds, pt)) continue;
            if (!PtInRect(&bodyRect, pt)) continue;

            if (auto* search = dynamic_cast<ScrollingItemWidget*>(wc); search && search->UsesFolderSearch() &&
                slot->GetItem() && snowdesktop::widget_search_context_menu::NeedsPathMenu(*search, *slot->GetItem()))
            {
                const size_t parentIndex = FindWidgetIndexById(wc->GetWidgetData()->id);
                const auto paths = snowdesktop::widget_search_context_menu::Prepare(*search, pt,
                    [this] { ClearSelection(); },
                    [this, parentIndex] {
                        ClearSelectionOutsideWidget(parentIndex);
                        if (parentIndex < widgets_.size()) widgets_[parentIndex].selected = true;
                    },
                    [this](Item* candidate) {
                        const auto* desktop = dynamic_cast<DesktopIcon*>(candidate);
                        return !desktop || (desktop->GetDesktopItem() && !IsProtectedDesktopIcon(*desktop->GetDesktopItem()));
                    });
                if (paths)
                {
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    // The sentinel pair denotes a transient search selection,
                    // whose files are identified by paths instead of members.
                    ShowFolderEntryContextMenu(screenPt, static_cast<size_t>(-1), static_cast<size_t>(-1));
                    return;
                }
            }

            auto* desktopIcon =
                dynamic_cast<DesktopIcon*>(slot->GetItem());
            DesktopItem* item = desktopIcon
                ? desktopIcon->GetDesktopItem()
                : nullptr;
            auto* folderIcon =
                dynamic_cast<FolderEntryIcon*>(
                    slot->GetItem());
            const auto itemKind = desktopIcon
                ? snowdesktop::right_click_contract::
                    SlotItemKind::DesktopItem
                : folderIcon
                ? snowdesktop::right_click_contract::
                    SlotItemKind::FolderEntry
                : snowdesktop::right_click_contract::
                    SlotItemKind::None;
            const auto itemMenuKind =
                snowdesktop::right_click_contract::
                    ResolveSlotItemMenu(
                        wc->GetSlotSurfaceKind(),
                        itemKind,
                        desktopIcon && item &&
                            IsProtectedDesktopIcon(*item));
            if (!item)
            {
                FolderEntry* entry = folderIcon ? folderIcon->GetFolderEntry() : nullptr;
                if (!entry) break;
                if (itemMenuKind !=
                    snowdesktop::right_click_contract::
                        ContextMenuKind::FolderEntry)
                    break;

                auto* folderWidget = dynamic_cast<WidgetContainer*>(wc);
                DesktopWidget* data = nullptr;
                if (folderWidget)
                {
                    if (auto* fileGroup =
                            dynamic_cast<FileGroup*>(folderWidget))
                    {
                        // FileGroup slots clone hosted entries; resolve the
                        // real source widget before matching the member index.
                        auto* source =
                            fileGroup->GetSourceContainerForItem(
                                folderIcon);
                        data = source
                            ? source->GetWidgetData()
                            : nullptr;
                    }
                    else
                    {
                        data = folderWidget->GetWidgetData();
                    }
                }
                size_t widgetIndex = static_cast<size_t>(-1);
                size_t memberIndex = static_cast<size_t>(-1);
                for (size_t wi = 0; wi < widgets_.size(); ++wi)
                {
                    if (&widgets_[wi] != data) continue;
                    widgetIndex = wi;
                    for (size_t mi = 0; mi < widgets_[wi].folderEntries.size(); ++mi)
                    {
                        if (&widgets_[wi].folderEntries[mi] == entry)
                        {
                            memberIndex = mi;
                            break;
                        }
                    }
                    break;
                }
                if (widgetIndex == static_cast<size_t>(-1) ||
                    memberIndex == static_cast<size_t>(-1))
                    break;

                size_t parentWidgetIndex =
                    static_cast<size_t>(-1);
                if (folderWidget)
                {
                    DesktopWidget* parentData =
                        folderWidget->GetWidgetData();
                    for (size_t wi = 0;
                         wi < widgets_.size(); ++wi)
                    {
                        if (&widgets_[wi] == parentData)
                        {
                            parentWidgetIndex = wi;
                            break;
                        }
                    }
                }
                if (parentWidgetIndex >= widgets_.size())
                    break;

                // Keep the owning hover-only component selected while the
                // member menu is used, matching widget-level right-click.
                if (snowdesktop::right_click_contract::
                        ShouldPreserveSelectionOnRightClick(
                            entry->selected))
                {
                    ClearSelectionOutsideWidget(
                        parentWidgetIndex);
                }
                else
                {
                    ClearSelection();
                }
                widgets_[parentWidgetIndex].selected = true;
                if (!entry->selected)
                {
                    widgets_[widgetIndex].
                        folderEntries[memberIndex].
                            selected = true;
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                ShowFolderEntryContextMenu(screenPt, widgetIndex, memberIndex);
                return;
            }

            size_t itemIndex = FindItemIndexByKey(item->layoutKey);
            if (itemIndex == static_cast<size_t>(-1)) break;
            if (itemMenuKind !=
                    snowdesktop::right_click_contract::
                        ContextMenuKind::DesktopItem &&
                itemMenuKind !=
                    snowdesktop::right_click_contract::
                        ContextMenuKind::ShellDesktopItem)
                break;

            if (!items_[itemIndex].selected)
                SelectOnly(static_cast<int>(itemIndex));
            InvalidateRect(hwnd_, nullptr, FALSE);
            ShowItemContextMenu(screenPt, static_cast<int>(itemIndex));
            return;
        }
    }

    if (popupGroup)
    {
        SelectWidgetOnly(popupWidgetIndex_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowWidgetContextMenu(screenPt, popupWidgetIndex_);
        return;
    }

    // Check widget hit after member items.
    size_t hitWidget = static_cast<size_t>(-1);
    for (size_t wi = 0; wi < widgets_.size(); ++wi)
    {
        if (desktopIconsHidden_ &&
            !widgets_[wi].keepWhenDesktopHidden)
            continue;
        for (auto& c : containers_)
        {
            auto* wc = dynamic_cast<WidgetContainer*>(c.get());
            if (!wc || wc->GetWidgetData() != &widgets_[wi]) continue;
            if (wc->HitTestWidget(pt) != WidgetHit::None)
            {
                hitWidget = wi;
                break;
            }
        }
        if (hitWidget != static_cast<size_t>(-1)) break;
    }

    if (hitWidget != static_cast<size_t>(-1))
    {
        for (auto& c : containers_)
        {
            auto* wc = dynamic_cast<WidgetContainer*>(c.get());
            if (!wc ||
                wc->GetWidgetData() != &widgets_[hitWidget])
                continue;
            if (snowdesktop::right_click_contract::
                    ResolveContainerMenu(
                        wc->GetSlotSurfaceKind()) !=
                snowdesktop::right_click_contract::
                    ContextMenuKind::Widget)
            {
                hitWidget = static_cast<size_t>(-1);
                break;
            }

            // Select the widget and show its context menu
            SelectWidgetOnly(hitWidget);
            InvalidateRect(hwnd_, nullptr, FALSE);
            ShowWidgetContextMenu(screenPt, hitWidget);
            return;
        }
    }

    size_t hitStandaloneWidget = HitTestStandaloneWidgetIndex(pt);
    if (hitStandaloneWidget != static_cast<size_t>(-1))
    {
        SelectWidgetOnly(hitStandaloneWidget);
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowWidgetContextMenu(screenPt, hitStandaloneWidget);
        return;
    }

    if (IsPointOverWidgetChrome(pt))
    {
        ClearSelection();
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowBackgroundContextMenu(screenPt);
        return;
    }

    int hit = HitTestItem(pt);
    if (hit >= 0 && !items_[hit].selected)
        SelectOnly(hit);
    else if (hit < 0)
        ClearSelection();
    InvalidateRect(hwnd_, nullptr, FALSE);

    const auto desktopItemMenuKind =
        snowdesktop::right_click_contract::
            ResolveSlotItemMenu(
                snowdesktop::slot_contract::
                    SlotSurfaceKind::Desktop,
                snowdesktop::right_click_contract::
                    SlotItemKind::DesktopItem,
                hit >= 0 &&
                    IsProtectedDesktopIcon(items_[hit]));
    if (hit >= 0)
    {
        if (!keyboard && desktopItemMenuKind ==
            snowdesktop::right_click_contract::
                ContextMenuKind::ShellDesktopItem)
            ShowShellContextMenu(screenPt, hit);
        else if (keyboard || desktopItemMenuKind ==
                 snowdesktop::right_click_contract::
                     ContextMenuKind::DesktopItem)
            ShowItemContextMenu(screenPt, hit);
    }
    else
        ShowBackgroundContextMenu(screenPt);
}

/**
 * @brief 处理定时器事件
 * @param timerId 定时器 ID
 */
