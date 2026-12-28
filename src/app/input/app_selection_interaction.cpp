#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "app/dock/persistent_dock_host.h"
#include "settings/shell_extension_settings.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "widgets/widget_folder_search.h"
#include "shell/shell_extension_service.h"
#include "drag_drop/drag_input_rules.h"
#include "widgets/single_cell_widget_rules.h"
#include "widgets/lua_logical_slot.h"
#include "widgets/collection_renderer_drop_target.h"
#include "ui/input/private_pointer.h"

// Selection projection, keyboard focus sync and marquee selection.

namespace
{
std::wstring DesktopSelectionKey(const DesktopItem& item)
{
    return L"item:" + ToUpperInvariant(item.layoutKey);
}

std::wstring FolderSelectionKey(
    std::wstring_view owner, const FolderEntry& entry, std::wstring_view libraryMember = {})
{
    std::wstring key = L"folder:";
    key += owner;
    if (!libraryMember.empty())
    {
        key += L'\n';
        key += libraryMember;
    }
    return key + L":" + ToUpperInvariant(entry.fullPath);
}
}

std::vector<SelectionController::Target>
DesktopApp::GetDesktopSelectionTargets(const std::wstring& pageId)
{
    struct TargetPosition { GridCell cell; SelectionController::Target target; };
    std::vector<TargetPosition> ordered;
    for (auto& item : items_)
    {
        if (item.name.empty() || IsRectEmptyRect(item.bounds) ||
            IsItemInAnyWidget(item) ||
            (desktopIconsHidden_ && !IsRetainedLargeIcon(item)) ||
            (!pageId.empty() && item.gridCell.pageId != pageId))
            continue;
        if (!gridPages_.empty() && std::none_of(
                gridPages_.begin(), gridPages_.end(),
                [&](const GridPage& page) {
                    return page.id == item.gridCell.pageId;
                }))
            continue;
        ordered.push_back({item.gridCell, {DesktopSelectionKey(item), &item.selected}});
    }
    for (auto& widget : widgets_)
    {
        if (!snowdesktop::single_cell_widget::IsIconMode(widget) ||
            IsGroupedWidget(widget) || IsRectEmptyRect(widget.bounds) ||
            (desktopIconsHidden_ && !widget.keepWhenDesktopHidden) ||
            (!pageId.empty() && widget.gridCell.pageId != pageId)) continue;
        ordered.push_back({widget.gridCell, {L"widget:" + widget.id, &widget.selected}});
    }
    // Match desktop keyboard traversal: top to bottom, then the next column.
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        if (a.cell.pageId != b.cell.pageId) return a.cell.pageId < b.cell.pageId;
        if (a.cell.column != b.cell.column) return a.cell.column < b.cell.column;
        if (a.cell.row != b.cell.row) return a.cell.row < b.cell.row;
        return a.target.key < b.target.key;
    });
    std::vector<SelectionController::Target> targets;
    for (const auto& item : ordered) targets.push_back(item.target);
    return targets;
}

std::vector<SelectionController::Target>
DesktopApp::GetWidgetSelectionTargets(size_t widgetIndex)
{
    std::vector<SelectionController::Target> targets;
    if (widgetIndex >= widgets_.size()) return targets;
    auto& widget = widgets_[widgetIndex];
    const auto appendKeys = [&](const auto& keys) {
        for (const auto& key : keys)
        {
            const size_t index = FindItemIndexByKey(key);
            if (index < items_.size())
                targets.push_back({ DesktopSelectionKey(items_[index]),
                    &items_[index].selected });
        }
    };
    const auto appendFolders = [&](DesktopWidget& owner, const auto& indices) {
        for (const size_t index : indices)
            if (index < owner.folderEntries.size())
            {
                auto& entry = owner.folderEntries[index];
                targets.push_back({ FolderSelectionKey(owner.id, entry),
                    &entry.selected });
            }
    };
    for (auto& container : containers_)
    {
        auto* view = dynamic_cast<WidgetContainer*>(container.get());
        if (!view || view->GetWidgetData() != &widget) continue;
        if (auto* search = dynamic_cast<ScrollingItemWidget*>(view); search && search->UsesFolderSearch())
        {
            for (size_t i = 0; i < search->FolderSearchCount(); ++i)
            {
                auto* item = search->FolderSearchItem(i, true);
                if (auto* desktop = dynamic_cast<DesktopIcon*>(item))
                    targets.push_back({GetItemSelectionKey(item), &desktop->GetDesktopItem()->selected});
                else if (auto* folder = dynamic_cast<FolderEntryIcon*>(item))
                    targets.push_back({GetItemSelectionKey(item), &folder->GetFolderEntry()->selected});
            }
            break;
        }
        if (auto* fileGroup = dynamic_cast<FileGroup*>(view))
        {
            if (fileGroup->IsGroupSearchActive())
            {
                for (const auto& result : fileGroup->GetGroupSearchResults())
                {
                    if (!result.folderMapping)
                        appendKeys(std::vector<std::wstring>{ result.desktopKey });
                    else
                    {
                        const size_t source = FindWidgetIndexById(result.sourceId);
                        if (source < widgets_.size())
                            appendFolders(widgets_[source],
                                std::vector<size_t>{ result.folderEntryIndex });
                    }
                }
            }
            else
            {
                appendKeys(fileGroup->GetHostedVisibleItemKeys());
                if (auto* source = fileGroup->GetActiveSourceContainer();
                    source && source->GetWidgetData())
                    appendFolders(*source->GetWidgetData(),
                        fileGroup->GetHostedVisibleFolderIndices());
            }
        }
        else if (auto* collectionGroup = dynamic_cast<CollectionGroup*>(view))
            appendKeys(collectionGroup->GetVisibleItemKeys());
        else if (auto* categories = dynamic_cast<FileCategories*>(view))
            appendKeys(categories->GetSearchResultKeys());
        else if (auto* mapping = dynamic_cast<FolderMapping*>(view))
            appendFolders(widget, mapping->GetVisibleEntryIndices());
        else if (widget.type == DesktopWidgetType::Collection)
            appendKeys(widget.itemKeys);
        break;
    }
    return targets;
}

