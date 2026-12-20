#include "app/app.h"
#include "drag_drop/pending_drop_rules.h"
#include "drag_drop/pending_drop_completion.h"
#include "drag_drop/pending_drop_placement.h"
#include "drag_drop/desktop_output_placement.h"
#include "drag_drop/file_drop_positions.h"
#include "icons/large_icon_renderer.h"
#include "layout/collection_titleless_rules.h"
#include "layout/item_visual_metrics.h"
#include "desktop_preview_source.h"
#include "desktop_preview_cache.h"
#include "widgets/folder_member_order.h"

// Desktop drop-preview rendering, caching and deferred placement.

std::uint64_t DesktopApp::BeginFileDropRead(const DropPreviewList& preview, bool present,
    const std::wstring& widgetId, const std::wstring& folderPath, bool popup,
    const std::vector<std::wstring>& knownPaths)
{
    PendingLandingCache cache;
    if (preview.targetKind == DropTargetKind::Desktop && !preview.pinMaterializedItemsToDock)
    {
        cache.hideDesktopPlacement = preview.hideDesktopPlacement;
        if (preview.desktopInsertion) cache.desktopInsertion = preview.desktopInsertion->target;
    }
    if (preview.pinMaterializedItemsToDock)
    {
        cache.dockMonitor = preview.dockMonitor;
        cache.dockInsertIndex = preview.dockInsertIndex;
        cache.dockSection = preview.dockSection;
    }
    else if (preview.targetKind == DropTargetKind::FolderMapping)
    {
        PendingFolderPlacement folder;
        folder.widgetId = popup ? dockFolderPopupMappingWidgetId_ : widgetId;
        folder.popupSourceId = popup ? PendingFolderPopupId() : std::wstring{};
        folder.sourceFolderPath = folderPath;
        folder.insertIndex = preview.insertIndex;
        folder.sourcePaths = knownPaths;
        cache.folderPlacements.push_back(std::move(folder));
    }
    else
    {
        auto landings = preview.landings;
        if (knownPaths.size() > landings.size() && !landings.empty())
        {
            if (landings.front().kind == DropLandingKind::DesktopCell)
                landings = BuildExternalDesktopPreviewList(landings.front().cell, knownPaths.size()).landings;
            else if (landings.front().kind == DropLandingKind::WidgetIndex)
                while (landings.size() < knownPaths.size())
                {
                    auto next = landings.back();
                    ++next.sourceIndex;
                    ++next.insertIndex;
                    landings.push_back(std::move(next));
                }
        }
        for (const auto& landing : landings)
        {
            PendingLandingEntry entry;
            entry.kind = landing.kind;
            entry.sourceIndex = landing.sourceIndex;
            entry.cell = landing.cell;
            entry.span = landing.span;
            entry.plannedPageSize = landing.plannedPageSize;
            entry.insertIndex = landing.insertIndex;
            entry.widgetId = landing.widgetId;
            cache.entries.push_back(std::move(entry));
        }
    }
    DragSourceList sources;
    // Delayed OLE data can expose a landing before it exposes any paths.
    // Keep the same per-source boundary available for a drag during the read.
    if (knownPaths.empty() && !cache.dockMonitor)
    {
        for (const auto& entry : cache.entries)
            cache.files.emplace_back().sourceIndex = entry.sourceIndex;
        if (cache.files.empty() && !cache.folderPlacements.empty()) cache.files.emplace_back();
    }
    for (const auto& path : knownPaths)
    {
        DragSourceEntry entry;
        entry.sourceIndex = sources.entries.size();
        entry.filePath = path;
        entry.displayName = FileNameFromPath(path);
        sources.entries.push_back(std::move(entry));
    }
    return BeginFileDropVisual(std::move(cache), present, &sources, preview.action, preview.readPlacement.get());
}

void DesktopApp::FinishFileDropRead(std::uint64_t id, DropPreviewList& preview)
{
    if (!id) return;
    auto read = TakeFileDropVisual(id);
    if (!read.visualId) return;
    for (auto& file : read.files) file.appearance.reset();
    preview.readPlacement = std::make_shared<PendingLandingCache>(std::move(read));
}

