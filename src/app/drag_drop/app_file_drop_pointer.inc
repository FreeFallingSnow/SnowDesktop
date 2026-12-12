// A placeholder may move only inside its current container. Capture lives on
// the desktop window so replacing a popup view or rebuilding a grid during
// Shell completion cannot leave a borrowed slot in the input state.
bool DesktopApp::RouteFileDropPointer(UINT message, POINT point)
{
    namespace pointer = snowdesktop::private_pointer;
    auto& drag = fileDropDrag_;
    if (message == WM_LBUTTONDOWN)
    {
        if (drag.ticket || !hwnd_ || !ResolveFileDropPointer(point, true, false)) return false;
        drag.down = drag.current = point;
        drag.capture = hwnd_;
        pointer::SetPointerCapture(hwnd_);
        if (pointer::Capture() != hwnd_) drag = {};
        return true;
    }
    if (!drag.ticket) return false;
    const bool release = message == WM_LBUTTONUP;
    const bool cancel = message == WM_CANCELMODE;
    RECT dirty = drag.marker;
    UnionRect(&dirty, &dirty, &drag.ghost);
    if (!cancel)
    {
        drag.current = point;
        drag.dragging |= std::abs(point.x - drag.down.x) >= GetSystemMetrics(SM_CXDRAG) ||
            std::abs(point.y - drag.down.y) >= GetSystemMetrics(SM_CYDRAG);
        if (drag.dragging)
        {
            drag.marker = {};
            drag.ghost = {};
            if (ResolveFileDropPointer(point, false, release) && !release)
            {
                if (!drag.dock)
                {
                    const LONG half = std::clamp(std::max(drag.marker.right - drag.marker.left,
                        drag.marker.bottom - drag.marker.top) / 2, 24L, 48L);
                    drag.ghost = {point.x - half, point.y - half, point.x + half, point.y + half};
                    InflateRect(&drag.ghost, 12, 6);
                }
                UnionRect(&dirty, &dirty, &drag.ghost);
                UnionRect(&dirty, &dirty, &drag.marker);
            }
        }
    }
    const auto dock = drag.dock;
    const bool popup = drag.popup;
    if (cancel || release)
    {
        const HWND captured = drag.capture;
        drag = {};
        if (pointer::Capture() == captured) pointer::ReleasePointerCapture();
    }
    if (!IsRectEmpty(&dirty))
    {
        InflateRect(&dirty, 6, 8);
        InvalidateRect(hwnd_, &dirty, FALSE);
    }
    if (popup) InvalidateFloatingPopupWindow(false);
    if (dock) InvalidateFloatingDockWindow(false);
    return true;
}

