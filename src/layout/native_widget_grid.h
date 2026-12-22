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

    static SizeGrid For(RECT work, UINT dpi, float zoom, bool legacy = false, POINT iconSpacing = {},
        POINT counts = {})
    {
        const int rowPitch = legacy ? 124 : 100;
        const auto width = std::max(1L, work.right - work.left);
        const auto height = std::max(1L, work.bottom - work.top);
        SizeGrid grid;
        // Use Explorer's center-to-center pitch, including the label. The
        // logical 100/124 units below continue to encode saved row offsets.
        const float fallback = 75.f * static_cast<float>(dpi ? dpi : 96) / 96.f;
        const float factor = std::max(1.f, zoom) / 100.f;
        const float pitchX = (iconSpacing.x > 0 ? static_cast<float>(iconSpacing.x) : fallback) * factor;
        const float pitchY = (iconSpacing.y > 0 ? static_cast<float>(iconSpacing.y) : fallback) * factor;
        grid.scale = std::min({pitchX / 100.f, pitchY / 100.f,
            static_cast<float>(width) / 124.f, static_cast<float>(height) / (rowPitch + 24)});
        // A configured page divides its work area once. Keep horizontal and
        // vertical steps independent; only the shared decoration scale is uniform.
        const bool configured = counts.x > 0 && counts.y > 0;
        if (configured)
        {
            counts.x = std::clamp(counts.x, 1L, width);
            counts.y = std::clamp(counts.y, 1L, height);
            grid.scale = std::min(static_cast<float>(width) / (100.f * counts.x + 24.f),
                static_cast<float>(height) / (100.f * counts.y + 24.f));
        }
        const LONG margin = std::lround(16.f * grid.scale);
        grid.gap = std::lround(8.f * grid.scale);
        // Distribute the remainder once across the available size steps,
        // independently on each axis. The last card needs no trailing gap.
        const auto axis = [&](LONG extent, int pitch, float target, LONG requested) {
            const auto available = std::max(1L, extent - 2 * margin + grid.gap);
            const int count = configured ? static_cast<int>(requested) :
                std::max(1, static_cast<int>(std::floor(available / std::max(1.f, target))));
            return Axis{count, pitch, static_cast<double>(available) / count};
        };
        grid.x = axis(width, 100, pitchX, counts.x);
        grid.y = axis(height, rowPitch, pitchY * (legacy ? 1.24f : 1.f), counts.y);
        return grid;
    }
};
}
