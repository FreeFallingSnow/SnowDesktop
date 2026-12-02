#pragma once

#include "dock/dock_layout_settings.h"
#include "dock/dock_widget_regions.h"

namespace snowdesktop
{
struct DockStackIndicatorPlacement
{
    RECT bounds;
    RECT bridge;
};

constexpr bool DockStackIndicatorRunsHorizontally(DockPosition edge) noexcept
{
    return edge == DockPosition::Top || edge == DockPosition::Bottom;
}

inline DockStackIndicatorPlacement PlaceDockStackIndicator(RECT frame, RECT output,
    DockPosition edge, int length, int thickness, int gap) noexcept
{
    const bool horizontal = DockStackIndicatorRunsHorizontally(edge);
    const int first = DockWidgetAxisStart(frame, !horizontal);
    const int last = DockWidgetAxisEnd(frame, !horizontal);
    if (DockWidgetAxisEnd(output, !horizontal) - DockWidgetAxisStart(output, !horizontal) < length)
        return {};
    const int start = std::clamp((first + last - length) / 2,
        DockWidgetAxisStart(output, !horizontal), DockWidgetAxisEnd(output, !horizontal) - length);
    RECT bounds = DockWidgetAxisRect(frame, !horizontal, start, start + length);
    switch (edge)
    {
    case DockPosition::Top:    bounds.top = frame.bottom + gap; bounds.bottom = bounds.top + thickness; break;
    case DockPosition::Bottom: bounds.bottom = frame.top - gap; bounds.top = bounds.bottom - thickness; break;
    case DockPosition::Left:   bounds.left = frame.right + gap; bounds.right = bounds.left + thickness; break;
    case DockPosition::Right:  bounds.right = frame.left - gap; bounds.left = bounds.right - thickness; break;
    }
    if (bounds.left < output.left || bounds.top < output.top ||
        bounds.right > output.right || bounds.bottom > output.bottom) return {};
    // The bridge retains hover on diagonal moves to either end of the pill.
    // Only the pill itself becomes part of the popup's input region.
    const RECT bridge = horizontal
        ? RECT{std::min(frame.left, bounds.left), std::min(frame.bottom, bounds.bottom),
            std::max(frame.right, bounds.right), std::max(frame.top, bounds.top)}
        : RECT{std::min(frame.right, bounds.right), std::min(frame.top, bounds.top),
            std::max(frame.left, bounds.left), std::max(frame.bottom, bounds.bottom)};
    return {bounds, bridge};
}

}