void DesktopApp::ContinueFileDropRead(const PendingLandingCache* read, PendingLandingCache& next)
{
    if (!read) return;
    for (auto& file : next.files)
    {
        const auto* old = read->FindFile(file.sourceIndex);
        if (old && !old->sourcePath.empty() && !PathsEqualInsensitive(old->sourcePath, file.sourcePath))
        {
            const auto match = std::ranges::find_if(read->files, [&](const auto& candidate) {
                return PathsEqualInsensitive(candidate.sourcePath, file.sourcePath);
            });
            if (match == read->files.end()) continue;
            old = &*match;
        }
        if (old) file.position = old->position;
        const auto previous = old ? old->sourceIndex : file.sourceIndex;
        if (fileDropDrag_.ticket == read->visualId && fileDropDrag_.sourceIndex == previous)
        {
            fileDropDrag_.ticket = next.visualId;
            fileDropDrag_.sourceIndex = file.sourceIndex;
            fileDropDrag_.appearance = file.appearance;
            fileDropDrag_.previewDirty = true;
        }
        const auto entry = std::ranges::find(next.entries, file.sourceIndex, &PendingLandingEntry::sourceIndex);
        if (entry == next.entries.end() || entry->kind != DropLandingKind::DesktopCell) continue;
        const auto prior = std::ranges::find(read->entries, previous, &PendingLandingEntry::sourceIndex);
        if (prior == read->entries.end() || !prior->reserved || prior->kind != DropLandingKind::DesktopCell) continue;
        // The expanded batch may already have allocated this cell to a
        // sibling. Swap reservations instead of publishing duplicate cells.
        for (auto& other : next.entries)
            if (&other != &*entry && snowdesktop::file_drop_positions::SameCell(other.cell, prior->cell))
            {
                other.cell = entry->cell;
                other.plannedPageSize = entry->plannedPageSize;
                break;
            }
        entry->cell = prior->cell;
        entry->plannedPageSize = prior->plannedPageSize;
        entry->reserved = true;
    }
}

