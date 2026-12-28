#include "app/app.h"
#include "native_widget_layer.h"
#include "app/layout/grid_geometry.h"
#include "app/render/system_icon_placeholder_demand.h"
#include "core/widget.h"
#include "dock/dock_desktop_return.h"
#include "layout/grid_occupancy.h"
#include "ui/input/private_pointer.h"
#include "widget/view/widget_surface_renderer.h"
#include "widget/runtime/widget_engine.h"
#include "widgets/widget_group_membership.h"
#include "widgets/group_tab_drag_preview.h"
#include "common/l10n.h"

#include <algorithm>
#include <utility>
#include <windowsx.h>

// Windows desktop cards reuse the model and the live WidgetContainer. Keep
// their client-to-screen conversion here, outside the container and grid code.
WidgetContainer* DesktopApp::NativeStorageContainer(const std::wstring& id) const
{
    const auto index = FindWidgetIndexById(id);
    if (index >= widgets_.size()) return nullptr;
    for (const auto& container : containers_)
        if (auto* view = dynamic_cast<WidgetContainer*>(container.get());
            view && view->GetWidgetData() == &widgets_[index]) return view;
    return nullptr;
}

void DesktopApp::ProjectNativeStorageItem(DesktopWidget& widget, const snowdesktop::native_widgets::Item* view)
{
    RECT bounds{};
    GridSpan span{0, 0};
    float scale = 1.0f;
    if (view && NativeStorageActive() && widget.gridCell.pageId != kDockPageId &&
        !IsDockExclusiveWidgetId(widget.id) &&
        !snowdesktop::widget_groups::HasNativeGroup(widgets_, widget))
    {
        bounds = view->rect;
        OffsetRect(&bounds, -virtualLeft_, -virtualTop_);
        span = {view->cols, view->rows};
        scale = view->scale;
    }
    if (EqualRect(&bounds, &widget.bounds) && widget.projectedStorageSpan.columns == span.columns &&
        widget.projectedStorageSpan.rows == span.rows && widget.cellScale == scale) return;
    widget.bounds = bounds;
    widget.cellScale = scale;
    widget.projectedStorageSpan = span;
    if (auto* container = NativeStorageContainer(widget.id)) container->InvalidateSlots();
}

void DesktopApp::ProjectNativeStorage(std::span<const snowdesktop::native_widgets::Item> items)
{
    if (customDesktopVisible_) return;
    for (auto& widget : widgets_)
    {
        if (!SupportsStorageRenderer(widget.type) || (!NativeStorageActive() && !widget.IsProjectedStorage())) continue;
        const auto view = std::ranges::find(items, widget.id, &snowdesktop::native_widgets::Item::storageId);
        ProjectNativeStorageItem(widget, view == items.end() ? nullptr : &*view);
    }
}

void DesktopApp::DrawNativeStorage(const snowdesktop::native_widgets::Item& item,
    ID2D1DeviceContext* context, POINT offset, snowdesktop::widget_runtime::WidgetSurfacePaint* paint)
{
    auto* view = NativeStorageContainer(item.storageId);
    if (!view || !NativeStorageActive()) return;
    auto* widget = view->GetWidgetData();
    if (!widget->IsProjectedStorage() || IsRectEmpty(&widget->bounds)) return;
    const auto bounds = widget->bounds;
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(offset.x - bounds.left), static_cast<float>(offset.y - bounds.top)));
    const POINT cursor = lastMousePoint_;
    if ((!nativeWidgets_->Hovered(item.id) && !dragSession_.IsActive()) ||
        SuppressDesktopWidgetDragTargets() || IsPointOccludedByLuaWidgetPanel(cursor) ||
        (!GetInlineFolderPreviewData(*widget) && IsPointOccludedByOpenPopup(cursor)))
        lastMousePoint_ = {LONG_MIN, LONG_MIN};

    // Record the same background, content and chrome into this card's one
    // color surface. Only its paired local backdrop may sample behind it.
    const bool drawing = std::exchange(desktopWidgetCompositionDrawInProgress_, true);
    const bool requested = std::exchange(desktopWidgetBackdropRequestedDuringDraw_, false);
    const auto radius = desktopWidgetBackdropCornerRadiusDuringDraw_;
    const auto blur = desktopWidgetBackdropBlurRadiusDuringDraw_;
    snowdesktop::SystemIconPlaceholderDemand::Paint demand(systemIconDemand_,
        snowdesktop::SystemIconPlaceholderDemand::Host::Widget, widget, widget->id);
    view->DrawChrome(context, lastMousePoint_);
    if (paint && desktopWidgetBackdropRequestedDuringDraw_)
    {
        paint->appearance = CurrentPersonalization();
        paint->appearance->glassEnabled = true;
        paint->appearance->cornerRadius = desktopWidgetBackdropCornerRadiusDuringDraw_ / item.scale;
        paint->appearance->glassBlurRadius = desktopWidgetBackdropBlurRadiusDuringDraw_;
    }
    lastMousePoint_ = cursor;
    desktopWidgetBackdropRequestedDuringDraw_ = requested;
    desktopWidgetBackdropCornerRadiusDuringDraw_ = radius;
    desktopWidgetBackdropBlurRadiusDuringDraw_ = blur;
    desktopWidgetCompositionDrawInProgress_ = drawing;

    const auto index = FindWidgetIndexById(item.storageId);
    const bool dragTarget = dragSession_.IsActive() &&
        (dragSession_.TargetContainer() == view || widgetPairTargetIndex_ == index);
    if (dragTarget || (dragSession_.HasContext() && dragSession_.SourceList().originWidgetId == item.storageId))
        nativeWidgets_->MarkStorageDragPaint(item.id);
    if (dragTarget || (marqueeActive_ && marqueeWidgetIndex_ == index))
        DrawDynamicOverlays(context, false, &bounds);
}

