#include "app/app.h"
#include "app/popup/categorized_popup_scope.h"
#include "layout/collection_popup_layout.h"
#include "layout/folder_preview_header_layout.h"
#include "layout/folder_self_drop_rules.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "core/drag_target_resolver.h"
#include "layout/popup_drag_rules.h"
#include "layout/page_navigation_rules.h"
#include "widget/runtime/widget_item_layout.h"
#include "core/drag_source_rebind.h"
#include "core/transient_drag_slot.h"
#include "drag_drop/default_file_drop_action.h"
#include "drag_drop/file_source_eligibility.h"
#include "drag_drop/library_location_drop.h"
#include "ui/input/private_pointer.h"
#include <cstring>
#include <map>
#include <tuple>

// Drag-target resolution, popup hit testing and page-navigation dwell.

std::optional<std::wstring> DesktopApp::SearchDropHandoffPath(const std::wstring& path)
{
    const auto [result, inserted] = searchDropHandoffPaths_.try_emplace(path);
    if (inserted) result->second = ResolveFileHandoffPath(path);
    return result->second;
}

bool DesktopApp::SearchDropReturnsToSource(const std::vector<std::wstring>& paths, const std::wstring& directory)
{
    using snowdesktop::folder_self_drop_rules::NormalizeFolderPath;
    const auto target = NormalizeFolderPath(directory);
    if (target.empty() || paths.empty()) return false;
    const auto identity = [&](const std::wstring& path) {
        const auto [result, inserted] = searchDropDirectoryIds_.try_emplace(NormalizeFolderPath(path));
        if (inserted) result->second = snowdesktop::default_file_drop_action::FileIdentity(path, false);
        return result->second;
    };
    for (const auto& path : paths)
    {
        const auto parent = std::filesystem::path(path).parent_path().wstring();
        if (parent.empty()) continue;
        if (NormalizeFolderPath(parent) == target) return true;
        const auto destinationId = identity(directory);
        if (!destinationId) continue;
        const auto parentId = identity(parent);
        if (parentId && parentId->VolumeSerialNumber == destinationId->VolumeSerialNumber &&
            std::memcmp(parentId->FileId.Identifier, destinationId->FileId.Identifier,
                sizeof(destinationId->FileId.Identifier)) == 0)
            return true;
    }
    return false;
}