std::uint64_t DesktopApp::BeginFileDropVisual(PendingLandingCache cache, bool present,
    const DragSourceList* sources, DropAction action, const PendingLandingCache* read)
{
    if (cache.entries.empty() && cache.folderPlacements.empty() && !cache.dockMonitor &&
        !cache.dropSelectionRevision && !cache.desktopInsertion) return 0;
    const auto id = ++nextFileDropVisual_;
    const bool dock = cache.dockMonitor != nullptr;
    cache.visualId = id;
    cache.movingFiles = action == DropAction::Move;
    if (sources) CaptureFileDropAppearance(cache, *sources);
    ContinueFileDropRead(read, cache);
    cache.UpdateMovedSourceKeys();
    cache.waitingForFiles = true;
    cache.active = true;
    pendingLandingCaches_.push_back(std::move(cache));
    fileDropLayouts_.clear();
    if (desktopAutoArrangeMode_ && desktopItemsReady_ &&
        snowdesktop::file_drop_positions::IsDesktop(pendingLandingCaches_.back()) &&
        ArrangeDesktopIcons(*desktopAutoArrangeMode_, desktopAutoArrangeAscending_, true))
    {
        if (!dragSession_.HasContext() && GetDesktopGrid()) GetDesktopGrid()->InvalidateSlots();
        InvalidateDragStaticScene();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    InvalidateFileDropVisual(pendingLandingCaches_.back(), true);
    if (present && hwnd_)
    {
        PresentDesktopPointerUpdate();
        if (dock) InvalidateFloatingDockWindow(true);
        else if (ShouldShowFloatingPopupWindow()) InvalidateFloatingPopupWindow(true);
        FlushPendingCompositionCommit();
    }
    return id;
}

PendingLandingCache DesktopApp::TakeFileDropVisual(std::uint64_t id)
{
    if (!id) return {};
    const auto found = std::find_if(pendingLandingCaches_.begin(), pendingLandingCaches_.end(),
        [id](const auto& cache) { return cache.waitingForFiles && cache.visualId == id; });
    if (found == pendingLandingCaches_.end()) return {};
    auto cache = std::move(*found);
    pendingLandingCaches_.erase(found);
    fileDropLayouts_.clear();
    cache.waitingForFiles = false;
    InvalidateFileDropVisual(cache, true);
    // Take and Complete run in one UI callback. Repack only after successful
    // outputs have been republished, so a cancellation closes just its holes.
    const bool desktop = desktopAutoArrangeMode_ && snowdesktop::file_drop_positions::IsDesktop(cache);
    if (desktop || id == fileDropDrag_.ticket)
        uiAnimationScheduler_.ScheduleOnce(0, [this, desktop, id](auto) {
            if (exitRequested_) return;
            if (fileDropDrag_.ticket == id && fileDropDrag_.result.empty() &&
                std::ranges::none_of(pendingLandingCaches_, [&](const auto& request) {
                    return request.visualId == id && request.FindFile(fileDropDrag_.sourceIndex);
                }))
                RouteFileDropPointer(WM_CANCELMODE, {});
            if (!desktop || !ApplyDesktopAutoArrange()) return;
            if (auto* grid = GetDesktopGrid()) grid->InvalidateSlots();
            InvalidateDragStaticScene();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        });
    QueueDragPageCleanup();
    return cache;
}

void DesktopApp::InvalidateFileDropVisual(const PendingLandingCache& cache, bool layoutChanged)
{
    if (layoutChanged && fileDropDrag_.ticket)
    {
        fileDropDrag_.hitBounds = {};
        fileDropDrag_.freeCell.Clear();
    }
    if (!hwnd_) return;
    if (cache.dockMonitor)
    {
        for (const auto& container : containers_)
            if (auto* dock = dynamic_cast<DockContainer*>(container.get()); dock && dock->GetMonitor() == cache.dockMonitor)
            {
                if (layoutChanged) dock->InvalidateSlots();
                const RECT bounds = dock->GetAnimationVisualBounds();
                InvalidateRect(hwnd_, &bounds, FALSE);
                if (auto* host = FindPersistentDockHost(dock)) InvalidateFloatingDockWindow(*host, false);
            }
    }
    RECT dirty{};
    std::unordered_set<std::wstring> owners;
    bool popup = false;
    if (cache.movingFiles)
    {
        owners.insert(cache.originWidgetId);
        std::unordered_set<std::wstring> folders;
        for (const auto& file : cache.files)
        {
            UnionRect(&dirty, &dirty, &file.sourceBounds);
            folders.insert(snowdesktop::shell_refresh::FolderKey(std::filesystem::path(file.sourcePath).parent_path().wstring()));
        }
        for (const auto& widget : widgets_)
            if (widget.type == DesktopWidgetType::FolderMapping && folders.contains(snowdesktop::shell_refresh::FolderKey(widget.sourceFolderPath)))
                owners.insert(widget.id);
        popup = dockFolderPopupOpen_ && folders.contains(snowdesktop::shell_refresh::FolderKey(dockFolderPopupWidget_.sourceFolderPath));
    }
    for (const auto& entry : cache.entries)
    {
        if (entry.kind == DropLandingKind::DesktopCell)
        {
            const RECT rect = GetGridRect(gridPages_, entry.cell, entry.span);
            UnionRect(&dirty, &dirty, &rect);
        }
        else owners.insert(entry.widgetId);
    }
    const auto popupId = cache.folderPlacements.empty() ? std::wstring{} : PendingFolderPopupId();
    for (const auto& folder : cache.folderPlacements)
    {
        owners.insert(folder.widgetId);
        popup |= !folder.popupSourceId.empty() && folder.popupSourceId == popupId;
    }
    if (const auto* open = GetOpenPopupWidget()) popup |= owners.contains(open->id);
    if (popup && folderPreview_ && folderPreview_->inlineBounds) owners.insert(folderPreview_->hostWidgetId);
    for (const auto& owner : owners)
    {
        auto group = FindCollectionGroupIndexForChild(owner);
        if (group >= widgets_.size()) group = FindFileGroupIndexForChild(owner);
        const auto index = group < widgets_.size() ? group : FindWidgetIndexById(owner);
        if (index >= widgets_.size()) continue;
        const auto& widget = widgets_[index];
        popup |= GetOpenPopupWidget() == &widget;
        UnionRect(&dirty, &dirty, &widget.bounds);
    }
    if (layoutChanged && !dragSession_.HasContext())
    {
        for (const auto& container : containers_)
        {
            auto* view = dynamic_cast<WidgetContainer*>(container.get());
            if (!view || !view->GetWidgetData()) continue;
            const auto* content = view->GetContentViewData();
            if (!owners.contains(view->GetWidgetData()->id) && !(content && owners.contains(content->id))) continue;
            if (auto* group = dynamic_cast<FileGroup*>(view))
                if (auto* source = group->GetActiveSourceContainer()) source->InvalidateSlots();
            view->InvalidateSlots();
        }
        if (popup && dockFolderPopupContainer_) dockFolderPopupContainer_->InvalidateSlots();
    }
    if (popup)
    {
        UnionRect(&dirty, &dirty, &popupRect_);
        InvalidateCollectionPopupContent();
        InvalidateFloatingPopupWindow(false);
    }
    if (!IsRectEmpty(&dirty)) InvalidateRect(hwnd_, &dirty, FALSE);
}

void DesktopApp::DrawFileDropPlaceholders(ID2D1DeviceContext* context, const DesktopWidget* widget,
    WidgetContainer* view, const RECT* popup)
{
    if (pendingLandingCaches_.empty() && !fileDropDrag_.ticket) return;
    const auto& drag = fileDropDrag_;
    const auto* model = !popup && view ? view->GetContentViewData() : widget;
    const bool showDrag = drag.dragging && !drag.dock && !IsRectEmpty(&drag.marker) &&
        (model ? drag.InMemberView(model) :
            !widget && !drag.page.empty());
    if (!widget)
    {
        for (const auto& request : pendingLandingCaches_)
        {
            if (!snowdesktop::file_drop_positions::IsDesktop(request)) continue;
            for (const auto& entry : request.entries)
            {
                if (entry.kind != DropLandingKind::DesktopCell ||
                    drag.HidesPending(request.visualId, entry.sourceIndex)) continue;
                const auto* file = request.FindFile(entry.sourceIndex);
                DrawPendingFile(context, GetGridRect(gridPages_, entry.cell, entry.span),
                    file ? file->appearance.get() : nullptr);
            }
        }
        if (showDrag) DrawDesktopFileMarker(context, drag.marker, drag.insertion);
        return;
    }

    const auto& layout = FileDropMemberLayout(*widget, popup ? nullptr : view);
    if (layout.gaps.empty() && !showDrag) return;
    const RECT viewport = popup ? GetCollectionPopupContentRect(*popup) : view->GetContentViewportRect();
    const bool light = popup ? collectionPopupLightTheme_ : view->UsesLightContentTheme();
    const bool list = popup ? UsesCollectionPopupList(*widget) :
        view->GetContentViewData() && view->GetContentViewData()->listMode;
    const bool privateView = popup ? IsWidgetPrivacyActive(*widget, *popup, lastMousePoint_) :
        view->IsPrivacyActive();
    int titlelessIconSize = 0;
    if (!popup && !view->IsPopupHosted() &&
        widget->type == DesktopWidgetType::Collection && widget->scrollContainerMode &&
        snowdesktop::collection_titleless_rules::IsActive(widget->largeFolderTitleless,
            widget->gridSpan.columns, widget->gridSpan.rows))
    {
        const auto metrics = view->GetItemVisualMetrics();
        titlelessIconSize = snowdesktop::collection_titleless_rules::ResolveScrollingLayout(
            viewport, list ? metrics.listIconSize : metrics.iconSize, metrics.sideInset,
            list ? view->GetListSpacing() : view->GetScrollingIconSpacing()).iconSize;
    }
    context->PushAxisAlignedClip(ToD2DRect(viewport), D2D1_ANTIALIAS_MODE_ALIASED);
    for (const auto& gap : layout.gaps)
    {
        const bool single = !popup && view->IsSingleCellPresentation();
        if (drag.HidesPending(gap.ticket, gap.sourceIndex))
        {
            if (single) break;
            continue;
        }
        const RECT rect = popup ? FileDropPopupCell(*popup, gap.position) :
            single ? view->GetBodyRect() : view->GetMemberLayoutRect(gap.position);
        RECT visible{};
        const bool inView = IntersectRect(&visible, &rect, &viewport) != FALSE;
        if (inView && titlelessIconSize)
        {
            const auto* file = privateView ? nullptr : gap.file.get();
            const RECT icon = snowdesktop::ResolveCenteredIconRect(rect, titlelessIconSize);
            auto* bitmap = file && file->iconBitmap ? GetTargetIconBitmap(
                context, file->iconBitmap, file->fullPath, file->iconIsMediaThumbnail) : nullptr;
            if (bitmap)
                DrawIconBitmap(context, bitmap, icon, 0.7f * view->MemberIconOpacity());
            else
                DrawPlaceholderIcon(context, file ? file->sysIconIndex : -1, icon,
                    0.4f * view->MemberIconOpacity(), false);
        }
        else if (inView)
            DrawPendingFile(context, rect, privateView ? nullptr : gap.file.get(), view, list, light);
        if (single) break;
    }
    if (showDrag)
    {
        const Slot target(view, drag.marker, 0, SlotLifetime::TransientDragTarget);
        target.DrawDropIndicatorWithStyle(context, !drag.insertion ? HitRegion::Empty :
            drag.after ? HitRegion::SortAfter : HitRegion::SortBefore,
            drag.horizontalBar ? BarStyle::HBar : BarStyle::VBar, drag.pad);
    }
    context->PopAxisAlignedClip();
}

bool DesktopApp::ApplyPendingFolderPlacements(DesktopWidget& targetWidget,
    const std::wstring& widgetId, const std::wstring& popupSourceId)
{
    fileDropLayouts_.clear();
    bool changed = false;
    for (auto& cache : pendingLandingCaches_)
        changed = ApplyPendingFolderPlacements(cache, targetWidget, widgetId, popupSourceId) || changed;
    std::erase_if(pendingLandingCaches_, [](const auto& cache) { return !cache.active; });
    return changed;
}

bool DesktopApp::ApplyPendingFolderPlacements(
    PendingLandingCache& cache, DesktopWidget& targetWidget,
    const std::wstring& widgetId,
    const std::wstring& popupSourceId)
{
    const bool livePopup = &targetWidget == &dockFolderPopupWidget_;
    // A pinned mapping and its popup share an ordering model. Apply a drop
    // made into the popup to that view first so its icons get the selection.
    if (cache.dropSelectionRevision && !livePopup && !widgetId.empty() && dockFolderPopupOpen_ &&
        std::ranges::any_of(cache.folderPlacements, [&](const auto& placement) {
            return !placement.popupSourceId.empty() && placement.popupSourceId == PendingFolderPopupId() &&
                PathsEqualInsensitive(placement.sourceFolderPath, dockFolderPopupWidget_.sourceFolderPath);
        })) return false;
    return snowdesktop::pending_drop::ApplyFolder(cache, targetWidget, widgetId, popupSourceId,
        MatchPendingName, ToUpperInvariant, PathsEqualInsensitive, [&](const auto& paths) {
            if (fileDropDrag_.ticket && fileDropDrag_.ticket == cache.visualId)
                if (const auto* file = cache.FindFile(fileDropDrag_.sourceIndex); file && !file->destination.empty() &&
                    std::ranges::find(paths, file->destination) != paths.end() &&
                    std::ranges::none_of(cache.folderPlacements, [&](const auto& group) {
                        return group.existingPaths.contains(ToUpperInvariant(file->destination));
                    }))
                    fileDropDrag_.result = file->destination;
            if (!cache.dropSelectionRevision || (!livePopup && widgetId.empty())) return;
            std::unordered_set<std::wstring> outputPaths;
            for (const auto& path : paths) outputPaths.insert(ToUpperInvariant(path));
            std::vector<FolderEntry*> selected;
            for (auto& entry : targetWidget.folderEntries)
                if (outputPaths.contains(ToUpperInvariant(entry.fullPath))) selected.push_back(&entry);
            if (selected.empty() || !BeginDropResultSelection(cache.dropSelectionRevision)) return;
            for (auto* entry : selected) entry->selected = true;
            // Clearing the source selection can also change pixels outside
            // the target directory's normal refresh bounds.
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        });
}

void DesktopApp::ApplyPendingFolderPreviewPlacements(
    const snowdesktop::shell_refresh::FolderSnapshot& snapshot)
{
    if (!snapshot.complete || pendingLandingCaches_.empty()) return;
    fileDropLayouts_.clear();
    const auto key = snowdesktop::shell_refresh::FolderKey(snapshot.path);
    const auto popupId = L"folder-preview:" + key;
    const auto matches = [&](const PendingFolderPlacement& placement) {
        return placement.popupSourceId == popupId;
    };
    if (std::none_of(pendingLandingCaches_.begin(), pendingLandingCaches_.end(),
            [&](const auto& cache) {
                return !cache.waitingForFiles && std::any_of(cache.folderPlacements.begin(), cache.folderPlacements.end(), matches);
            })) return;

    auto sort = folderPreviewSort_.Get(key);
    if (sort.mode != snowdesktop::folder_sort_rules::kManual)
    {
        // A position selected in the currently displayed order is valid even
        // before the directory has its first manual sort preference.
        for (auto& cache : pendingLandingCaches_)
        {
            if (cache.waitingForFiles) continue;
            std::erase_if(cache.folderPlacements, [&](const PendingFolderPlacement& placement) {
                if (!matches(placement)) return false;
                const auto& atDrop = placement.previewSortAtDrop;
                return !atDrop || atDrop->mode != sort.mode || atDrop->ascending != sort.ascending;
            });
            cache.active = !cache.entries.empty() || !cache.folderPlacements.empty();
        }
        std::erase_if(pendingLandingCaches_, [](const auto& cache) { return !cache.active; });
    }
    // The active directory preview uses the same reconciliation on its live
    // model. Inactive previews only need the stored order.
    if (folderPreview_ && dockFolderPopupOpen_ &&
        PathsEqualInsensitive(dockFolderPopupWidget_.sourceFolderPath, snapshot.path)) return;

    DesktopWidget target;
    target.sourceFolderPath = snapshot.path;
    target.folderEntries = snapshot.entries;
    target.folderSortMode = sort.mode;
    target.folderSortAscending = sort.ascending;
    target.itemKeys = std::move(sort.order);
    snowdesktop::folder_member_order::Refresh(target, ToUpperInvariant);
    if (ApplyPendingFolderPlacements(target, {}, popupId) &&
        !folderPreviewSort_.Set(key, {target.folderSortMode, target.folderSortAscending, std::move(target.itemKeys)}))
        MessageBeep(MB_ICONWARNING);
}

void DesktopApp::DrawDesktopFileMarker(ID2D1DeviceContext* context, const RECT& bounds, bool insertion)
{
    if (insertion)
        DrawD2DRoundedRectangle(context, bounds, 2.0f,
            D2D1::ColorF(0.39f, 0.66f, 1.0f, 1.0f), D2D1::ColorF(0, 0.0f), 0.0f);
    else
        DrawD2DRoundedRectangle(context, bounds, 6.0f,
            D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.12f),
            D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.50f), 2.0f);
}

