#pragma once

#include "core/drop_model.h"
#include "layout/desktop_item_sort_rules.h"
#include "layout/list_detail_rules.h"

#include <algorithm>
#include <ranges>

namespace snowdesktop::file_drop_positions
{
inline int SortMode(const DesktopWidget& model)
{
    using namespace folder_sort_rules;
    if (model.type == DesktopWidgetType::FolderMapping) return model.folderSortMode;
    using list_detail_rules::Column;
    switch (model.contentSortColumn)
    {
    case Column::Name: return kName;
    case Column::Modified: return kModified;
    case Column::Type: return kType;
    case Column::Size: return kSize;
    default: return kManual;
    }
}

inline DesktopItem SortItem(const FolderEntry* file, const std::wstring& fallback)
{
    DesktopItem item;
    item.name = file ? file->DisplayName() : fallback;
    if (file)
    {
        item.parsingName = file->fullPath;
        item.typeName = file->typeName;
        item.fileSize = file->fileSize;
        if (file->lastWriteTime.dwLowDateTime || file->lastWriteTime.dwHighDateTime)
            item.modifiedTime = file->lastWriteTime;
        item.isShortcut = file->isShortcut;
        item.isApplicationShortcut = file->isApplicationShortcut;
        item.shortcutTarget = file->shortcutTarget;
    }
    return item;
}

inline bool SameCell(const GridCell& a, const GridCell& b)
{
    return a.pageId == b.pageId && a.column == b.column && a.row == b.row;
}

inline constexpr auto GridKey(const GridCell& cell, bool horizontal)
{
    return horizontal ? std::pair{cell.row, cell.column} : std::pair{cell.column, cell.row};
}

inline bool IsDesktop(const PendingLandingCache& request)
{
    return request.active && request.visualId && !request.dockMonitor &&
        std::ranges::any_of(request.entries, [](const auto& entry) {
            return entry.kind == DropLandingKind::DesktopCell && !entry.cell.pageId.empty();
        });
}

inline bool IsOrdinary(const PendingLandingEntry& entry)
{
    return entry.kind == DropLandingKind::DesktopCell && !entry.copiedLargeIcon &&
        entry.span.columns == 1 && entry.span.rows == 1;
}

inline PendingLandingEntry* Resolve(std::vector<PendingLandingCache>& queue,
    const DesktopIconInsertion::Placement& placement)
{
    const auto request = std::ranges::find(queue, placement.ticket, &PendingLandingCache::visualId);
    if (request == queue.end() || !IsDesktop(*request)) return nullptr;
    const auto entry = std::ranges::find(request->entries, placement.sourceIndex, &PendingLandingEntry::sourceIndex);
    return entry != request->entries.end() && IsOrdinary(*entry) ? &*entry : nullptr;
}

// Rotate identities through the occupied cells, leaving large items and
// widgets in place. The pointer group is valid only for this UI call.
inline constexpr bool Insert(std::vector<GridCell*> cells, GridCell* source,
    const GridCell& target, bool horizontal, bool after, bool commit, GridCell& anchor)
{
    const auto key = [&](const GridCell* cell) { return GridKey(*cell, horizontal); };
    std::ranges::sort(cells, {}, key);
    const auto from = std::ranges::find(cells, source);
    if (from == cells.end()) return false;
    const auto edge = GridKey(target, horizontal);
    auto to = std::ranges::find_if(cells, [&](const GridCell* cell) {
        return after ? key(cell) > edge : key(cell) >= edge;
    });
    const bool trailing = to == cells.end() || (to != cells.begin() && after && key(*(to - 1)) == edge);
    anchor = **(trailing ? to - 1 : to);
    if (!commit || from == to || from + 1 == to) return true;
    const auto saved = *source;
    if (from < to)
    {
        *source = **(to - 1);
        for (auto it = to - 1; it > from + 1; --it) **it = **(it - 1);
        **(from + 1) = saved;
    }
    else
    {
        *source = **to;
        for (auto it = to; it < from - 1; ++it) **it = **(it + 1);
        **(from - 1) = saved;
    }
    return true;
}

inline size_t Resolve(const PendingLandingCache::Boundary& boundary, size_t count, auto key)
{
    if (boundary.before.empty()) return count;
    for (size_t i = 0; i < count; ++i)
        if (_wcsicmp(key(i).c_str(), boundary.before.c_str()) == 0) return i;
    return std::min(boundary.index, count);
}

// Restore individually dragged outputs relative to surviving real members.
// Failed copies, overwrites and unrelated concurrent operations have no row.
template<class Rows, class Key>
bool Restore(Rows& rows, const PendingLandingCache& cache,
    const std::unordered_set<std::wstring>& existing, Key key)
{
    using File = PendingLandingCache::FileVisual;
    std::vector<const File*> placed;
    for (const auto& file : cache.files)
        if (file.position && !file.destination.empty() && !existing.contains(ToUpperInvariant(file.destination)))
            placed.push_back(&file);
    std::ranges::stable_sort(placed, {}, [](const File* file) { return file->position->order; });
    bool changed = false;
    for (const auto* file : placed)
    {
        const auto row = std::ranges::find_if(rows, [&](const auto& item) {
            return _wcsicmp(key(item).c_str(), file->destination.c_str()) == 0;
        });
        if (row == rows.end()) continue;
        auto item = std::move(*row);
        rows.erase(row);
        const size_t at = Resolve(*file->position, rows.size(), [&](size_t i) -> const auto& { return key(rows[i]); });
        rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(at), std::move(item));
        changed = true;
    }
    return changed;
}
}
