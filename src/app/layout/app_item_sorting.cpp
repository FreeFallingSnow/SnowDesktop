#include "app/app.h"
#include "grid_geometry.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "desktop/windows_desktop_layout.h"
#include "desktop/windows_desktop_layout_registry.h"
#include "dock/dock_folder_rules.h"
#include "drag_drop/desktop_drop_dispatch.h"
#include "drag_drop/file_drop_positions.h"
#include "diagnostics/debug_profile.h"
#include "layout/folder_sort_rules.h"
#include "layout/list_detail_rules.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "diagnostics/diagnostic_log.h"
#include "layout/desktop_item_sort_rules.h"
#include "layout/grid_occupancy.h"
#include "shell/item_sort_metadata.h"
#include "settings/control_native_widget_settings.h"
#include "platform/operation_feedback.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <optional>
#include <tuple>
#include <utility>

// Desktop and widget sorting plus clipboard cut-state updates.

namespace
{
bool IsFixedDesktopSortIcon(const DesktopItem& item)
{
    return item.largeIcon || item.gridSpan.columns != 1 || item.gridSpan.rows != 1;
}

bool IsAutoArrangeArrival(const DragSourceEntry& source, DropAction action, const DesktopItem* item)
{
    if (source.desktopWidgetIcon || (source.kind != DropSourceKind::DesktopIcon &&
            source.kind != DropSourceKind::FolderEntry && source.kind != DropSourceKind::ExternalFile &&
            source.kind != DropSourceKind::SearchResult)) return false;
    if (action == DropAction::Link) return true;
    return source.originalSpan.columns == 1 && source.originalSpan.rows == 1 &&
        (!item || !IsFixedDesktopSortIcon(*item));
}

auto DesktopSortKey(const GridCell& cell, bool horizontal)
{
    return horizontal ? std::pair{cell.row, cell.column} : std::pair{cell.column, cell.row};
}

void MarkDesktopSortWidgets(const std::vector<DesktopWidget>& widgets, const GridPage& page,
    snowdesktop::grid_occupancy::Slots& used, const auto& ignore)
{
    for (const auto& widget : widgets)
        if (widget.gridCell.pageId == page.id && !ignore(widget))
            snowdesktop::grid_occupancy::MarkWidget(used, widget);
}

std::unordered_set<size_t> TypeDirectoryIndices(std::vector<DesktopItem>& items,
    const std::vector<size_t>& indices, int mode)
{
    std::unordered_set<size_t> result;
    if (mode != snowdesktop::folder_sort_rules::kType) return result;
    // Sample filesystem attributes and saved shortcut targets once, outside
    // comparisons. Namespace identity supplies the separate system group.
    for (const size_t index : indices)
        if (index < items.size())
        {
            const DWORD attributes = GetFileAttributesW(items[index].parsingName.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                result.insert(index);
            else
                snowdesktop::item_sort_metadata::Prepare(items[index], items[index].parsingName);
        }
    return result;
}

snowdesktop::list_detail_rules::Column ContentSortColumnForMode(int mode)
{
    switch (mode)
    {
    case snowdesktop::folder_sort_rules::kName:
        return snowdesktop::list_detail_rules::Column::Name;
    case snowdesktop::folder_sort_rules::kType:
        return snowdesktop::list_detail_rules::Column::Type;
    case snowdesktop::folder_sort_rules::kModified:
        return snowdesktop::list_detail_rules::Column::Modified;
    case snowdesktop::folder_sort_rules::kSize:
        return snowdesktop::list_detail_rules::Column::Size;
    default:
        return snowdesktop::list_detail_rules::Column::None;
    }
}
}

void DesktopApp::SortIcons(int mode, bool ascending)
{
    if (desktopAutoArrangeMode_)
    {
        desktopAutoArrangeMode_ = mode;
        desktopAutoArrangeAscending_ = ascending;
        RebuildContainersAndItems();
    }
    else
    {
        const bool moved = ArrangeDesktopIcons(mode, ascending, false);
        const bool fillGaps = mode == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal ||
            mode == snowdesktop::desktop_item_sort_rules::kFillGapsVertical;
        if (!fillGaps) LayoutItems();
        else if (!moved) return;
    }
    SaveLayoutSlots();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void DesktopApp::ToggleDesktopAutoArrange()
{
    if (desktopAutoArrangeMode_)
    {
        desktopAutoArrangeMode_.reset();
        desktopAutoArrangeAscending_ = true;
        SaveLayoutSlots();
        return;
    }

    desktopAutoArrangeMode_ = snowdesktop::desktop_item_sort_rules::kFillGapsVertical;
    SortIcons(*desktopAutoArrangeMode_, true);
}

bool DesktopApp::ApplyDesktopAutoArrange()
{
    if (!desktopAutoArrangeMode_ || !desktopItemsReady_ || dragSession_.HasContext() ||
        widgetAction_ != WidgetAction::None || barWidgetPointer_.dragging)
        return false;
    if (!ArrangeDesktopIcons(*desktopAutoArrangeMode_, desktopAutoArrangeAscending_, true))
        return false;
    RequestLayoutSave();
    return true;
}

bool DesktopApp::IsAutoArrangeDesktopMove(const DragSourceList& sources, DropAction action) const
{
    if (!desktopAutoArrangeMode_ || action != DropAction::Move || sources.Empty() || containers_.empty()) return false;
    const bool mapping = sources.hasOriginWidget && sources.originWidgetType == DesktopWidgetType::FolderMapping;
    if (!mapping && sources.origin != containers_.front().get()) return false;
    return std::ranges::all_of(sources.entries, [this, mapping](const auto& source) {
        if (source.kind != (mapping ? DropSourceKind::FolderEntry : DropSourceKind::DesktopIcon) ||
            source.desktopWidgetIcon) return false;
        const auto& key = snowdesktop::desktop_drop_dispatch::MoveKey(source);
        if (key.empty()) return false;
        const auto index = FindItemIndexByKey(key);
        if (index >= items_.size()) return false;
        const auto& item = items_[index];
        if (mapping && (!PathsEqualInsensitive(item.layoutKey, key) || !PathsEqualInsensitive(item.parsingName, key) ||
                IsStoredDesktopContentPath(source.filePath) || IsProtectedDesktopIcon(item))) return false;
        return !IsFixedDesktopSortIcon(item) && !IsItemInAnyWidget(item);
    });
}

bool DesktopApp::IsDesktopIconInsertionMode() const
{
    return desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal ||
        desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsVertical;
}

bool DesktopApp::CanAutoArrangeDesktopArrival(const DragSourceList& sources, DropAction action) const
{
    return desktopAutoArrangeMode_ && !sources.Empty() && std::ranges::all_of(sources.entries,
        [&](const auto& source) {
            const auto index = FindItemIndexByKey(source.desktopKey.empty() ? source.dockReference : source.desktopKey);
            return IsAutoArrangeArrival(source, action, index < items_.size() ? &items_[index] : nullptr);
        });
}

void DesktopApp::SetDesktopArrivalPreview(const DragSourceList& sources, POINT point, DropPreviewList& preview) const
{
    if (!desktopAutoArrangeMode_ || sources.Empty()) return;
    std::unordered_set<size_t> manualSources;
    for (const auto& source : sources.entries)
    {
        const auto index = FindItemIndexByKey(source.desktopKey.empty() ? source.dockReference : source.desktopKey);
        if (!IsAutoArrangeArrival(source, preview.action, index < items_.size() ? &items_[index] : nullptr))
            manualSources.insert(source.sourceIndex);
    }
    if (manualSources.size() == sources.entries.size()) return;

    preview.hideDesktopPlacement = true;
    for (auto& landing : preview.landings)
        landing.showManualDesktopPlacement = manualSources.contains(landing.sourceIndex);
    if (IsDesktopIconInsertionMode() && (preview.fileBacked ||
            std::ranges::any_of(preview.landings, [](const auto& landing) { return !landing.showManualDesktopPlacement; })))
        PlanDesktopIconInsertion(sources, point, preview, false);
}

std::vector<size_t> DesktopApp::DesktopIconSortOrder(const GridPage& page, bool horizontal,
    const std::unordered_set<size_t>& moving, std::unordered_set<std::wstring>& used,
    std::vector<DesktopIconInsertion::Placement>& pending) const
{
    std::vector<size_t> order;
    // Inserting a real icon ahead of an unfinished copy moves that copy
    // forward too. Only fixed footprints are obstacles to an insertion.
    for (const auto& request : pendingLandingCaches_)
        if (snowdesktop::file_drop_positions::IsDesktop(request))
            for (const auto& entry : request.entries)
                if (entry.kind == DropLandingKind::DesktopCell && entry.cell.pageId == page.id)
                {
                    if (!snowdesktop::file_drop_positions::IsOrdinary(entry))
                        MarkGridArea(used, entry.cell, entry.span);
                    else
                    {
                        order.push_back(items_.size() + pending.size());
                        pending.push_back({{}, entry.cell, request.visualId, entry.sourceIndex});
                    }
                }
    for (size_t index = 0; index < items_.size(); ++index)
    {
        const auto& item = items_[index];
        if (item.gridCell.pageId != page.id || item.name.empty() || IsItemInAnyWidget(item) || moving.contains(index))
            continue;
        if (IsFixedDesktopSortIcon(item)) MarkGridArea(used, item.gridCell, item.gridSpan);
        else order.push_back(index);
    }
    std::ranges::stable_sort(order, {}, [&](size_t index) {
        return DesktopSortKey(index < items_.size() ? items_[index].gridCell : pending[index - items_.size()].cell, horizontal);
    });
    return order;
}

void DesktopApp::PlanDesktopIconInsertion(const DragSourceList& sources, POINT point, DropPreviewList& preview,
    bool reorderExisting) const
{
    const auto* page = GridPageFromPoint(point);
    if (!page || IsRectEmpty(&page->workArea) || !PtInRect(&page->bounds, point)) return;
    const bool horizontal = desktopAutoArrangeMode_ == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal;

    std::unordered_map<size_t, size_t> sourceIndices;
    std::unordered_set<size_t> movingIndices;
    std::unordered_set<std::wstring> movingWidgets;
    std::vector<size_t> moving;
    std::unordered_set<size_t> landedSources;
    if (!reorderExisting && !preview.fileBacked)
        for (const auto& landing : preview.landings) landedSources.insert(landing.sourceIndex);
    if (reorderExisting || !preview.fileBacked)
        for (const auto& source : sources.entries)
        {
            if (!reorderExisting && !landedSources.contains(source.sourceIndex)) continue;
            if (source.desktopWidgetIcon)
            {
                movingWidgets.insert(source.widgetId);
                continue;
            }
            const auto& key = reorderExisting ? snowdesktop::desktop_drop_dispatch::MoveKey(source) :
                (source.desktopKey.empty() ? source.dockReference : source.desktopKey);
            const auto index = FindItemIndexByKey(key);
            if (index >= items_.size())
            {
                if (reorderExisting) return;
                continue;
            }
            if (!movingIndices.insert(index).second) continue;
            if (reorderExisting)
            {
                sourceIndices.emplace(index, source.sourceIndex);
                moving.push_back(index);
            }
        }
    std::vector<DesktopIconInsertion::Placement> pending;
    const auto sortKey = [&](size_t index) {
        return DesktopSortKey(index < items_.size() ? items_[index].gridCell : pending[index - items_.size()].cell, horizontal);
    };
    const auto pageIndex = [&](const auto& cell) {
        return std::ranges::find(savedPageIds_, cell.pageId) - savedPageIds_.begin();
    };
    std::ranges::stable_sort(moving, {}, [&](size_t index) {
        return std::pair{pageIndex(items_[index].gridCell), sortKey(index)};
    });

    snowdesktop::grid_occupancy::Slots used;
    auto order = DesktopIconSortOrder(*page, horizontal, movingIndices, used, pending);
    MarkDesktopSortWidgets(widgets_, *page, used, [&](const auto& widget) {
        return IsGroupedWidget(widget) || movingWidgets.contains(widget.id);
    });
    for (const auto& landing : preview.landings)
        if (landing.showManualDesktopPlacement && landing.cell.pageId == page->id)
            MarkGridArea(used, landing.cell, landing.span);

    const GridCell hovered = CellFromPoint(point);
    const RECT hoverBounds = GetGridRect(gridPages_, hovered, {1, 1});
    const auto hoverKey = DesktopSortKey(hovered, horizontal);
    const bool after = horizontal ? point.x >= (hoverBounds.left + hoverBounds.right) / 2 :
        point.y >= (hoverBounds.top + hoverBounds.bottom) / 2;
    const auto split = std::ranges::find_if(order, [&](size_t index) {
        return after ? sortKey(index) > hoverKey : sortKey(index) >= hoverKey;
    });
    // At a wrap, keep the line on the side of the icon the pointer is over.
    const bool afterAnchor = split != order.begin() &&
        (split == order.end() || (after && sortKey(*(split - 1)) == hoverKey));
    std::optional<GridCell> anchor;
    DesktopIconInsertion insertion;
    if (!order.empty())
    {
        const auto index = afterAnchor ? *(split - 1) : *split;
        anchor = index < items_.size() ? items_[index].gridCell : pending[index - items_.size()].cell;
        if (index < items_.size()) insertion.target.neighborKey = items_[index].layoutKey;
    }
    insertion.target.cell = anchor.value_or(hovered);
    insertion.target.after = afterAnchor;
    insertion.target.horizontal = horizontal;
    std::vector<DropLanding> landings;
    int nextSlot = 0;
    if (reorderExisting)
    {
        order.insert(split, moving.begin(), moving.end());
        for (const auto index : order)
        {
            const auto cell = snowdesktop::grid_occupancy::NextFree(*page, horizontal, {1, 1}, used, nextSlot);
            if (!cell) return;
            if (index >= items_.size())
            {
                auto placement = pending[index - items_.size()];
                placement.cell = *cell;
                insertion.placements.push_back(std::move(placement));
                continue;
            }
            insertion.placements.push_back({items_[index].layoutKey, *cell});
            if (const auto source = sourceIndices.find(index); source != sourceIndices.end())
            {
                if (!anchor) anchor = *cell;
                DropLanding landing;
                landing.kind = DropLandingKind::DesktopCell;
                landing.sourceIndex = source->second;
                landing.cell = *cell;
                landings.push_back(std::move(landing));
            }
        }
        if (!anchor || landings.empty()) return;
        preview.anchorCell = landings.front().cell;
        preview.landings = std::move(landings);
    }
    else
    {
        std::optional<GridCell> freeCell;
        for (size_t i = 0; i <= order.size(); ++i)
        {
            freeCell = snowdesktop::grid_occupancy::NextFree(*page, horizontal, {1, 1}, used, nextSlot);
            if (!freeCell) return;
        }
        if (!anchor) anchor = *freeCell;
    }

    RECT line = GetGridRect(gridPages_, *anchor, {1, 1});
    const LONG halfThickness = std::max(1L, std::lround(1.5f * GetGridPageCuScale(*page)));
    if (horizontal)
    {
        const LONG edge = afterAnchor ? line.right + page->gapX / 2 : line.left - page->gapX / 2;
        const LONG x = std::clamp(edge, page->workArea.left, page->workArea.right - 1);
        line.left = x - halfThickness;
        line.right = x + halfThickness;
    }
    else
    {
        const LONG edge = afterAnchor ? line.bottom + page->gapY / 2 : line.top - page->gapY / 2;
        const LONG y = std::clamp(edge, page->workArea.top, page->workArea.bottom - 1);
        line.top = y - halfThickness;
        line.bottom = y + halfThickness;
    }
    IntersectRect(&insertion.line, &line, &page->workArea);
    preview.desktopInsertion = std::move(insertion);
}

bool DesktopApp::ApplyDesktopIconArrival(const DesktopInsertionTarget& target, const std::vector<std::wstring>& keys)
{
    using namespace snowdesktop::desktop_item_sort_rules;
    if (desktopAutoArrangeMode_ != (target.horizontal ? kFillGapsHorizontal : kFillGapsVertical)) return false;
    const auto* page = FindGridPage(gridPages_, target.cell.pageId);
    GridPage hiddenPage;
    if (!page)
    {
        if (std::ranges::find(savedPageIds_, target.cell.pageId) == savedPageIds_.end()) return false;
        const auto [columns, rows] = SavedOrDefaultPageGridDimensions(target.cell.pageId);
        hiddenPage.id = target.cell.pageId;
        hiddenPage.columns = columns;
        hiddenPage.rows = rows;
        page = &hiddenPage;
    }

    const auto place = [&](bool targetOnly) {
        std::unordered_set<size_t> moving;
        std::vector<size_t> arrivals;
        for (const auto& key : keys)
        {
            const auto index = FindItemIndexByKey(key);
            if (index >= items_.size() || IsItemInAnyWidget(items_[index]) || IsFixedDesktopSortIcon(items_[index]) ||
                (targetOnly && items_[index].gridCell.pageId != page->id)) continue;
            if (moving.insert(index).second) arrivals.push_back(index);
        }
        if (arrivals.empty()) return false;

        snowdesktop::grid_occupancy::Slots used;
        std::vector<DesktopIconInsertion::Placement> pending;
        auto order = DesktopIconSortOrder(*page, target.horizontal, moving, used, pending);
        MarkDesktopSortWidgets(widgets_, *page, used, [this](const auto& widget) { return IsGroupedWidget(widget); });
        const auto neighbor = FindItemIndexByKey(target.neighborKey);
        auto split = std::ranges::find(order, neighbor);
        if (split != order.end())
        {
            if (target.after) ++split;
        }
        else
        {
            const auto edge = DesktopSortKey(target.cell, target.horizontal);
            split = std::ranges::find_if(order, [&](size_t index) {
                const auto key = DesktopSortKey(index < items_.size() ? items_[index].gridCell :
                    pending[index - items_.size()].cell, target.horizontal);
                return target.after ? key > edge : key >= edge;
            });
        }
        order.insert(split, arrivals.begin(), arrivals.end());

        std::vector<GridCell> cells;
        cells.reserve(order.size());
        int nextSlot = 0;
        for (size_t i = 0; i < order.size(); ++i)
        {
            auto cell = snowdesktop::grid_occupancy::NextFree(*page, target.horizontal, {1, 1}, used, nextSlot);
            if (!cell) return false;
            cells.push_back(std::move(*cell));
        }
        std::vector<PendingLandingEntry*> entries;
        for (const auto& placement : pending)
        {
            auto* entry = snowdesktop::file_drop_positions::Resolve(pendingLandingCaches_, placement);
            if (!entry) return false;
            entries.push_back(entry);
        }
        bool changedPage = false;
        for (size_t i = 0; i < order.size(); ++i)
        {
            if (order[i] >= items_.size())
            {
                auto* entry = entries[order[i] - items_.size()];
                entry->cell = std::move(cells[i]);
                entry->reserved = true;
                continue;
            }
            auto& cell = items_[order[i]].gridCell;
            changedPage |= cell.pageId != cells[i].pageId;
            cell = std::move(cells[i]);
        }
        if (changedPage) QueueDragPageCleanup(true);
        return true;
    };
    // When a batch genuinely overflows, insert the portion which landed here.
    return place(false) || place(true);
}

bool DesktopApp::CommitDesktopIconInsertion(const DesktopIconInsertion& insertion)
{
    if (!IsDesktopIconInsertionMode() || insertion.placements.empty()) return false;
    std::vector<GridCell*> cells;
    cells.reserve(insertion.placements.size());
    bool changedPage = false;
    for (const auto& placement : insertion.placements)
    {
        if (placement.ticket)
        {
            auto* entry = snowdesktop::file_drop_positions::Resolve(pendingLandingCaches_, placement);
            if (!entry) return false;
            cells.push_back(&entry->cell);
            continue;
        }
        const auto index = FindItemIndexByKey(placement.key);
        if (index >= items_.size() || IsFixedDesktopSortIcon(items_[index]) || IsItemInAnyWidget(items_[index]))
            return false;
        changedPage |= items_[index].gridCell.pageId != placement.cell.pageId;
        cells.push_back(&items_[index].gridCell);
    }
    for (size_t i = 0; i < cells.size(); ++i)
        *cells[i] = insertion.placements[i].cell;
    if (changedPage)
    {
        ArrangeDesktopIcons(*desktopAutoArrangeMode_, true, true);
        QueueDragPageCleanup(true);
    }
    LayoutItems();
    RequestLayoutSave();
    return true;
}

bool DesktopApp::ArrangeDesktopIcons(int mode, bool ascending, bool keepLargeIcons)
{
    const bool horizontal = mode == snowdesktop::desktop_item_sort_rules::kFillGapsHorizontal;
    const bool fillGaps = horizontal || mode == snowdesktop::desktop_item_sort_rules::kFillGapsVertical;
    const bool singleCellOnly = fillGaps || keepLargeIcons;
    const GridPage* firstPage = GetFirstPageGridPage();
    bool moved = false;
    auto sortForPage = [&](const GridPage& page) {
        namespace positions = snowdesktop::file_drop_positions;
        std::unordered_set<std::wstring> usedSlots;
        std::vector<size_t> order;
        for (size_t i = 0; i < items_.size(); ++i)
        {
            auto& item = items_[i];
            if (item.name.empty() || IsItemInAnyWidget(item)) continue;
            const auto& cell = item.gridCell;
            const auto& pageId = cell.pageId.empty() && firstPage ? firstPage->id : cell.pageId;
            if (pageId != page.id) continue;
            if (singleCellOnly && IsFixedDesktopSortIcon(item))
                MarkGridArea(usedSlots, {pageId, cell.column, cell.row}, item.gridSpan);
            else
                order.push_back(i);
        }

        // Transient indices are local to this plan. No fake path, Shell
        // object or membership is ever published into the desktop model.
        struct Reservation
        {
            PendingLandingEntry* entry;
            const DesktopInsertionTarget* insertion;
            DesktopItem metadata;
            bool directory;
        };
        std::vector<Reservation> reservations;
        for (auto& request : pendingLandingCaches_)
        {
            if (!positions::IsDesktop(request)) continue;
            for (auto& entry : request.entries)
            {
                if (entry.kind != DropLandingKind::DesktopCell || entry.cell.pageId != page.id) continue;
                if (!positions::IsOrdinary(entry))
                {
                    MarkGridArea(usedSlots, entry.cell, entry.span);
                    continue;
                }
                const auto* file = request.FindFile(entry.sourceIndex);
                const auto* appearance = file ? file->appearance.get() : nullptr;
                const auto* insertion = !entry.reserved && request.desktopInsertion &&
                    request.desktopInsertion->cell.pageId == page.id && request.desktopInsertion->horizontal == horizontal
                    ? &*request.desktopInsertion : nullptr;
                auto metadata = positions::SortItem(appearance, entry.sourceName);
                metadata.gridCell = entry.cell;
                if (!fillGaps || !insertion) order.push_back(items_.size() + reservations.size());
                reservations.push_back({&entry, insertion, std::move(metadata), appearance && appearance->isDirectory});
            }
        }
        const auto itemAt = [&](size_t index) -> const DesktopItem& {
            return index < items_.size() ? items_[index] : reservations[index - items_.size()].metadata;
        };
        if (fillGaps)
        {
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return DesktopSortKey(itemAt(a).gridCell, horizontal) < DesktopSortKey(itemAt(b).gridCell, horizontal);
            });
            // Insert each batch once. On subsequent sorts its assigned cells
            // carry the current order, even if the original neighbor moved.
            for (size_t i = 0; i < reservations.size();)
            {
                const auto* target = reservations[i].insertion;
                if (!target) { ++i; continue; }
                const auto neighbor = FindItemIndexByKey(target->neighborKey);
                auto split = std::ranges::find(order, neighbor);
                if (split != order.end())
                {
                    if (target->after) ++split;
                }
                else
                {
                    const auto edge = DesktopSortKey(target->cell, horizontal);
                    split = std::ranges::find_if(order, [&](size_t index) {
                        const auto key = DesktopSortKey(itemAt(index).gridCell, horizontal);
                        return target->after ? key > edge : key >= edge;
                    });
                }
                std::vector<size_t> batch;
                while (i < reservations.size() && reservations[i].insertion == target)
                    batch.push_back(items_.size() + i++);
                order.insert(split, batch.begin(), batch.end());
            }
        }
        else
        {
            auto directories = TypeDirectoryIndices(items_, order, mode);
            for (size_t i = 0; i < reservations.size(); ++i)
                if (reservations[i].directory) directories.insert(items_.size() + i);
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return snowdesktop::desktop_item_sort_rules::LessOnDesktop(
                    itemAt(a), itemAt(b), mode, ascending, directories.contains(a), directories.contains(b));
            });
        }

        for (const auto& widget : widgets_)
            if (!IsGroupedWidget(widget) &&
                widget.gridCell.pageId == page.id)
                snowdesktop::grid_occupancy::MarkWidget(usedSlots, widget);

        std::vector<PendingGridMove> placements;
        placements.reserve(order.size());
        int nextSlot = 0;
        for (size_t itemIndex : order)
        {
            const auto span = itemAt(itemIndex).gridSpan;
            int slot = nextSlot;
            const auto cell = snowdesktop::grid_occupancy::NextFree(page, horizontal, span, usedSlots, slot);
            // Sorting is transactional: a packed page may have no valid new
            // arrangement. Preserve every original position in that case.
            if (!cell) return;
            placements.push_back({itemIndex, *cell});
            if (singleCellOnly) nextSlot = slot;
            else MarkGridArea(usedSlots, *cell, span);
        }
        for (const auto& placement : placements)
        {
            if (placement.index >= items_.size())
            {
                auto& entry = *reservations[placement.index - items_.size()].entry;
                moved |= !positions::SameCell(entry.cell, placement.cell);
                entry.cell = placement.cell;
                entry.reserved = true;
                continue;
            }
            auto& item = items_[placement.index];
            const auto& cell = placement.cell;
            if (item.gridCell.pageId == cell.pageId &&
                item.gridCell.column == cell.column && item.gridCell.row == cell.row)
                continue;
            item.gridCell = cell;
            item.slot = SlotFromCell(gridPages_, cell);
            item.bounds = GetGridRect(gridPages_, cell, item.gridSpan);
            moved = true;
        }
    };

    for (const auto& page : gridPages_)
        sortForPage(page);

    return moved;
}

