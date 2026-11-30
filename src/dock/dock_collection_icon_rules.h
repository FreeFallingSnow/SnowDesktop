#pragma once

#include <windows.h>

#include <algorithm>

namespace snowdesktop::dock_collection_icon_rules
{

inline constexpr float kCellRatio = .33f;
inline constexpr float kGapRatio = .05f;

struct CellGeometry
{
    float left, top, size;
};

constexpr CellGeometry PreciseCellRect(const RECT& iconRect, int column, int row) noexcept
{
    const float width = static_cast<float>(iconRect.right - iconRect.left);
    const float height = static_cast<float>(iconRect.bottom - iconRect.top);
    const float side = std::max(0.f, std::min(width, height));
    const float cell = side * kCellRatio;
    const float gap = side * kGapRatio;
    const float group = 2.f * cell + gap;
    return {iconRect.left + (width - group) * .5f + std::clamp(column, 0, 1) * (cell + gap),
        iconRect.top + (height - group) * .5f + std::clamp(row, 0, 1) * (cell + gap), cell};
}

struct Layout
{
    RECT background{};
    RECT content{};
    int gap = 0;
    int cellSize = 0;
    int groupSize = 0;
};

constexpr Layout CalculateLayout(
    const RECT& iconRect) noexcept
{
    Layout result;
    result.background = iconRect;
    const int width = std::max(
        0, static_cast<int>(
            iconRect.right - iconRect.left));
    const int height = std::max(
        0, static_cast<int>(
            iconRect.bottom - iconRect.top));
    const int outerSide =
        std::min(width, height);
    if (outerSide < 2)
        return result;

    // Round the thumbnail and gap independently. Enforcing equal integer
    // margins at every size would make the gap fluctuate as the plate grows.
    result.cellSize = std::max(1, static_cast<int>(outerSide * kCellRatio + .5f));
    result.gap = static_cast<int>(outerSide * kGapRatio + .5f);
    result.groupSize =
        result.cellSize * 2 + result.gap;
    // Center the actual group once, rather than truncating both an inner
    // frame's inset and the group's offset within that frame.
    const int contentLeft =
        static_cast<int>(iconRect.left) +
        (width - result.groupSize) / 2;
    const int contentTop =
        static_cast<int>(iconRect.top) +
        (height - result.groupSize) / 2;
    result.content = {
        contentLeft,
        contentTop,
        contentLeft + result.groupSize,
        contentTop + result.groupSize
    };
    return result;
}

constexpr RECT CellRect(
    const Layout& layout,
    int column,
    int row) noexcept
{
    const int contentWidth = static_cast<int>(
        layout.content.right -
        layout.content.left);
    const int contentHeight = static_cast<int>(
        layout.content.bottom -
        layout.content.top);
    const int groupLeft =
        static_cast<int>(layout.content.left) +
        (contentWidth - layout.groupSize) / 2;
    const int groupTop =
        static_cast<int>(layout.content.top) +
        (contentHeight - layout.groupSize) / 2;
    const int left = groupLeft +
        std::clamp(column, 0, 1) *
            (layout.cellSize + layout.gap);
    const int top = groupTop +
        std::clamp(row, 0, 1) *
            (layout.cellSize + layout.gap);
    return {
        left, top,
        left + layout.cellSize,
        top + layout.cellSize
    };
}

} // namespace snowdesktop::dock_collection_icon_rules
