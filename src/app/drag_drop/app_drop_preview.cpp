#include "app/app.h"
#include "desktop/desktop_content_directory.h"
#include "common/utils.h"
#include "core/drag_target_resolver.h"
#include "drag_drop/drop_pipeline.h"
#include "widgets/collection_group_rules.h"
#include "drag_drop/empty_group_drop_rules.h"
#include "widgets/collection_renderer_drop_target.h"
#include "widgets/single_cell_widget_rules.h"
#include "drag_drop/desktop_drop_dispatch.h"
#include "drag_drop/desktop_icon_drop_order.h"
#include "drag_drop/file_source_eligibility.h"
#include "dock/dock_desktop_return.h"
#include "widgets/widget_folder_search.h"
#include "layout/grid_occupancy.h"

// Drag source normalization and destination preview planning.

DragSourceList DesktopApp::BuildDragSourceList(
    const std::vector<Item*>& sourceItems, Container* origin) const
{
    DragSourceList list;
    list.BindRuntimeOrigin(origin);

    WidgetContainer* originWidget = dynamic_cast<WidgetContainer*>(origin);
    FileGroup* fileGroupOrigin =
        dynamic_cast<FileGroup*>(originWidget);
    const bool fileGroupLabelDrag =
        std::any_of(
            sourceItems.begin(), sourceItems.end(),
            [](Item* item) {
                return dynamic_cast<
                    FileGroupEntryItem*>(item) != nullptr;
            });
    if (fileGroupOrigin && !fileGroupLabelDrag)
    {
        ScrollingItemWidget* logicalSource =
            !sourceItems.empty()
                ? fileGroupOrigin->
                    GetSourceContainerForItem(
                        sourceItems.front())
                : nullptr;
        if (!logicalSource)
            logicalSource =
                fileGroupOrigin->
                    GetActiveSourceContainer();
        if (logicalSource)
        {
            originWidget = logicalSource;
            list.BindRuntimeOrigin(logicalSource);
        }
    }
    DesktopWidget* originData = originWidget ? originWidget->GetWidgetData() : nullptr;
    if (originData)
    {
        list.hasOriginWidget = true;
        list.originWidgetId = originData->id;
        list.originWidgetType = originData->type;
    }

    for (auto* src : sourceItems)
    {
        if (!src) continue;
        DragSourceEntry entry;
        entry.item = src;
        entry.sourceIndex = list.entries.size();
        entry.displayName = src->GetTitle();
        entry.filePath = src->GetPath();

        if (auto* dockItem = dynamic_cast<DockEntryItem*>(src))
        {
            entry.fromDock = true;
            entry.dockReference = dockItem->GetReference();
            entry.dockEntryType = dockItem->GetEntryType();
            if (entry.dockEntryType == DockEntryType::DesktopItem)
            {
                entry.kind = DropSourceKind::DesktopIcon;
                entry.desktopKey = entry.dockReference;
                entry.desktopIndex = FindItemIndexByKey(entry.desktopKey);
                list.hasDesktopIcons = true;
                if (entry.desktopIndex < items_.size())
                {
                    const DesktopItem& item = items_[entry.desktopIndex];
                    entry.filePath = item.parsingName;
                    entry.originalCell = item.gridCell;
                    entry.originalSpan = {1, 1}; // A Dock entry always has ordinary icon geometry.
                    entry.protectedDesktopIcon = IsProtectedDesktopIcon(item);
                }
            }
            else if (!IsDockLayoutEntry(entry.dockEntryType))
            {
                entry.kind = DropSourceKind::Widget;
                list.hasWidgets = true;
                size_t widgetIndex = FindWidgetIndexById(entry.dockReference);
                if (widgetIndex < widgets_.size())
                {
                    entry.originalCell = widgets_[widgetIndex].gridCell;
                    entry.originalSpan = widgets_[widgetIndex].gridSpan;
                }
            }
        }
        else if (auto* frequentItem = dynamic_cast<DockFrequentItem*>(src))
        {
            entry.fromDock = true;
            entry.kind = DropSourceKind::DesktopIcon;
            entry.desktopIndex = frequentItem->GetItemIndex();
            list.hasDesktopIcons = true;
            if (entry.desktopIndex < items_.size())
            {
                const DesktopItem& item = items_[entry.desktopIndex];
                entry.desktopKey = item.layoutKey;
                entry.filePath = item.parsingName;
                entry.originalCell = item.gridCell;
                entry.originalSpan = item.gridSpan;
            }
        }
        else if (auto* widget = dynamic_cast<Widget*>(src))
        {
            entry.kind = DropSourceKind::Widget;
            list.hasWidgets = true;
            if (const auto* data = widget->GetWidgetData())
            {
                entry.widgetId = data->id;
                entry.widgetType = data->type;
                entry.originalCell = data->gridCell;
                entry.originalSpan = data->gridSpan;
                entry.dockEntryType = DockEntryTypeForWidget(data->type);
                entry.desktopWidgetIcon = origin && !containers_.empty() && origin == containers_.front().get() &&
                    snowdesktop::single_cell_widget::IsIconMode(*data) && !IsGroupedWidget(*data);
            }
        }
        else if (auto* groupEntry =
            dynamic_cast<CollectionGroupEntryItem*>(src))
        {
            entry.kind = DropSourceKind::CollectionGroupEntry;
            entry.widgetId = groupEntry->GetCollectionId();
            list.hasCollectionGroupEntries = true;
            const size_t widgetIndex =
                FindWidgetIndexById(entry.widgetId);
            if (widgetIndex < widgets_.size())
            {
                entry.originalCell = widgets_[widgetIndex].gridCell;
                entry.originalSpan = widgets_[widgetIndex].gridSpan;
            }
        }
        else if (auto* fileGroupEntry =
            dynamic_cast<FileGroupEntryItem*>(src))
        {
            list.hasFileGroupSourceLabels = true;
            entry.widgetId =
                fileGroupEntry->GetChildWidgetId();
            const size_t widgetIndex =
                FindWidgetIndexById(entry.widgetId);
            if (widgetIndex < widgets_.size())
            {
                entry.originalCell = widgets_[widgetIndex].gridCell;
                entry.originalSpan = widgets_[widgetIndex].gridSpan;
                if (widgets_[widgetIndex].type ==
                        DesktopWidgetType::FolderMapping)
                {
                    entry.kind = DropSourceKind::Widget;
                    entry.dockEntryType =
                        DockEntryType::FolderMapping;
                    list.hasWidgets = true;
                }
                else
                {
                    entry.kind =
                        DropSourceKind::FileGroupEntry;
                    list.hasFileGroupEntries = true;
                }
            }
        }
        else if (auto* icon = dynamic_cast<DesktopIcon*>(src))
        {
            entry.kind = DropSourceKind::DesktopIcon;
            list.hasDesktopIcons = true;
            if (originData &&
                originData->type == DesktopWidgetType::CollectionGroup)
            {
                auto* group =
                    dynamic_cast<CollectionGroup*>(
                        originWidget);
                entry.widgetId = group
                    ? group->GetActiveCollectionId()
                    : originData->activeCategoryId;
                if (DesktopItem* item = icon->GetDesktopItem())
                {
                    const size_t active = FindWidgetIndexById(entry.widgetId);
                    if (active >= widgets_.size() ||
                        std::find(widgets_[active].itemKeys.begin(), widgets_[active].itemKeys.end(), item->layoutKey) ==
                            widgets_[active].itemKeys.end())
                        for (const auto& childId : originData->childWidgetIds)
                        {
                            const size_t child = FindWidgetIndexById(childId);
                            if (child < widgets_.size() &&
                                std::find(widgets_[child].itemKeys.begin(), widgets_[child].itemKeys.end(), item->layoutKey) !=
                                    widgets_[child].itemKeys.end())
                            {
                                entry.widgetId = childId;
                                break;
                            }
                        }
                }
            }
            else if (fileGroupOrigin)
            {
                if (auto* logicalSource =
                        fileGroupOrigin->
                            GetSourceContainerForItem(src))
                {
                    if (DesktopWidget* logicalData =
                            logicalSource->
                                GetWidgetData())
                        entry.widgetId =
                            logicalData->id;
                }
            }
            if (DesktopItem* item = icon->GetDesktopItem())
            {
                entry.desktopKey = item->layoutKey;
                entry.desktopIndex = FindItemIndexByKey(item->layoutKey);
                entry.originalCell = item->gridCell;
                entry.originalSpan = item->gridSpan;
                entry.protectedDesktopIcon = IsProtectedDesktopIcon(*item);
                if (entry.filePath.empty() && !entry.protectedDesktopIcon)
                    entry.filePath = icon->GetPath();
            }
        }
        else if (dynamic_cast<FolderEntryIcon*>(src))
        {
            entry.kind = DropSourceKind::FolderEntry;
            list.hasFolderEntries = true;
            // Only bind direct children present in the Shell inventory.
            // Names, descendants and shortcut targets are not identities.
            const auto desktop = FindItemIndexByKey(entry.filePath);
            if (desktop < items_.size() && !IsProtectedDesktopIcon(items_[desktop]) &&
                PathsEqualInsensitive(entry.filePath, items_[desktop].parsingName) &&
                AreDesktopContentPaths({entry.filePath}))
            {
                const auto& item = items_[desktop];
                entry.desktopIndex = desktop;
                entry.desktopKey = item.layoutKey;
                entry.originalCell = item.gridCell;
                entry.originalSpan = item.gridSpan;
            }
            if (fileGroupOrigin)
            {
                if (auto* logicalSource =
                        fileGroupOrigin->
                            GetSourceContainerForItem(src))
                {
                    if (DesktopWidget* logicalData =
                            logicalSource->
                                GetWidgetData())
                        entry.widgetId =
                            logicalData->id;
                }
            }
        }
        else if (dynamic_cast<ExternalFileItem*>(src))
        {
            entry.kind = DropSourceKind::ExternalFile;
            list.hasExternalFiles = true;
        }

        if (originData)
        {
            if (originData->type == DesktopWidgetType::FolderMapping)
            {
                auto it = std::find_if(originData->folderEntries.begin(), originData->folderEntries.end(),
                    [&](const FolderEntry& folderEntry) {
                        return PathsEqualInsensitive(folderEntry.fullPath, entry.filePath);
                    });
                if (it != originData->folderEntries.end())
                    entry.memberIndex = static_cast<size_t>(std::distance(originData->folderEntries.begin(), it));
            }
            else if (originData->type ==
                DesktopWidgetType::CollectionGroup)
            {
                if (entry.kind ==
                        DropSourceKind::CollectionGroupEntry &&
                    !entry.widgetId.empty())
                {
                    auto it = std::find(
                        originData->childWidgetIds.begin(),
                        originData->childWidgetIds.end(),
                        entry.widgetId);
                    if (it != originData->childWidgetIds.end())
                        entry.memberIndex = static_cast<size_t>(
                            std::distance(
                                originData->childWidgetIds.begin(), it));
                }
                else if (entry.kind ==
                             DropSourceKind::DesktopIcon &&
                         !entry.widgetId.empty() &&
                         !entry.desktopKey.empty())
                {
                    const size_t childIndex =
                        FindWidgetIndexById(entry.widgetId);
                    if (childIndex < widgets_.size())
                    {
                        const auto& childKeys =
                            widgets_[childIndex].itemKeys;
                        auto it = std::find_if(
                            childKeys.begin(), childKeys.end(),
                            [&](const std::wstring& key) {
                                return ToUpperInvariant(key) ==
                                    ToUpperInvariant(entry.desktopKey);
                            });
                        if (it != childKeys.end())
                            entry.memberIndex =
                                static_cast<size_t>(
                                    std::distance(
                                        childKeys.begin(), it));
                    }
                }
            }
            else if (originData->type ==
                DesktopWidgetType::FileGroup)
            {
                if (entry.kind ==
                        DropSourceKind::FileGroupEntry &&
                    !entry.widgetId.empty())
                {
                    auto it = std::find(
                        originData->childWidgetIds.begin(),
                        originData->childWidgetIds.end(),
                        entry.widgetId);
                    if (it != originData->childWidgetIds.end())
                        entry.memberIndex =
                            static_cast<size_t>(
                                std::distance(
                                    originData->childWidgetIds.begin(),
                                    it));
                }
            }
            else if (!entry.desktopKey.empty())
            {
                auto it = std::find_if(originData->itemKeys.begin(), originData->itemKeys.end(),
                    [&](const std::wstring& key) {
                        return ToUpperInvariant(key) == ToUpperInvariant(entry.desktopKey);
                    });
                if (it != originData->itemKeys.end())
                    entry.memberIndex = static_cast<size_t>(std::distance(originData->itemKeys.begin(), it));
            }
        }

        if (entry.kind == DropSourceKind::DesktopIcon && !entry.filePath.empty())
        {
            // First hover must use the same folder/shortcut partition as the
            // eventual commit, rather than waiting for a previous drag's IO.
            const DockEntry probe{DockEntryType::DesktopItem, entry.desktopKey, true};
            (void)ResolveDockFolderTarget(probe, nullptr, true);
        }
        if (entry.originalSpan.columns <= 0) entry.originalSpan.columns = 1;
        if (entry.originalSpan.rows <= 0) entry.originalSpan.rows = 1;
        list.entries.push_back(entry);
    }
    if (std::any_of(sourceItems.begin(), sourceItems.end(), [](const Item* item) {
            return item && item->IsSearchResult(); }))
    {
        list.hasSearchResults = true;
        list.retainedViewId = origin && dynamic_cast<WidgetContainer*>(origin)
            ? dynamic_cast<WidgetContainer*>(origin)->GetWidgetData()->id : L"";
        list.hasDesktopIcons = false;
        list.hasExternalFiles = false;
        list.hasFolderEntries = true;
        for (auto& entry : list.entries)
        {
            entry.kind = DropSourceKind::SearchResult;
            entry.memberIndex = static_cast<size_t>(-1);
            entry.widgetId.clear();
            entry.retainedItem = snowdesktop::CaptureSearchDragItem(*entry.item,
                const_cast<DesktopApp*>(this));
            entry.item = entry.retainedItem.get();
        }
        std::unordered_set<std::wstring> paths;
        std::erase_if(list.entries, [&](const auto& entry) {
            return !entry.filePath.empty() && !paths.insert(ToUpperInvariant(entry.filePath)).second;
        });
        list.BindRuntimeOrigin(list.origin);
    }
    else if (originData && originData->libraryLocations && list.hasFolderEntries)
    {
        list.librarySourceFolder = originData->sourceFolderPath;
        if (auto* view = dynamic_cast<WidgetContainer*>(origin); view && view->GetWidgetData())
            list.retainedViewId = view->GetWidgetData()->id;
        for (auto& entry : list.entries)
        {
            entry.retainedItem = snowdesktop::CaptureSearchDragItem(*entry.item,
                const_cast<DesktopApp*>(this), false);
            entry.item = entry.retainedItem.get();
        }
    }
    return list;
}