void DesktopApp::DrawDesktopDropPreviewList(ID2D1DeviceContext* ctx,
    const DropPreviewList& preview)
{
    if (!ctx) return;
    if (preview.desktopInsertion)
        DrawDesktopFileMarker(ctx, preview.desktopInsertion->line, true);
    if (preview.hideDesktopPlacement &&
        std::ranges::none_of(preview.landings, &DropLanding::showManualDesktopPlacement)) return;
    const snowdesktop::desktop_preview_source::Lookup sourceLookup(items_, dragSession_.IsActive());
    for (const auto& landing : preview.landings)
    {
        if (landing.kind != DropLandingKind::DesktopCell ||
            (preview.hideDesktopPlacement && !landing.showManualDesktopPlacement)) continue;
        GridSpan span{
            std::max(1, landing.span.columns),
            std::max(1, landing.span.rows)
        };
        RECT targetRect = GetGridRect(gridPages_, landing.cell, span);
        if (dragSession_.IsActive())
        {
            const auto& sources = dragSession_.SourceList().entries;
            const auto source = std::find_if(sources.begin(), sources.end(),
                [&](const auto& entry) { return entry.sourceIndex == landing.sourceIndex; });
            const auto* sourceItem = source != sources.end() ? sourceLookup.Find(*source) : nullptr;
            if (sourceItem)
            {
                DesktopWidget geometry; geometry.bounds = targetRect; geometry.gridCell = landing.cell;
                if (const auto* page = FindGridPage(gridPages_, landing.cell.pageId)) geometry.cellScale = GetGridPageCuScale(*page);
                const auto config = snowdesktop::large_icon_render_rules::ResolveComponentRadius(
                    EffectiveLargeIconConfig(*sourceItem), CurrentPersonalization().cornerRadius);
                snowdesktop::large_icon_renderer::DrawPlacementPreview(ctx, config, GetStandaloneWidgetFrameRect(geometry),
                    GetItemLayoutScale(targetRect), true, &targetRect);
                continue;
            }
        }
        DrawDesktopFileMarker(ctx, targetRect, false);
    }
}