void DesktopApp::InvalidateNativeStorageAt(POINT point)
{
    if (!nativeWidgets_ || !NativeStorageActive()) return;
    for (const auto& widget : widgets_)
        if (widget.IsProjectedStorage() && PtInRect(&widget.bounds, point))
            nativeWidgets_->Invalidate(widget.id, std::nullopt);
}

LRESULT DesktopApp::HandleNativeStorageInput(HWND window, const std::wstring& id,
    UINT message, WPARAM keys, LPARAM parameter, POINT screen)
{
    // An Explorer desktop press reaches us through the existing pointer
    // observer. The private device only addresses our message-only window.
    if (!window && id.empty())
    {
        if (!NativeStorageActive() || !nativeWidgets_ || exitRequested_ || reloading_ ||
            mouseDown_ || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
            HasActiveContextMenuSession() || luaWidgetPanelRequest_.modal) return 0;
        CancelRenameClick();
        if (renameInputWindow_) CommitRename(false);
        if (widgetEngine_) widgetEngine_->BlurHostInput(false);
        if (!luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.dismissOnOutside)
            CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
        if (!popupAnimation_.IsHidden() && !popupAnimation_.IsClosing()) CloseCollectionPopup();
        HideLuaStackIndicator();
        for (const auto& container : containers_)
        {
            if (auto* mapping = dynamic_cast<FolderMapping*>(container.get()))
                mapping->ClearLibraryTabFocus();
            if (auto* view = dynamic_cast<ScrollingItemWidget*>(container.get()); view && view->IsSearchFocused())
            {
                view->SetSearchFocused(false);
                InvalidateWidgetControls(*view);
            }
        }
        ClearInlineFolderPreviewSelectionOutside({screen.x - virtualLeft_, screen.y - virtualTop_});
        if (!shellFileOperationInFlight_) selectionController_.BeginInteraction();
        ClearItemSelection();
        // Explorer owns the next mouse move. Recalculate after releasing
        // selection and search retention, even when the pointer stays put.
        UpdateWidgetHoverExpansion({screen.x - virtualLeft_, screen.y - virtualTop_});
        nativeWidgets_->InvalidateStorageDragPaint();
        return 0;
    }
    if (!NativeStorageActive() || !nativeWidgets_ || !NativeStorageContainer(id)) return 0;
    // Input for the shared container tree is in virtual desktop client
    // coordinates. Capture stays on the card, never on the hidden grid.
    const POINT point{screen.x - virtualLeft_, screen.y - virtualTop_};
    const auto client = MAKELPARAM(point.x, point.y);
    const auto previous = lastMousePoint_;
    struct SourceScope
    {
        HWND& source;
        HWND previous;
        ~SourceScope() { source = previous; }
    } scope{nativeStorageInput_, std::exchange(nativeStorageInput_, window)};
    switch (message)
    {
    case WM_SETCURSOR:
        if (!UpdateWidgetHandleCursor(point)) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_LBUTTONDOWN:
        OnLeftButtonDown(keys, client);
        break;
    case WM_LBUTTONDBLCLK:
        HandleMessage(hwnd_, message, keys, client);
        break;
    case WM_LBUTTONUP:
        OnLeftButtonUpAt(keys, point);
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        OnRightButtonDown(nullptr, point);
        break;
    case WM_RBUTTONUP:
        OnRightButtonUp(client);
        break;
    case WM_MOUSEWHEEL:
        OnMouseWheel(keys, parameter);
        break;
    case WM_MOUSEMOVE:
    {
        bool synced = false;
        if (OnNativeMouseMoveAt(keys, point, &synced))
        {
            if (dragSession_.IsActive() || marqueeActive_) PresentPointerInteractionFrame(synced);
            UpdateLuaStackIndicator(point);
        }
        break;
    }
    case WM_MOUSELEAVE:
        // A delayed leave from the old card must not clear the new card's
        // pointer. Fold the old frame even if a popup or capture owns input.
        if (snowdesktop::private_pointer::Capture() != window &&
            nativeWidgets_->WindowAt(screen) == nullptr)
            OnMouseLeave();
        UpdateWidgetHoverExpansion(lastMousePoint_);
        break;
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if (!IsOwnedPointerCaptureWindow(reinterpret_cast<HWND>(parameter)) && CanCancelPointerPressAfterCaptureLoss())
            CancelPointerPressWithoutCaptureRelease();
        if (message == WM_CANCELMODE && snowdesktop::private_pointer::Capture() == window)
            ReleaseCapturePreservingPointerState();
        break;
    default:
        return DefWindowProcW(window, message, keys, parameter);
    }
    if (nativeWidgets_ && NativeStorageActive())
    {
        nativeWidgets_->Invalidate(id, std::nullopt);
        InvalidateNativeStorageAt(previous);
        InvalidateNativeStorageAt(point);
    }
    return 0;
}

