#pragma once

#include "common/constants.h"
#include "layout/grid_spacing_rules.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace snowdesktop::widget_item_layout
{

struct Axis
{
    int start = 0;
    int extent = 1;
    int count = 1;
    int cell = 1;
    int gap = 0;
    int edge = 0;
    int visualItemSize = 0;
    int visualOuterPadding = -1;
};

struct Layout
{
    RECT viewport{};
    Axis horizontal{};
    Axis vertical{};
    bool scrolling = false;
};

struct CollectionPresentation
{
    std::size_t materializedItemCount = 0;
    std::size_t visibleItemCount = 0;
    std::size_t allButtonSlot = 0;
    bool showAllButton = false;
    // Compact mosaics are previews; only full-size exposed items are targets.
    std::size_t interactiveItemCount = 0;
};

inline bool IsCompactCollectionSpan(int columns, int rows)
{
    return columns <= 1 && rows <= 1;
}

inline bool CollectionUsesFullFrame(
    bool scrolling, int columns, int rows)
{
    return !scrolling && !IsCompactCollectionSpan(columns, rows);
}

inline CollectionPresentation ResolveCollectionPresentation(
    std::size_t itemCount, std::size_t physicalCapacity,
    bool compact, bool compatibleItemDrag)
{
    if (compact)
    {
        const std::size_t visible = std::min<std::size_t>(
            itemCount, 4);
        return { visible, visible, 0, false };
    }

    physicalCapacity = std::max<std::size_t>(
        1, physicalCapacity);
    const std::size_t ordinaryCapacity =
        physicalCapacity - 1;
    const bool exactlyFillsPhysicalGrid =
        itemCount == physicalCapacity;
    const bool showAllButton =
        itemCount > ordinaryCapacity &&
        (!exactlyFillsPhysicalGrid || compatibleItemDrag);
    const std::size_t materializedItemCount =
        std::min(itemCount,
            exactlyFillsPhysicalGrid
                ? physicalCapacity : ordinaryCapacity);
    const std::size_t visibleItemCount = showAllButton
        ? std::min(itemCount, ordinaryCapacity)
        : materializedItemCount;
    return {
        materializedItemCount,
        visibleItemCount,
        ordinaryCapacity,
        showAllButton,
        visibleItemCount,
    };
}

// The Show all cell carries the collection title, and titleless grids hide all
// text, so only those presentations may omit the bottom-bar title. An ordinary
// final cell (exactly filled or sparse grid) leaves the bottom title as the
// collection's only visible name. The title bar overlays the content edge and
// never changes the grid geometry.
inline bool LargeFolderHidesBottomBarTitle(
    bool titleless, const CollectionPresentation& presentation)
{
    return titleless || presentation.showAllButton;
}

inline int DesiredGap(int pitch, float percent, float spacingScale)
{
    return std::max(0, static_cast<int>(std::round(
        std::max(1, pitch) * percent *
        layout_spacing_rules::ClampScale(spacingScale))));
}

inline Axis ResolveBoundedAxis(int start, int extent, int count,
    int minimumCell, float gapPercent, float spacingScale)
{
    Axis result;
    result.start = start;
    result.extent = std::max(1, extent);
    result.count = std::max(1, count);
    const auto geometry = grid_spacing_rules::ResolveAxis(
        result.extent, result.count, 0,
        gapPercent, minimumCell, spacingScale);
    result.gap = geometry.gap;
    result.edge = geometry.margin;
    result.cell = geometry.cell;
    return result;
}

inline Axis ResolveScrollingAxis(int start, int minimumCell,
    float gapPercent, float spacingScale)
{
    Axis result;
    result.start = start;
    result.extent = std::max(1, minimumCell);
    result.cell = std::max(1, minimumCell);
    result.gap = std::max(0, static_cast<int>(std::round(
        result.cell * gapPercent *
        layout_spacing_rules::ClampRowSpacingScale(spacingScale))));
    result.edge = result.gap / 2;
    return result;
}

// Scrolling columns always use the baseline horizontal geometry. Row spacing
// must not change the title widths, column capacity or either outside padding.
inline Axis ResolveScrollingColumns(int start, int extent, int columns,
    int minimumCell)
{
    const int count = std::clamp(columns, 1, 50);
    auto result = ResolveBoundedAxis(start, extent, count,
        minimumCell, kGapPercentX, 1.0f);
    result.edge = std::max(0, (result.extent - count * result.cell -
        (count - 1) * result.gap) / 2);
    // Distribute integer rounding between cells rather than into the right
    // padding, so both outside edges retain their baseline geometry.
    result.visualItemSize = result.cell;
    result.visualOuterPadding = result.edge;
    return result;
}

inline Layout ResolveGrid(RECT viewport, int columns,
    int fixedRows, int minimumCellWidth, int minimumCellHeight,
    layout_spacing_rules::ContentSpacing spacing)
{
    Layout result;
    result.viewport = viewport;
    result.scrolling = fixedRows <= 0;
    result.horizontal = result.scrolling
        ? ResolveScrollingColumns(viewport.left, viewport.right - viewport.left,
            columns, minimumCellWidth)
        : ResolveBoundedAxis(viewport.left, viewport.right - viewport.left,
            columns, minimumCellWidth, kGapPercentX, spacing.horizontal);
    result.vertical = result.scrolling
        ? ResolveScrollingAxis(
            viewport.top, minimumCellHeight,
            kGapPercentY, spacing.vertical)
        : ResolveBoundedAxis(
            viewport.top, viewport.bottom - viewport.top,
            fixedRows, minimumCellHeight,
            kGapPercentY, spacing.vertical);
    return result;
}

inline Layout ResolveList(RECT viewport, int minimumRowHeight,
    layout_spacing_rules::ContentSpacing spacing, int columns = 1)
{
    Layout result;
    result.viewport = viewport;
    result.scrolling = true;
    result.horizontal.start = viewport.left;
    result.horizontal.extent = std::max<int>(
        1, viewport.right - viewport.left);
    result.horizontal.count = std::clamp(columns, 1, 4);
    result.horizontal.edge = std::min(
        std::max(0, (result.horizontal.extent - 1) / 2),
        DesiredGap(minimumRowHeight, kGapPercentX, spacing.horizontal) / 2);
    result.horizontal.cell = std::max(
        1, result.horizontal.extent - result.horizontal.edge * 2);
    result.horizontal.gap = result.horizontal.count > 1
        ? std::min(DesiredGap(minimumRowHeight, kGapPercentX, spacing.horizontal),
            std::max(0, (result.horizontal.cell - result.horizontal.count) /
                (result.horizontal.count - 1))) : 0;
    result.horizontal.cell = std::max(1,
        (result.horizontal.cell - (result.horizontal.count - 1) * result.horizontal.gap) /
            result.horizontal.count);
    result.vertical = ResolveScrollingAxis(
        viewport.top, minimumRowHeight,
        kGapPercentY, spacing.vertical);
    return result;
}

// A fixed large-folder grid keeps its saved row/column capacity while its
// complete icon/title rows become shorter. Keep each row's original center;
// freed title space becomes a full inner gap and half as much at each edge.
inline Layout CompressFixedGridRows(Layout layout, int savedTitleHeight)
{
    if (layout.scrolling || savedTitleHeight <= 0) return layout;
    const int reduction = std::min(savedTitleHeight, layout.vertical.cell - 1);
    layout.vertical.cell -= reduction;
    layout.vertical.gap += reduction;
    layout.vertical.edge += reduction / 2;
    return layout;
}

inline int BoundedAxisCellStart(const Axis& axis, int index)
{
    if (axis.visualItemSize > 0 &&
        axis.visualOuterPadding >= 0)
    {
        const int extent = std::max(1, axis.extent);
        const int count = std::max(1, axis.count);
        const int clampedIndex = std::clamp(
            index, 0, count - 1);
        const int itemSize = std::clamp(
            axis.visualItemSize, 1, extent);
        const int outerPadding = std::clamp(
            axis.visualOuterPadding, 0,
            std::max(0, extent - itemSize));
        int visualStart = outerPadding;
        if (count > 1)
        {
            const int intervals = count - 1;
            const int span = std::max(
                0, extent - outerPadding * 2 - itemSize);
            const std::int64_t numerator =
                static_cast<std::int64_t>(clampedIndex) * span;
            visualStart += static_cast<int>(
                (numerator + intervals / 2) / intervals);
        }
        const int cellInset = std::max(
            0, (std::max(1, axis.cell) - itemSize) / 2);
        return axis.start + visualStart - cellInset;
    }

    grid_spacing_rules::AxisGeometry geometry;
    geometry.extent = std::max(1, axis.extent);
    geometry.count = std::max(1, axis.count);
    geometry.baseMargin = std::max(0, axis.edge - axis.gap / 2);
    geometry.margin = std::max(0, axis.edge);
    geometry.cell = std::max(1, axis.cell);
    geometry.gap = std::max(0, axis.gap);
    return axis.start + grid_spacing_rules::CellStart(
        geometry, index);
}

inline int RowPitch(const Axis& axis)
{
    return std::max(1, axis.cell + axis.gap);
}

inline int NearestRow(const Axis& axis, int offset)
{
    const int pitch = RowPitch(axis);
    return (std::max(0, offset) + pitch / 2) / pitch;
}

inline int AxisCellStart(const Axis& axis, int index)
{
    return axis.start + axis.edge + std::max(0, index) * (axis.cell + axis.gap);
}

inline int RowStart(const Layout& layout, int row, int scrollOffset)
{
    const auto& axis = layout.vertical;
    if (!layout.scrolling) return BoundedAxisCellStart(axis, row) - scrollOffset;
    if (axis.visualItemSize <= 0) return AxisCellStart(axis, row) - scrollOffset;

    // Keep rounding and outside margins tied to the visible grid. Offscreen
    // rows must reveal by an exact number of pitches for keyboard navigation.
    const int local = row - NearestRow(axis, scrollOffset);
    if (local < 0) return axis.start + local * RowPitch(axis);
    if (local >= axis.count)
        return axis.start + axis.extent + (local - axis.count) * RowPitch(axis) + axis.gap;
    return BoundedAxisCellStart(axis, local);
}

inline RECT ItemRect(const Layout& layout, std::size_t index,
    int scrollOffset = 0)
{
    const int columns = std::max(1, layout.horizontal.count);
    const int column = static_cast<int>(index %
        static_cast<std::size_t>(columns));
    const int row = static_cast<int>(index /
        static_cast<std::size_t>(columns));
    const int left = layout.scrolling && layout.horizontal.visualOuterPadding < 0
        ? AxisCellStart(layout.horizontal, column)
        : BoundedAxisCellStart(layout.horizontal, column);
    const int top = RowStart(layout, row, scrollOffset);
    return RECT{ left, top,
        left + layout.horizontal.cell,
        top + layout.vertical.cell };
}

inline int ContentHeight(const Layout& layout, std::size_t itemCount)
{
    if (itemCount == 0) return 0;
    const std::size_t columns = static_cast<std::size_t>(
        std::max(1, layout.horizontal.count));
    const int rows = static_cast<int>(
        (itemCount + columns - 1) / columns);
    const auto& axis = layout.vertical;
    if (layout.scrolling && axis.visualItemSize > 0)
    {
        return axis.extent + std::max(0, rows - axis.count) * RowPitch(axis);
    }
    return axis.edge * 2 + rows * axis.cell + (rows - 1) * axis.gap;
}

inline std::pair<std::size_t, std::size_t> VisibleRange(
    const Layout& layout, std::size_t itemCount,
    int scrollOffset, int visibleHeight)
{
    if (itemCount == 0) return { 0, 0 };
    const auto& axis = layout.vertical;
    const int pitch = RowPitch(axis);
    const bool dense = layout.scrolling && axis.visualItemSize > 0;
    const int first = dense ? NearestRow(axis, scrollOffset) : (scrollOffset - axis.edge) / pitch;
    const int end = dense ? first + axis.count :
        (scrollOffset + std::max(1, visibleHeight) + pitch - 1) / pitch;
    const int firstRow = std::max(0, first - 1);
    const int lastRow = end + 1;
    const std::size_t columns = static_cast<std::size_t>(
        std::max(1, layout.horizontal.count));
    return {
        std::min(itemCount,
            static_cast<std::size_t>(firstRow) * columns),
        std::min(itemCount,
            static_cast<std::size_t>(std::max(firstRow, lastRow)) * columns)
    };
}

// Date groups can end with partial rows. Use the displayed rows rather than
// an index/column quotient when moving vertically across their headers.
template<class Bounds>
inline int VerticalNeighbor(std::size_t count, int current, bool down, Bounds bounds)
{
    if (current < 0 || static_cast<std::size_t>(current) >= count) return current;
    const RECT origin = bounds(static_cast<std::size_t>(current));
    int result = current;
    auto bestRow = std::numeric_limits<long long>::max();
    auto bestColumn = bestRow;
    for (std::size_t index = 0; index < count; ++index)
    {
        const RECT candidate = bounds(index);
        if (candidate.right <= candidate.left || candidate.bottom <= candidate.top) continue;
        const long long row = down ? static_cast<long long>(candidate.top) - origin.top
            : static_cast<long long>(origin.top) - candidate.top;
        if (row <= 0) continue;
        const long long dx = static_cast<long long>(candidate.left) + candidate.right -
            origin.left - origin.right;
        const long long column = dx < 0 ? -dx : dx;
        if (row < bestRow || (row == bestRow && column < bestColumn))
        {
            bestRow = row;
            bestColumn = column;
            result = static_cast<int>(index);
        }
    }
    return result;
}

inline int ScrollOffsetToReveal(
    RECT viewport, RECT target, int currentOffset, int maximumOffset)
{
    int result = std::clamp(
        currentOffset, 0, std::max(0, maximumOffset));
    if (target.top < viewport.top)
        result -= viewport.top - target.top;
    else if (target.bottom > viewport.bottom)
        result += target.bottom - viewport.bottom;
    return std::clamp(result, 0, std::max(0, maximumOffset));
}

inline bool SharesInsertionBoundary(
    RECT before, RECT after, bool verticalBar)
{
    if (verticalBar)
    {
        return before.right <= after.left &&
            std::max(before.top, after.top) <
                std::min(before.bottom, after.bottom);
    }
    return before.bottom <= after.top &&
        std::max(before.left, after.left) <
            std::min(before.right, after.right);
}

inline bool PointInInsertionGap(
    RECT before, RECT after, POINT point, bool verticalBar)
{
    if (!SharesInsertionBoundary(before, after, verticalBar))
        return false;
    if (verticalBar)
    {
        return point.x >= before.right &&
            point.x < after.left &&
            point.y >= std::max(before.top, after.top) &&
            point.y < std::min(before.bottom, after.bottom);
    }
    return point.y >= before.bottom &&
        point.y < after.top &&
        point.x >= std::max(before.left, after.left) &&
        point.x < std::min(before.right, after.right);
}

inline float InsertionBoundaryPad(
    RECT before, RECT after, bool verticalBar)
{
    if (!SharesInsertionBoundary(before, after, verticalBar))
        return 0.0f;
    const int gap = verticalBar
        ? after.left - before.right
        : after.top - before.bottom;
    return static_cast<float>(std::max(0, gap)) * 0.5f;
}

} // namespace snowdesktop::widget_item_layout