void DesktopApp::ResolveCurrentDragTargetAt(POINT clientPoint, bool committing)
{
    if (dockRunningDrag_ && dragSession_.IsActive())
    {
        UpdateDockRunningDrag(clientPoint);
        return;
    }
    if (HitTestLuaFileDropTarget(clientPoint) < widgets_.size())
    {
        ResetDockHandoffDwell();
        dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
        return;
    }
    if (!dragSession_.IsActive()) return;

    if (committing)
    {
        // Pointer movement reuses the resolution for this drag. At release,
        // revalidate shortcuts and aliases before hiding any source items.
        searchDropHandoffPaths_.clear();
        searchDropDirectoryIds_.clear();
    }
    dragSession_.UpdatePoint(clientPoint);

    const auto& sources = dragSession_.SourceList();
    // Explorer-provided system icons use the same targets as the shared grid.
    const bool external = dragDropController_.IsExternalDragActive() && !sources.hasDesktopIcons;
    const bool dockLayoutDrag = std::any_of(sources.entries.begin(), sources.entries.end(),
        [](const auto& source) { return source.fromDock && IsDockLayoutEntry(source.dockEntryType); });
    if (dockLayoutDrag)
    {
        auto* dock = GetDockContainerAtPoint(clientPoint);
        Slot* slot = nullptr;
        auto region = dock ? dock->HitTestDrag(clientPoint, slot) : HitRegion::None;
        if (dock) region = dock->ResolveFreeOrderPreviewTarget(clientPoint, slot, region);
        dragSession_.UpdateTarget(region == HitRegion::None ? nullptr : dock, slot, region);
        return;
    }
    const bool suppressDesktopWidgetTargets = !external && SuppressDesktopWidgetDragTargets();
    bool popupHit = false;
    const auto resolve = [&]() -> DragTargetResolution {
        DragTargetResolution target;
        popupHit = !suppressDesktopWidgetTargets &&
            (external || !(sources.hasCollectionGroupEntries || sources.hasFileGroupEntries) || GetGroupPopupView()) &&
            HitTestPopupForDrag(clientPoint, target.container, target.slot, target.region, committing);
        if (popupHit) return target;

        const auto visible = [&](const Container& candidate) {
            if (NativeStorageActive())
            {
                if (dynamic_cast<const DesktopGrid*>(&candidate)) return false;
                if (const auto* view = dynamic_cast<const WidgetContainer*>(&candidate))
                    return view->GetWidgetData() && view->GetWidgetData()->IsProjectedStorage();
            }
            return !desktopIconsHidden_ || IsRetainedContainer(&candidate);
        };
        if (external) return dragDropController_.ResolveExternalTarget(containers_, clientPoint, visible);
        return dragDropController_.ResolveInternalTarget(containers_, clientPoint, [&](const Container& candidate) {
            return visible(candidate) && (!suppressDesktopWidgetTargets ||
                (!dynamic_cast<const DesktopGrid*>(&candidate) && !dynamic_cast<const WidgetContainer*>(&candidate)));
        });
    };
    auto target = resolve();

    if (!external && snowdesktop::file_source_eligibility::ContainsProtectedDesktopIcons(sources) &&
        snowdesktop::file_source_eligibility::ForPhysicalFolder(sources).Empty())
    {
        auto* widget = dynamic_cast<WidgetContainer*>(target.container);
        const DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
        if (auto* group = dynamic_cast<FileGroup*>(widget))
        {
            auto id = group->SourceIdAtPoint(clientPoint);
            if (id.empty() && group->IsGroupSearchActive() && target.slot)
                if (auto* source = group->GetSourceContainerForItem(target.slot->GetItem()))
                    if (auto* sourceData = source->GetWidgetData()) id = sourceData->id;
            if (id.empty()) id = group->GetActiveSourceId();
            const auto index = FindWidgetIndexById(id);
            data = index < widgets_.size() ? &widgets_[index] : nullptr;
        }
        if (data && data->type == DesktopWidgetType::FolderMapping)
        {
            target.slot = nullptr;
            target.region = HitRegion::Blocked;
        }
    }

    const auto revealAll = [&] {
        if (target.region != HitRegion::Empty && target.region != HitRegion::SortBefore &&
            target.region != HitRegion::SortAfter) return false;
        auto* view = dynamic_cast<ScrollingItemWidget*>(target.container);
        if (!view || view->IsSearchActive()) return false;
        auto* group = dynamic_cast<FileGroup*>(view);
        auto* source = group ? group->GetActiveSourceContainer() : view;
        const auto* data = source ? source->GetWidgetData() : nullptr;
        if (!data || !data->showFileCategories || data->activeCategoryId == L"all" ||
            (data->type != DesktopWidgetType::FileCategories && data->type != DesktopWidgetType::FolderMapping))
            return false;
        if (popupHit && !group)
        {
            // The popup hit test already limits placement to its item viewport.
            if (GetCategorizedPopupView() != view) return false;
        }
        else
        {
            if (view->IsSingleCellDesktopPoint(clientPoint)) return false;
            const RECT viewport = view->GetContentViewportRect();
            if (clientPoint.y < viewport.top || clientPoint.y >= viewport.bottom) return false;
        }
        if (external)
        {
            const auto& summary = dragDropController_.ExternalSummary();
            if (!DragTargetResolver::AcceptsExternal(*view, static_cast<size_t>(std::max(1, summary.fileCount))) ||
                (data->type == DesktopWidgetType::FolderMapping &&
                 IsSelfContainedFolderDrop(externalFileDropPaths_, data->sourceFolderPath)))
                return false;
            return view->RevealAllForMemberDrop(sources, true);
        }

        const auto plan = BuildDropPreviewList(sources, view, target.slot, target.region,
            DropActionToMods(dragSession_.Action()), clientPoint);
        return !plan.Empty() && plan.targetContainer == source &&
            view->RevealAllForMemberDrop(sources, plan.fileBacked);
    };
    if (revealAll())
    {
        const auto* switched = target.container;
        dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
        if (popupHit)
        {
            popupScrollOffset_ = 0;
            InvalidateCollectionPopupContent();
            RefreshOpenCollectionPopupGeometry();
        }
        InvalidateDragStaticScene();
        RequestLayoutSave();
        InvalidateRect(hwnd_, nullptr, FALSE);
        target = resolve();
        if (target.container == switched && target.region == HitRegion::Handoff && target.slot)
            dragSession_.KeepPlacementAfterViewChange(target.container, target.slot->GetBounds());
    }

    if (auto* dock = dynamic_cast<DockContainer*>(target.container))
        target.region = dock->ResolveFreeOrderPreviewTarget(clientPoint, target.slot, target.region);
    else
        ResetDockHandoffDwell();
    const auto* searchView = dynamic_cast<const ScrollingItemWidget*>(target.container);
    const bool searching = searchView && searchView->IsSearchActive();
    if (!searching && target.region == HitRegion::Handoff && target.slot &&
        dragSession_.KeepsPlacementAfterViewChange(target.container))
    {
        const RECT bounds = target.slot->GetBounds();
        const auto* popup = popupHit ? GetOpenPopupWidget() : nullptr;
        const bool vertical = popup && !IsGroupWidgetType(popup->type)
            ? UsesCollectionPopupList(*popup) && GetCollectionPopupColumnCount(GetCollectionPopupRect(*popup)) == 1
            : target.container->GetInsertionStyle() == BarStyle::HBar;
        target.region = snowdesktop::popup_drag_rules::IsAfterInsertionMidpoint(bounds, clientPoint, vertical)
            ? HitRegion::SortAfter : HitRegion::SortBefore;
    }
    if (searching)
    {
        const auto role = target.slot ? target.slot->GetFeedbackIdentity().role : SlotFeedbackRole::None;
        const bool groupTab = role == SlotFeedbackRole::FileGroupSourceTab || role == SlotFeedbackRole::CollectionGroupTab;
        const bool placement = target.region == HitRegion::SortBefore || target.region == HitRegion::SortAfter ||
            target.region == HitRegion::Empty;
        bool blocked = placement && !groupTab;
        if (target.region == HitRegion::Handoff || (placement && groupTab))
        {
            const auto paths = external ? externalFileDropPaths_ : sources.FilePaths();
            if (target.region == HitRegion::Handoff)
            {
                if (const auto* item = target.slot ? target.slot->GetItem() : nullptr)
                {
                    const auto path = SearchDropHandoffPath(item->GetPath());
                    blocked = !path || SearchDropReturnsToSource(paths, *path);
                }
            }
            else if (!paths.empty())
            {
                auto* view = static_cast<WidgetContainer*>(target.container);
                const auto destination = view->ResolveMemberDestination(target.slot, target.region, clientPoint);
                if (const auto* model = destination.model)
                {
                    if (model->type == DesktopWidgetType::FolderMapping)
                        blocked = SearchDropReturnsToSource(paths, model->sourceFolderPath);
                    else
                        blocked = std::ranges::all_of(paths, [&](const auto& path) {
                            const size_t index = FindItemIndexByKey(path);
                            const auto& key = index < items_.size() ? items_[index].layoutKey : path;
                            return std::ranges::any_of(model->itemKeys,
                                [&](const auto& existing) { return PathsEqualInsensitive(existing, key); });
                        });
                }
            }
        }
        if (blocked)
        {
            target.slot = nullptr;
            target.region = HitRegion::Blocked;
        }
    }
    // Date groups own their order. Keep member feedback consistent with the
    // release plan without suppressing folder handoffs or real file moves.
    if (!external && !searching && searchView && dragSession_.Action() == DropAction::Move &&
        (target.region == HitRegion::SortBefore || target.region == HitRegion::SortAfter ||
         target.region == HitRegion::Empty))
    {
        const auto* content = searchView->GetContentViewData();
        if (content && content->dateHeaders)
        {
            const auto plan = BuildDropPreviewList(sources, target.container, target.slot, target.region,
                DropActionToMods(dragSession_.Action()), clientPoint);
            if (plan.targetWidget && plan.targetWidget->dateHeaders && plan.Empty())
            {
                target.slot = nullptr;
                target.region = HitRegion::Blocked;
            }
        }
    }
    if (committing && target.region == HitRegion::Handoff && target.slot)
        if (const auto* tab = dynamic_cast<const snowdesktop::LibraryLocationDropItem*>(target.slot->GetItem());
            tab && !tab->IsCurrent())
        {
            target.slot = nullptr;
            target.region = HitRegion::Blocked;
        }
    float itemPad = 0.f;
    if (popupHit && target.slot &&
        (target.region == HitRegion::SortBefore || target.region == HitRegion::SortAfter))
    {
        const auto role = target.slot->GetFeedbackIdentity().role;
        if (role == SlotFeedbackRole::None || role == SlotFeedbackRole::FileGroupHosted)
            if (auto* group = GetGroupPopupView(); group && group == target.container)
                itemPad = group->GetDropInsertionPad(target.slot, target.region);
    }
    dragSession_.UpdateTarget(target.container, target.slot, target.region, itemPad);
    // Keep the projected directory alive for a released file placement. A
    // tab handoff selects its captured location when the release is accepted.
    if (committing && target.region != HitRegion::None && target.region != HitRegion::Blocked &&
        !(target.slot && dynamic_cast<const snowdesktop::LibraryLocationDropItem*>(target.slot->GetItem())))
    {
        if (auto* mapping = dynamic_cast<FolderMapping*>(target.container)) mapping->KeepLibraryLocationAfterDrag();
        else if (auto* group = dynamic_cast<FileGroup*>(target.container); group && group->SourceIdAtPoint(clientPoint).empty())
            group->WithHostedLibraryView([](FolderMapping& view) {
                view.KeepLibraryLocationAfterDrag();
                return true;
            });
    }
}