/**
 * @brief 获取或重建缓存的桌面放置预览。
 *
 * 拖拽渲染每帧调用 DrawDropPreview → BuildDropPreviewList → BuildDesktopLandings，
 * 后者遍历全部 items/widgets 搜索空位。当鼠标位置/动作/目标不变时复用缓存，
 * 避免每帧重建导致卡顿（尤其阶段2-4全页/跨页/新建页搜索）。
 */
const DropPreviewList& DesktopApp::GetCachedDesktopDropPreview(
    bool hasItemDrag, const DragSourceList& sourceList,
    Container* target, Slot* slot, HitRegion region, int mods, POINT dragPoint)
{
    const size_t externalCount = hasItemDrag ? 0 : static_cast<size_t>(std::max(1, dragDropController_.ExternalSummary().fileCount));
    return snowdesktop::desktop_preview_cache::Read(
        {cachedDropPreview_, cachedDropPreviewPoint_, cachedDropPreviewMods_, cachedDropPreviewTarget_, cachedDropPreviewSlot_,
            cachedDropPreviewRegion_, cachedDropPreviewHasItems_, cachedDropPreviewSourceCount_,
            cachedDropPreviewSceneRevision_, cachedDropPreviewExternalCount_},
        {hasItemDrag, dragPoint, mods, target, slot, region, sourceList.entries.size(), dragSession_.StaticSceneRevision(), externalCount},
        [&] { return BuildDropPreviewList(sourceList, target, slot, region, mods, dragPoint); },
        [&]() -> DropPreviewList {
            GridCell targetCell = CellFromPoint(dragPoint);
            if (targetCell.pageId.empty()) return {};
            return BuildExternalDesktopPreviewList(targetCell, externalCount, dragPoint);
        });
}