size_t DesktopApp::MovingWidgetIndex() const
{
    if (widgetAction_ == WidgetAction::Move) return mouseDownWidgetIndex_;
    return nativeStorageDragId_.empty() ? static_cast<size_t>(-1) : FindWidgetIndexById(nativeStorageDragId_);
}

void DesktopApp::SetWidgetDockPlacement(DockContainer* dock, size_t insertion)
{
    if (widgetDockTargetContainer_ == dock && widgetDockTarget_ == (dock != nullptr) &&
        widgetDockInsertIndex_ == insertion) return;
    widgetDockTarget_ = dock != nullptr;
    widgetDockTargetContainer_ = dock;
    widgetDockInsertIndex_ = insertion;
    if (!nativeStorageDragId_.empty()) InvalidatePersistentDockHosts();
}

void DesktopApp::UpdateWidgetGroupPlacement(size_t group, POINT point)
{
    constexpr auto none = static_cast<size_t>(-1);
    const auto oldGroup = widgetCollectionGroupTargetIndex_;
    const auto oldInsertion = widgetCollectionGroupInsertIndex_;
    widgetCollectionGroupTargetIndex_ = group;
    widgetCollectionGroupInsertIndex_ = none;
    auto* dock = group < widgets_.size() ? GetDockContainerAtPoint(point) : nullptr;
    auto* entry = dock && !IsPointOccludedByOpenPopup(point)
        ? dock->EntryAtPoint(point) : nullptr;
    if (entry && IsGroupDockEntryType(entry->GetEntryType()))
    {
        if (dockHandoffDwellIndex_ != entry->GetEntryIndex())
        {
            dockHandoffDwellIndex_ = entry->GetEntryIndex();
            dockHandoffDwellStartTick_ = GetTickCount();
            SetTimer(hwnd_, kDockHandoffDwellTimerId, kDockHandoffDwellIntervalMs, nullptr);
        }
    }
    else
    {
        ResetDockHandoffDwell();
        if (group < widgets_.size())
        {
            const bool popup = GetOpenPopupWidget() == &widgets_[group];
            auto* view = popup ? GetGroupPopupView() : NativeStorageContainer(widgets_[group].id);
            if (view && (popup || !widgets_[group].HasCollectionRenderer()))
            {
                Slot* slot = nullptr;
                const auto region = view->HitTestDrag(point, slot);
                if (snowdesktop::group_tab_drag_preview::IsTabInsertion(slot, region))
                    widgetCollectionGroupInsertIndex_ = std::min(view->GetDropInsertIndex(slot, region),
                        widgets_[group].childWidgetIds.size());
            }
        }
    }
    if (nativeStorageDragId_.empty() || (oldGroup == group && oldInsertion == widgetCollectionGroupInsertIndex_))
        return;
    const auto refresh = [&](size_t target) {
        if (target >= widgets_.size()) return;
        if (GetOpenPopupWidget() == &widgets_[target]) InvalidateCollectionPopupContent();
        else if (nativeWidgets_) nativeWidgets_->Invalidate(widgets_[target].id, std::nullopt);
    };
    refresh(oldGroup);
    if (oldGroup != group) refresh(group);
}