bool DesktopApp::ResolveFileDropPointer(POINT point, bool press, bool commit)
{
    namespace positions = snowdesktop::file_drop_positions;
    namespace occupancy = snowdesktop::grid_occupancy;
    auto& drag = fileDropDrag_;
    const auto request = std::ranges::find(pendingLandingCaches_, drag.ticket, &PendingLandingCache::visualId);
    if (!press && drag.result.empty() && request == pendingLandingCaches_.end()) return false;
    auto* popup = GetOpenPopupWidget();
    const bool overPopup = popup && IsPointOccludedByOpenPopup(point);
    auto* dock = overPopup ? nullptr : GetDockContainerAtPoint(point);
    if (dock || (!press && drag.dock))
    {
        if (!dock) return false;
        if (press)
        {
            const auto* hit = dock->PendingFileAt(point);
            if (!hit) return false;
            for (const auto& cache : pendingLandingCaches_)
                if (cache.waitingForFiles && cache.dockMonitor == dock->GetMonitor())
                    for (const auto& file : cache.files)
                        if (file.appearance.get() == hit)
                        {
                            drag.ticket = cache.visualId;
                            drag.sourceIndex = file.sourceIndex;
                            drag.appearance = file.appearance;
                            drag.dock = cache.dockMonitor;
                            drag.dockFiles = cache.dockSection ? *cache.dockSection == DockEntrySection::Files :
                                file.appearance->isDirectory;
                            return true;
                        }
            return false;
        }
        if (drag.dock != dock->GetMonitor() || !drag.appearance) return false;
        const size_t at = dock->PendingFileBoundary(point, drag.dockFiles);
        drag.dockIndex = at;
        drag.marker = dock->GetInteractiveBounds();
        if (!commit) return true;
        if (!drag.result.empty())
        {
            const auto index = std::ranges::find_if(dockEntries_, [&](const auto& entry) {
                return entry.type == DockEntryType::DesktopItem && PathsEqualInsensitive(entry.reference, drag.result);
            });
            if (index == dockEntries_.end()) return false;
            auto destination = dockEntries_.begin() + static_cast<std::ptrdiff_t>(std::min(at, dockEntries_.size()));
            if (index < destination) std::rotate(index, index + 1, destination);
            else if (index > destination) std::rotate(destination, index, index + 1);
            RequestLayoutSave();
            LayoutItems();
        }
        else
        {
            const auto file = std::ranges::find(request->files, drag.sourceIndex, &PendingLandingCache::FileVisual::sourceIndex);
            if (file == request->files.end()) return false;
            file->position = PendingLandingCache::Boundary{at,
                at < dockEntries_.size() ? dockEntries_[at].reference : std::wstring{}, 0};
            InvalidateFileDropVisual(*request, true);
        }
        return true;
    }

    const size_t widgetIndex = overPopup ? widgets_.size() : HitTestStandaloneWidgetIndex(point);
    if (overPopup || widgetIndex < widgets_.size() || (!press && !drag.owner.empty()))
        return ResolveFileDropMember(point, press, commit, overPopup ? popup : nullptr, widgetIndex);
    if (desktopIconsHidden_ || (desktopAutoArrangeMode_ && !IsDesktopIconInsertionMode())) return false;

    const auto cell = CellFromPoint(point);
    const auto* page = FindGridPage(gridPages_, cell.pageId);
    if (!page || !PtInRect(&page->bounds, point)) return false;
    if (press)
    {
        for (const auto& cache : pendingLandingCaches_)
        {
            if (!positions::IsDesktop(cache)) continue;
            for (const auto& entry : cache.entries)
            {
                if (!positions::IsOrdinary(entry) || !positions::SameCell(entry.cell, cell)) continue;
                const auto* file = cache.FindFile(entry.sourceIndex);
                drag.ticket = cache.visualId;
                drag.sourceIndex = entry.sourceIndex;
                if (file) drag.appearance = file->appearance;
                drag.page = cell.pageId;
                return true;
            }
        }
        return false;
    }
    if (cell.pageId != drag.page) return false;

    GridCell* source = nullptr;
    std::vector<GridCell*> cells;
    occupancy::Slots used;
    for (const auto& widget : widgets_)
        if (!IsGroupedWidget(widget) && widget.gridCell.pageId == cell.pageId && !widget.barPlacement.ReplacesDesktop())
            occupancy::MarkWidget(used, widget);
    for (auto& item : items_)
    {
        if (item.gridCell.pageId != cell.pageId || item.name.empty() || IsItemInAnyWidget(item)) continue;
        const bool ordinary = !item.largeIcon && item.gridSpan.columns == 1 && item.gridSpan.rows == 1;
        if (ordinary) cells.push_back(&item.gridCell);
        if (ordinary && !drag.result.empty() && PathsEqualInsensitive(item.layoutKey, drag.result)) source = &item.gridCell;
        else if (!ordinary || !desktopAutoArrangeMode_) occupancy::Mark(used, item.gridCell, item.gridSpan);
    }
    for (auto& cache : pendingLandingCaches_)
    {
        if (!positions::IsDesktop(cache)) continue;
        for (auto& entry : cache.entries)
        {
            if (entry.cell.pageId != cell.pageId || entry.kind != DropLandingKind::DesktopCell) continue;
            const bool ordinary = positions::IsOrdinary(entry);
            if (ordinary) cells.push_back(&entry.cell);
            if (ordinary && cache.visualId == drag.ticket && entry.sourceIndex == drag.sourceIndex)
                source = &entry.cell;
            else if (!ordinary || !desktopAutoArrangeMode_) occupancy::Mark(used, entry.cell, entry.span);
        }
    }
    if (!source || occupancy::Occupied(used, cell, {1, 1})) return false;
    drag.marker = GetGridRect(gridPages_, cell);
    if (desktopAutoArrangeMode_)
    {
        const bool horizontal = *desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal;
        const bool after = horizontal ? point.x >= (drag.marker.left + drag.marker.right) / 2 :
            point.y >= (drag.marker.top + drag.marker.bottom) / 2;
        GridCell anchor;
        if (!positions::Insert(std::move(cells), source, cell, horizontal, after, commit, anchor)) return false;
        const auto bounds = GetGridRect(gridPages_, anchor);
        const bool trailing = positions::GridKey(anchor, horizontal) < positions::GridKey(cell, horizontal) ||
            (positions::SameCell(anchor, cell) && after);
        if (horizontal)
        {
            const auto edge = trailing ? bounds.right : bounds.left;
            drag.marker = {edge - 2, bounds.top, edge + 2, bounds.bottom};
        }
        else
        {
            const auto edge = trailing ? bounds.bottom : bounds.top;
            drag.marker = {bounds.left, edge - 2, bounds.right, edge + 2};
        }
    }
    else if (commit) *source = cell;
    if (commit)
    {
        if (request != pendingLandingCaches_.end())
            for (auto& entry : request->entries)
                if (entry.sourceIndex == drag.sourceIndex) entry.reserved = true;
        const auto dirtyPage = page->bounds;
        LayoutItems();
        RequestLayoutSave();
        InvalidateDragStaticScene();
        InvalidateRect(hwnd_, &dirtyPage, FALSE);
    }
    return true;
}