bool DesktopApp::CanArrangeNativeDesktop() const
{
    return !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled &&
        desktopItemsReady_ && !exitRequested_ &&
        !explorerIconVisibility_.RestorePending() && !snowdesktop::debug_profile::Enabled();
}

void DesktopApp::ArrangeNativeDesktopFromSoftwareLayout(bool keepMenuOpen)
{
    if (!CanArrangeNativeDesktop()) return;
    nativeDesktopArrangePending_.push_back({
        {generalSettings_.nativeDesktopArrangeByRows,
            generalSettings_.nativeDesktopArrangeSplitRows,
            generalSettings_.nativeDesktopArrangeStartNewLine},
        keepMenuOpen});
    StartNextNativeDesktopArrangement();
}

void DesktopApp::StartNextNativeDesktopArrangement()
{
    if (!CanArrangeNativeDesktop())
    {
        nativeDesktopArrangePending_.clear();
        return;
    }
    if (nativeDesktopArrangeInFlight_ || nativeDesktopArrangePending_.empty()) return;

    const auto [options, keepMenuOpen] = nativeDesktopArrangePending_.front();
    nativeDesktopArrangePending_.pop_front();
    if (!keepMenuOpen)
    {
        const auto layoutCount = snowdesktop::windows_desktop_layout::CountSavedIconLayouts();
        if (layoutCount > 1)
            ShowBalloonNotification(L"SnowDesktop",
                _LFW("app.interact.native_layout_multiple", std::to_wstring(layoutCount)));
    }

    const auto cellOrder = [this, byRows = options.byRows](const GridCell& cell) {
        const auto page = std::ranges::find(savedPageIds_, cell.pageId);
        return std::tuple{page - savedPageIds_.begin(),
            byRows ? cell.row : cell.column, byRows ? cell.column : cell.row};
    };
    std::vector<const DesktopItem*> loose;
    for (const auto& item : items_)
        if (!item.parsingName.empty() && item.gridCell.pageId != kDockPageId && !IsItemInAnyWidget(item))
            loose.push_back(&item);
    std::ranges::stable_sort(loose, {}, [&](const auto* item) { return cellOrder(item->gridCell); });

    std::vector<bool> sourceWidgets(widgets_.size());
    for (size_t index = 0; index < widgets_.size(); ++index)
    {
        const auto& widget = widgets_[index];
        const bool onDesktop = !widget.gridCell.pageId.empty() && widget.gridCell.pageId != kDockPageId &&
            !widget.barPlacement.ReplacesDesktop();
        if (IsGroupedWidget(widget) || (!onDesktop && !IsDockExclusiveWidgetId(widget.id)))
            continue;
        if (!IsGroupWidgetType(widget.type))
        {
            sourceWidgets[index] = true;
            continue;
        }
        for (const auto& id : widget.childWidgetIds)
            if (const auto childIndex = FindWidgetIndexById(id); childIndex < widgets_.size())
                sourceWidgets[childIndex] = true;
    }

    std::vector<std::vector<std::wstring>> groups(1);
    const auto appendKey = [&](std::vector<std::wstring>& names, const std::wstring& key) {
        const auto index = FindItemIndexByKey(key);
        if (index < items_.size() && !items_[index].parsingName.empty())
            names.push_back(items_[index].parsingName);
    };
    for (const auto* entry : snowdesktop::dock_folder_rules::EntriesInUserOrder(dockEntries_))
        if (entry->type == DockEntryType::DesktopItem && !entry->keepOnDesktop)
            appendKey(groups.front(), entry->reference);
    for (const auto* item : loose) groups.front().push_back(item->parsingName);

    for (const auto index : GetQuickNavigationCollectionIndices())
    {
        if (!sourceWidgets[index]) continue;

        const auto& widget = widgets_[index];
        auto& names = groups.emplace_back();
        if (widget.type == DesktopWidgetType::FolderMapping)
        {
            if (!widget.sourceDesktopItemKey.empty()) appendKey(names, widget.sourceDesktopItemKey);
            for (const auto& entry : widget.folderEntries)
                if (!entry.fullPath.empty()) names.push_back(entry.fullPath);
        }
        else
        {
            for (const auto& key : widget.itemKeys) appendKey(names, key);
        }
    }

    const auto complete = [this, keepMenuOpen](const std::optional<HRESULT>& value) {
        nativeDesktopArrangeInFlight_ = false;
        const HRESULT result = value.value_or(E_FAIL);
        if (result != S_OK && CanArrangeNativeDesktop())
        {
            const auto* key = result == S_FALSE
                ? "app.interact.arrange_native_desktop_auto" : "app.interact.arrange_native_desktop_failed";
            if (keepMenuOpen || !nativeDesktopArrangePending_.empty())
                ShowBalloonNotification(L"SnowDesktop", _LW(key));
            else
                snowdesktop::operation_feedback::ShowMessageBox(
                    controlHwnd_ ? controlHwnd_ : hwnd_, _LW(key), L"SnowDesktop", MB_OK | MB_ICONWARNING);
        }
        StartNextNativeDesktopArrangement();
    };
    if (std::ranges::all_of(groups, [](const auto& names) { return names.empty(); }))
    {
        complete(std::nullopt);
        return;
    }
    const HWND receiver = controlHwnd_ ? controlHwnd_ : hwnd_;
    nativeDesktopArrangeInFlight_ = true;
    if (!shellModelWork_.Submit(kNativeDesktopArrangeWorkKey,
            [groups = std::move(groups), options, stop = nativeDesktopLayoutLifetime_.get_token()]() -> std::optional<HRESULT> {
                return snowdesktop::windows_desktop_layout::ArrangeIcons(groups, options, stop);
            }, complete, receiver, kBackgroundShellReadyMessage))
        complete(std::nullopt);
}

