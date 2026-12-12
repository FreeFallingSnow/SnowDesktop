// A placeholder may move only inside its current container. Capture lives on
// the desktop window so replacing a popup view or rebuilding a grid during
// Shell completion cannot leave a borrowed slot in the input state.
bool DesktopApp::RouteFileDropPointer(UINT message, POINT point)
{
    namespace pointer = snowdesktop::private_pointer;
    auto& drag = fileDropDrag_;
    if (message == WM_LBUTTONDOWN)
    {
        if (drag.ticket || trayDragPreview_ || !hwnd_ || !ResolveFileDropPointer(point, true, false)) return false;
        drag.down = drag.current = point;
        drag.capture = hwnd_;
        pointer::SetPointerCapture(hwnd_);
        if (pointer::Capture() != hwnd_) drag = {};
        return true;
    }
    if (!drag.ticket) return false;
    snowdesktop::performance::Scope trace("desktop.input", "pending_file.pointer");
    const bool release = message == WM_LBUTTONUP;
    const bool cancel = message == WM_CANCELMODE;
    const bool wasDragging = drag.dragging;
    const RECT previous = drag.marker;
    const auto previousIndex = drag.dockIndex;
    const bool previousAfter = drag.after;
    const bool previousInsertion = drag.insertion;
    const bool previousHorizontalBar = drag.horizontalBar;
    const float previousPad = drag.pad;
    if (!cancel)
    {
        drag.current = point;
        drag.dragging |= std::abs(point.x - drag.down.x) >= GetSystemMetrics(SM_CXDRAG) ||
            std::abs(point.y - drag.down.y) >= GetSystemMetrics(SM_CYDRAG);
        if (drag.dragging)
        {
            // Move the shared compact surface first. A pointer move within
            // one target never requires a desktop, widget or popup repaint.
            if (!release)
            {
                SyncDragPreviewWindow();
                if (!drag.ticket || (drag.sceneRevision == dragSession_.StaticSceneRevision() &&
                    PtInRect(&drag.hitBounds, point))) return true;
            }
            snowdesktop::performance::Scope resolve("desktop.input", "pending_file.target");
            drag.marker = {};
            drag.hitBounds = {};
            drag.sceneRevision = dragSession_.StaticSceneRevision();
            drag.insertion = drag.after = drag.horizontalBar = false;
            drag.pad = 0.f;
            if (!ResolveFileDropPointer(point, false, release)) drag.marker = {};
        }
    }
    const auto dock = drag.dock;
    const bool popup = drag.popup;
    const bool sourceChanged = wasDragging != (drag.dragging && !cancel && !release);
    RECT sourceDamage{};
    if (sourceChanged && !dock)
    {
        // The first move can already be outside the container, and Escape
        // need not have a marker to erase. Refresh the source independently.
        sourceDamage = drag.sourceBounds;
        if (popup) sourceDamage = popupRect_;
        else if (!drag.owner.empty())
        {
            // A list preview follows the cursor, not the original row. The
            // host may also have scrolled or been rebuilt during the copy.
            auto index = FindCollectionGroupIndexForChild(drag.owner);
            if (index >= widgets_.size()) index = FindFileGroupIndexForChild(drag.owner);
            if (index >= widgets_.size()) index = FindWidgetIndexById(drag.owner);
            if (index < widgets_.size()) sourceDamage = widgets_[index].bounds;
        }
        else
        {
            if (!drag.result.empty())
            {
                const auto index = FindItemIndexByKey(drag.result);
                if (index < items_.size()) sourceDamage = items_[index].bounds;
            }
            else
            {
                const auto request = std::ranges::find(pendingLandingCaches_, drag.ticket, &PendingLandingCache::visualId);
                if (request != pendingLandingCaches_.end())
                {
                    const auto entry = std::ranges::find(request->entries, drag.sourceIndex, &PendingLandingEntry::sourceIndex);
                    if (entry != request->entries.end()) sourceDamage = GetGridRect(gridPages_, entry->cell, entry->span);
                }
            }
            if (!IsRectEmpty(&sourceDamage))
            {
                const RECT title = GetItemTextRect(sourceDamage, true);
                UnionRect(&sourceDamage, &sourceDamage, &title);
            }
        }
    }
    if (cancel || release)
    {
        const HWND captured = drag.capture;
        const bool dragging = drag.dragging;
        drag = {};
        if (dragging) HideDragPreviewWindow();
        if (pointer::Capture() == captured) pointer::ReleasePointerCapture();
    }
    if (!sourceChanged && EqualRect(&previous, &drag.marker) && (IsRectEmpty(&previous) ||
        (previousIndex == drag.dockIndex && previousAfter == drag.after &&
         previousInsertion == drag.insertion && previousHorizontalBar == drag.horizontalBar &&
         previousPad == drag.pad))) return true;

    snowdesktop::performance::Scope present("desktop.input", "pending_file.marker");
    if (dock)
    {
        for (const auto& container : containers_)
            if (auto* target = dynamic_cast<DockContainer*>(container.get()); target && target->GetMonitor() == dock)
            {
                if (auto* host = FindPersistentDockHost(target); host && IsPersistentDockHostEffectivelyFloating(*host))
                {
                    InvalidateFloatingDockWindow(*host, true);
                    return true;
                }
                if (sourceChanged) sourceDamage = target->GetAnimationVisualBounds();
                break;
            }
    }
    if (popup && sourceChanged) InvalidateCollectionPopupContent();
    if (popup && ShouldShowFloatingPopupWindow())
    {
        InvalidateFloatingPopupWindow(true);
        return true;
    }
    const auto invalidate = [&](RECT bounds, float pad) {
        if (IsRectEmpty(&bounds)) return;
        const LONG margin = static_cast<LONG>(std::ceil(pad)) + 4;
        InflateRect(&bounds, margin, margin);
        InvalidateRect(hwnd_, &bounds, FALSE);
    };
    invalidate(sourceDamage, 0.f);
    invalidate(previous, previousPad);
    invalidate(drag.marker, drag.pad);
    PresentDesktopPointerUpdate();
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
            RECT bounds{};
            const auto* hit = dock->PendingFileAt(point, bounds);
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
                            drag.sourceBounds = bounds;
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

    const POINT origin{drag.sourceBounds.left + point.x - drag.down.x,
        drag.sourceBounds.top + point.y - drag.down.y};
    const auto cell = press || desktopAutoArrangeMode_ ? CellFromPoint(point) :
        ResolveGridDragCell(gridPages_, point, origin, GetFirstPageGridPage());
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
                drag.sourceBounds = GetGridRect(gridPages_, cell);
                return true;
            }
        }
        return false;
    }
    if (cell.pageId != drag.page) return false;

    const auto target = GetGridRect(gridPages_, cell);
    const bool fill = desktopAutoArrangeMode_.has_value();
    const bool horizontal = desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal;
    const bool after = horizontal ? point.x >= (target.left + target.right) / 2 :
        point.y >= (target.top + target.bottom) / 2;
    namespace search = snowdesktop::desktop_drop_cache;
    const search::BestCellKey keyForMove{cell,
        search::ResolveSearchDirection(point.x - drag.down.x, point.y - drag.down.y),
        drag.sceneRevision};
    if (fill)
        drag.hitBounds = snowdesktop::file_drop_presentation::HitHalf(target, !horizontal, after);
    else
    {
        GridCell cached;
        if (drag.freeCell.TryGet(!commit, keyForMove, cached))
        {
            drag.marker = GetGridRect(gridPages_, cached);
            return true;
        }
    }

    // Keep compact footprints, not a string key per occupied grid cell. In
    // free mode only probe neighbors if the original target is occupied.
    std::vector<RECT> occupied;
    const auto obstacle = [&](const GridCell& start, GridSpan span) {
        const RECT area{start.column, start.row, start.column + span.columns, start.row + span.rows};
        if (!fill) occupied.push_back(area);
        return !fill || !PtInRect(&area, {cell.column, cell.row});
    };
    for (const auto& widget : widgets_)
        if (widget.gridCell.pageId == cell.pageId && occupancy::ReservesCells(widget) &&
            !widget.barPlacement.ReplacesDesktop() && !IsGroupedWidget(widget) &&
            !obstacle(widget.gridCell, widget.gridSpan)) return false;

    GridCell* source = nullptr;
    std::vector<GridCell*> cells;
    const GridCell* previous = nullptr;
    const GridCell* next = nullptr;
    const auto key = [horizontal](const GridCell& value) { return positions::GridKey(value, horizontal); };
    const auto consider = [&](GridCell& at, GridSpan span, bool ordinary, bool moving) {
        if (!ordinary) return obstacle(at, span);
        if (moving) source = &at;
        if (!fill) return moving || obstacle(at, span);
        if (commit) cells.push_back(&at);
        else if (!moving)
        {
            // Exclude the source when finding the same neighboring half
            // boundary as the normal single-file insertion preview.
            if (after ? key(at) <= key(cell) : key(at) < key(cell))
            {
                if (!previous || key(at) > key(*previous)) previous = &at;
            }
            else if (!next || key(at) < key(*next)) next = &at;
        }
        return true;
    };
    for (auto& item : items_)
    {
        if (item.gridCell.pageId != cell.pageId || item.name.empty()) continue;
        const bool moving = !drag.result.empty() && PathsEqualInsensitive(item.layoutKey, drag.result);
        if (IsItemInAnyWidget(item)) continue;
        if (!consider(item.gridCell, item.gridSpan,
            !item.largeIcon && item.gridSpan.columns == 1 && item.gridSpan.rows == 1, moving)) return false;
    }
    for (auto& cache : pendingLandingCaches_)
    {
        if (!positions::IsDesktop(cache)) continue;
        for (auto& entry : cache.entries)
        {
            if (entry.cell.pageId != cell.pageId || entry.kind != DropLandingKind::DesktopCell) continue;
            if (!consider(entry.cell, entry.span, positions::IsOrdinary(entry),
                cache.visualId == drag.ticket && entry.sourceIndex == drag.sourceIndex)) return false;
        }
    }
    if (!source) return false;
    if (!fill)
    {
        const auto canPlace = [&](const GridCell& candidate) {
            return std::ranges::none_of(occupied, [&](const auto& rect) {
                return PtInRect(&rect, {candidate.column, candidate.row});
            });
        };
        const auto landing = search::FindBestCell(drag.freeCell, !commit, keyForMove,
            false, page->columns, page->rows, canPlace);
        if (!canPlace(landing)) { drag.freeCell.Clear(); return false; }
        if (!commit)
        {
            drag.marker = GetGridRect(gridPages_, landing);
            return true;
        }
        *source = landing;
    }
    else if (!commit)
    {
        const bool trailing = previous && (!next || (after && key(*previous) == key(cell)));
        const auto* anchor = trailing ? previous : next;
        const RECT bounds = GetGridRect(gridPages_, anchor ? *anchor : *source);
        drag.insertion = true;
        drag.marker = DesktopInsertionLine(*page, bounds, horizontal, trailing);
        return true;
    }
    else
    {
        GridCell anchor;
        if (!positions::Insert(std::move(cells), source, cell, horizontal, after, true, anchor)) return false;
    }
    if (request != pendingLandingCaches_.end())
        for (auto& entry : request->entries)
            if (entry.sourceIndex == drag.sourceIndex) entry.reserved = true;
    const auto dirtyPage = page->bounds;
    LayoutItems();
    RequestLayoutSave();
    InvalidateDragStaticScene();
    InvalidateRect(hwnd_, &dirtyPage, FALSE);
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
            drag.sourceBounds = rect;
            drag.concealed = view ? view->IsPrivacyActive() : IsWidgetPrivacyActive(*popup, popupRect_, point);
            if (view ? view->SingleColumn() : UsesCollectionPopupList(*popup))
            {
                const RECT icon = GetItemIconRect(rect);
                const LONG dx = point.x - (icon.left + icon.right) / 2;
                const LONG dy = point.y - (icon.top + icon.bottom) / 2;
                OffsetRect(&drag.sourceBounds, dx, dy);
            }
            return true;
        }
        return false;
    }

    const bool horizontalBar = view ? view->GetInsertionStyle() == BarStyle::HBar :
        UsesCollectionPopupList(*popup) && GetCollectionPopupColumnCount(popupRect_) == 1;
    const size_t count = layout.Count(members.Count());
    size_t at = count;
    RECT hit{};
    // Scrolling views may have thousands of rows above the viewport. Seek
    // the first candidate row and keep the linear fallback for sparse views.
    size_t first = 0;
    if (count > 32 && (!view || view->GetScrollOffset() > 0))
    {
        size_t end = count;
        while (first < end)
        {
            const size_t mid = first + (end - first) / 2;
            const RECT bounds = rectAt(mid);
            if (IsRectEmpty(&bounds)) { first = 0; break; }
            if (bounds.bottom <= point.y) first = mid + 1;
            else end = mid;
        }
    }
    for (size_t i = first; i < count; ++i)
    {
        const auto rect = rectAt(i);
        if (rect.top > point.y) break;
        if (!PtInRect(&rect, point)) continue;
        hit = rect;
        const bool after = horizontalBar ? point.y >= (rect.top + rect.bottom) / 2 :
            point.x >= (rect.left + rect.right) / 2;
        at = i + (after ? 1u : 0u);
        drag.marker = rect;
        drag.insertion = true;
        drag.after = after;
        drag.horizontalBar = horizontalBar;
        const RECT half = snowdesktop::file_drop_presentation::HitHalf(rect, horizontalBar, after);
        IntersectRect(&drag.hitBounds, &half, &viewport);
        if (at && at < count)
            drag.pad = snowdesktop::widget_item_layout::InsertionBoundaryPad(rectAt(at - 1), rectAt(at), !horizontalBar);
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