/**
 * @brief 判断拖拽操作是否需要文件系统支持（复制/链接到文件夹映射等场景）。
 * @param sourceList 拖拽源列表。
 * @param targetKind 目标类型。
 * @param action 拖拽动作。
 * @return 需要文件系统支持返回 true。
 */
bool DesktopApp::IsDropFileBacked(const DragSourceList& sourceList,
    DropTargetKind targetKind, DropAction action) const
{
    if (sourceList.Empty()) return false;
    if (targetKind == DropTargetKind::FolderMapping) return true;
    if (action == DropAction::Copy || action == DropAction::Link) return true;
    if (action == DropAction::Move && sourceList.MapsDesktopFiles() &&
        (targetKind == DropTargetKind::Desktop || targetKind == DropTargetKind::KeyedWidget)) return false;
    // A change of ownership within the desktop does not require a Shell drop.
    // Maintenance resolves the physical location once the new layout is saved.
    if (targetKind == DropTargetKind::Desktop && IsDockFileDrag(sourceList) &&
        !AreDesktopContentPaths(sourceList.FilePaths())) return true;
    return sourceList.hasExternalFiles || sourceList.hasFolderEntries;
}

bool DesktopApp::IsAutoCollectFileCategorySource(
    const DragSourceList& sourceList) const
{
    if (sourceList.hasSearchResults || !sourceList.hasOriginWidget ||
        sourceList.originWidgetType != DesktopWidgetType::FileCategories)
        return false;
    const size_t widgetIndex = FindWidgetIndexById(sourceList.originWidgetId);
    if (widgetIndex >= widgets_.size()) return false;
    const DesktopWidget& widget = widgets_[widgetIndex];
    if (!widget.autoCollect) return false;
    // Retained members of categories that are no longer selected stay in the
    // component but are no longer owned by its auto-collection. They can be
    // dragged out without being re-collected, so decide per dragged item.
    const FileCategories* view = nullptr;
    for (const auto& container : containers_)
    {
        if (auto* categories = dynamic_cast<FileCategories*>(container.get());
            categories && categories->GetWidgetData() == &widget)
        {
            view = categories;
            break;
        }
    }
    if (!view)
    {
        // File groups host their sources instead of keeping a desktop
        // container for each child widget.
        for (const auto& container : containers_)
        {
            auto* group = dynamic_cast<FileGroup*>(container.get());
            if (!group || !group->GetWidgetData()) continue;
            const auto& children = group->GetWidgetData()->childWidgetIds;
            if (std::find(children.begin(), children.end(), widget.id) ==
                children.end())
                continue;
            view = dynamic_cast<FileCategories*>(
                group->GetSourceContainerById(widget.id));
            break;
        }
    }
    if (!view) return true;
    for (const auto& entry : sourceList.entries)
    {
        if (entry.desktopKey.empty() || view->AutoCollectsItem(entry.desktopKey))
            return true;
    }
    return false;
}