std::vector<SelectionController::Target> DesktopApp::GetPopupSelectionTargets()
{
    std::vector<SelectionController::Target> targets;
    auto* popup = GetOpenPopupWidget();
    if (!popup) return targets;
    if (GetGroupPopupView()) return GetWidgetSelectionTargets(popupWidgetIndex_);
    if (dockFolderPopupOpen_)
    {
        if (snowdesktop::IsLibraryFolderSearch(dockFolderPopupContainer_.get()))
        {
            for (const auto& row : dockFolderPopupContainer_->folderSearch_->rows)
                if (row.recursive)
                    targets.push_back({FolderSelectionKey(row.sourceId, *row.recursive, row.libraryMember),
                        &row.recursive->selected});
            return targets;
        }
        for (size_t i = 0; i < GetPopupItemCount(*popup); ++i)
        {
            const size_t index = GetPopupFolderEntryIndex(*popup, i);
            if (index >= popup->folderEntries.size()) continue;
            auto& entry = popup->folderEntries[index];
            targets.push_back({ FolderSelectionKey(popup->id, entry), &entry.selected });
        }
    }
    else
        for (const auto& key : GetPopupItemKeys(*popup))
        {
            const size_t index = FindItemIndexByKey(key);
            if (index < items_.size())
                targets.push_back({ DesktopSelectionKey(items_[index]),
                    &items_[index].selected });
        }
    return targets;
}

std::wstring DesktopApp::GetItemSelectionKey(Item* item) const
{
    if (const auto* widget = dynamic_cast<const WidgetContainer*>(item);
        widget && widget->GetWidgetData() &&
        snowdesktop::single_cell_widget::IsIconMode(*widget->GetWidgetData()) &&
        !IsGroupedWidget(*widget->GetWidgetData()))
        return L"widget:" + widget->GetWidgetData()->id;
    if (auto* icon = dynamic_cast<DesktopIcon*>(item);
        icon && icon->GetDesktopItem())
        return DesktopSelectionKey(*icon->GetDesktopItem());
    if (auto* icon = dynamic_cast<FolderEntryIcon*>(item);
        icon && icon->GetFolderEntry())
    {
        const auto source = icon->GetSearchItemSource();
        if (!source.widgetId.empty())
            return FolderSelectionKey(source.widgetId, *icon->GetFolderEntry(), source.libraryMember);
        auto* owner = dynamic_cast<WidgetContainer*>(icon->GetContainer());
        if (auto* group = dynamic_cast<FileGroup*>(owner))
            owner = group->GetSourceContainerForItem(item);
        if (owner && owner->GetWidgetData())
            return FolderSelectionKey(owner->GetWidgetData()->id, *icon->GetFolderEntry());
    }
    return L"";
}

std::wstring DesktopApp::GetWidgetSelectionScope(size_t widgetIndex) const
{
    return widgetIndex < widgets_.size()
        ? L"widget:" + widgets_[widgetIndex].id : L"";
}

std::wstring DesktopApp::GetPopupSelectionScope() const
{
    return dockFolderPopupOpen_
        ? L"dock-popup:" + dockFolderPopupWidget_.id
        : L"popup:" + GetWidgetSelectionScope(popupWidgetIndex_);
}

size_t DesktopApp::GetSelectionWidgetIndex() const
{
    const auto contentIndex = [&](size_t index) {
        const auto* member = ResolveDesktopStackMember(widgets_[index]);
        return member && IsPresentedStackStorage(*member) ? FindWidgetIndexById(member->id) : index;
    };
    if (keyboardNavInsideWidget_ && keyboardNavWidgetIndex_ < widgets_.size())
    {
        const auto& focused = widgets_[keyboardNavWidgetIndex_];
        if (!SupportsStorageRenderer(focused.type) || IsPresentedStackStorage(focused) ||
            snowdesktop::lua_stack::Owner(widgets_, focused.id) >= widgets_.size())
            return contentIndex(keyboardNavWidgetIndex_);
    }
    for (size_t index = 0; index < widgets_.size(); ++index)
        if ((!IsGroupedWidget(widgets_[index]) || IsPresentedStackStorage(widgets_[index])) &&
            (!snowdesktop::single_cell_widget::IsIconMode(widgets_[index]) ||
                (IsCollectionPopupInteractive() && popupWidgetIndex_ == index)) &&
            (widgets_[index].selected || HasSelectedFilesInWidget(index)))
            return contentIndex(index);
    return static_cast<size_t>(-1);
}

bool DesktopApp::ExtendPointerSelection(const std::wstring& scope,
    const std::vector<SelectionController::Target>& targets,
    const std::wstring& key, bool additive)
{
    return selectionController_.SelectRange(scope, targets, key, additive, [&]() {
        ClearSelection();
        // Dock folder entries live outside the desktop model ranges.
        if (dockFolderPopupOpen_)
            for (auto& entry : dockFolderPopupWidget_.folderEntries)
                entry.selected = false;
    });
}

bool DesktopApp::IsMarqueePointerGesturePendingOrActive() const
{
    const bool hasMarqueeTarget =
        marqueeDockFolderPopup_ ||
        marqueeWidgetIndex_ < widgets_.size() ||
        mouseDownWidgetIndex_ >= widgets_.size();
    return snowdesktop::drag_input_rules::IsMarqueePointerGesture(
        marqueeActive_, mouseDown_, mouseDownHit_ != nullptr,
        pendingWidgetButtonAction_ != WidgetHit::None,
        widgetAction_ != WidgetAction::None,
        middleButtonWidgetMove_, detailColumnResizeActive_,
        widgetScrollbarDragging_, popupScrollbarDragging_,
        luaWidgetPanelMouseDown_, hasMarqueeTarget);
}