// The native card owns capture and movement. The same slot contract, pair
// resolution and model transactions as a software handle drop own the result.
bool DesktopApp::RouteNativeStoragePlacement(size_t index, POINT screen, bool commit, bool explicitMove)
{
    if (!NativeStorageActive() || !nativeWidgets_ || index >= widgets_.size() ||
        !widgets_[index].IsProjectedStorage()) return false;
    namespace slots = snowdesktop::slot_contract;
    namespace pair = snowdesktop::widget_pair_drop;
    const POINT point{screen.x - virtualLeft_, screen.y - virtualTop_};
    const int mods = explicitMove ? 0 : (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) < 0 ? MK_CONTROL : 0) |
        (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) < 0 ? MK_SHIFT : 0) |
        (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) < 0 ? MK_ALT : 0);
    if (!commit)
    {
        nativeStorageDragId_ = widgets_[index].id;
        lastMousePoint_ = point;
    }
    const auto payload = slots::PayloadForWidgetType(widgets_[index].type);
    const auto accepts = [&](slots::SlotSurfaceKind destination) {
        return slots::AcceptsSlotDrop(slots::SlotSurfaceKind::Desktop, payload,
            destination, slots::DragRelation::CrossSurface);
    };
    const bool collection = accepts(slots::SlotSurfaceKind::CollectionGroup);
    const auto group = collection ? HitTestCollectionGroupIndex(point, index) :
        accepts(slots::SlotSurfaceKind::FileGroup) ? HitTestFileGroupIndex(point, index) : widgets_.size();
    auto* dock = GetDockContainerAtPoint(point);
    const auto preview = [&](RECT client, const std::wstring& text, bool highlight = true) {
        OffsetRect(&client, virtualLeft_, virtualTop_);
        SetNativeWidgetDropPreview(client, highlight);
        if (!text.empty()) ShowDragHintWindowScreen(screen, text, true);
        else HideDragHintWindow();
    };
    const auto frame = [&](size_t target) {
        if (dock)
            if (auto* entry = dock->EntryAtPoint(point)) return entry->GetBounds();
        return GetWidgetPlacementTargetRect(widgets_[target]);
    };
    UpdateWidgetGroupPlacement(group, point);
    if (group < widgets_.size())
    {
        const auto insertion = widgetCollectionGroupInsertIndex_;
        if (!commit)
        {
            SetWidgetDockPlacement(nullptr);
            if (insertion != static_cast<size_t>(-1)) preview({}, L"");
            else preview(frame(group), _LW(collection ? "core.drag.move_collection_group" : "core.drag.move_file_group"));
        }
        else if (collection) AddCollectionToGroup(index, group, insertion);
        else AddWidgetToFileGroup(index, group, insertion);
        return true;
    }
    const size_t target = dock ? HitTestWidgetPairTarget(point, index)
        : FindWidgetIndexById(nativeWidgets_->TargetAt(screen, widgets_[index].id));
    std::wstring hint;
    if (!explicitMove && !IsPointOccludedByOpenPopup(point) && pair::CanPair(widgets_, index, target))
    {
        const auto action = ResolveWidgetPairAction({index, {}}, target, mods, hint);
        if (action != pair::Action::None)
        {
            if (!commit)
            {
                SetWidgetDockPlacement(nullptr);
                preview(frame(target), hint);
            }
            else if (!CommitWidgetPairDrop(index, target, action)) MessageBeep(MB_ICONWARNING);
            return true;
        }
    }
    if (dock && accepts(slots::SlotSurfaceKind::Dock) && !IsPointOccludedByOpenPopup(point))
    {
        const auto insertion = dock->GetInsertIndexAtPoint(point);
        if (!commit)
        {
            preview({}, _LW("core.drag.move_widget_dock"));
            SetWidgetDockPlacement(dock, insertion);
        }
        else
        {
            Widget moving(&widgets_[index], this);
            if (CommitDockDrop({&moving}, nullptr, dock, insertion, mods & MK_CONTROL).Effect())
            {
                ApplyPageMapping();
                LayoutItems();
                RequestLayoutSave();
            }
        }
        return true;
    }
    if (!commit)
    {
        SetWidgetDockPlacement(nullptr);
        SetNativeWidgetDropPreview();
        if (hint.empty()) HideDragHintWindow();
        else ShowDragHintWindowScreen(screen, hint, false);
    }
    return false;
}