void DesktopApp::RefreshDragTargetAt(POINT clientPoint, int mods)
{
    if (!dragSession_.IsActive()) return;

    if (!dragDropController_.IsExternalDragActive())
        dragSession_.UpdateActionFromMods(mods);
    ResolveCurrentDragTargetAt(clientPoint);

    if (!UpdateWidgetPairDragHint(clientPoint, mods))
        ShowDragHintWindow(clientPoint, GetCurrentDragTargetHint(mods));
    // A stationary OLE drag also refreshes here as the folder listing
    // arrives. No Dock marker changes while the popup owns the pointer.
    if (floatingDockHoverTargetOwner_ || !folderPreviewDragDwell_.requested ||
        !IsCollectionPopupHostedByFloatingWindow() || !IsPointOccludedByOpenPopup(clientPoint) ||
        dynamic_cast<const DockContainer*>(dragSession_.TargetContainer()))
        InvalidateFloatingDockWindow(true);
}

std::wstring DesktopApp::GetCurrentDragTargetHint(
    int mods, std::optional<DWORD> negotiatedEffect) const
{
    const auto* target = dragSession_.TargetContainer();
    const auto region = dragSession_.TargetRegion();
    if (!target || region == HitRegion::None || region == HitRegion::Blocked) return {};
    if (dragDropController_.IsExternalDragActive() &&
        dragDropController_.ExternalSummary().applicationShortcut && dynamic_cast<const DockContainer*>(target) &&
        region != HitRegion::Handoff)
        return _LW(!externalFileDropPaths_.empty()
            ? "core.dock.release_dock_map_full" : "app.dock.pin_move_to_dock");
    auto* slot = dragSession_.TargetSlot();
    if (const auto* dock = dynamic_cast<const DockContainer*>(target); dock && region != HitRegion::Handoff)
    {
        const auto& sources = dragSession_.SourceList();
        const bool nativeDesktopFiles = dragDropController_.IsExternalDragActive() && !externalOwnedContent_ &&
            (AreDesktopContentPaths(externalFileDropPaths_) || (!customDesktopVisible_ && externalFileDropPaths_.empty()));
        const bool softwareDesktopFiles = !dragDropController_.IsExternalDragActive() &&
            sources.origin == (containers_.empty() ? nullptr : containers_.front().get()) && AreDesktopContentPaths(sources.FilePaths());
        if (!generalSettings_.UsesContentStorage() && (nativeDesktopFiles || softwareDesktopFiles))
        {
            auto hint = dock->GetDragHint(slot, region, dragSession_.Items(), dragSession_.Source(), mods);
            if (!hint.empty()) hint += L" · ";
            return hint + _LW("settings.desktopContentStorage.dragInNotice");
        }
        if (generalSettings_.UsesContentStorage() && !externalOwnedContent_ &&
            (nativeDesktopFiles || softwareDesktopFiles || dragDropController_.IsExternalDragActive()))
        {
            const auto effect = negotiatedEffect.value_or(DropEffectFromAction(DropActionFromMods(mods)));
            if (effect == DROPEFFECT_MOVE) return _LW("settings.desktopContentStorage.moveIntoDock");
            if (effect == DROPEFFECT_COPY) return _LW("settings.desktopContentStorage.copyIntoDock");
            if (effect == DROPEFFECT_LINK) return _LW("settings.desktopContentStorage.linkIntoDock");
        }
    }
    if (region == HitRegion::Handoff)
    {
        const auto* item = slot ? slot->GetItem() : nullptr;
        const bool desktopTarget = dynamic_cast<const DesktopGrid*>(target) != nullptr;
        if (!item && desktopTarget)
            item = HitTestIcon(dragSession_.CurrentPoint());
        const DesktopItem* desktop = nullptr;
        bool directory = false;
        if (const auto* icon = dynamic_cast<const DesktopIcon*>(item))
            desktop = icon->GetDesktopItem();
        else if (const auto* frequent = dynamic_cast<const DockFrequentItem*>(item))
        {
            const auto index = frequent->GetItemIndex();
            if (index < items_.size()) desktop = &items_[index];
        }
        else if (const auto* folderIcon = dynamic_cast<const FolderEntryIcon*>(item))
        {
            if (const auto* entry = folderIcon->GetFolderEntry())
                directory = entry->isDirectory || entry->shortcutTarget.directory;
        }
        else if (const auto* dockItem = dynamic_cast<const DockEntryItem*>(item))
        {
            const auto index = dockItem->GetEntryIndex();
            if (index < dockEntries_.size())
                directory = ResolveDockFolderTarget(dockEntries_[index]).available;
        }
        else if (folderPreview_ && slot == popupDragTarget_.Get())
            directory = dynamic_cast<const ExternalFileItem*>(item) != nullptr;

        const bool canCopyLargeIconSettings = desktopTarget && desktop && !rightButtonItemDrag_ &&
            (mods & (MK_SHIFT | MK_ALT)) == 0 &&
            FindLargeIconSettingsDragSource(dragSession_.SourceList(), *desktop);
        if (canCopyLargeIconSettings && (mods & MK_CONTROL))
            return _LFW("core.drag.release_copy_large_icon_settings", desktop->name);
        const auto withSettingsHint = [canCopyLargeIconSettings](std::wstring hint) {
            return canCopyLargeIconSettings && !hint.empty()
                ? _LFW("core.drag.with_large_icon_settings_hint", hint) : hint;
        };
        if (desktop && desktop->desktopIconClsid.empty())
        {
            // Filesystem enumeration records a timestamp for both types and
            // a size only for files. Link metadata identifies directory links.
            directory = desktop->shortcutTarget.directory ||
                (desktop->modifiedTime.has_value() && !desktop->fileSize.has_value());
        }
        if (directory)
        {
            DWORD effect = negotiatedEffect.value_or(DROPEFFECT_NONE);
            if (!negotiatedEffect)
            {
                const DWORD allowed = dragDropController_.IsExternalDragActive()
                    ? dragDropController_.ExternalSummary().allowedEffects
                    : DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
                effect = dragDropController_.IsExternalDragActive() && externalOwnedContent_
                    ? allowed & DROPEFFECT_COPY
                    : ChooseDropEffect(static_cast<DWORD>(mods), allowed);
            }
            auto name = item->GetTitle();
            if (name.empty()) name = item->GetPath();
            switch (effect)
            {
            case DROPEFFECT_MOVE: return withSettingsHint(_LFW("core.drag.move_into_folder", name));
            case DROPEFFECT_COPY: return withSettingsHint(_LFW("core.drag.copy_into_folder", name));
            case DROPEFFECT_LINK: return withSettingsHint(_LFW("core.drag.link_in_folder", name));
            default: return {};
            }
        }
        return withSettingsHint(target->GetDragHint(slot, region, dragSession_.Items(), dragSession_.Source(), mods));
    }
    return target->GetDragHint(slot, region, dragSession_.Items(), dragSession_.Source(), mods);
}

/**
 * @brief 在重建容器后重新绑定拖拽源
 * @note 用于在容器重建后恢复拖拽会话的源引用
 */