bool DesktopApp::ClearSelection(const DesktopWidget* localWidget)
{
    if (widgetEngine_)
    {
        const auto* retained = localWidget && IsLuaDesktopSurface(*localWidget)
            ? ResolveLuaWidgetContent(localWidget) : nullptr;
        widgetEngine_->ClearDesktopTouchHoverUnless(retained ? std::wstring_view(retained->id) : std::wstring_view{});
    }
    bool changed = ClearDesktopSurfaceKeyboardFocus() || keyboardNavVisualFocus_;
    changed |= ClearFolderPreviewHeaderFocus();
    if (NativeStorageActive() && nativeWidgets_)
    {
        // Resolve every previous selection owner before clearing its model.
        // Input can arrive on a different card, a popup, Dock or Explorer.
        UpdateWidgetControlSelection(localWidget, [&] { changed |= ClearSelectionModel(localWidget); });
        return changed;
    }
    return ClearSelectionModel(localWidget) || changed;
}

bool DesktopApp::ClearSelectionModel(const DesktopWidget* localWidget)
{
    bool changed = false;
    const auto clearSearchRows = [&](const ScrollingItemWidget* view) {
        if (view && view->folderSearch_)
            for (const auto& row : view->folderSearch_->rows)
                if (row.recursive)
                {
                    changed |= row.recursive->selected;
                    row.recursive->selected = false;
                }
    };
    for (const auto& container : containers_)
        clearSearchRows(dynamic_cast<const ScrollingItemWidget*>(container.get()));
    clearSearchRows(dockFolderPopupContainer_.get());

    changed |= selectionController_.ClearAll(
        items_, dockEntries_,
        dockUnpinnedRunningApps_, widgets_, localWidget);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavMemberIndex_ = -1;
    keyboardNavVisualFocus_ = false;
    keyboardNavSearchBox_ = false;
    keyboardNavCollectionGroupTabs_ = false;
    keyboardNavFileGroupCategoryTabs_ = false;
    return changed;
}

void DesktopApp::ClearItemSelection()
{
    ClearSelection();
    if (dockFolderPopupOpen_)
        for (auto& entry : dockFolderPopupWidget_.folderEntries)
            entry.selected = false;
}

bool DesktopApp::BeginDropResultSelection(std::optional<std::uint64_t> revision)
{
    if (!revision) return false;
    const auto first = selectionController_.BeginDropResult(*revision);
    if (!first) return false;
    if (*first)
    {
        // Result delivery can be inside model refresh. Clear selection flags
        // without dispatching widget hover callbacks or presenting another frame.
        ClearSelectionModel();
        ClearFolderPreviewHeaderFocus();
        for (auto& entry : dockFolderPopupWidget_.folderEntries)
            entry.selected = false;
    }
    return true;
}

