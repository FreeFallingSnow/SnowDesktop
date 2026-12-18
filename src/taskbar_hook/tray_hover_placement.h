#pragma once

#include <windows.h>
#include <algorithm>
#include <array>

namespace snowdesktop::tray::hover_placement
{
// The hook runs in the application's DPI space. The host observes physical
// rectangles. Pass all geometry in the same space to both placement paths.
constexpr bool ChromiumCardSize(const RECT& bounds)
{
    return bounds.left < bounds.right && bounds.top < bounds.bottom &&
        bounds.right - bounds.left <= 640 && bounds.bottom - bounds.top <= 480;
}

constexpr bool NearQqIcon(const RECT& bounds, const RECT& icon, const RECT& work)
{
    // QQ can shrink a list away from the row while keeping its opposite edge
    // fixed. Require the card to span the invoking icon and be on this screen.
    return ChromiumCardSize(bounds) && bounds.left < icon.right && bounds.right > icon.left &&
        bounds.top < icon.bottom + 512 && bounds.bottom > icon.top - 512 &&
        bounds.left < work.right && bounds.right > work.left &&
        bounds.top < work.bottom && bounds.bottom > work.top;
}

constexpr POINT RowOffset(const RECT& bounds, const RECT& row, const RECT& work, LONG gap, bool preferAbove)
{
    const auto width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0 || width > work.right - work.left || height > work.bottom - work.top) return {};
    const auto x = std::clamp(bounds.left, work.left, work.right - width);
    const auto y = std::clamp(bounds.top, work.top, work.bottom - height);
    const POINT above{x, row.top - gap - height};
    const POINT below{x, row.bottom + gap};
    const POINT left{row.left - gap - width, y};
    const POINT right{row.right + gap, y};
    const std::array positions{preferAbove ? above : below, preferAbove ? below : above, left, right};
    for (const auto point : positions)
        if (point.x >= work.left && point.x <= work.right - width &&
            point.y >= work.top && point.y <= work.bottom - height)
            return {point.x - bounds.left, point.y - bounds.top};
    return {};
}
}
