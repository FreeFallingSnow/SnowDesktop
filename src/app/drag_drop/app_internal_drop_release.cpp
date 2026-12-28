#include "app/app.h"
#include "member_drop_layout.h"
#include "drag_drop/default_file_drop_action.h"
#include "drag_drop/library_location_drop.h"
#include "drag_drop/ole_drag_rules.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include <filesystem>

DWORD DesktopApp::CommitInternalDragRelease(POINT point, DWORD keys, DWORD allowed)
{
    const int mods = keys & (MK_CONTROL | MK_SHIFT | MK_ALT);
    // A mapped or frequent icon owns only its Dock entrance, including over Explorer.
    bool removeDockPin = !GetDockDragOutRemovalHint(point).empty();
    if (!removeDockPin && IsNativeDockDropAt(point, dragSession_.SourceList()))
    {
        if (NativeStorageActive() && GetWidgetPairDragSource().widgetIndex < widgets_.size())
        {
            if (!(allowed & DROPEFFECT_MOVE)) return DROPEFFECT_NONE;
            return ReturnNativeStorageWidget(point, nullptr) ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
        }
        auto sources = dragSession_.SourceList();
        const bool returnIcons = CanReturnDesktopIcons(sources);
        const auto effect = (returnIcons || IsDockFileDrag(sources)) ? ChooseDropEffect(keys, allowed) : DROPEFFECT_NONE;
        const bool autoCollected = effect == DROPEFFECT_MOVE && IsAutoCollectFileCategorySource(sources);
        POINT screenPoint = point;
        const bool hasScreenPoint = ClientToScreen(hwnd_, &screenPoint) != FALSE;
        EndDragSession();
        ReleaseCapturePreservingPointerState();
        if (!effect || !hasScreenPoint || autoCollected) return DROPEFFECT_NONE;
        if (returnIcons)
            return effect == DROPEFFECT_MOVE && ReturnDesktopIcons(sources, screenPoint) ? effect : DROPEFFECT_NONE;
        return CommitNativeDockFileDrop(sources, DropActionFromClipboardEffect(effect), screenPoint)
            ? effect : DROPEFFECT_NONE;
    }
    dragSession_.UpdateActionFromMods(mods);
    ResolveCurrentDragTargetAt(point, true);
    ResolveFolderPreviewOverflowDrop(point);
    auto* target = dragSession_.TargetContainer();
    auto* slot = dragSession_.TargetSlot();
    const auto region = dragSession_.TargetRegion();
    const bool canDrop = target && region != HitRegion::None && region != HitRegion::Blocked;
    // Mixed selections over the desktop bin must also process the collected files.
    if (removeDockPin && canDrop && region == HitRegion::Handoff && target == GetDesktopGrid() &&
        IsRecycleDropTarget(slot && slot->GetItem() ? slot->GetItem() : HitTestIcon(point)))
        removeDockPin = false;
    const bool touch = !snowdesktop::private_pointer::Active() &&
        snowdesktop::touch_input::IsCurrentTouchInput();
    // A commit can rebuild the containers, so carry the destination by its stable ID.
    const auto dropWidgetId = touch && canDrop && !removeDockPin ? GetContainerWidgetId(target) : std::wstring{};
    const bool handoff = canDrop && region == HitRegion::Handoff;
    const auto* libraryTab = handoff && slot
        ? dynamic_cast<const snowdesktop::LibraryLocationDropItem*>(slot->GetItem()) : nullptr;
    const auto libraryDrop = libraryTab ? std::optional(libraryTab->Drop()) : std::nullopt;
    const bool dockInsertion = canDrop && !handoff && dynamic_cast<DockContainer*>(target);
    auto sources = dragSession_.SourceList();
    const bool retainDropSelection = sources.entries.size() > 1 && canDrop && !removeDockPin;
    const auto items = dragSession_.Items();
    const auto* targetIcon = handoff && target == GetDesktopGrid() ? HitTestIcon(point) : nullptr;
    const auto* targetDesktopItem = targetIcon ? targetIcon->GetDesktopItem() : nullptr;
    const auto* settingsSource = targetDesktopItem && !rightButtonItemDrag_ && mods == MK_CONTROL
        ? FindLargeIconSettingsDragSource(sources, *targetDesktopItem) : nullptr;
    DropPreviewList preview;
    if (canDrop && !removeDockPin && !handoff)
        preview = GetCachedDesktopDropPreview(true, sources, target, slot, region, mods, point);

    const bool submitVisualEnd = !removeDockPin && !settingsSource && (handoff || preview.fileBacked);
    if (submitVisualEnd)
        HoldReleasingFileSources(handoff ? DropActionFromClipboardEffect(ChooseDropEffect(keys, allowed)) : preview.action);
    dragSession_.DeactivateForDrop();
    mouseDown_ = false;
    mouseDownHit_ = nullptr;
    ReleaseCapturePreservingPointerState();
    if (submitVisualEnd) CommitDragVisualEndBeforeShellOperation();

    DWORD effect = DROPEFFECT_NONE;
    bool reload = false;
    bool layout = false;
    bool save = true;
    bool refreshPopup = false;
    bool selectResults = false;
    if (removeDockPin && (allowed & DROPEFFECT_MOVE))
    {
        layout = RemoveDockDragOutItems(items);
        if (layout) effect = DROPEFFECT_MOVE;
    }
    else if (canDrop && allowed && dragSession_.HasContext() && target == dragSession_.TargetContainer() &&
        region == dragSession_.TargetRegion() && slot == dragSession_.TargetSlot())
    {
        auto* item = slot ? slot->GetItem() : nullptr;
        if (!item && handoff && target == GetDesktopGrid()) item = HitTestIcon(point);
        const bool logical = target->GetSlotSurfaceKind() == snowdesktop::slot_contract::SlotSurfaceKind::LuaLogicalSlot;
        if (retainDropSelection && !logical && !settingsSource)
            sources.dropSelectionRevision = selectionController_.InteractionRevision();
        selectResults = sources.dropSelectionRevision.has_value() && !handoff;
        refreshPopup = IsOpenDockFolderPopupDropTarget(target, item) ||
            (dockFolderPopupOpen_ && sources.origin == dockFolderPopupContainer_.get());
        const ItemDrop drop{items, sources, preview, slot, region, mods, point, allowed};
        if (settingsSource)
        {
            const auto index = FindItemIndexByKey(targetDesktopItem->layoutKey);
            if ((allowed & DROPEFFECT_COPY) && ApplyLargeIconSettings(*settingsSource, {index}))
                effect = DROPEFFECT_COPY;
            save = false; // The large-icon settings commit owns persistence.
            refreshPopup = false;
        }
        else if (handoff)
        {
            effect = CommitItemHandoff(item, drop, keys, refreshPopup, selectResults);
            // The asynchronous file callback refreshes the popup when its contents change.
            refreshPopup = false;
        }
        else
        {
            save = !logical;
            // File completion refreshes the actual outputs. Rebuilding here
            // would invalidate live slots and icons against the old directory.
            reload = !preview.fileBacked && target->NeedsShellReloadAfterDrop();
            const bool dockReorder = dynamic_cast<DockContainer*>(target) && dynamic_cast<DockContainer*>(sources.origin) &&
                std::none_of(items.begin(), items.end(), [](const Item* source) {
                    return dynamic_cast<const DockFrequentItem*>(source) != nullptr;
                });
            const bool desktop = target == GetDesktopGrid();
            const bool handlesLayout = preview.fileBacked || (snowdesktop::member_drop_layout::OnlyReordersMembers(
                sources, preview) && !GetOpenPopupWidget() && !IsGroupedWidget(*preview.targetWidget));
            const auto revision = layoutPassRevision_;
            effect = target->OnItemsDropped(drop).Effect();
            layout = !handlesLayout && !dockReorder && !logical && (!desktop || revision == layoutPassRevision_);
        }
    }

    if (effect && dockInsertion) DockContainer::FinishFreeOrderForDrag(*this, true);
    if (effect && save) RequestLayoutSave();
    if (effect && libraryDrop) FolderMapping::AcceptLibraryLocationDrop(*this, *libraryDrop);
    if (!selectResults && (effect || !preview.hideDesktopPlacement))
    {
        const bool selectedDestination = effect && !dropWidgetId.empty() && SelectWidgetInteractionOwner(dropWidgetId);
        if (!selectedDestination && (canDrop || removeDockPin) && (effect || !touch))
            ClearSelection();
    }
    if (dragSession_.HasContext()) EndDragSession();
    if (effect && refreshPopup && dockFolderPopupOpen_) RefreshDockFolderPopup();
    if (effect && reload)
    {
        RebuildContainersAndItems();
        ReloadItems();
    }
    else if (effect && layout)
    {
        if (!removeDockPin) ApplyPageMapping();
        LayoutItems();
    }
    else if (effect && ApplyDesktopAutoArrange())
        RebuildContainersAndItems();
    if (effect && selectResults)
    {
        if (folderPreview_ && folderPreview_->inlineBounds)
            (void)QueueDesktopWidgetComposition(folderPreview_->hostWidgetId);
        if (ShouldShowFloatingPopupWindow()) InvalidateFloatingPopupWindow(false);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return effect;
}

DesktopWidget* DesktopApp::FindFolderDropSelectionTarget(const std::wstring& path)
{
    if (dockFolderPopupOpen_ && PathsEqualInsensitive(dockFolderPopupWidget_.sourceFolderPath, path))
        return &dockFolderPopupWidget_;
    DesktopWidget* result = nullptr;
    for (auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::FolderMapping || widget.gridCell.pageId == kDockPageId ||
            !PathsEqualInsensitive(widget.sourceFolderPath, path)) continue;
        if (result) return nullptr;
        result = &widget;
    }
    return result;
}

