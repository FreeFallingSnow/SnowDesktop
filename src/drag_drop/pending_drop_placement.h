#pragma once

#include "drag_drop/pending_drop_completion.h"
#include "drag_drop/file_drop_positions.h"
#include "layout/folder_sort_rules.h"
#include "layout/grid_occupancy.h"
#include <functional>

namespace snowdesktop::pending_drop
{
template<class PageGeometry, class FindFreeCell, class SlotForCell>
inline bool PlaceDesktop(DesktopItem& item, const PendingLandingEntry& landing,
    grid_occupancy::Slots& used, PageGeometry pageGeometry, FindFreeCell findFree,
    SlotForCell slotForCell)
{
    GridSpan span{std::max(1, item.gridSpan.columns), std::max(1, item.gridSpan.rows)};
    GridCell cell = landing.cell;
    const auto page = pageGeometry(cell.pageId);
    const bool fits = page && grid_occupancy::Fits(*page, cell, span);
    if ((!fits || grid_occupancy::Occupied(used, cell, span)) &&
        !findFree(span, used, cell, landing.cell.pageId, slotForCell(landing.cell))) return false;
    item.gridCell = cell;
    item.slot = slotForCell(cell);
    item.selected = true;
    grid_occupancy::Mark(used, cell, span);
    return true;
}

// Reconcile actual operation outputs against a freshly enumerated model. The
// caller supplies locale/path comparisons and acceptance/rendering services;
// matching, stable target selection, membership and insertion are shared.
template<class MatchName, class NormalizeKey, class PathsEqual, class SelectOutputs>
inline bool ApplyFolder(PendingLandingCache& cache, DesktopWidget& targetWidget,
    const std::wstring& widgetId, const std::wstring& popupSourceId,
    MatchName matchName, NormalizeKey normalizeKey, PathsEqual pathsEqual,
    SelectOutputs selectOutputs)
{
    if (!cache.active || cache.waitingForFiles ||
        cache.folderPlacements.empty())
        return false;
    bool changed = false;
    std::vector<PendingFolderPlacement> remaining;
    remaining.reserve(
        cache.folderPlacements.size());
    for (auto& placement :
        cache.folderPlacements)
    {
        const bool widgetMatches =
            !widgetId.empty() &&
            !placement.widgetId.empty() &&
            placement.widgetId == widgetId;
        const bool popupMatches =
            !popupSourceId.empty() &&
            !placement.popupSourceId.empty() &&
            placement.popupSourceId == popupSourceId;
        const bool pathMatches =
            placement.sourceFolderPath.empty() ||
            pathsEqual(
                placement.sourceFolderPath,
                targetWidget.sourceFolderPath);
        if ((!widgetMatches && !popupMatches) || !pathMatches)
        {
            remaining.push_back(std::move(placement));
            continue;
        }

        // A directory read can start before this operation finishes and be
        // delivered afterwards. Keep the entire captured batch until every
        // successful output is visible, including paths that were overwritten.
        // A partial snapshot must not consume the insertion boundary or apply
        // only the first arriving members in a different order.
        if (std::any_of(placement.createdPaths.begin(), placement.createdPaths.end(),
                [&](const auto& path) {
                    return std::none_of(targetWidget.folderEntries.begin(), targetWidget.folderEntries.end(),
                        [&](const auto& entry) { return MatchesExactPath(entry.fullPath, path); });
                }))
        {
            remaining.push_back(std::move(placement));
            continue;
        }

        if (!placement.createdPaths.empty()) selectOutputs(placement.createdPaths);
        // A sort performed during the copy takes priority over an older
        // manual insertion. The refreshed values now include actual metadata.
        if (targetWidget.folderSortMode != folder_sort_rules::kManual)
        {
            folder_sort_rules::StableSort(targetWidget.folderEntries, targetWidget.folderSortMode,
                targetWidget.folderSortAscending);
            folder_sort_rules::RewriteOrderKeys(targetWidget.folderEntries, targetWidget.itemKeys);
            changed = true;
            continue;
        }
        std::vector<FolderEntry> inserted =
            snowdesktop::pending_drop_rules::ExtractMatching(
                targetWidget.folderEntries,
                [&](const FolderEntry& entry) {
                    if (placement.existingPaths.contains(normalizeKey(entry.fullPath))) return false;
                    if (!placement.createdPaths.empty())
                        return std::any_of(placement.createdPaths.begin(), placement.createdPaths.end(),
                            [&](const auto& path) { return snowdesktop::pending_drop::MatchesExactPath(entry.fullPath, path); });
                    return placement.sourceNames.empty() ||
                        std::any_of(placement.sourceNames.begin(), placement.sourceNames.end(),
                            [&](const auto& name) { return matchName(entry.name, name); });
                });

        if ((!placement.createdPaths.empty() || !placement.sourceNames.empty()) &&
            inserted.size() > 1)
        {
            std::vector<FolderEntry> ordered;
            ordered.reserve(inserted.size());
            for (const auto& sourceName :
                (placement.createdPaths.empty() ? placement.sourceNames : placement.createdPaths))
            {
                auto match = std::find_if(
                    inserted.begin(), inserted.end(),
                    [&](const FolderEntry& entry) {
                        return placement.createdPaths.empty() ? matchName(entry.name, sourceName) :
                            snowdesktop::pending_drop::MatchesExactPath(entry.fullPath, sourceName);
                    });
                if (match == inserted.end())
                    continue;
                ordered.push_back(std::move(*match));
                inserted.erase(match);
            }
            std::move(
                inserted.begin(), inserted.end(),
                std::back_inserter(ordered));
            inserted = std::move(ordered);
        }

        if (!inserted.empty())
        {
            snowdesktop::pending_drop_rules::InsertAt(
                targetWidget.folderEntries,
                placement.insertIndex,
                std::move(inserted));
            file_drop_positions::Restore(targetWidget.folderEntries, cache, placement.existingPaths,
                [](const FolderEntry& entry) -> const auto& { return entry.fullPath; });
            snowdesktop::folder_sort_rules::RewriteOrderKeys(
                targetWidget.folderEntries,
                targetWidget.itemKeys);
            targetWidget.folderSortMode =
                snowdesktop::folder_sort_rules::kManual;
            targetWidget.contentSortColumn =
                snowdesktop::list_detail_rules::Column::None;
            changed = true;
        }
        // A successful file operation gets one complete reconciliation pass.
        // If it overwrote an existing path there is no new member to move, and
        // retaining this snapshot could capture an unrelated later file.
    }

    cache.folderPlacements =
        std::move(remaining);
    cache.active =
        !cache.entries.empty() ||
        !cache.folderPlacements.empty();
    return changed;
}

template<class NormalizeKey, class MatchesLegacyName, class AllowsKey,
    class PlaceDesktop, class KeyCommitted, class SelectOutput>
inline bool ApplyEntries(PendingLandingCache& cache, std::vector<DesktopWidget>& widgets,
    std::vector<DesktopItem>& items, std::unordered_set<std::wstring>& claimed,
    NormalizeKey normalizeKey, MatchesLegacyName matchesLegacyName, AllowsKey allowsKey,
    PlaceDesktop placeDesktop, KeyCommitted keyCommitted, SelectOutput selectOutput)
{
    if (!cache.active || cache.waitingForFiles) return false;
    bool changed = false;
    for (const auto& landing : cache.entries)
    {
        for (auto& item : items)
        {
            const auto key = normalizeKey(item.layoutKey);
            if (key.empty() || claimed.contains(key)) continue;
            const bool existing = cache.existingDesktopKeys.contains(key);
            const bool selectExactDesktopOutput = cache.dropSelectionRevision && !landing.createdPath.empty() &&
                (landing.kind == DropLandingKind::DesktopCell || landing.kind == DropLandingKind::None);
            if (existing && !selectExactDesktopOutput) continue;
            const bool matches = !landing.createdPath.empty()
                ? MatchesExactPath(item.parsingName, landing.createdPath)
                : matchesLegacyName(item, landing.sourceName);
            if (!matches) continue;
            const bool wasSelected = item.selected;
            if (existing || landing.kind == DropLandingKind::None)
            {
                // Keep the position of overwritten and unplanned outputs.
                selectOutput(item, landing, wasSelected);
                claimed.insert(key);
                break;
            }
            if (landing.kind == DropLandingKind::WidgetIndex && !landing.widgetId.empty())
            {
                const auto target = std::find_if(widgets.begin(), widgets.end(),
                    [&](const auto& widget) { return widget.id == landing.widgetId; });
                if (target == widgets.end() || !allowsKey(landing, key)) break;
                if (!CommitKeyedLanding(widgets, item, landing, key)) break;
                keyCommitted(landing.widgetId);
            }
            else if (landing.kind == DropLandingKind::DesktopCell)
            {
                if (!placeDesktop(item, landing) && !selectExactDesktopOutput) break;
            }
            else break;
            selectOutput(item, landing, wasSelected);
            claimed.insert(key);
            changed = true;
            break;
        }
    }
    cache.entries.clear();
    cache.active = !cache.folderPlacements.empty();
    return changed;
}
}