void DesktopApp::RebindDragSourceAfterRebuild()
{
    if (!dragSession_.IsActive()) return;

    Container* source = nullptr;
    FileGroup* sourceFileGroup = nullptr;
    const DragSourceList& oldSourceList = dragSession_.SourceList();
    // External OLE drags do not have an internal source. Keep the session active
    // with empty source bindings; the next DragOver will rebuild its target.
    if (oldSourceList.Empty()) return;

    if (oldSourceList.hasSearchResults || !oldSourceList.librarySourceFolder.empty())
    {
        DragSourceList rebound = oldSourceList;
        if (dockFolderPopupOpen_ && dockFolderPopupContainer_ &&
            dockFolderPopupWidget_.id == oldSourceList.retainedViewId)
            source = dockFolderPopupContainer_.get();
        for (const auto& container : containers_)
            if (auto* widget = dynamic_cast<WidgetContainer*>(container.get()); !source && widget &&
                widget->GetWidgetData()->id == oldSourceList.retainedViewId) { source = widget; break; }
        if (!source) { EndDragSession(); return; }
        std::vector<Item*> retained;
        for (auto& entry : rebound.entries)
        {
            if (!entry.retainedItem) { EndDragSession(); return; }
            entry.item = entry.retainedItem.get();
            if (!entry.desktopKey.empty()) entry.desktopIndex = FindItemIndexByKey(entry.desktopKey);
            retained.push_back(entry.item);
        }
        const auto* group = dynamic_cast<const FileGroup*>(source);
        rebound.BindRuntimeOrigin(group && !oldSourceList.librarySourceFolder.empty()
            ? group->GetSourceContainerById(oldSourceList.originWidgetId) : source);
        dragSession_.RebindSource(source, std::move(retained), std::move(rebound));
        return;
    }

    if (oldSourceList.SourceSurfaceKind() ==
        snowdesktop::slot_contract::SlotSurfaceKind::Dock)
    {
        // All monitor Docks share the same entries. Prefer the source display,
        // not the display currently under the pointer after a cross-screen drag.
        const GridPage* sourcePage = GridPageFromPoint(
            { dragGroupOriginX_, dragGroupOriginY_ });
        DockContainer* dock = nullptr;
        for (auto& container : containers_)
        {
            auto* candidate = dynamic_cast<DockContainer*>(container.get());
            if (!candidate) continue;
            if (!dock) dock = candidate;
            const RECT bounds = candidate->GetBounds();
            const GridPage* page = GridPageFromPoint(
                { bounds.left, bounds.top });
            if (sourcePage && page && page->monitorId == sourcePage->monitorId)
            {
                dock = candidate;
                break;
            }
        }
        auto reboundItems = snowdesktop::drag_source_rebind::
            ResolveRecordedDockItems(oldSourceList,
                [&](const DragSourceEntry& entry) -> Item* {
                    if (!dock) return nullptr;
                    for (const auto& slot : dock->GetSlots())
                    {
                        auto* item = slot->GetItem();
                        auto* dockItem = dynamic_cast<DockEntryItem*>(item);
                        if (dockItem && !entry.dockReference.empty() &&
                            dockItem->GetReference() == entry.dockReference &&
                            dockItem->GetEntryType() == entry.dockEntryType)
                            return item;
                        auto* frequent = dynamic_cast<DockFrequentItem*>(item);
                        if (frequent && entry.dockReference.empty() && !entry.desktopKey.empty() &&
                            frequent->GetItemIndex() == FindItemIndexByKey(entry.desktopKey))
                            return item;
                    }
                    return nullptr;
                });
        if (reboundItems.empty())
        {
            EndDragSession();
            return;
        }
        DragSourceList reboundList = oldSourceList;
        reboundList.BindRuntimeOrigin(dock);
        for (size_t i = 0; i < reboundItems.size(); ++i)
        {
            reboundList.entries[i].item = reboundItems[i];
            if (!reboundList.entries[i].desktopKey.empty())
                reboundList.entries[i].desktopIndex = FindItemIndexByKey(reboundList.entries[i].desktopKey);
        }
        dragSession_.RebindSource(dock, std::move(reboundItems),
            std::move(reboundList));
        return;
    }

    if (oldSourceList.hasOriginWidget)
    {
        for (auto& c : containers_)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(c.get());
            DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
            if (data && data->id == oldSourceList.originWidgetId)
            {
                source = widget;
                break;
            }
        }
        const size_t fileGroupIndex =
            FindFileGroupIndexForChild(
                oldSourceList.originWidgetId);
        if (fileGroupIndex < widgets_.size())
        {
            for (auto& c : containers_)
            {
                auto* group =
                    dynamic_cast<FileGroup*>(c.get());
                if (group &&
                    group->GetWidgetData() ==
                        &widgets_[fileGroupIndex])
                {
                    source = group->
                        GetSourceContainerById(
                            oldSourceList.originWidgetId);
                    sourceFileGroup = group;
                    break;
                }
            }
        }
    }
    else
    {
        source = GetDesktopGrid();
    }

    if (!source)
    {
        EndDragSession();
        return;
    }

    std::vector<Item*> reboundItems =
        sourceFileGroup
            ? sourceFileGroup->
                GetHostedSelectedItemsForSource(
                    oldSourceList.originWidgetId)
            : source->GetSelectedItems();
    if (oldSourceList.HasDesktopWidgetIcons())
    {
        reboundItems.clear();
        for (const auto& entry : oldSourceList.entries)
        {
            Item* item = nullptr;
            if (entry.desktopWidgetIcon)
            {
                for (const auto& container : containers_)
                {
                    auto* widget = dynamic_cast<WidgetContainer*>(container.get());
                    if (widget && widget->GetWidgetData() &&
                        widget->GetWidgetData()->id == entry.widgetId)
                    {
                        item = widget;
                        break;
                    }
                }
            }
            else for (const auto& object : items_oo_)
            {
                auto* icon = dynamic_cast<DesktopIcon*>(object.get());
                if (icon && icon->GetDesktopItem() &&
                    PathsEqualInsensitive(icon->GetDesktopItem()->layoutKey, entry.desktopKey))
                {
                    item = icon;
                    break;
                }
            }
            if (!item)
            {
                EndDragSession();
                return;
            }
            reboundItems.push_back(item);
        }
    }

    // When the page turn replaces the page on the same physical monitor,
    // the source widget is rebuilt after its model bounds become empty.  A
    // Collection/FolderMapping normally materializes drag items from visible
    // slots, so there are no selected runtime wrappers to rebind even though
    // the stable source entries still identify the exact members that began
    // the drag.  Recreate only those recorded members; do not broaden the drag
    // to other selected items that happened to be hidden at drag start.
    auto* widgetSource =
        dynamic_cast<WidgetContainer*>(source);
    reboundItems = snowdesktop::drag_source_rebind::
        ResolveItemsAfterRebuild(
            std::move(reboundItems),
            oldSourceList,
            [&](size_t memberIndex) -> Item* {
                return widgetSource
                    ? widgetSource->
                        GetMemberItem(memberIndex)
                    : nullptr;
            });
    // Selection can change while a menu or reload pumps messages. It is a UI
    // state, not a new drag payload. Resolve only the recorded identities, in
    // their original order, and never substitute a newly selected member.
    const auto identity = [](const DragSourceEntry& entry) {
        return std::tuple{entry.kind, entry.fromDock, entry.desktopWidgetIcon,
            entry.protectedDesktopIcon, entry.widgetType, entry.dockEntryType,
            entry.widgetId, ToUpperInvariant(entry.desktopKey),
            ToUpperInvariant(entry.filePath), ToUpperInvariant(entry.dockReference)};
    };
    using Identity = decltype(identity(oldSourceList.entries.front()));
    // A hosted drag starts on the group. BuildDragSourceList needs that view
    // to record each child's ID, while its logical origin remains the child.
    Container* sourceView = sourceFileGroup && !oldSourceList.entries.front().widgetId.empty()
        ? sourceFileGroup : source;
    const auto resolveRecorded = [&](const std::vector<Item*>& candidates) {
        std::vector<Item*> resolved;
        const auto current = BuildDragSourceList(candidates, sourceView);
        if (current.SourceSurfaceKind() != oldSourceList.SourceSurfaceKind() ||
            current.hasOriginWidget != oldSourceList.hasOriginWidget ||
            (current.hasOriginWidget && (current.originWidgetId != oldSourceList.originWidgetId ||
                current.originWidgetType != oldSourceList.originWidgetType))) return resolved;
        std::map<Identity, Item*> live;
        for (const auto& entry : current.entries)
            if (entry.item && (!entry.desktopKey.empty() || !entry.filePath.empty() ||
                    !entry.widgetId.empty() || !entry.dockReference.empty()))
                live.emplace(identity(entry), entry.item);
        std::unordered_set<Item*> used;
        for (const auto& entry : oldSourceList.entries)
        {
            const auto found = live.find(identity(entry));
            if (found == live.end() || !used.insert(found->second).second) return std::vector<Item*>{};
            resolved.push_back(found->second);
        }
        return resolved;
    };
    auto recordedItems = resolveRecorded(reboundItems);
    if (recordedItems.empty() && oldSourceList.hasDesktopIcons)
    {
        // Filtered views use display indices, not indices in the backing model.
        // A page turn can leave the view without any materialized slots.
        const std::vector<std::wstring>* keys = nullptr;
        if (auto* categories = dynamic_cast<FileCategories*>(source))
            keys = &categories->GetSearchResultKeys();
        else if (auto* group = dynamic_cast<CollectionGroup*>(source))
            keys = &group->GetVisibleItemKeys();
        if (keys)
        {
            std::vector<size_t> indices;
            for (const auto& entry : oldSourceList.entries)
            {
                const auto it = std::ranges::find_if(*keys, [&](const auto& key) {
                    return PathsEqualInsensitive(key, entry.desktopKey);
                });
                if (it == keys->end()) break;
                indices.push_back(static_cast<size_t>(it - keys->begin()));
            }
            if (indices.size() == oldSourceList.entries.size())
            {
                std::vector<Item*> members;
                for (const auto index : indices)
                    if (auto* item = widgetSource->GetMemberItem(index)) members.push_back(item);
                recordedItems = resolveRecorded(members);
            }
        }
    }
    if (recordedItems.empty())
    {
        // An original member may no longer be highlighted but still be a live
        // member of the same source view. Query its current wrappers without
        // changing selection. Do not retain selected-wrapper pointers across
        // the lazy slot build, which may replace their cache.
        std::vector<Item*> visible;
        std::unordered_set<Item*> added;
        for (const auto& slot : source->GetSlots())
            if (auto* item = slot->GetItem(); item && added.insert(item).second) visible.push_back(item);
        for (const auto& object : items_oo_)
            if (object->GetContainer() == source && added.insert(object.get()).second) visible.push_back(object.get());
        recordedItems = resolveRecorded(visible);
    }
    if (recordedItems.empty())
    {
        EndDragSession();
        return;
    }
    DragSourceList reboundList = BuildDragSourceList(recordedItems, sourceView);
    for (size_t i = 0; i < reboundList.entries.size(); ++i)
        reboundList.entries[i].sourceIndex = oldSourceList.entries[i].sourceIndex;
    dragSession_.RebindSource(sourceView, std::move(recordedItems), std::move(reboundList));
}