bool DesktopApp::ReturnNativeStorageWidget(POINT point, RECT* preview)
{
    if (!NativeStorageActive() || !nativeWidgets_ || !dragSession_.IsActive()) return false;
    const auto source = GetWidgetPairDragSource();
    if (source.widgetIndex >= widgets_.size()) return false;
    const auto& data = widgets_[source.widgetIndex];
    if (!SupportsStorageRenderer(data.type)) return false;
    // Only placement data is needed for pointer samples. A folder's entries,
    // search results and thumbnails stay in the existing model.
    DesktopWidget card;
    card.id = data.id;
    card.type = data.type;
    card.gridSpan = data.gridSpan;
    card.nativeStorageSpan = data.NativeSpan();
    card.nativeStorageLocked = data.nativeStorageLocked;
    card.minGridSpan = data.minGridSpan;
    card.maxGridSpan = data.maxGridSpan;
    const bool fromDock = IsDockExclusiveWidgetId(card.id);
    const POINT screen{point.x + virtualLeft_, point.y + virtualTop_};
    RECT candidate{};
    if (!nativeWidgets_->Add(card, screen, false, preview ? preview : &candidate)) return false;
    if (preview) return true;

    // Revalidate by ID after ending the gesture. A hover callback can rebuild
    // containers or select a different group tab without moving the source.
    EndDragSession();
    ReleaseCapturePreservingPointerState();
    const auto index = FindWidgetIndexById(card.id);
    if (!NativeStorageActive() || !nativeWidgets_ || index >= widgets_.size() ||
        widgets_[index].type != card.type || IsDockExclusiveWidgetId(card.id) != fromDock ||
        !snowdesktop::widget_pair_drop::CanUseSource(widgets_, index, source.groupId)) return false;
    auto& widget = widgets_[index];
    GridCell landing = widget.gridCell;
    if (fromDock || !source.groupId.empty())
    {
        std::unordered_set<std::wstring> occupied;
        for (const auto& other : widgets_)
            if (other.id != widget.id && other.gridCell.pageId != kDockPageId && !IsGroupedWidget(other))
                snowdesktop::grid_occupancy::MarkWidget(occupied, other);
        for (const auto& item : items_)
            if (!item.name.empty() && !IsItemInAnyWidget(item) && item.gridCell.pageId != kDockPageId)
                MarkGridArea(occupied, item.gridCell, item.gridSpan);
        if (fromDock && !widget.dockReturnCell.pageId.empty()) landing = widget.dockReturnCell;
        const auto* page = FindGridPage(gridPages_, landing.pageId);
        GridPage hiddenPage{};
        if (!page && std::ranges::find(savedPageIds_, landing.pageId) != savedPageIds_.end())
        {
            const auto span = SavedOrDefaultPageGridDimensions(landing.pageId);
            hiddenPage.id = landing.pageId;
            hiddenPage.columns = span.columns;
            hiddenPage.rows = span.rows;
            page = &hiddenPage;
        }
        if (!page || !GridAreaFitsPage(*page, landing, widget.gridSpan) ||
            AreGridSlotsMarked(occupied, landing, widget.gridSpan))
        {
            const auto preferred = landing.pageId;
            if (!FindDockReturnCell(occupied, preferred, 0, widget.gridSpan, landing)) return false;
        }
    }
    if (!nativeWidgets_->Add(card, screen, false)) return false;
    if (fromDock)
    {
        const auto entry = std::ranges::find_if(dockEntries_, [&](const auto& item) {
            return IsWidgetDockEntryType(item.type) && item.reference == card.id;
        });
        if (entry == dockEntries_.end()) return false;
        const auto slot = static_cast<size_t>(entry - dockEntries_.begin());
        if (!snowdesktop::dock_desktop_return::Apply(dockEntries_, widgets_, items_,
            {{slot, entry->type, card.id, landing, widget.gridSpan, true}}, DockDesktopReturnServices())) return false;
        NormalizeDockRecycleBinPosition();
    }
    else if (!source.groupId.empty())
    {
        snowdesktop::widget_pair_drop::DetachGroupedSource(widgets_, card.id, source.groupId);
        widget.gridCell = landing;
    }
    EnsureNavTabOrder();
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    return true;
}
