#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace snowdesktop::windows_desktop_layout
{
inline constexpr int kMaximumGridAxis = 50;

inline int MonitorSpacing(int spacing, unsigned sourceDpi, unsigned targetDpi) noexcept
{
    if (spacing <= 0) return 0;
    if (!sourceDpi || !targetDpi || sourceDpi == targetDpi) return spacing;
    // Explorer truncates its logical pitch when projecting to physical pixels.
    // Recover that pitch before truncating at the destination DPI.
    const auto logical = (static_cast<std::int64_t>(spacing) * 96 + sourceDpi - 1) / sourceDpi;
    constexpr auto maxSpacing = std::numeric_limits<int>::max();
    if (logical > static_cast<std::int64_t>(maxSpacing) * 96 / targetDpi) return maxSpacing;
    return std::max(1, static_cast<int>(logical * targetDpi / 96));
}

struct Pitch
{
    int width;
    int height;
};

// Extents and fit calculations are in 96-DPI pixels. Keep the whole-cell
// capacity of each work area while allocating spare space between cells.
inline Pitch FitGridPitch(Pitch minimum, std::span<const Pitch> workAreas) noexcept
{
    if (workAreas.empty()) return minimum;
    const auto padded = [](int extent, int pitch)
    {
        return pitch + (extent % pitch) / std::max(1, extent / pitch);
    };
    const auto totalRemainder = [&](int pitch)
    {
        std::int64_t total = 0;
        for (const auto& area : workAreas) total += area.width % pitch;
        return total;
    };
    int width = padded(workAreas.front().width, minimum.width);
    int widthLimit = width;
    int heightLimit = padded(workAreas.front().height, minimum.height);
    int height = minimum.height;
    for (const auto& area : workAreas)
    {
        widthLimit = std::min(widthLimit, padded(area.width, minimum.width));
        heightLimit = std::min(heightLimit, padded(area.height, minimum.height));
        const int remainder = std::max(0, area.height % minimum.height - minimum.height * 3 / 10);
        height = std::max(height, minimum.height + remainder / std::max(1, area.height / minimum.height));
    }
    auto bestRemainder = totalRemainder(width);
    for (int candidate = minimum.width; candidate < widthLimit; ++candidate)
    {
        if (workAreas.front().width % candidate >= minimum.width / 10) continue;
        const auto remainder = totalRemainder(candidate);
        if (remainder >= bestRemainder) continue;
        width = candidate;
        bestRemainder = remainder;
    }
    return {width, std::min(height, heightLimit)};
}

inline Pitch MinimumGridPitch(int iconSize, int systemWidth, int titleAllowance, unsigned largestDpi) noexcept
{
    // Explorer reduces growth of larger presets as the largest monitor DPI
    // approaches the image list's physical 256 px limit.
    const int limit = static_cast<int>(std::clamp(256u * 96 / std::max(1u, largestDpi), 2u, 256u));
    const int threshold = limit / 2;
    const int size = std::clamp(iconSize > 0 ? iconSize : 48, 16, 256);
    const int adjusted = size <= threshold ? size
        : threshold + ((limit - threshold) * (size - threshold) + (256 - threshold) / 2) / (256 - threshold);
    const int iconPitch = adjusted + 6 + std::max(0, 9 * (adjusted - 16) + 120) / 240;
    return {std::max(systemWidth, iconPitch), iconPitch + titleAllowance};
}

inline int AxisCount(int extent, int spacing) noexcept
{
    if (extent <= 0 || spacing <= 0) return 0;
    return std::clamp(extent / spacing, 1, kMaximumGridAxis);
}

// Explorer reports the upper-left position of an item, not its visual center.
// Round to the nearest native cell before mapping into SnowDesktop's grid.
inline int AxisIndex(int position, int origin, int spacing) noexcept
{
    if (spacing <= 0) return 0;
    const auto delta = static_cast<std::int64_t>(position) - origin;
    return static_cast<int>(std::clamp<std::int64_t>(
        std::llround(static_cast<double>(delta) / spacing),
        0, kMaximumGridAxis - 1));
}

struct Cell
{
    int column = 0;
    int row = 0;
    bool operator==(const Cell&) const = default;
};

// Free-positioned Explorer items may round into the same cell. Keep both
// items by choosing the closest vacant cell, with deterministic column-first
// ties matching Explorer's usual fill direction.
inline std::optional<Cell> ClaimNearestCell(
    Cell requested, int columns, int rows, std::vector<bool>& occupied)
{
    if (columns < 1 || rows < 1 || columns > kMaximumGridAxis ||
        rows > kMaximumGridAxis || occupied.size() != static_cast<size_t>(columns * rows))
        return std::nullopt;
    requested.column = std::clamp(requested.column, 0, columns - 1);
    requested.row = std::clamp(requested.row, 0, rows - 1);
    std::optional<Cell> nearest;
    int distance = std::numeric_limits<int>::max();
    for (int column = 0; column < columns; ++column)
    {
        for (int row = 0; row < rows; ++row)
        {
            if (occupied[column * rows + row]) continue;
            const int dx = column - requested.column;
            const int dy = row - requested.row;
            const int candidate = dx * dx + dy * dy;
            if (candidate < distance)
            {
                distance = candidate;
                nearest = Cell{column, row};
            }
        }
    }
    if (nearest) occupied[nearest->column * rows + nearest->row] = true;
    return nearest;
}
}