DWORD DesktopApp::CommitItemHandoff(Item* item, const ItemDrop& drop, DWORD keys,
    bool refreshPopup, bool& selectResults)
{
    if (!item) return DROPEFFECT_NONE;
    const auto& items = drop.items;
    const auto& sources = drop.sources;
    const DWORD allowed = drop.allowedEffects;
    POINT point = drop.point;
    const bool dockSource = dynamic_cast<DockContainer*>(sources.origin) != nullptr;
    const bool recycle = IsRecycleDropTarget(item);
    if (dockSource && recycle)
    {
        if (ChooseDropEffect(keys, allowed) != DROPEFFECT_MOVE) return DROPEFFECT_NONE;
        if (sources.hasWidgets)
            return !dynamic_cast<DockEntryItem*>(item) &&
                MoveDockItemsToDesktop(items, ResolveDesktopRequestCell(sources, point))
                ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
        DragSourceList files;
        std::vector<Item*> pins;
        for (const auto& source : sources.entries)
        {
            if (dynamic_cast<DockFrequentItem*>(source.item))
            {
                pins.push_back(source.item);
                continue;
            }
            const auto* pin = dynamic_cast<DockEntryItem*>(source.item);
            if (!pin || pin->GetEntryIndex() >= dockEntries_.size()) return DROPEFFECT_NONE;
            const auto& entry = dockEntries_[pin->GetEntryIndex()];
            if (entry.type != DockEntryType::DesktopItem || entry.reference != source.dockReference)
                return DROPEFFECT_NONE;
            if (entry.keepOnDesktop)
            {
                pins.push_back(source.item);
                continue;
            }
            // GetPath() may resolve a folder shortcut. Recycle only the original file.
            const auto index = FindItemIndexByKey(entry.reference);
            if (index >= items_.size() || IsProtectedDesktopIcon(items_[index]) ||
                items_[index].parsingName != source.filePath || !std::filesystem::path(source.filePath).is_absolute())
                return DROPEFFECT_NONE;
            files.entries.push_back({.desktopKey = source.desktopKey, .filePath = source.filePath,
                .dockReference = source.dockReference, .fromDock = true});
        }
        const bool queued = !files.entries.empty() && QueueShellFileOperation(
            snowdesktop::CreateRecycleBinDeleteRequest(files.FilePaths()),
            [this, files](bool succeeded) {
                if (succeeded)
                {
                    // Drag ownership prevents snapshotting at enqueue time. Resolve
                    // slots again after confirmation, before removing any siblings.
                    for (size_t i = 0; i < dockEntries_.size(); ++i)
                    {
                        const auto& entry = dockEntries_[i];
                        if (entry.type != DockEntryType::DesktopItem ||
                            std::none_of(files.entries.begin(), files.entries.end(), [&](const auto& source) {
                                return !source.dockReference.empty() &&
                                    PathsEqualInsensitive(entry.reference, source.dockReference);
                            })) continue;
                        for (const auto& container : containers_)
                            if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                                dock->PrepareEntryRemoval(i);
                    }
                    CompleteDockFileMove(files, files.FilePaths());
                    EnsureUiAnimationFrame();
                }
                else RequestShellRefresh();
                CheckRecycleBinStatus();
            });
        if (!queued && !files.entries.empty()) return DROPEFFECT_NONE;
        const bool removed = !pins.empty() && RemoveDockDragOutItems(pins);
        if (removed) LayoutItems();
        return queued || removed ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
    }
    bool explicitFolder = IsOpenDockFolderPopupDropTarget(dragSession_.TargetContainer(), item);
    if (auto* dock = dynamic_cast<DockEntryItem*>(item))
    {
        const auto index = dock->GetEntryIndex();
        explicitFolder = index < dockEntries_.size() && IsFolderDockEntry(dockEntries_[index]);
        if (IsLogicalDockEntryType(dock->GetEntryType()))
        {
            selectResults = sources.dropSelectionRevision.has_value();
            const auto receipt = DropItemsIntoDockCollection(drop, dock);
            if (receipt.action)
            {
                LayoutItems();
                if (refreshPopup && dockFolderPopupOpen_) RefreshDockFolderPopup();
            }
            return receipt.Effect();
        }
    }

    const auto* libraryItem = dynamic_cast<const snowdesktop::LibraryLocationDropItem*>(item);
    const auto libraryDrop = libraryItem ? std::optional(libraryItem->Drop()) : std::nullopt;
    const auto originalPath = item->GetPath();
    const auto* searchView = dynamic_cast<const ScrollingItemWidget*>(dragSession_.TargetContainer());
    const bool searching = searchView && searchView->IsSearchActive();
    const auto targetPath = searching ? SearchDropHandoffPath(originalPath) : ResolveFileHandoffPath(originalPath);
    if (!targetPath) return DROPEFFECT_NONE;
    const auto paths = sources.FilePaths();
    if (libraryDrop && snowdesktop::default_file_drop_action::Requested(keys, allowed))
        keys |= snowdesktop::ole_drag_rules::ModifiersForDropEffect(
            snowdesktop::default_file_drop_action::Preferred(paths, *targetPath).value_or(DROPEFFECT_COPY));
    else if (!libraryDrop && explicitFolder &&
        (keys & (MK_CONTROL | MK_ALT | MK_SHIFT)) == 0 && (allowed & DROPEFFECT_MOVE))
        keys |= MK_SHIFT;
    const DWORD selected = ChooseDropEffect(keys, allowed);
    if (!selected) return DROPEFFECT_NONE;
    const auto refreshFolder = [this, refreshPopup, libraryDrop](bool succeeded) {
        if (!succeeded) return;
        if (libraryDrop) RequestFolderRefresh({libraryDrop->directory});
        else if (refreshPopup && dockFolderPopupOpen_) RefreshDockFolderPopup();
    };
    const auto finished = [this, refreshFolder](bool succeeded) {
        if (succeeded) RequestShellRefresh();
        refreshFolder(succeeded);
    };
    const DWORD attributes = targetPath->empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(targetPath->c_str());
    if (!paths.empty() && attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        const auto action = DropActionFromClipboardEffect(selected);
        if (auto* view = !libraryDrop && sources.dropSelectionRevision
            ? FindFolderDropSelectionTarget(*targetPath) : nullptr)
        {
            DropPreviewList preview;
            preview.targetKind = DropTargetKind::FolderMapping;
            preview.targetWidget = view;
            preview.fileBacked = true;
            preview.action = action;
            preview.insertIndex = view->folderEntries.size();
            if (ExecuteFileBackedDropPlan(sources, preview))
            {
                selectResults = true;
                return selected;
            }
        }
        else if (MaterializeFilesToFolder(sources, *targetPath, action, finished)) return selected;
    }

    ClientToScreen(hwnd_, &point);
    const POINTL screen{point.x, point.y};
    if (!paths.empty() && paths.size() == sources.entries.size() && !targetPath->empty() &&
        QueueShellDrop(paths, *targetPath, keys, screen, allowed, refreshFolder, recycle))
        return selected;

    // A namespace item or a rejected queue submission needs the synchronous Shell protocol.
    ComPtr<IDropTarget> target;
    if (auto* icon = dynamic_cast<DesktopIcon*>(item))
    {
        const auto* model = icon->GetDesktopItem();
        if (model && model->childPidl.get() && desktopFolder_)
        {
            PCUITEMID_CHILD child = reinterpret_cast<PCUITEMID_CHILD>(model->childPidl.get());
            desktopFolder_->GetUIObjectOf(hwnd_, 1, &child, IID_IDropTarget, nullptr,
                reinterpret_cast<void**>(target.GetAddressOf()));
        }
    }
    if (!target && !originalPath.empty())
    {
        ComPtr<IShellItem> shellItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(originalPath.c_str(), nullptr, IID_PPV_ARGS(&shellItem))))
            shellItem->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&target));
    }
    if (!target) return DROPEFFECT_NONE;
    auto data = CreateDataObjectForItems(items);
    if (!data) return DROPEFFECT_NONE;
    DwmFlush();
    DWORD effect = allowed;
    if (FAILED(target->DragEnter(data.Get(), keys, screen, &effect))) return DROPEFFECT_NONE;
    effect = allowed;
    if (FAILED(target->DragOver(keys, screen, &effect)) || !effect)
    {
        target->DragLeave();
        return DROPEFFECT_NONE;
    }
    effect = allowed;
    if (FAILED(target->Drop(data.Get(), keys, screen, &effect))) return DROPEFFECT_NONE;
    finished(true);
    return effect & allowed;
}