bool DesktopApp::CompleteItemSelectionClick(WPARAM keys, POINT point)
{
    const auto scope = std::exchange(pendingPlainSelectionScope_, {});
    const bool dock = scope == L"dock";
    constexpr int dragThreshold = snowdesktop::drag_input_rules::kDesktopItemDragThreshold;
    const int thresholdX = dock ? std::max(8, GetSystemMetrics(SM_CXDRAG)) : dragThreshold;
    const int thresholdY = dock ? std::max(8, GetSystemMetrics(SM_CYDRAG)) : dragThreshold;
    if (scope.empty() || !mouseDown_ || !mouseDownHit_ ||
        !mouseDownHit_->IsSelected() || dragSession_.HasContext() || marqueeActive_ ||
        (keys & (MK_CONTROL | MK_SHIFT | MK_RBUTTON | MK_MBUTTON)) ||
        (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000) ||
        std::abs(point.x - mouseDownPoint_.x) > thresholdX ||
        std::abs(point.y - mouseDownPoint_.y) > thresholdY)
        return false;
    const auto key = GetItemSelectionKey(mouseDownHit_);
    if (!dock && key.empty()) return false;
    auto* item = mouseDownHit_;
    ClearItemSelection();
    item->SetSelected(true);
    if (!dock) selectionController_.RememberAnchor(scope, key);
    else InvalidateFloatingDockWindow(false);
    SyncKeyboardNavFromSelection();
    if (dockFolderPopupOpen_)
    {
        if (folderPreview_ && folderPreview_->inlineBounds)
            (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
        else if (ShouldShowFloatingPopupWindow())
            InvalidateFloatingPopupWindow(true);
    }
    return true;
}

void DesktopApp::ClearInlineFolderPreviewSelectionOutside(POINT point)
{
    if (!folderPreview_ || !folderPreview_->inlineBounds || PtInRect(&*folderPreview_->inlineBounds, point)) return;
    folderPreview_->keyboardFocused = false;
    bool changed = ClearFolderPreviewHeaderFocus();
    if (dockFolderPopupContainer_ && dockFolderPopupContainer_->IsSearchFocused())
    {
        dockFolderPopupContainer_->SetSearchFocused(false);
        changed = true;
    }
    for (auto& entry : dockFolderPopupWidget_.folderEntries)
        changed |= std::exchange(entry.selected, false);
    if (!changed) return;
    UpdateWidgetHoverExpansion(point);
    (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
    InvalidateRect(hwnd_, &*folderPreview_->inlineBounds, FALSE);
}

void DesktopApp::ClearSelectionForExternalWindow(HWND window)
{
    // Focus can move between our non-activating surfaces and input proxies.
    // Menus and drag transports still need the original selected objects.
    if (!window || !IsWindow(window) ||
        IsDesktopInteractionSurfaceWindow(window) ||
        IsShellDesktopForegroundWindow(window) ||
        IsSameWindowTree(floatingDockInputHwnd_, window) ||
        IsSameWindowTree(renameInputWindow_, window) ||
        HasActiveContextMenuSession() || mouseDown_ ||
        dragSession_.HasContext() || dragDropController_.IsTransportActive())
        return;

    if (filePreview_.RetainsSelection(window) || IsFolderPreviewSearchImeWindow(window)) return;

    const bool previewSearchBlurred =
        folderPreview_ && dockFolderPopupContainer_ && dockFolderPopupContainer_->IsSearchFocused();
    const bool previewHeaderBlurred = folderPreview_ && folderPreview_->headerFocus.has_value();
    if (previewHeaderBlurred || previewSearchBlurred)
        folderPreview_->keyboardFocused = false;
    if (previewSearchBlurred)
        dockFolderPopupContainer_->SetSearchFocused(false);
    const auto revision = selectionController_.Revision();
    const bool keyboardFocus = keyboardNavVisualFocus_;
    ClearSelection();
    if (previewHeaderBlurred || previewSearchBlurred)
        RefreshDockFolderPopupGeometry();
    bool popupSelection = false;
    for (auto& entry : dockFolderPopupWidget_.folderEntries)
    {
        popupSelection = popupSelection || entry.selected;
        entry.selected = false;
    }
    if (revision == selectionController_.Revision() &&
        !keyboardFocus && !popupSelection && !previewSearchBlurred && !previewHeaderBlurred)
        return;
    if (shellFileOperationInFlight_ == 0)
        selectionController_.BeginInteraction();

    // Expanded selected titles and keyboard frames can extend beyond their
    // ordinary bounds, including projections into a separate Dock or popup.
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    InvalidatePersistentDockHosts();
    InvalidateFloatingPopupWindow();
}

void DesktopApp::UpdateWidgetControlSelection(const DesktopWidget* nextOwner, const std::function<void()>& update,
    bool refreshPopup)
{
    // Capture the old title extents and the visible projections before clearing selection.
    std::vector<RECT> desktopDamage;
    std::vector<HWND> dockDamage;
    std::unordered_set<std::wstring> selectedKeys;
    std::unordered_set<std::wstring> owners;
    bool popupDamage = refreshPopup && keyboardNavVisualFocus_ && IsCollectionPopupKeyboardTarget();
    for (const auto& item : items_)
    {
        if (!item.selected) continue;
        selectedKeys.insert(ToUpperInvariant(item.layoutKey));
        if (IsItemInAnyWidget(item) || IsRectEmpty(&item.bounds) ||
            (desktopIconsHidden_ && !IsRetainedLargeIcon(item))) continue;
        RECT bounds = item.largeIcon ? GetLargeIconFrameRect(item) : item.bounds;
        const RECT adornment = item.largeIcon ? GetLargeIconResizeHandleRect(item) : GetItemTextRect(item.bounds, true);
        UnionRect(&bounds, &bounds, &adornment);
        desktopDamage.push_back(bounds);
    }
    for (const auto& widget : widgets_)
    {
        if (&widget == nextOwner || widget.selected ||
            std::ranges::any_of(widget.folderEntries, [](const FolderEntry& entry) { return entry.selected; }) ||
            (!selectedKeys.empty() && std::ranges::any_of(widget.itemKeys, [&](const auto& key) {
                return selectedKeys.contains(ToUpperInvariant(key));
            })))
        {
            owners.insert(widget.id);
            owners.insert(ResolveLuaWidgetFrameOwner(widget).id);
        }
    }
    if (keyboardNavVisualFocus_ && keyboardNavInsideWidget_ && keyboardNavWidgetIndex_ < widgets_.size())
        owners.insert(widgets_[keyboardNavWidgetIndex_].id);
    const bool selectedRunning = std::ranges::any_of(dockUnpinnedRunningApps_, [](const auto& app) { return app.selected; });
    const bool dockSelectionPossible = selectedRunning || !selectedKeys.empty() || !owners.empty() ||
        std::ranges::any_of(dockEntries_, [](const DockEntry& entry) { return entry.selected; });
    for (const auto& container : containers_)
    {
        if (auto* view = dynamic_cast<ScrollingItemWidget*>(container.get()); view && view->folderSearch_ &&
            std::ranges::any_of(view->folderSearch_->rows, [](const auto& row) { return row.recursive && row.recursive->selected; }))
            owners.insert(view->GetWidgetData()->id);
        auto* dock = dynamic_cast<DockContainer*>(container.get());
        if (!dock || !dockSelectionPossible) continue;
        const bool runningHere = selectedRunning && std::ranges::any_of(dock->KeyboardTargets(), [&](const auto& target) {
            return target.kind == DockContainer::KeyboardTarget::Kind::Running && target.index < dockUnpinnedRunningApps_.size() &&
                dockUnpinnedRunningApps_[target.index].selected;
        });
        if (!runningHere && dock->GetSelectedItems().empty()) continue;
        if (IsDockHostedByPersistentHost(dock))
        {
            if (auto* host = FindPersistentDockHost(dock)) dockDamage.push_back(host->hwnd);
        }
        else desktopDamage.push_back(dock->GetInteractiveBounds());
    }
    const auto* popup = refreshPopup ? GetOpenPopupWidget() : nullptr;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& widget = widgets_[i];
        if (!owners.contains(widget.id) && !std::ranges::any_of(widget.childWidgetIds, [&](const auto& id) {
                return owners.contains(id);
            })) continue;
        popupDamage |= popup == &widget ||
            (refreshPopup && dockFolderPopupOpen_ && dockFolderPopupMappingWidgetId_ == widget.id);
        if (NativeStorageActive() && nativeWidgets_ && widget.IsProjectedStorage())
        {
            nativeWidgets_->Invalidate(widget.id, std::nullopt);
            continue;
        }
        if (IsGroupedWidget(widget) || IsRectEmpty(&widget.bounds) ||
            (desktopIconsHidden_ && !widget.keepWhenDesktopHidden)) continue;
        RECT bounds = GetStandaloneWidgetFrameRect(widget);
        if (snowdesktop::single_cell_widget::IsIconMode(widget))
        {
            const RECT title = GetItemTextRect(widget.bounds, true);
            UnionRect(&bounds, &bounds, &title);
        }
        desktopDamage.push_back(bounds);
    }
    update();
    for (auto bounds : desktopDamage)
    {
        if (IsRectEmpty(&bounds)) continue;
        InflateRect(&bounds, 4, 4);
        if (hwnd_) InvalidateRect(hwnd_, &bounds, FALSE);
    }
    for (HWND dock : dockDamage)
        if (dock && IsWindow(dock)) InvalidateRect(dock, nullptr, FALSE);
    if (popupDamage) InvalidateCollectionPopupControls();
}

void DesktopApp::PrepareWidgetSearchFocus(ScrollingItemWidget& target, bool selectOwner)
{
    std::vector<ScrollingItemWidget*> previous;
    const auto addFocused = [&](ScrollingItemWidget* view) {
        if (view && view != &target && view->IsSearchFocused())
            previous.push_back(view);
    };
    addFocused(dockFolderPopupContainer_.get());
    for (const auto& container : containers_)
        addFocused(dynamic_cast<ScrollingItemWidget*>(container.get()));

    if (selectOwner && target.GetWidgetData())
    {
        const size_t index = FindWidgetIndexById(target.GetWidgetData()->id);
        UpdateWidgetControlSelection(target.GetWidgetData(), [&] { SelectWidgetOnly(index); });
    }
    for (auto* view : previous)
    {
        view->SetSearchFocused(false);
        InvalidateWidgetControls(*view);
    }
}

bool DesktopApp::OwnsWidgetKeyboardNavigation(
    const ScrollingItemWidget* widget) const
{
    if (!widget || widget->IsPreviewRendering() ||
        !keyboardNavInsideWidget_ ||
        keyboardNavWidgetIndex_ >= widgets_.size())
        return false;

    const DesktopWidget* data = widget->GetWidgetData();
    const auto& owner = widgets_[keyboardNavWidgetIndex_];
    if (data == &owner)
        return true;
    if (!widget->IsHosted() ||
        owner.type != DesktopWidgetType::FileGroup ||
        !data)
        return false;
    return std::find(
        owner.childWidgetIds.begin(),
        owner.childWidgetIds.end(),
        data->id) != owner.childWidgetIds.end();
}

bool DesktopApp::HasSelectedFilesInWidget(
    size_t widgetIndex) const
{
    if (widgetIndex >= widgets_.size())
        return false;

    const auto hasDirectSelection = [&](const DesktopWidget& widget) {
        for (const auto& key : widget.itemKeys)
        {
            const size_t itemIndex =
                FindItemIndexByKey(key);
            if (itemIndex < items_.size() &&
                items_[itemIndex].selected)
                return true;
        }
        return std::any_of(
            widget.folderEntries.begin(),
            widget.folderEntries.end(),
            [](const FolderEntry& entry) {
                return entry.selected;
            });
    };

    const auto& widget = widgets_[widgetIndex];
    if (const auto* preview = GetInlineFolderPreviewData(widget);
        preview && std::any_of(preview->folderEntries.begin(), preview->folderEntries.end(),
            [](const FolderEntry& entry) { return entry.selected; })) return true;
    for (const auto& container : containers_)
        if (const auto* view = dynamic_cast<const ScrollingItemWidget*>(container.get()); view && view->GetWidgetData() == &widget && view->folderSearch_)
            for (const auto& row : view->folderSearch_->rows) if (row.recursive && row.recursive->selected) return true;
    if (hasDirectSelection(widget))
        return true;
    if (widget.type != DesktopWidgetType::CollectionGroup &&
        widget.type != DesktopWidgetType::FileGroup)
        return false;

    for (const auto& childId : widget.childWidgetIds)
    {
        const size_t childIndex =
            FindWidgetIndexById(childId);
        if (childIndex < widgets_.size() &&
            hasDirectSelection(widgets_[childIndex]))
            return true;
    }
    return false;
}

/**
 * @brief 根据当前选中状态同步键盘导航上下文
 *
 * 扫描所有组件成员项的选中状态，
 * 若有成员项被选中则将导航上下文切换到该组件内部，
 * 否则重置为桌面网格导航模式。
 */
void DesktopApp::SyncKeyboardNavFromSelection()
{
    if (snowdesktop::shell_extensions::HasOptIns(generalSettings_.shellExtensions))
    {
        snowdesktop::shell_extensions::Request request;
        request.paths = GetSelectedFolderEntryPaths();
        if (request.paths.empty())
            for (const auto &item : items_) if (item.selected && !item.parsingName.empty()) request.paths.push_back(item.parsingName);
        snowdesktop::shell_extensions::SharedMenuService().Prewarm(request);
    }

    // Pointer selection may seed the next arrow-key navigation position, but
    // it must not display the keyboard-only focus outline.
    keyboardNavVisualFocus_ = false;
    keyboardNavSearchBox_ = false;
    keyboardNavCollectionGroupTabs_ = false;
    keyboardNavFileGroupCategoryTabs_ = false;
    for (size_t wi = 0; wi < widgets_.size(); ++wi)
    {
        const auto& w = widgets_[wi];
        if (IsGroupedWidget(w) && !IsPresentedStackStorage(w))
            continue;
        for (const auto& container : containers_)
            if (const auto* view = dynamic_cast<const ScrollingItemWidget*>(container.get()); view && view->GetWidgetData() == &w && view->UsesFolderSearch())
            {
                const auto selected = view->FolderSearchSelectedIndices();
                if (!selected.empty())
                {
                    keyboardNavInsideWidget_ = true; keyboardNavWidgetIndex_ = wi;
                    keyboardNavMemberIndex_ = static_cast<int>(selected.front());
                    return;
                }
            }
        if (w.type == DesktopWidgetType::FileGroup)
        {
            for (auto& container : containers_)
            {
                auto* group =
                    dynamic_cast<FileGroup*>(
                        container.get());
                if (!group ||
                    group->GetWidgetData() != &w)
                    continue;
                const auto& sourceIds =
                    group->GetVisibleSourceIds();
                for (size_t k = 0;
                    k < sourceIds.size(); ++k)
                {
                    const size_t childIndex =
                        FindWidgetIndexById(
                            sourceIds[k]);
                    if (childIndex < widgets_.size() &&
                        widgets_[childIndex].selected)
                    {
                        keyboardNavInsideWidget_ = true;
                        keyboardNavWidgetIndex_ = wi;
                        keyboardNavMemberIndex_ =
                            static_cast<int>(k);
                        keyboardNavCollectionGroupTabs_ =
                            true;
                        return;
                    }
                }
                const auto keys =
                    group->GetHostedVisibleItemKeys();
                for (size_t k = 0; k < keys.size(); ++k)
                {
                    const size_t itemIndex =
                        FindItemIndexByKey(keys[k]);
                    if (itemIndex < items_.size() &&
                        items_[itemIndex].selected)
                    {
                        keyboardNavInsideWidget_ = true;
                        keyboardNavWidgetIndex_ = wi;
                        keyboardNavMemberIndex_ =
                            static_cast<int>(k);
                        return;
                    }
                }
                auto* active =
                    group->GetActiveSourceContainer();
                DesktopWidget* activeData = active
                    ? active->GetWidgetData() : nullptr;
                const auto indices =
                    group->
                        GetHostedVisibleFolderIndices();
                if (activeData)
                    for (size_t k = 0;
                        k < indices.size(); ++k)
                    {
                        const size_t entryIndex =
                            indices[k];
                        if (entryIndex <
                                activeData->
                                    folderEntries.size() &&
                            activeData->
                                folderEntries[entryIndex].
                                    selected)
                        {
                            keyboardNavInsideWidget_ = true;
                            keyboardNavWidgetIndex_ = wi;
                            keyboardNavMemberIndex_ =
                                static_cast<int>(k);
                            return;
                        }
                    }
                break;
            }
        }
        if (w.type == DesktopWidgetType::CollectionGroup)
        {
            for (auto& container : containers_)
            {
                auto* group =
                    dynamic_cast<CollectionGroup*>(container.get());
                if (!group || group->GetWidgetData() != &w)
                    continue;
                const auto& keys = group->GetVisibleItemKeys();
                for (size_t k = 0; k < keys.size(); ++k)
                {
                    const size_t itemIndex =
                        FindItemIndexByKey(keys[k]);
                    if (itemIndex < items_.size() &&
                        items_[itemIndex].selected)
                    {
                        keyboardNavInsideWidget_ = true;
                        keyboardNavWidgetIndex_ = wi;
                        keyboardNavMemberIndex_ =
                            static_cast<int>(k);
                        return;
                    }
                }
                break;
            }
        }
        for (size_t k = 0; k < w.itemKeys.size(); ++k)
        {
            size_t idx = FindItemIndexByKey(w.itemKeys[k]);
            if (idx != static_cast<size_t>(-1) && items_[idx].selected)
            {
                keyboardNavInsideWidget_ = true;
                keyboardNavWidgetIndex_ = wi;
                keyboardNavMemberIndex_ = static_cast<int>(k);
                return;
            }
        }
        for (size_t k = 0; k < w.folderEntries.size(); ++k)
        {
            if (w.folderEntries[k].selected)
            {
                keyboardNavInsideWidget_ = true;
                keyboardNavWidgetIndex_ = wi;
                keyboardNavMemberIndex_ = static_cast<int>(k);
                return;
            }
        }
        if (w.type == DesktopWidgetType::CollectionGroup)
        {
            for (size_t k = 0; k < w.childWidgetIds.size(); ++k)
            {
                const size_t childIndex =
                    FindWidgetIndexById(w.childWidgetIds[k]);
                if (childIndex < widgets_.size() &&
                    widgets_[childIndex].selected)
                {
                    keyboardNavInsideWidget_ = true;
                    keyboardNavWidgetIndex_ = wi;
                    keyboardNavMemberIndex_ =
                        static_cast<int>(k);
                    keyboardNavCollectionGroupTabs_ = true;
                    return;
                }
            }
        }
    }
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavMemberIndex_ = -1;
    keyboardNavSearchBox_ = false;
    keyboardNavCollectionGroupTabs_ = false;
    keyboardNavFileGroupCategoryTabs_ = false;
}

/**
 * @brief 清除指定小部件之外的所有选中状态
 * @param widgetIndex 保留选中的小部件索引
 */
void DesktopApp::ClearSelectionOutsideWidget(size_t widgetIndex)
{
    for (const auto& container : containers_)
        if (const auto* view = dynamic_cast<const ScrollingItemWidget*>(container.get()); view && view->folderSearch_ &&
            (widgetIndex >= widgets_.size() || view->GetWidgetData() != &widgets_[widgetIndex]))
            for (const auto& row : view->folderSearch_->rows) if (row.recursive) row.recursive->selected = false;

    for (auto& entry : dockEntries_)
        entry.selected = false;
    std::unordered_set<std::wstring> allowedKeys;
    std::unordered_set<std::wstring> allowedWidgetIds;
    std::unordered_set<std::wstring>
        allowedFolderWidgetIds;
    if (widgetIndex < widgets_.size())
    {
        for (const auto& key : widgets_[widgetIndex].itemKeys)
            allowedKeys.insert(ToUpperInvariant(key));
        if (widgets_[widgetIndex].type ==
                DesktopWidgetType::CollectionGroup ||
            widgets_[widgetIndex].type ==
                DesktopWidgetType::FileGroup)
        {
            allowedWidgetIds.insert(
                widgets_[widgetIndex].childWidgetIds.begin(),
                widgets_[widgetIndex].childWidgetIds.end());
            for (const auto& childId :
                widgets_[widgetIndex].childWidgetIds)
            {
                const size_t childIndex =
                    FindWidgetIndexById(childId);
                if (childIndex >= widgets_.size()) continue;
                for (const auto& key :
                    widgets_[childIndex].itemKeys)
                    allowedKeys.insert(ToUpperInvariant(key));
                if (widgets_[childIndex].type ==
                    DesktopWidgetType::FolderMapping)
                    allowedFolderWidgetIds.insert(
                        widgets_[childIndex].id);
            }
        }
    }

    for (auto& item : items_)
    {
        std::wstring key = ToUpperInvariant(item.layoutKey);
        if (!allowedKeys.contains(key))
            item.selected = false;
    }

    for (size_t wi = 0; wi < widgets_.size(); ++wi)
    {
        if (!allowedWidgetIds.contains(widgets_[wi].id))
            widgets_[wi].selected = false;
        if ((wi == widgetIndex &&
             widgets_[wi].type ==
                DesktopWidgetType::FolderMapping) ||
            allowedFolderWidgetIds.contains(
                widgets_[wi].id))
            continue;
        for (auto& entry : widgets_[wi].folderEntries)
            entry.selected = false;
    }
}

/**
 * @brief 清除桌面区域之外（即小部件内）的所有选中状态
 */
void DesktopApp::ClearSelectionOutsideDesktop()
{
    for (const auto& container : containers_)
        if (const auto* view = dynamic_cast<const ScrollingItemWidget*>(container.get()); view && view->folderSearch_)
            for (const auto& row : view->folderSearch_->rows) if (row.recursive) row.recursive->selected = false;

    for (auto& entry : dockEntries_)
        entry.selected = false;
    for (auto& item : items_)
    {
        if (IsItemInAnyWidget(item))
            item.selected = false;
    }
    for (auto& widget : widgets_)
    {
        if (!snowdesktop::single_cell_widget::IsIconMode(widget) ||
            IsGroupedWidget(widget))
            widget.selected = false;
        for (auto& entry : widget.folderEntries)
            entry.selected = false;
    }
}

/**
 * @brief 仅选中指定索引的桌面项（清除其他所有选中状态）
 * @param index 桌面项索引
 */
void DesktopApp::SelectOnly(int index)
{
    ClearSelection();
    if (index >= 0 && static_cast<size_t>(index) < items_.size())
    {
        // Find the OO icon for this item
        selectionController_.SelectDesktop(
            items_, static_cast<size_t>(index));
    }
}

/**
 * @brief 切换指定桌面项的选中/未选中状态
 * @param index 桌面项索引
 */
void DesktopApp::ToggleSelection(int index)
{
    if (index >= 0 && static_cast<size_t>(index) < items_.size())
        selectionController_.ToggleDesktop(
            items_, static_cast<size_t>(index));
}

int DesktopApp::GetMarqueeScrollOffset() const
{
    if (marqueeDockFolderPopup_ &&
        dockFolderPopupOpen_)
        return popupScrollOffset_;
    if (marqueeWidgetIndex_ >= widgets_.size())
        return 0;
    if (popupWidgetIndex_ == marqueeWidgetIndex_ && !GetGroupPopupView())
        return popupScrollOffset_;

    for (const auto& container : containers_)
    {
        auto* widgetContainer = dynamic_cast<WidgetContainer*>(container.get());
        if (widgetContainer &&
            widgetContainer->GetWidgetData() == &widgets_[marqueeWidgetIndex_])
        {
            return widgetContainer->GetScrollOffset();
        }
    }
    return 0;
}

RECT DesktopApp::GetMarqueeViewportRect() const
{
    if (marqueeDockFolderPopup_ &&
        dockFolderPopupOpen_)
    {
        if (folderPreview_) return GetPresentedCollectionPopupGeometry().content;
        return GetCollectionPopupContentRect(
            GetCollectionPopupRect(
                dockFolderPopupWidget_));
    }
    if (marqueeWidgetIndex_ >= widgets_.size())
    {
        RECT client{};
        if (hwnd_)
            GetClientRect(hwnd_, &client);
        return client;
    }
    if (popupWidgetIndex_ == marqueeWidgetIndex_)
    {
        return GetCollectionPopupContentRect(
            GetCollectionPopupRect(widgets_[popupWidgetIndex_]));
    }

    for (const auto& container : containers_)
    {
        auto* widgetContainer = dynamic_cast<WidgetContainer*>(container.get());
        if (widgetContainer &&
            widgetContainer->GetWidgetData() == &widgets_[marqueeWidgetIndex_])
        {
            return widgetContainer->GetContentViewportRect();
        }
    }
    return {};
}

void DesktopApp::RememberMarqueeSelection(const std::vector<SelectionController::Target>& targets)
{
    // Targets may be rebuilt while scrolling or switching views. Retain identities only.
    for (const auto& target : targets)
        if (target.selected && *target.selected)
            marqueeInitialKeys_.insert(target.key);
}

void DesktopApp::UpdateMarqueeSelection(POINT current)
{
    if (marqueeDockFolderPopup_ &&
        dockFolderPopupOpen_)
    {
        const int currentScroll =
            popupScrollOffset_;
        const RECT popup =
            GetCollectionPopupRect(
                dockFolderPopupWidget_);
        const RECT viewport = GetMarqueeViewportRect();
        if (IsRectEmpty(&viewport)) return;
        const POINT contentAnchor{
            marqueeAnchorPoint_.x,
            marqueeAnchorPoint_.y +
                marqueeInitialScrollOffset_
        };
        const POINT contentCurrent{
            std::clamp<LONG>(
                current.x,
                viewport.left,
                viewport.right),
            std::clamp<LONG>(
                current.y,
                viewport.top,
                viewport.bottom) +
                currentScroll
        };
        const RECT contentSelectionRect =
            NormalizeRect(
                contentAnchor,
                contentCurrent);

        marqueeRect_ = contentSelectionRect;
        OffsetRect(
            &marqueeRect_, 0,
            -currentScroll);
        if (folderPreview_ && folderPreview_->inlineBounds && dockFolderPopupContainer_)
        {
            auto& view = *dockFolderPopupContainer_;
            view.ApplyMarqueeSelection(contentSelectionRect);
            auto& entries = dockFolderPopupWidget_.folderEntries;
            for (size_t i = 0; i < std::min(entries.size(), dockFolderPopupMarqueeInitialSelection_.size()); ++i)
                entries[i].selected = entries[i].selected || dockFolderPopupMarqueeInitialSelection_[i];
            return;
        }
        const size_t count = GetPopupItemCount(dockFolderPopupWidget_);
        auto& entries = dockFolderPopupWidget_.folderEntries;
        for (size_t i = 0; i < count; ++i)
        {
            RECT itemRect =
                GetCollectionPopupItemRect(
                    popup, i);
            OffsetRect(
                &itemRect, 0,
                currentScroll);
            const size_t entry = GetPopupFolderEntryIndex(dockFolderPopupWidget_, i);
            entries[entry].selected =
                (entry < dockFolderPopupMarqueeInitialSelection_.size() &&
                    dockFolderPopupMarqueeInitialSelection_[entry]) ||
                (!IsRectEmptyRect(itemRect) && RectsIntersect(
                    itemRect,
                    contentSelectionRect));
        }
        return;
    }

    if (marqueeWidgetIndex_ < widgets_.size())
    {
        const int currentScroll = GetMarqueeScrollOffset();
        RECT viewport = GetMarqueeViewportRect();
        POINT contentAnchor{
            marqueeAnchorPoint_.x,
            marqueeAnchorPoint_.y + marqueeInitialScrollOffset_
        };
        POINT contentCurrent{
            std::clamp<LONG>(current.x, viewport.left, viewport.right),
            std::clamp<LONG>(current.y, viewport.top, viewport.bottom) + currentScroll
        };
        RECT contentSelectionRect = NormalizeRect(contentAnchor, contentCurrent);

        marqueeRect_ = contentSelectionRect;
        OffsetRect(&marqueeRect_, 0, -currentScroll);

        if (popupWidgetIndex_ == marqueeWidgetIndex_ && !GetGroupPopupView())
        {
            RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
            std::vector<std::wstring> popupKeys =
                GetPopupItemKeys(widgets_[popupWidgetIndex_]);
            for (size_t i = 0; i < popupKeys.size(); ++i)
            {
                RECT itemRect = GetCollectionPopupItemRect(popup, i);
                OffsetRect(&itemRect, 0, currentScroll);
                size_t itemIndex = FindItemIndexByKey(popupKeys[i]);
                if (itemIndex == static_cast<size_t>(-1))
                    continue;
                items_[itemIndex].selected =
                    !IsRectEmptyRect(itemRect) && RectsIntersect(itemRect, contentSelectionRect);
            }
        }
        else
        {
            for (auto& container : containers_)
            {
                auto* widgetContainer =
                    dynamic_cast<WidgetContainer*>(container.get());
                if (widgetContainer &&
                    widgetContainer->GetWidgetData() ==
                        &widgets_[marqueeWidgetIndex_])
                {
                    widgetContainer->ApplyMarqueeSelection(
                        contentSelectionRect);
                    break;
                }
            }
        }
        if (!marqueeInitialKeys_.empty())
        {
            const auto targets = popupWidgetIndex_ == marqueeWidgetIndex_
                ? GetPopupSelectionTargets() : GetWidgetSelectionTargets(marqueeWidgetIndex_);
            for (const auto& target : targets)
                if (target.selected && marqueeInitialKeys_.contains(target.key))
                    *target.selected = true;
        }
    }
    else
    {
        marqueeRect_ = NormalizeRect(marqueeAnchorPoint_, current);
        for (auto& itemObject : items_oo_)
        {
            auto* icon = dynamic_cast<DesktopIcon*>(itemObject.get());
            if (!icon)
                continue;
            DesktopItem* item = icon->GetDesktopItem();
            if (!item || IsItemInAnyWidget(*item) || IsRectEmptyRect(item->bounds))
                continue;
            RECT selectionRect = item->largeIcon ? GetLargeIconFrameRect(*item)
                : GetItemSelectionRect(item->bounds, false);
            item->selected = RectsIntersect(selectionRect, marqueeRect_) ||
                (!marqueeInitialKeys_.empty() && marqueeInitialKeys_.contains(DesktopSelectionKey(*item)));
        }
        for (auto& widget : widgets_)
        {
            if (!snowdesktop::single_cell_widget::IsIconMode(widget) ||
                IsGroupedWidget(widget) || IsRectEmptyRect(widget.bounds) ||
                (desktopIconsHidden_ && !widget.keepWhenDesktopHidden))
                continue;
            widget.selected = RectsIntersect(
                GetItemSelectionRect(widget.bounds, false), marqueeRect_) ||
                (!marqueeInitialKeys_.empty() && marqueeInitialKeys_.contains(L"widget:" + widget.id));
        }
    }
}

/**
 * @brief 仅选中指定小部件（清除其他所有选中状态）
 * @param index 小部件索引
 */
bool DesktopApp::SelectWidgetOnly(size_t index)
{
    if (index >= widgets_.size()) return false;
    index = FindWidgetIndexById(ResolveLuaWidgetFrameOwner(widgets_[index]).id);
    if (index >= widgets_.size()) return false;
    const bool otherSelectionChanged = ClearSelection(&widgets_[index]);
    selectionController_.SelectWidget(widgets_, index);
    const auto* content = ResolveLuaWidgetContent(&widgets_[index]);
    if (widgetEngine_ && content && widgetEngine_->EnsureWidgetLoaded(content->id, content->packageId))
        widgetEngine_->InvokeSelected(content->id);
    return otherSelectionChanged;
}

std::wstring DesktopApp::GetContainerWidgetId(const Container* target)
{
    if (const auto* initial = dynamic_cast<const snowdesktop::collection_renderer::InitialDropTarget*>(target))
        return initial->Renderer()->id;
    if (!target) return {};
    if (const auto* logical = dynamic_cast<const LuaLogicalSlotContainer*>(target))
        return logical->WidgetId();
    if (target == dockFolderPopupContainer_.get())
    {
        if (const auto* component = GetFolderPreviewComponent()) return component->id;
        return dockFolderPopupMappingWidgetId_;
    }
    const auto* view = dynamic_cast<const WidgetContainer*>(target);
    return view && view->GetWidgetData() ? view->GetWidgetData()->id : std::wstring{};
}

bool DesktopApp::SelectWidgetInteractionOwner(const std::wstring& widgetId, bool hoverOnly)
{
    if (widgetId.empty()) return false;
    auto index = FindWidgetIndexById(widgetId);
    if (index >= widgets_.size()) return false;
    const auto collectionGroup = FindCollectionGroupIndexForChild(widgetId);
    const auto fileGroup = FindFileGroupIndexForChild(widgetId);
    if (collectionGroup < widgets_.size()) index = collectionGroup;
    else if (fileGroup < widgets_.size()) index = fileGroup;
    const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[index]);
    if (hoverOnly && (!owner.ViewHoverOnly() || owner.selected)) return false;
    SelectWidgetOnly(index);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

/**
 * @brief 处理鼠标左键按下事件
 * @param wp WPARAM（含修饰键状态）
 * @param lp LPARAM（含鼠标坐标）
 * @details 处理逻辑：集合弹窗点击 -> 页面导航点击 -> 小部件点击 -> 桌面图标点击
 */