/**
 * @brief 构建拖拽预览列表，计算放置目标、动作和落点。
 * @param sourceList 拖拽源列表。
 * @param target 目标容器。
 * @param targetSlot 目标槽位。
 * @param region 命中区域。
 * @param mods 修饰键。
 * @param dropPoint 放置点坐标。
 * @return 拖拽预览列表。
 */
DropPreviewList DesktopApp::BuildDropPreviewList(const DragSourceList& sourceList,
    Container* target, Slot* targetSlot, HitRegion region, int mods, POINT dropPoint) const
{
    DropPreviewList preview;
    preview.targetContainer = target;
    const auto* targetWidget = dynamic_cast<WidgetContainer*>(target);
    const bool fileGroupSourceInsertion = sourceList.UsesFileGroupSourceInsertion() &&
        targetWidget && targetWidget->GetWidgetData() &&
        targetWidget->GetWidgetData()->type == DesktopWidgetType::FileGroup;
    if (target && sourceList.HasDesktopWidgetIcons() &&
        (containers_.empty() || target != containers_.front().get() || (mods & (MK_CONTROL | MK_ALT)) != 0))
    {
        preview = BuildDropPreviewList(sourceList.WithoutDesktopWidgetIcons(),
            target, targetSlot, region, mods, dropPoint);
        if (targetWidget && targetWidget->GetWidgetData() && IsGroupWidgetType(targetWidget->GetWidgetData()->type))
            preview.groupInsertIndex = targetWidget->GroupDropInsertIndex(targetSlot, region, dropPoint);
        return preview;
    }
    if (targetWidget && targetWidget->GetWidgetData() && IsGroupWidgetType(targetWidget->GetWidgetData()->type) &&
        (sourceList.hasWidgets || sourceList.hasCollectionGroupEntries || sourceList.hasFileGroupEntries || fileGroupSourceInsertion))
        preview.groupInsertIndex = targetWidget->GroupDropInsertIndex(targetSlot, region, dropPoint);
    if (auto* dock = dynamic_cast<DockContainer*>(target); dock && region != HitRegion::Handoff && region != HitRegion::Blocked)
    {
        const auto index = dock->GetDropInsertIndex(targetSlot, region);
        if (!sourceList.MapsDesktopFiles())
            preview = dock->FilePinPreview(sourceList, index, dropPoint);
        preview.dockInsertIndex = index;
        if (dockSettings_.freeItemOrder) preview.dockSection = dock->GetSectionAtPoint(dropPoint);
        return preview;
    }
    if (sourceList.Empty() || !target ||
        (sourceList.hasWidgets && !sourceList.HasDesktopWidgetIcons() && !fileGroupSourceInsertion) ||
        region == HitRegion::Handoff || region == HitRegion::Blocked)
        return preview;
    if (!DragTargetResolver::AcceptsInternal(
            *target, sourceList))
        return preview;

    DropAction defaultAction = sourceList.hasExternalFiles ? DropAction::Copy : DropAction::Move;
    preview.action = DropActionFromMods(mods, defaultAction);

    if (!containers_.empty() && target == containers_.front().get())
    {
        preview.targetKind = DropTargetKind::Desktop;
        if (sourceList.hasCollectionGroupEntries ||
            sourceList.hasFileGroupEntries)
        {
            preview.action = DropAction::Move;
            preview.fileBacked = false;
            // Match RefreshDragPresentationAnchor across grid gaps. A tab
            // follows the pointer's nearest cell, regardless of the grab offset.
            const GridCell targetCell = ResolveDesktopRequestCell(sourceList, dropPoint);
            preview.anchorCell = targetCell;
            const GridPage* page =
                FindGridPage(gridPages_, targetCell.pageId);
            if (!page) return preview;

            std::unordered_set<std::wstring> usedSlots;
            for (const auto& widget : widgets_)
                if (!IsGroupedWidget(widget))
                    snowdesktop::grid_occupancy::MarkWidget(usedSlots, widget);
            for (const auto& item : items_)
                if (!item.name.empty() &&
                    !IsItemInAnyWidget(item))
                    MarkGridArea(
                        usedSlots, item.gridCell,
                        item.gridSpan);

            std::vector<const DragSourceEntry*>
                groupEntries;
            std::vector<
                snowdesktop::collection_group_rules::Span>
                requestedSpans;
            for (const auto& entry : sourceList.entries)
            {
                const bool matchingEntry =
                    sourceList.hasCollectionGroupEntries
                        ? entry.kind ==
                            DropSourceKind::CollectionGroupEntry
                        : entry.kind ==
                            DropSourceKind::FileGroupEntry;
                if (!matchingEntry)
                    continue;
                groupEntries.push_back(&entry);
                requestedSpans.push_back({
                    entry.originalSpan.columns,
                    entry.originalSpan.rows
                });
            }
            const auto placements =
                snowdesktop::collection_group_rules::
                    PlanExactPlacements(
                        page->columns, page->rows,
                        targetCell.column,
                        targetCell.row,
                        requestedSpans,
                        [&](const auto& placement) {
                            return AreGridSlotsMarked(
                                usedSlots,
                                {
                                    targetCell.pageId,
                                    placement.column,
                                    placement.row
                                },
                                {
                                    placement.span.columns,
                                    placement.span.rows
                                });
                        },
                        [&](const auto& placement) {
                            MarkGridArea(
                                usedSlots,
                                {
                                    targetCell.pageId,
                                    placement.column,
                                    placement.row
                                },
                                {
                                    placement.span.columns,
                                    placement.span.rows
                                });
                        });
            if (!placements)
                return preview;

            for (size_t i = 0;
                i < placements->size(); ++i)
            {
                const auto& placement =
                    (*placements)[i];
                DropLanding landing;
                landing.kind =
                    DropLandingKind::DesktopCell;
                landing.sourceIndex =
                    groupEntries[i]->sourceIndex;
                landing.cell = {
                    targetCell.pageId,
                    placement.column,
                    placement.row
                };
                landing.span = {
                    placement.span.columns,
                    placement.span.rows
                };
                preview.landings.push_back(landing);
            }
            return preview;
        }
        if (preview.action == DropAction::Move &&
            IsAutoCollectFileCategorySource(sourceList))
            return preview;

        GridCell targetCell = ResolveDesktopRequestCell(
            sourceList, dropPoint);
        const bool internalMove = !IsDropFileBacked(sourceList, preview.targetKind, preview.action);
        if ((internalMove || sourceList.hasFolderEntries) && IsAutoArrangeDesktopMove(sourceList, preview.action))
        {
            preview.hideDesktopPlacement = true;
            if (IsDesktopIconInsertionMode())
            {
                PlanDesktopIconInsertion(sourceList, dropPoint, preview);
                return preview;
            }
            // Sorting will choose the final coordinates. Reserve one cell per
            // icon on this page, without translating the selection rectangle.
            const auto* page = FindGridPage(gridPages_, targetCell.pageId);
            if (!page) return preview;
            std::unordered_set<size_t> moving;
            bool changesPage = false;
            for (const auto& entry : sourceList.entries)
            {
                const auto index = FindItemIndexByKey(snowdesktop::desktop_drop_dispatch::MoveKey(entry));
                if (index >= items_.size() || !moving.insert(index).second) return preview;
                changesPage |= items_[index].gridCell.pageId != page->id;
            }
            if (!changesPage) return preview;

            namespace occupancy = snowdesktop::grid_occupancy;
            occupancy::Slots used;
            for (const auto& cache : pendingLandingCaches_)
                if (cache.active && cache.visualId && !cache.dockMonitor)
                    for (const auto& entry : cache.entries)
                        if (entry.kind == DropLandingKind::DesktopCell && entry.cell.pageId == page->id)
                            occupancy::Mark(used, entry.cell, entry.span);
            for (const auto& widget : widgets_)
                if (widget.gridCell.pageId == page->id && !IsGroupedWidget(widget))
                    occupancy::MarkWidget(used, widget);
            for (size_t i = 0; i < items_.size(); ++i)
            {
                const auto& item = items_[i];
                if (item.gridCell.pageId == page->id && !item.name.empty() && !moving.contains(i) && !IsItemInAnyWidget(item))
                    occupancy::Mark(used, item.gridCell, item.gridSpan);
            }
            std::vector<DropLanding> landings;
            landings.reserve(sourceList.entries.size());
            int nextSlot = 0;
            for (const auto& entry : sourceList.entries)
            {
                const auto cell = occupancy::NextFree(*page, false, {1, 1}, used, nextSlot);
                if (!cell) return preview;
                auto& landing = landings.emplace_back();
                landing.kind = DropLandingKind::DesktopCell;
                landing.sourceIndex = entry.sourceIndex;
                landing.cell = *cell;
            }
            preview.anchorCell = landings.front().cell;
            preview.landings = std::move(landings);
            return preview;
        }
        if (internalMove && sourceList.SourceSurfaceKind() == snowdesktop::slot_contract::SlotSurfaceKind::Dock &&
            snowdesktop::desktop_drop_dispatch::OrdinaryFiles(sourceList))
        {
            // DesktopGrid commits these entries through the dedicated Dock
            // return transaction. Publish that same plan, resolved by stable
            // references, rather than the generic file-materialization order.
            std::vector<size_t> indices;
            for (const auto& source : sourceList.entries)
                for (size_t i = 0; i < dockEntries_.size(); ++i)
                    if (dockEntries_[i].type == source.dockEntryType &&
                        PathsEqualInsensitive(dockEntries_[i].reference, source.dockReference))
                    { indices.push_back(i); break; }
            const auto planned = snowdesktop::dock_desktop_return::Plan(
                {dockEntries_, widgets_, items_, gridPages_}, std::move(indices), targetCell, DockDesktopReturnServices());
            preview.anchorCell = targetCell;
            preview.fileBacked = false;
            for (const auto& result : planned)
            {
                if (!result.accepted) continue;
                const auto source = std::find_if(sourceList.entries.begin(), sourceList.entries.end(),
                    [&](const auto& entry) { return PathsEqualInsensitive(entry.dockReference, result.reference); });
                if (source == sourceList.entries.end()) continue;
                DropLanding landing;
                landing.kind = DropLandingKind::DesktopCell;
                landing.sourceIndex = source->sourceIndex;
                landing.cell = result.cell; landing.span = result.span;
                preview.landings.push_back(std::move(landing));
            }
            SetDesktopArrivalPreview(sourceList, dropPoint, preview);
            return preview;
        }
        if (internalMove)
            targetCell = FindBestDropCell(sourceList, targetCell);
        preview.anchorCell = targetCell;
        preview.fileBacked = !internalMove;
        preview.landings = BuildDesktopLandings(sourceList, targetCell, internalMove);
        SetDesktopArrivalPreview(sourceList, dropPoint, preview);
        return preview;
    }

    auto* widget = dynamic_cast<WidgetContainer*>(target);
    auto* initialCollection = dynamic_cast<snowdesktop::collection_renderer::InitialDropTarget*>(target);
    if (widget || initialCollection)
    {
        preview.targetWidget = widget ? widget->GetWidgetData() : initialCollection->Renderer();
        if (sourceList.hasCollectionGroupEntries ||
            sourceList.hasFileGroupEntries || fileGroupSourceInsertion)
        {
            const DesktopWidgetType expectedGroup =
                sourceList.hasCollectionGroupEntries
                    ? DesktopWidgetType::CollectionGroup
                    : DesktopWidgetType::FileGroup;
            if (!preview.targetWidget ||
                preview.targetWidget->type != expectedGroup)
                return preview;
            preview.targetKind = DropTargetKind::KeyedWidget;
            preview.action = DropAction::Move;
            preview.fileBacked = false;
            preview.insertIndex = preview.groupInsertIndex;
            for (const auto& entry : sourceList.entries)
            {
                const bool matchingEntry =
                    sourceList.hasCollectionGroupEntries
                        ? entry.kind ==
                            DropSourceKind::CollectionGroupEntry
                        : entry.kind ==
                            DropSourceKind::FileGroupEntry ||
                            (fileGroupSourceInsertion && entry.kind == DropSourceKind::Widget);
                if (!matchingEntry)
                    continue;
                DropLanding landing;
                landing.kind = DropLandingKind::WidgetIndex;
                landing.sourceIndex = entry.sourceIndex;
                landing.widget = preview.targetWidget;
                landing.widgetId = preview.targetWidget->id;
                landing.insertIndex =
                    preview.insertIndex + preview.landings.size();
                preview.landings.push_back(landing);
            }
            return preview;
        }
        auto destination = widget ? widget->ResolveMemberDestination(targetSlot, region, dropPoint)
            : WidgetMemberDestination{nullptr, initialCollection->Renderer(), 0, {}};
        if (!destination.model || (IsGroupWidgetType(destination.model->type) &&
            !snowdesktop::empty_group_drop_rules::IsEmptyGroup(*destination.model, widgets_))) return preview;
        if (widget) preview.targetContainer = destination.view;
        preview.targetWidget = destination.model;
        preview.insertIndex = destination.index;
        preview.activateChildId = std::move(destination.activateChildId);
        const auto destinationType = initialCollection ? initialCollection->ItemDestination() : preview.targetWidget->type;
        preview.targetKind = destinationType == DesktopWidgetType::FolderMapping
                ? DropTargetKind::FolderMapping
                : DropTargetKind::KeyedWidget;
        if (preview.targetKind == DropTargetKind::FolderMapping &&
            snowdesktop::file_source_eligibility::ContainsProtectedDesktopIcons(sourceList))
            return BuildDropPreviewList(snowdesktop::file_source_eligibility::ForPhysicalFolder(sourceList),
                target, targetSlot, region, mods, dropPoint);
        // 文件夹拖入自身（或自身子目录）的映射/弹窗：不生成落点计划，
        // 执行层也会拦截，避免把文件夹递归复制进自己。
        if (preview.targetKind == DropTargetKind::FolderMapping &&
            preview.targetWidget &&
            IsSelfContainedFolderDrop(
                sourceList.FilePaths(),
                preview.targetWidget->sourceFolderPath))
            return preview;
        const bool sourceFromDock = std::any_of(sourceList.entries.begin(), sourceList.entries.end(),
            [](const DragSourceEntry& entry) { return entry.fromDock; });
        // A mapped root can already show the dragged file. Resolve this
        // before Dock's copy fallback so a local reorder never makes a copy.
        const bool sameDesktopFolder = preview.targetKind == DropTargetKind::FolderMapping &&
            preview.targetContainer && preview.action == DropAction::Move && !sourceList.hasSearchResults &&
            std::ranges::all_of(sourceList.entries, [&](const auto& entry) {
                return !entry.desktopKey.empty() && snowdesktop::desktop_content_directory::IsTopLevelFile(
                    preview.targetWidget->sourceFolderPath, entry.filePath);
            });
        if (!sameDesktopFolder && preview.targetKind == DropTargetKind::FolderMapping && sourceFromDock &&
            preview.action == DropAction::Move &&
            std::ranges::any_of(sourceList.entries, [&](const auto& entry) {
                return entry.fromDock && CanPinExistingDesktopPaths({entry.filePath});
            }))
        {
            // Dock entries are layout references. A logical move out of Dock
            // must not physically remove the backing desktop file/shortcut.
            preview.action = DropAction::Copy;
            preview.consumeDockSource = true;
        }
        const bool reorder = !sourceList.hasSearchResults &&
            (sameDesktopFolder || sourceList.origin == preview.targetContainer) &&
            preview.action == DropAction::Move && (sourceList.librarySourceFolder.empty() ||
                PathsEqualInsensitive(sourceList.librarySourceFolder, preview.targetWidget->sourceFolderPath));
        if (preview.targetWidget->dateHeaders && reorder)
            return preview;
        preview.fileBacked = !reorder && IsDropFileBacked(sourceList, preview.targetKind, preview.action);
        if (preview.fileBacked && preview.targetKind == DropTargetKind::KeyedWidget &&
            preview.targetWidget && UsesWidgetContentStorage(*preview.targetWidget) &&
            (generalSettings_.nativeStorageWidgetsEnabled || !sourceList.hasOriginWidget ||
                sourceList.originWidgetId != preview.targetWidget->id))
        {
            const auto paths = sourceList.FilePaths();
            preview.storeInDockDirectory = generalSettings_.nativeStorageWidgetsEnabled ||
                (paths.size() == sourceList.entries.size() && AreDesktopContentPaths(paths));
        }
        for (const auto* entry : snowdesktop::desktop_icon_drop_order::WidgetInsertionSources(
                sourceList, savedPageIds_))
        {
            DropLanding landing;
            landing.kind = preview.targetKind == DropTargetKind::FolderMapping
                ? DropLandingKind::Folder
                : DropLandingKind::WidgetIndex;
            landing.sourceIndex = entry->sourceIndex;
            landing.widget = preview.targetWidget;
            if (preview.targetWidget)
                landing.widgetId = preview.targetWidget->id;
            landing.insertIndex = preview.insertIndex + preview.landings.size();
            if (preview.targetWidget)
                landing.cell = preview.targetWidget->gridCell;
            preview.landings.push_back(landing);
        }
        return preview;
    }

    return preview;
}

/**
 * @brief 构建外部文件拖入桌面的放置预览列表。
 * @param targetCell 目标网格单元格。
 * @param count 外部文件数量。
 * @return 拖拽预览列表。
 */
DropPreviewList DesktopApp::BuildExternalDesktopPreviewList(GridCell targetCell, size_t count,
    std::optional<POINT> point) const
{
    DragSourceList list;
    list.hasExternalFiles = true;
    for (size_t i = 0; i < count; ++i)
    {
        DragSourceEntry entry;
        entry.kind = DropSourceKind::ExternalFile;
        entry.sourceIndex = i;
        entry.originalSpan = {1, 1};
        list.entries.push_back(entry);
    }

    DropPreviewList preview;
    preview.targetKind = DropTargetKind::Desktop;
    preview.action = DropAction::Copy;
    preview.fileBacked = true;
    preview.anchorCell = targetCell;
    preview.landings = BuildDesktopLandings(list, targetCell, false);
    if (point) SetDesktopArrivalPreview(list, *point, preview);
    return preview;
}

/**
 * @brief 执行拖拽管线的完整流程（文件落地或内部移动）。
 * @param sourceList 拖拽源列表。
 * @param preview 拖拽预览列表。
 * @return 执行成功返回 true。
 */