/**
 * @brief 对指定组件（文件夹映射/桌面文件/集合）中的内容排序。
 * @param widgetIndex 组件索引。
 * @param mode 排序模式：0 按名称，1 按类型，2 按修改时间，3 按大小。
 */
void DesktopApp::SortWidgetContents(size_t widgetIndex, int mode, bool ascending, bool persist)
{
    if (widgetIndex >= widgets_.size()) return;
    fileDropLayouts_.clear();
    if (persist)
    {
        using namespace snowdesktop::control;
        using namespace snowdesktop::control_settings;
        const auto state = CaptureNativeWidgetSettings(widgets_[widgetIndex].id);
        const auto patch = ParseNativeWidgetSettingsPatch(state, Object({
            {"sortColumn", String(std::string(snowdesktop::list_detail_rules::ToString(ContentSortColumnForMode(mode))))},
            {"sortAscending", Boolean(ascending)}}));
        (void)ApplyNativeWidgetSettings(state, patch);
        return;
    }
    DesktopWidget& w = widgets_[widgetIndex];

    if (IsGroupWidgetType(w.type))
        for (auto& container : containers_)
        {
            auto* group = dynamic_cast<ScrollingItemWidget*>(container.get());
            if (!group || group->GetWidgetData() != &w || !group->UsesFolderSearch()) continue;
            w.contentSortColumn = ContentSortColumnForMode(mode);
            w.contentSortAscending = ascending;
            if (auto* fileGroup = dynamic_cast<FileGroup*>(group)) fileGroup->InvalidateHostedView();
            group->RefreshFolderSearch();
            return;
        }

    if (w.type == DesktopWidgetType::CollectionGroup)
    {
        std::wstring active = w.activeCategoryId;
        if (std::find(
                w.childWidgetIds.begin(),
                w.childWidgetIds.end(), active) ==
            w.childWidgetIds.end())
            active = w.childWidgetIds.empty()
                ? L""
                : w.childWidgetIds.front();
        const size_t activeIndex =
            FindWidgetIndexById(active);
        if (activeIndex < widgets_.size() &&
            widgets_[activeIndex].type ==
                DesktopWidgetType::Collection)
            SortWidgetContents(
                activeIndex, mode, ascending, false);
        return;
    }

    if (w.type == DesktopWidgetType::FileGroup)
    {
        std::wstring active = w.activeCategoryId;
        if (std::find(
                w.childWidgetIds.begin(), w.childWidgetIds.end(), active) ==
            w.childWidgetIds.end())
            active = w.childWidgetIds.empty() ? L"" : w.childWidgetIds.front();
        const size_t activeIndex = FindWidgetIndexById(active);
        if (activeIndex < widgets_.size())
            SortWidgetContents(activeIndex, mode, ascending, false);
        return;
    }

    w.contentSortColumn = ContentSortColumnForMode(mode);
    w.contentSortAscending = ascending;

    if (w.type == DesktopWidgetType::FolderMapping)
    {
        w.folderSortMode =
            snowdesktop::folder_sort_rules::
                NormalizeMode(mode);
        w.folderSortAscending = ascending;
        snowdesktop::item_sort_metadata::PrepareFolder(w.folderEntries, w.folderSortMode);
        snowdesktop::folder_sort_rules::StableSort(
            w.folderEntries,
            w.folderSortMode,
            w.folderSortAscending);
        snowdesktop::folder_sort_rules::
            RewriteOrderKeys(
                w.folderEntries, w.itemKeys);
        SaveLibraryFolderOrder(w);
    }
    else if (w.type == DesktopWidgetType::FileCategories || w.type == DesktopWidgetType::Collection)
    {
        if (mode < 0) return; // Manual order preserves the existing membership order.
        std::vector<std::wstring> keys;
        std::unordered_set<std::wstring> seen;
        for (const auto& rawKey : w.itemKeys)
        {
            std::wstring nk = ToUpperInvariant(rawKey);
            if (seen.insert(nk).second)
                keys.push_back(rawKey);
        }

        std::vector<size_t> indices;
        indices.reserve(keys.size());
        for (const auto& key : keys) indices.push_back(FindItemIndexByKey(key));
        const auto directories = TypeDirectoryIndices(items_, indices, mode);
        std::stable_sort(keys.begin(), keys.end(),
            [this, mode, ascending, &directories](const std::wstring& ka, const std::wstring& kb) {
                size_t ia = FindItemIndexByKey(ka);
                size_t ib = FindItemIndexByKey(kb);
                if (ia == static_cast<size_t>(-1) || ib == static_cast<size_t>(-1)) return false;
                return snowdesktop::desktop_item_sort_rules::Less(
                    items_[ia], items_[ib], mode, ascending, directories.contains(ia), directories.contains(ib));
            });

        w.itemKeys = std::move(keys);
    }
}

