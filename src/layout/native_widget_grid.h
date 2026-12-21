#pragma once

#include <windows.h>
#include <algorithm>
#include <cmath>

namespace snowdesktop::native_widgets
{
// Size units only. A card's position is a free screen point, never a cell.
struct SizeGrid
{
    struct Axis
    {
        int count = 1;
        int pitch = 100;
        double step = 100.0;

        LONG Pixels(int units) const { return std::lround(units * step / pitch); }
        int Units(LONG pixels) const { return static_cast<int>(std::lround(pixels * pitch / step)); }
    };

    Axis x, y;
    float scale = 1.f;
    LONG gap = 8;
    LONG Width(int columns) const { return std::max(1L, x.Pixels(columns * x.pitch) - gap); }
    LONG Height(int rows) const { return std::max(1L, y.Pixels(rows * y.pitch) - gap); }

    static SizeGrid For(RECT work, UINT dpi, float zoom, bool legacy = false)
    {
        const int rowPitch = legacy ? 124 : 100;
        const auto width = std::max(1L, work.right - work.left);
        const auto height = std::max(1L, work.bottom - work.top);
        SizeGrid grid;
        grid.scale = std::min({static_cast<float>(dpi ? dpi : 96) * std::max(1.f, zoom) / 9600.f,
            static_cast<float>(width) / 124.f, static_cast<float>(height) / (rowPitch + 24)});
        const LONG margin = std::lround(16.f * grid.scale);
        grid.gap = std::lround(8.f * grid.scale);
        // Distribute the remainder once across the available size steps,
        // independently on each axis. The last card needs no trailing gap.
        const auto axis = [&](LONG extent, int pitch) {
            const auto available = std::max(1L, extent - 2 * margin + grid.gap);
            const int count = std::max(1, static_cast<int>(std::floor(available / (pitch * grid.scale))));
            return Axis{count, pitch, static_cast<double>(available) / count};
        };
        grid.x = axis(width, 100);
        grid.y = axis(height, rowPitch);
        return grid;
    }
};
}