/**
 * @brief 拖拽时优先检查集合弹窗命中（弹窗遮挡的容器不应被穿透命中）。
 * @param client 客户端坐标
 * @param[out] targetContainer 命中的容器
 * @param[out] targetSlot 命中的槽位
 * @param[out] targetRegion 命中的区域
 * @return 命中弹窗返回 true，否则 false
 */
bool DesktopApp::HitTestPopupForDrag(POINT client,
    Container*& targetContainer, Slot*& targetSlot, HitRegion& targetRegion, bool committing)
{
    if (!inactiveInlineFolderPreviews_.empty() && !IsPointOccludedByOpenPopup(client) &&
        FindInactiveInlineFolderPreviewHostAtPoint(client))
    {
        const bool external = dragDropController_.IsExternalDragActive();
        const bool fileDrag = external ? externalLuaFileDropAvailable_ || externalOwnedContent_
            : std::any_of(dragSession_.SourceList().entries.begin(), dragSession_.SourceList().entries.end(),
                [](const auto& entry) { return !entry.filePath.empty(); });
        if (fileDrag && IsCollectionPopupHostedByFloatingWindow())
        {
            pendingCollectionPopupOpen_.reset();
            BeginCollectionPopupClose(false);
            // Resolve a native release and the OLE acceptance effect against
            // the inline view even when the closing animation still owns it.
            if ((committing || external) && IsCollectionPopupHostedByFloatingWindow())
                FinalizeCloseCollectionPopup();
        }
        ActivateInlineFolderPreviewAtPoint(client, true);
        if (!IsPointOccludedByOpenPopup(client))
        {
            // The inline preview's homepage is not a visible drop target.
            targetRegion = HitRegion::Blocked;
            return true;
        }
    }
    if (!IsCollectionPopupInteractive())
        return false;
    if (desktopIconsHidden_ && !IsOpenPopupRetained())
        return false;

    if (auto* group = GetGroupPopupView())
    {
        const RECT popup = GetCollectionPopupRect(*group->GetWidgetData());
        if (!PtInRect(&popup, client)) return false;
        const RECT frame = GetCategorizedPopupFrame(popup);
        group->SetPopupFrame(&frame);
        targetContainer = group;
        targetSlot = nullptr;
        if (!dragDropController_.IsExternalDragActive() &&
            !DragTargetResolver::AcceptsInternal(*group, dragSession_.SourceList()))
        {
            targetRegion = HitRegion::Blocked;
            return true;
        }
        targetRegion = group->HitTestDrag(client, targetSlot);
        return true;
    }

    if (dockFolderPopupOpen_ &&
        dockFolderPopupContainer_)
    {
        const RECT popup = GetCollectionPopupRect(
            dockFolderPopupWidget_);
        if (folderPreview_)
        {
            const auto* motion = GetCollectionPopupResizeTransition();
            const RECT panel = motion ? motion->Panel(popup) : popup;
            const auto navigation = GetFolderPreviewNavigationRow(panel);
            if (PtInRect(&navigation.breadcrumb, client))
            {
                targetContainer = dockFolderPopupContainer_.get();
                targetSlot = nullptr;
                targetRegion = HitRegion::Blocked;
                if (!dockFolderPopupAvailable_) return true;

                const bool external = dragDropController_.IsExternalDragActive();
                const auto sourcePaths = external ? externalFileDropPaths_ : dragSession_.SourceList().FilePaths();
                if (!external && sourcePaths.empty()) return true;
                for (const auto& crumb : GetFolderPreviewBreadcrumbs(panel))
                {
                    if (!PtInRect(&crumb.bounds, client)) continue;
                    if (crumb.path.empty())
                    {
                        if (crumb.hiddenParents.empty()) return true;
                        targetSlot = popupDragTarget_.BindPlacement(
                            targetContainer, crumb.bounds, 0, SlotFeedbackRole::Popup);
                        targetRegion = HitRegion::Handoff;
                        return true;
                    }
                    if (IsSelfContainedFolderDrop(sourcePaths, crumb.path)) return true;

                    // Each ancestor has a distinct path length within this
                    // view, including when overflow changes the visible list.
                    targetSlot = popupDragTarget_.BindHandoff(targetContainer, crumb.bounds,
                        crumb.path.size(), SlotFeedbackRole::Popup, &dockFolderPopupWidget_,
                        [&] { return std::make_unique<ExternalFileItem>(crumb.path); });
                    targetRegion = HitRegion::Handoff;
                    return true;
                }
                return true;
            }
        }
        if (!PtInRect(&popup, client))
            return false;

        targetContainer = dockFolderPopupContainer_.get();
        if (auto* hosted = GetHostedFolderMappingPopupView(popup);
            hosted && hosted->HitTestLibraryLocationDrop(client, targetSlot, targetRegion))
            return true;
        if (dockFolderPopupContainer_->IsSearchActive())
        {
            CategorizedPopupScope scope(dockFolderPopupContainer_.get(), GetCategorizedPopupFrame(popup));
            if (dockFolderPopupContainer_->HitTestSearchDrop(client, targetSlot, targetRegion))
                return true;
        }

        // 文件夹不能拖入自身弹窗：目标即源文件夹本身或其子目录，
        // 直接整窗标记 Blocked，避免递归复制进自己并清掉 Dock 引用。
        if (IsSelfContainedFolderDrop(
                dragSession_.SourceList().FilePaths(),
                dockFolderPopupWidget_.sourceFolderPath))
        {
            targetContainer =
                dockFolderPopupContainer_.get();
            targetSlot = nullptr;
            targetRegion = HitRegion::Blocked;
            return true;
        }

        const RECT content =
            GetCollectionPopupContentRect(popup);
        targetSlot = nullptr;
        targetRegion = HitRegion::None;
        // Side padding belongs to the nearest insertion edge. Keep headers,
        // controls and the bottom chrome outside the item viewport.
        if (client.y < content.top || client.y >= content.bottom)
            return true;

        const size_t visibleCount = GetPopupItemCount(dockFolderPopupWidget_);
        if (visibleCount == 0)
        {
            RECT virtualItem =
                GetCollectionPopupItemRect(
                    popup, 0);
            RECT visibleItem{};
            if (!IntersectRect(
                    &visibleItem,
                    &virtualItem,
                    &content))
                visibleItem = content;
            targetSlot = popupDragTarget_.BindPlacement(
                targetContainer,
                visibleItem, 0, SlotFeedbackRole::Popup);
            targetRegion =
                HitRegion::SortBefore;
            return true;
        }

        for (size_t i = 0; i < visibleCount; ++i)
        {
            RECT itemRect =
                GetCollectionPopupItemRect(popup, i);
            RECT clipped{};
            if (!IntersectRect(
                    &clipped, &itemRect, &content) ||
                (!HitTestCollectionPopupItem(popup, i, client) &&
                 !HitTestCollectionPopupHandoff(popup, i, client)))
                continue;

            FolderEntry& entry =
                dockFolderPopupWidget_.folderEntries[GetPopupFolderEntryIndex(dockFolderPopupWidget_, i)];
            if (snowdesktop::popup_drag_rules::
                    CanHandoffToItem(
                        true, entry.selected) &&
                HitTestCollectionPopupHandoff(popup, i, client))
            {
                targetSlot = popupDragTarget_.BindHandoff(
                    targetContainer,
                    snowdesktop::popup_drag_rules::
                        HandoffIndicatorBounds(itemRect),
                    i, SlotFeedbackRole::Popup,
                    &entry,
                    [&]() -> std::unique_ptr<Item> {
                        return std::make_unique<
                            FolderEntryIcon>(
                                &entry,
                                dockFolderPopupContainer_.get(),
                                this);
                    });
                targetRegion = HitRegion::Handoff;
                return true;
            }

            targetSlot = popupDragTarget_.BindPlacement(
                targetContainer,
                itemRect, i, SlotFeedbackRole::Popup);
            targetRegion =
                snowdesktop::popup_drag_rules::
                    IsAfterInsertionMidpoint(
                        itemRect, client,
                        ((UsesCollectionPopupList(dockFolderPopupWidget_) && GetCollectionPopupColumnCount(popup) == 1) || UsesCollectionPopupFan(dockFolderPopupWidget_)))
                ? HitRegion::SortAfter
                : HitRegion::SortBefore;
            if (UsesCollectionPopupFan(dockFolderPopupWidget_))
                targetRegion = snowdesktop::collection_popup_layout::FanIsAfterInsertion(
                    GetCollectionPopupFanItem(popup, i), client, CollectionPopupFanRootAbove())
                    ? HitRegion::SortAfter : HitRegion::SortBefore;
            return true;
        }

        long long bestDistanceSquared =
            std::numeric_limits<
                long long>::max();
        size_t nearestIndex = 0;
        RECT nearestBounds{};
        HitRegion nearestRegion =
            HitRegion::SortAfter;
        for (size_t i = 0;
            i < GetPopupItemCount(dockFolderPopupWidget_); ++i)
        {
            const RECT itemRect =
                GetCollectionPopupItemRect(
                    popup, i);
            RECT clipped{};
            if (!IntersectRect(
                    &clipped, &itemRect,
                    &content))
                continue;
            const HitRegion edgeRegions[] = {
                HitRegion::SortBefore,
                HitRegion::SortAfter,
            };
            for (size_t edge = 0;
                edge < 2; ++edge)
            {
                const bool after = edge != 0;
                const auto popupMetrics =
                    GetOpenCollectionPopupLayoutMetrics();
                const bool listLayout = UsesCollectionPopupList(dockFolderPopupWidget_);
                const long gutter = folderPreview_
                    ? static_cast<long>(std::ceil(GetFolderPreviewInsertionPad(popup, i, after)))
                    : listLayout
                    ? static_cast<long>(snowdesktop::widget_item_layout::InsertionBoundaryPad(
                        GetCollectionPopupItemRect(popup, 0), GetCollectionPopupItemRect(popup, 1),
                        GetCollectionPopupColumnCount(popup) > 1))
                    : UsesCollectionPopupFan(dockFolderPopupWidget_) ? popupMetrics.gapY / 2 : popupMetrics.gapX / 2;
                const long long distance = UsesCollectionPopupFan(dockFolderPopupWidget_)
                    ? snowdesktop::collection_popup_layout::FanInsertionDistanceSquared(
                        snowdesktop::collection_popup_layout::FanInsertionLine(
                            GetCollectionPopupFanItem(popup, i), popup, popupMetrics,
                            CollectionPopupFanRootAbove(), after), client)
                    : snowdesktop::popup_drag_rules::
                        InsertionEdgeDistanceSquared(
                            itemRect, clipped, client,
                            ((UsesCollectionPopupList(dockFolderPopupWidget_) && GetCollectionPopupColumnCount(popup) == 1) || UsesCollectionPopupFan(dockFolderPopupWidget_)),
                            after, gutter);
                if (distance >=
                    bestDistanceSquared)
                    continue;
                bestDistanceSquared =
                    distance;
                nearestIndex = i;
                nearestBounds = itemRect;
                nearestRegion =
                    edgeRegions[edge];
            }
        }
        if (bestDistanceSquared !=
            std::numeric_limits<
                long long>::max())
        {
            targetSlot = popupDragTarget_.BindPlacement(
                targetContainer,
                nearestBounds, nearestIndex,
                SlotFeedbackRole::Popup);
            targetRegion =
                nearestRegion;
        }
        return true;
    }

    if (popupWidgetIndex_ >= widgets_.size()) return false;

    RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
    if (!PtInRect(&popup, client)) return false;

    WidgetContainer* popupContainer = nullptr;
    for (auto& c : containers_)
    {
        popupContainer = dynamic_cast<WidgetContainer*>(c.get());
        if (popupContainer && popupContainer->GetWidgetData() == &widgets_[popupWidgetIndex_])
            break;
        popupContainer = nullptr;
    }
    if (!popupContainer) return false;

    std::vector<std::wstring> popupKeys = GetPopupItemKeys(widgets_[popupWidgetIndex_]);
    RECT content = GetCollectionPopupContentRect(popup);
    targetContainer = popupContainer;
    targetSlot = nullptr;
    targetRegion = HitRegion::None;
    if (!CanCurrentDragUseCollectionPopup())
    {
        // The popup is the foreground surface, so consume the hit without
        // exposing a placement slot or passing through to the Dock below it.
        targetRegion = HitRegion::Blocked;
        return true;
    }
    if (client.y < content.top || client.y >= content.bottom)
        return true;

    size_t slotIndex = 0;
    RECT slotBounds = content;
    HitRegion region = HitRegion::Empty;

    if (popupKeys.empty())
    {
        RECT virtualItem =
            GetCollectionPopupItemRect(
                popup, 0);
        RECT visibleItem{};
        if (!IntersectRect(
                &visibleItem,
                &virtualItem,
                &content))
            visibleItem = content;
        targetSlot = popupDragTarget_.BindPlacement(
            popupContainer,
            visibleItem, 0, SlotFeedbackRole::Popup);
        targetRegion =
            HitRegion::SortBefore;
        return true;
    }

    for (size_t i = 0; i < popupKeys.size(); ++i)
    {
        RECT itemRect = GetCollectionPopupItemRect(popup, i);
        RECT clipped{};
        if (!IntersectRect(&clipped, &itemRect, &content) ||
            (!HitTestCollectionPopupItem(popup, i, client) &&
             !HitTestCollectionPopupHandoff(popup, i, client)))
            continue;

        size_t itemIndex = FindItemIndexByKey(popupKeys[i]);
        if (snowdesktop::popup_drag_rules::
                CanHandoffToItem(
                    itemIndex != static_cast<size_t>(-1),
                    itemIndex != static_cast<size_t>(-1) &&
                        items_[itemIndex].selected))
        {
            if (HitTestCollectionPopupHandoff(popup, i, client))
            {
                region = HitRegion::Handoff;
                // Keep the icon-sized activation area, but present the same
                // full-cell handoff feedback used by desktop widgets.
                slotBounds =
                    snowdesktop::popup_drag_rules::
                        HandoffIndicatorBounds(
                            itemRect);
            }
        }

        slotIndex = i;
        if (region != HitRegion::Handoff)
            slotBounds = itemRect;
        if (region != HitRegion::Handoff)
        {
            region = snowdesktop::popup_drag_rules::
                    IsAfterInsertionMidpoint(
                        itemRect, client,
                        ((UsesCollectionPopupList(widgets_[popupWidgetIndex_]) && GetCollectionPopupColumnCount(popup) == 1) || UsesCollectionPopupFan(widgets_[popupWidgetIndex_])))
                ? HitRegion::SortAfter
                : HitRegion::SortBefore;
        }
        if (region != HitRegion::Handoff && UsesCollectionPopupFan(widgets_[popupWidgetIndex_]))
            region = snowdesktop::collection_popup_layout::FanIsAfterInsertion(
                GetCollectionPopupFanItem(popup, i), client, CollectionPopupFanRootAbove())
                ? HitRegion::SortAfter : HitRegion::SortBefore;
        if (region == HitRegion::Handoff)
        {
            targetSlot = popupDragTarget_.BindHandoff(
                popupContainer, slotBounds, slotIndex,
                SlotFeedbackRole::Popup,
                &items_[itemIndex],
                [&]() -> std::unique_ptr<Item> {
                    return std::make_unique<DesktopIcon>(
                        &items_[itemIndex],
                        popupContainer, this);
                });
        }
        else
        {
            targetSlot = popupDragTarget_.BindPlacement(
                popupContainer, slotBounds, slotIndex,
                SlotFeedbackRole::Popup);
        }
        targetRegion = region;
        return true;
    }

    long long bestDistanceSquared = std::numeric_limits<long long>::max();
    for (size_t i = 0; i < popupKeys.size(); ++i)
    {
        RECT itemRect = GetCollectionPopupItemRect(popup, i);
        RECT clipped{};
        if (!IntersectRect(&clipped, &itemRect, &content))
            continue;

        const HitRegion edgeRegions[] = {
            HitRegion::SortBefore,
            HitRegion::SortAfter,
        };
        for (size_t edge = 0; edge < 2; ++edge)
        {
            const bool after = edge != 0;
            const auto popupMetrics =
                GetOpenCollectionPopupLayoutMetrics();
            const bool listMode =
                ((UsesCollectionPopupList(widgets_[popupWidgetIndex_]) && GetCollectionPopupColumnCount(popup) == 1) || UsesCollectionPopupFan(widgets_[popupWidgetIndex_]));
            const long gutter = UsesCollectionPopupList(widgets_[popupWidgetIndex_])
                ? static_cast<long>(snowdesktop::widget_item_layout::InsertionBoundaryPad(
                    GetCollectionPopupItemRect(popup, 0), GetCollectionPopupItemRect(popup, 1),
                    GetCollectionPopupColumnCount(popup) > 1))
                : listMode ? popupMetrics.gapY / 2 : popupMetrics.gapX / 2;
            const long long distanceSquared = UsesCollectionPopupFan(widgets_[popupWidgetIndex_])
                ? snowdesktop::collection_popup_layout::FanInsertionDistanceSquared(
                    snowdesktop::collection_popup_layout::FanInsertionLine(
                        GetCollectionPopupFanItem(popup, i), popup, popupMetrics,
                        CollectionPopupFanRootAbove(), after), client)
                : snowdesktop::popup_drag_rules::
                    InsertionEdgeDistanceSquared(
                        itemRect, clipped, client,
                        listMode, after, gutter);
            if (distanceSquared >= bestDistanceSquared) continue;
            bestDistanceSquared = distanceSquared;
            slotIndex = i;
            slotBounds = itemRect;
            region = edgeRegions[edge];
        }
    }

    if (bestDistanceSquared == std::numeric_limits<long long>::max())
        return true;

    targetSlot = popupDragTarget_.BindPlacement(
        popupContainer,
        slotBounds, slotIndex, SlotFeedbackRole::Popup);
    targetRegion = region;
    return true;
}