/**
 * @brief 更新所有桌面项的剪切状态（从剪贴板读取 DROPEFFECT_MOVE）。
 */
void DesktopApp::UpdateCutState(std::uint64_t clipboardCopyId)
{
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    const auto sequence = GetClipboardSequenceNumber();
    const auto queuedAt = clipboardCopyId ? Clock::now() : Clock::time_point{};
    const bool submitted = clipboardReadWork_.Submit(L"cut-state",
        [clipboardCopyId, queuedAt, sequence]() -> std::optional<std::unordered_set<std::wstring>> {
        const auto started = clipboardCopyId ? Clock::now() : Clock::time_point{};
        const DWORD readSequence = clipboardCopyId ? GetClipboardSequenceNumber() : 0;
        const auto initialized = OleInitialize(nullptr);
        struct OleScope { HRESULT hr; ~OleScope() { if (SUCCEEDED(hr)) OleUninitialize(); } } ole{initialized};
        std::unordered_set<std::wstring> clipCutPaths;
        ComPtr<IDataObject> clipObj;
        const auto getStarted = clipboardCopyId ? Clock::now() : Clock::time_point{};
        const HRESULT getResult = snowdesktop::startup_diagnostics::Call(L"Clipboard.OleGetClipboard", [&] {
            return OleGetClipboard(&clipObj);
        });
        const auto getFinished = clipboardCopyId ? Clock::now() : Clock::time_point{};
        wchar_t preferredDetails[112]{};
        if (SUCCEEDED(getResult) && clipObj)
        {
            CLIPFORMAT cfPreferred = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
            FORMATETC fmtPref{ cfPreferred, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM medPref{};
            bool isMove = false;
            const auto preferredStarted = clipboardCopyId ? Clock::now() : Clock::time_point{};
            const HRESULT preferredResult = snowdesktop::startup_diagnostics::Call(L"Clipboard.GetData.DropEffect", [&] {
                return clipObj->GetData(&fmtPref, &medPref);
            });
            if (clipboardCopyId)
            {
                swprintf_s(preferredDetails, L" PreferredDropEffect_hr=0x%08lX PreferredDropEffect_ms=%.3f",
                    static_cast<unsigned long>(preferredResult),
                    Milliseconds(Clock::now() - preferredStarted).count());
            }
            if (SUCCEEDED(preferredResult) && medPref.hGlobal)
            {
                DWORD* pEffect = static_cast<DWORD*>(GlobalLock(medPref.hGlobal));
                if (pEffect)
                {
                    if (*pEffect & DROPEFFECT_MOVE)
                        isMove = true;
                    GlobalUnlock(medPref.hGlobal);
                }
                ReleaseStgMedium(&medPref);
            }

            if (isMove)
            {
                FORMATETC fmtDrop{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
                STGMEDIUM medDrop{};
                if (SUCCEEDED(snowdesktop::startup_diagnostics::Call(L"Clipboard.GetData.FileList", [&] {
                        return clipObj->GetData(&fmtDrop, &medDrop);
                    })) && medDrop.hGlobal)
                {
                    HDROP hDrop = static_cast<HDROP>(medDrop.hGlobal);
                    UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                    for (UINT i = 0; i < count; ++i)
                    {
                        const UINT length = DragQueryFileW(hDrop, i, nullptr, 0);
                        if (length == 0) continue;
                        std::wstring path(static_cast<size_t>(length) + 1, L'\0');
                        if (DragQueryFileW(hDrop, i, path.data(), length + 1) == length)
                        {
                            path.resize(length);
                            clipCutPaths.insert(ToUpperInvariant(path));
                        }
                    }
                    ReleaseStgMedium(&medDrop);
                }
            }
        }
        if (clipboardCopyId)
        {
            const auto readFinished = Clock::now();
            const auto finishedSequence = GetClipboardSequenceNumber();
            wchar_t message[420]{};
            swprintf_s(message,
                L"File clipboard read pid=%lu copy_id=%llu queued_sequence=%lu "
                L"read_sequence=%lu finished_sequence=%lu "
                L"queue_ms=%.3f read_ms=%.3f OleGetClipboard_hr=0x%08lX OleGetClipboard_ms=%.3f%ls",
                GetCurrentProcessId(), static_cast<unsigned long long>(clipboardCopyId),
                sequence, readSequence, finishedSequence, Milliseconds(started - queuedAt).count(),
                Milliseconds(readFinished - started).count(), static_cast<unsigned long>(getResult),
                Milliseconds(getFinished - getStarted).count(), preferredDetails);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message);
        }
        if (FAILED(getResult)) return std::nullopt;
        return clipCutPaths;
    }, [this, sequence](auto clipCutPaths) {
        if (GetClipboardSequenceNumber() != sequence) { UpdateCutState(); return; }
        if (!clipCutPaths) return;
        clipboardCutSequence_ = sequence;
        clipboardCutPaths_ = std::move(*clipCutPaths);
        for (auto& item : items_)
            item.isCut = !clipboardCutPaths_.empty() && item.desktopIconClsid.empty() &&
                clipboardCutPaths_.contains(ToUpperInvariant(item.parsingName));

        for (auto& widget : widgets_)
            if (widget.type == DesktopWidgetType::FolderMapping)
                ApplyFolderCutState(widget.folderEntries);
        if (dockFolderPopupOpen_)
            ApplyFolderCutState(dockFolderPopupWidget_.folderEntries);
        if (folderPreview_ && folderPreview_->folderHome)
            ApplyFolderCutState(folderPreview_->folderHome->data.folderEntries);
        for (auto& [host, preview] : inactiveInlineFolderPreviews_)
            ApplyFolderCutState(preview.model.data.folderEntries);

        InvalidateRect(hwnd_, nullptr, FALSE);
        InvalidateDockRects();
        InvalidateFloatingPopupWindow(false);
        InvalidateQuickNavigationWindow();
    }, hwnd_, kBackgroundShellReadyMessage);
    if (clipboardCopyId && !submitted)
    {
        wchar_t message[160]{};
        swprintf_s(message, L"File clipboard read not queued pid=%lu copy_id=%llu sequence=%lu",
            GetCurrentProcessId(), static_cast<unsigned long long>(clipboardCopyId), sequence);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message);
    }
}

void DesktopApp::ApplyFolderCutState(std::vector<FolderEntry>& entries)
{
    if (entries.empty()) return;
    const bool current = clipboardCutSequence_ == GetClipboardSequenceNumber();
    if (!current) UpdateCutState();
    const bool hasCutPaths = current && !clipboardCutPaths_.empty();
    for (auto& entry : entries)
        entry.isCut = hasCutPaths && clipboardCutPaths_.contains(ToUpperInvariant(entry.fullPath));
}

// ── Shell 变更通知 ──────────────────────────────────────────

/**
 * @brief 注册 Shell 变更通知（文件创建、删除、重命名、属性变更等），用于实时刷新桌面。
 */