bool DesktopApp::ResolveFileDropMember(POINT point, bool press, bool commit, DesktopWidget* popup, size_t index)
{
    namespace positions = snowdesktop::file_drop_positions;
    auto& drag = fileDropDrag_;
    WidgetContainer* view = nullptr;
    if (!popup)
    {
        if (index >= widgets_.size() || HitTestStandaloneWidget(index, point) != WidgetHit::Content) return false;
        for (const auto& container : containers_)
        {
            auto* candidate = dynamic_cast<WidgetContainer*>(container.get());
            if (candidate && candidate->GetWidgetData() == &widgets_[index]) { view = candidate; break; }
        }
        if (!view || view->IsSingleCellPresentation()) return false;
    }
    else
    {
        view = GetHostedFolderMappingPopupView(popupRect_);
        if (!view) view = GetGroupPopupView();
    }
    auto* model = view ? view->GetContentViewData() : popup;
    if (!model || positions::SortMode(*model) != snowdesktop::folder_sort_rules::kManual) return false;
    if (!press && (drag.owner != model->id || drag.directory != model->sourceFolderPath ||
        drag.popup != (popup != nullptr))) return false;
    const RECT viewport = view ? view->GetContentViewportRect() : GetCollectionPopupContentRect(popupRect_);
    if (!PtInRect(&viewport, point)) return false;
    const auto& layout = FileDropMemberLayout(view ? *view->GetWidgetData() : *popup, view);
    const auto rectAt = [&](size_t i) {
        return view ? view->GetMemberLayoutRect(i) : FileDropPopupCell(popupRect_, i);
    };
    const auto members = [&] {
        if (view) return view->VisibleDropMembers(*model);
        WidgetContainer::DropMembers rows(*model);
        if (model->type != DesktopWidgetType::FolderMapping) rows.keys = &GetPopupItemKeysView(*popup);
        return rows;
    }();
    if (members.search) return false;
    if (press)
    {
        for (const auto& gap : layout.gaps)
        {
            const auto rect = rectAt(gap.position);
            if (!gap.ticket || !PtInRect(&rect, point)) continue;
            drag.ticket = gap.ticket;
            drag.sourceIndex = gap.sourceIndex;
            drag.appearance = gap.file;
            drag.owner = model->id;
            drag.directory = model->sourceFolderPath;
            drag.popup = popup != nullptr;
            return true;
        }
        return false;
    }

    const bool list = view ? model->listMode : UsesCollectionPopupList(*popup);
    const size_t count = layout.Count(members.Count());
    size_t at = count;
    RECT hit{};
    for (size_t i = 0; i < count; ++i)
    {
        const auto rect = rectAt(i);
        if (!PtInRect(&rect, point)) continue;
        hit = rect;
        const bool after = list ? point.y >= (rect.top + rect.bottom) / 2 : point.x >= (rect.left + rect.right) / 2;
        at = i + (after ? 1u : 0u);
        const auto edge = list ? (after ? rect.bottom : rect.top) : (after ? rect.right : rect.left);
        drag.marker = list ? RECT{rect.left, edge - 2, rect.right, edge + 2}
                           : RECT{edge - 2, rect.top, edge + 2, rect.bottom};
        break;
    }
    if (IsRectEmpty(&hit)) drag.marker = rectAt(count);
    if (!commit) return true;

    // Convert a display boundary back to the live model, skipping pending
    // rows and filtered members. Anchor to the next visible real identity.
    size_t row = 0;
    while (row < members.Count())
    {
        const auto position = layout.Member(row);
        if (position && *position >= at) break;
        ++row;
    }
    const size_t boundary = members.ModelBoundary(row);
    if (!drag.result.empty())
    {
        size_t from = 0;
        while (from < members.Count() && !PathsEqualInsensitive(members.KeyAt(from), drag.result)) ++from;
        if (from == members.Count()) return false;
        const auto source = members.ModelBoundary(from);
        if (model->type == DesktopWidgetType::FolderMapping)
        {
            auto* folderView = view ? view : dockFolderPopupContainer_.get();
            if (!folderView) return false;
            DragSourceList sources;
            sources.origin = folderView;
            auto& member = sources.entries.emplace_back();
            member.filePath = drag.result;
            member.memberIndex = source;
            DropPreviewList reorder;
            reorder.targetContainer = folderView;
            reorder.targetWidget = model;
            reorder.targetKind = DropTargetKind::FolderMapping;
            reorder.action = DropAction::Move;
            reorder.insertIndex = boundary;
            if (!ExecuteInternalDropPlan(sources, reorder)) return false;
        }
        else
        {
            if (source >= model->itemKeys.size() || boundary > model->itemKeys.size()) return false;
            auto& keys = model->itemKeys;
            const auto fromIt = keys.begin() + static_cast<std::ptrdiff_t>(source);
            const auto toIt = keys.begin() + static_cast<std::ptrdiff_t>(boundary);
            if (source < boundary) std::rotate(fromIt, fromIt + 1, toIt);
            else if (source > boundary) std::rotate(toIt, fromIt, fromIt + 1);
        }
        RequestLayoutSave();
    }
    else
    {
        const auto current = std::ranges::find(pendingLandingCaches_, drag.ticket, &PendingLandingCache::visualId);
        if (current == pendingLandingCaches_.end()) return false;
        const auto source = std::ranges::find(current->files, drag.sourceIndex, &PendingLandingCache::FileVisual::sourceIndex);
        if (source == current->files.end()) return false;
        const auto next = row < members.Count() ? members.KeyAt(row) : std::wstring{};
        size_t order = 0;
        // Capture the whole provisional run, so siblings can be reordered
        // independently even when all of them share a single boundary.
        for (const auto& gap : layout.gaps)
        {
            if (gap.ticket == drag.ticket && gap.sourceIndex == drag.sourceIndex) continue;
            if (gap.boundary != row) continue;
            const auto other = std::ranges::find(pendingLandingCaches_, gap.ticket, &PendingLandingCache::visualId);
            if (other == pendingLandingCaches_.end()) continue;
            const auto file = std::ranges::find(other->files, gap.sourceIndex, &PendingLandingCache::FileVisual::sourceIndex);
            if (file == other->files.end()) continue;
            file->position = PendingLandingCache::Boundary{boundary, next, 2 * order + (gap.position < at ? 0u : 2u)};
            ++order;
        }
        const auto preceding = std::ranges::count_if(layout.gaps, [&](const auto& gap) {
            return gap.boundary == row && gap.position < at &&
                (gap.ticket != drag.ticket || gap.sourceIndex != drag.sourceIndex);
        });
        source->position = PendingLandingCache::Boundary{boundary, next, 2 * static_cast<size_t>(preceding) + 1};
    }
    InvalidateFileRemovalViews();
    return true;
}