bool DesktopApp::CanAppendPageDuringDrag() const
{
    if (desktopIconsHidden_ || gridPages_.empty() || savedPageIds_.size() >= 9999 ||
        dockRunningDrag_ || !temporaryDragPageGuides_.empty() || pageOffset_ != MaxPageOffset()) return false;
    if (widgetAction_ == WidgetAction::Move)
        return mouseDownWidgetIndex_ < widgets_.size() &&
            widgets_[mouseDownWidgetIndex_].type != DesktopWidgetType::Guide;
    if (barWidgetPointer_.dragging) return CanMoveBarWidgetToDesktopPage();
    if (!dragSession_.IsActive() || SuppressDesktopWidgetDragTargets()) return false;
    return std::none_of(dragSession_.SourceList().entries.begin(),
        dragSession_.SourceList().entries.end(), [](const auto& entry) {
            return entry.fromDock && IsDockLayoutEntry(entry.dockEntryType);
        });
}

bool DesktopApp::UpdateDragPageCreationHover(POINT point)
{
    if (CanAppendPageDuringDrag())
    {
        RECT previous{}, next{};
        GetNavHotEdgeRects(previous, next);
        if (PtInRect(&next, point) && !IsPointOccludedByOpenPopup(point) &&
            !IsPointOccludedByLuaWidgetPanel(point))
        {
            lastMousePoint_ = point;
            navAutoFlipDir_ = 0;
            navAutoFlipTick_ = 0;
            SetPageNavHotEdgeHover(1);
            return true;
        }
    }
    if (navHotEdgeCreatesPage_) SetPageNavHotEdgeHover(0);
    return false;
}