/**
 * @brief 将新创建的文件分配到网格位置或组件中。
 */
bool DesktopApp::ApplyPendingPlacement(bool desktopOnly, std::vector<std::wstring>& largeIconCopies)
{
    if (desktopOnly && std::any_of(pendingLandingCaches_.begin(), pendingLandingCaches_.end(),
        [](const auto& cache) {
            return cache.active && !cache.waitingForFiles && !cache.entries.empty() &&
                (cache.dockMonitor || std::any_of(cache.entries.begin(), cache.entries.end(),
                    [](const auto& entry) {
                        return entry.kind != DropLandingKind::DesktopCell && entry.kind != DropLandingKind::None;
                    }));
        })) return false;

    fileDropLayouts_.clear();
    bool changed = false;
    std::unordered_set<std::wstring> claimed;
    for (auto& cache : pendingLandingCaches_)
        changed = ApplyPendingPlacement(cache, claimed, largeIconCopies) || changed;
    std::erase_if(pendingLandingCaches_, [](const auto& cache) { return !cache.active; });
    QueueDragPageCleanup();
    return changed;
}

bool DesktopApp::ApplyPendingPlacement(PendingLandingCache& cache,
    std::unordered_set<std::wstring>& claimed, std::vector<std::wstring>& largeIconCopies)
{
    if (!cache.active || cache.waitingForFiles || cache.entries.empty()) return false;
    auto usedSlots = snowdesktop::desktop_output_placement::Used(widgets_, items_, claimed, cache.existingDesktopKeys,
        ToUpperInvariant, [this](const auto& widget) { return IsGroupedWidget(widget); },
        [this](const auto& item) { return IsItemInAnyWidget(item); });
    for (const auto& other : pendingLandingCaches_)
        if (&other != &cache && snowdesktop::file_drop_positions::IsDesktop(other))
            for (const auto& entry : other.entries)
                if (entry.kind == DropLandingKind::DesktopCell)
                    MarkGridArea(usedSlots, entry.cell, entry.span);
    const bool hasLargeIconCopies = std::any_of(cache.entries.begin(), cache.entries.end(),
        [](const auto& landing) { return landing.copiedLargeIcon.has_value(); });
    if (hasLargeIconCopies)
    {
        // Files enumerated alongside the copies can already occupy a cell
        // even if they have no landing to reconcile in this operation.
        std::unordered_set<std::wstring> outputPaths;
        for (const auto& landing : cache.entries)
            if (!landing.createdPath.empty()) outputPaths.insert(ToUpperInvariant(landing.createdPath));
        for (const auto& item : items_)
            if (!item.name.empty() && !IsItemInAnyWidget(item) && !outputPaths.contains(ToUpperInvariant(item.parsingName)))
                MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
    }
    auto findWidgetContainer = [&](const std::wstring& widgetId) -> WidgetContainer* {
        for (auto& container : containers_)
        {
            auto* widget = dynamic_cast<WidgetContainer*>(container.get());
            DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
            if (data && data->id == widgetId)
                return widget;
        }
        const size_t groupedIndex =
            FindCollectionGroupIndexForChild(widgetId);
        if (groupedIndex < widgets_.size())
            for (auto& container : containers_)
            {
                auto* widget =
                    dynamic_cast<WidgetContainer*>(
                        container.get());
                if (widget &&
                    widget->GetWidgetData() ==
                        &widgets_[groupedIndex])
                    return widget;
            }
        return nullptr;
    };

    // Mapped-folder snapshots arrive independently of the desktop read.
    // Only their fresh enumeration can reconcile folder placements. Using
    // the current widget entries here could consume a batch before its files
    // appear in that old directory list.
    std::optional<bool> selectResults;
    std::vector<std::wstring> arrivalKeys;
    std::unordered_set<std::wstring> touched;
    const bool changed = snowdesktop::pending_drop::ApplyEntries(cache, widgets_, items_, claimed,
        ToUpperInvariant,
        [](const DesktopItem& item, const std::wstring& sourceName) {
            return MatchPendingName(item.name, sourceName) ||
                (!item.parsingName.empty() && MatchPendingName(FileNameFromPath(item.parsingName), sourceName));
        },
        [&](const PendingLandingEntry& landing, const std::wstring& key) {
            auto* widget = findWidgetContainer(landing.widgetId);
            return !widget || landing.action == DropAction::Link || widget->AllowsDesktopKey(key);
        },
        [&](DesktopItem& item, const PendingLandingEntry& landing) {
            snowdesktop::desktop_output_placement::Services services;
            services.reference = [this]() -> const GridPage* {
                auto monitorOrder = BuildMonitorRenderOrder();
                return !monitorOrder.empty()
                    ? &gridPages_[monitorOrder.back()] : GetFirstPageGridPage();
            };
            services.findFree = [this](GridSpan span, auto& used, GridCell& found, const auto& page, int slot) {
                return TryFindFreeCell(span, used, found, page, slot);
            };
            services.slot = [this](const auto& cell) { return SlotFromCell(gridPages_, cell); };
            const snowdesktop::desktop_output_placement::State state{
                savedPageIds_, savedPageColumns_, savedPageRows_, gridPages_};
            if (!landing.copiedLargeIcon || landing.createdPath.empty() || !CanEditLargeIcons())
            {
                const auto previousPage = cache.hideDesktopPlacement ? item.gridCell.pageId : std::wstring{};
                const bool placed = snowdesktop::desktop_output_placement::Place(state, item, landing, usedSlots, services);
                if (placed && !previousPage.empty() && previousPage != item.gridCell.pageId)
                    QueueDragPageCleanup(true);
                if (!landing.reserved && cache.desktopInsertion && (placed || !item.gridCell.pageId.empty()))
                {
                    arrivalKeys.push_back(item.layoutKey);
                    return true;
                }
                return placed;
            }

            auto placement = landing;
            if (placement.cell.pageId.empty()) placement.cell = item.gridCell;
            const auto initialSpan = item.gridSpan;
            item.gridSpan = placement.span;
            if (!snowdesktop::desktop_output_placement::Place(state, item, placement, usedSlots, services))
            {
                // Retain the configured size even if the desktop has shrunk
                // or the planned cells were taken while the copy was running.
                item.gridSpan = initialSpan;
                if (!snowdesktop::desktop_output_placement::Place(state, item, placement, usedSlots, services))
                    MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
            }
            item.largeIcon = landing.copiedLargeIcon;
            largeIconCopies.push_back(item.layoutKey);
            return true;
        },
        [&](const std::wstring& id) {
            RefreshCollectedKeysCache();
            touched.insert(id);
            if (auto* widget = findWidgetContainer(id)) widget->InvalidateSlots();
        },
        [&](DesktopItem& item, const PendingLandingEntry& landing, bool wasSelected) {
            if (fileDropDrag_.ticket && fileDropDrag_.ticket == cache.visualId &&
                fileDropDrag_.sourceIndex == landing.sourceIndex &&
                !cache.existingDesktopKeys.contains(ToUpperInvariant(item.layoutKey)))
                fileDropDrag_.result = item.layoutKey;
            if (!item.iconBitmap)
            {
                if (const auto* source = cache.FindFile(landing.sourceIndex); source && source->appearance)
                {
                    const auto& appearance = *source->appearance;
                    if (item.sysIconIndex < 0) item.sysIconIndex = appearance.sysIconIndex;
                    if (appearance.iconBitmap)
                    {
                        item.iconBitmap = static_cast<HBITMAP>(CopyImage(
                            appearance.iconBitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
                        if (item.iconBitmap)
                        {
                            item.iconBitmapSize = appearance.iconBitmapSize;
                            item.iconIsMediaThumbnail = appearance.iconIsMediaThumbnail;
                        }
                    }
                }
            }
            if (!cache.dropSelectionRevision || landing.createdPath.empty()) return;
            if (!selectResults)
                selectResults = BeginDropResultSelection(cache.dropSelectionRevision);
            item.selected = *selectResults || wasSelected;
        });
    for (const auto& id : touched)
    {
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) continue;
        auto& widget = widgets_[index];
        const int mode = snowdesktop::file_drop_positions::SortMode(widget);
        if (mode != snowdesktop::folder_sort_rules::kManual)
            SortWidgetContents(index, mode, widget.contentSortAscending, false);
        else
            snowdesktop::file_drop_positions::Restore(widget.itemKeys, cache, cache.existingDesktopKeys,
                [](const auto& name) -> const auto& { return name; });
    }
    if (cache.desktopInsertion && !arrivalKeys.empty())
        return ApplyDesktopIconArrival(*cache.desktopInsertion, arrivalKeys) || changed;
    return changed;
}

// ── 网格全局函数 ──────────────────────────────────────────

/**
 * @brief 根据页面 ID 在页面列表中查找对应的网格页面。
 * @param pages 页面列表。
 * @param pageId 页面 ID。
 * @return 找到的页面指针，未找到返回 nullptr。
 */