void DesktopApp::HandleDragPageDwell()
{
    POINT point{};
    const bool movingWidget = widgetAction_ == WidgetAction::Move;
    const bool movingBarWidget = barWidgetPointer_.dragging;
    const HWND capture = snowdesktop::private_pointer::Capture();
    const bool widgetCapture = movingBarWidget ? capture && capture == barWidgetPointer_.window
        : movingWidget && IsOwnedPointerCaptureWindow(capture);
    const int button = movingBarWidget && barWidgetPointer_.buttonMask == MK_MBUTTON
        ? VK_MBUTTON : PointerGestureVirtualKey();
    const bool gestureHeld = dragDropController_.IsTransportActive() ||
        (snowdesktop::private_pointer::AsyncKeyState(button) & 0x8000) != 0;
    // Captured components already route pointer samples in desktop coordinates.
    // Their own drag adornments can be the top window at the end of a dwell.
    const bool pointKnown = gestureHeld && ((movingWidget || movingBarWidget)
        ? widgetCapture && snowdesktop::private_pointer::CursorPosition(&point) && ScreenToClient(hwnd_, &point) &&
            !IsExternalDropWindowAt(point)
        : TryGetNativeDragHoverPointFromCursor(point));
    if (!pointKnown || HasActiveContextMenuSession() || IsPointOccludedByOpenPopup(point) ||
        IsPointOccludedByLuaWidgetPanel(point))
    {
        SetPageNavHotEdgeHover(0);
        return;
    }

    if (navHotEdgeCreatesPage_)
    {
        if (!UpdateDragPageCreationHover(point))
        {
            SetPageNavHotEdgeHover(0);
            return;
        }
        AddNewPage(true, true);
        RefreshPageNavHotEdgeHoverAt(point);
        InvalidateDragStaticScene();
        cachedDropPreview_ = {};
        cachedDropPreviewPoint_ = {-1, -1};
    }
    else
    {
        // A stationary pointer may never send another move or DragOver. Recheck
        // the live edge and use the same page mapping and target refresh as a move.
        const int previous = pageOffset_;
        if (movingWidget || movingBarWidget)
            UpdateWidgetDragPageNavigation(point, true);
        else if (!UpdateDragPageNavigation(point, true))
            return;
        if (previous == pageOffset_) return;
    }
    if (widgetAction_ == WidgetAction::Move)
        OnMouseMoveAt(0, point);
    else if (barWidgetPointer_.dragging)
    {
        barWidgetPointer_.lastPoint = {point.x + virtualLeft_, point.y + virtualTop_};
        UpdateBarWidgetPointerDrop();
    }
    else if (dragSession_.IsActive())
        RefreshDragTargetAt(point, DropActionToMods(dragSession_.Action()));
    if (dragDropController_.IsTransportActive()) PresentOleDragInteractionFrame();
    else PresentPointerInteractionFrame();
}

/**
 * @brief 更新拖拽翻页热边的悬停和自动翻页状态
 * @param clientPoint 当前鼠标客户端坐标
 * @return 拖拽会话仍可继续时返回 true
 */
bool DesktopApp::UpdateDragPageNavigation(POINT clientPoint, bool dwell)
{
    lastMousePoint_ = clientPoint;
    if (desktopIconsHidden_)
    {
        SetPageNavHotEdgeHover(0);
        navAutoFlipDir_ = 0;
        navAutoFlipTick_ = 0;
        return dragSession_.IsActive();
    }
    if (!dragSession_.IsActive())
    {
        SetPageNavHotEdgeHover(0);
        navAutoFlipDir_ = 0;
        navAutoFlipTick_ = 0;
        return false;
    }
    if (UpdateDragPageCreationHover(clientPoint)) return true;

    RECT prevEdge{}, nextEdge{};
    GetNavHotEdgeRects(prevEdge, nextEdge);

    const auto target = snowdesktop::page_navigation_rules::
        HitTestPointerTarget(clientPoint, prevEdge, nextEdge);
    int navSide = snowdesktop::page_navigation_rules::
        PointerTargetDirection(target);
    const bool directionAvailable =
        (navSide == -1 && pageOffset_ > 0) ||
        (navSide == 1 && pageOffset_ < MaxPageOffset());
    if (!directionAvailable)
        navSide = 0;
    SetPageNavHotEdgeHover(navSide);

    if (navSide == 0)
    {
        navAutoFlipDir_ = 0;
        navAutoFlipTick_ = 0;
        return true;
    }

    const DWORD now = GetTickCount();
    if (navAutoFlipDir_ != navSide)
    {
        navAutoFlipDir_ = navSide;
        navAutoFlipTick_ = now;
        return true;
    }
    if (!dwell && (navHotEdgeHintToken_ ||
        now - navAutoFlipTick_ < snowdesktop::page_navigation_rules::kHotEdgeHintDelayMs))
        return true;

    const int newOffset = NextNonEmptyOffset(pageOffset_, navSide);
    navAutoFlipTick_ = now;
    if (newOffset == pageOffset_)
        return true;

    const bool hasInternalItems = !dragSession_.Items().empty();
    pageOffset_ = newOffset;
    ApplyPageMapping();
    // As with keyboard paging, only change the visible page. Moving selected
    // icons here can repack the group around occupied cells before release,
    // while its ghost still uses the drag-start snapshot.
    LayoutItems();
    SetPageNavHotEdgeHover(0);
    RefreshPageNavHotEdgeHoverAt(clientPoint);
    if (!dragSession_.IsActive() || (hasInternalItems && dragSession_.Items().empty()))
    {
        mouseDownHit_ = nullptr;
        mouseDown_ = false;
        return false;
    }

    InvalidateDragStaticScene();
    // 页面迁移后 usedSlots 变化，预览缓存失效
    cachedDropPreview_ = {};
    cachedDropPreviewPoint_ = { -1, -1 };
    return true;
}

/**
 * @brief 清除所有桌面项、小部件和文件夹条目的选中状态
 */
