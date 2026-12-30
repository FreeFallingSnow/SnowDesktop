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
    DockPosition edge, int length, int thickness, int gap, RECT nearTooltip = {}) noexcept
{
    const bool horizontal = DockStackIndicatorRunsHorizontally(edge);
    const int first = DockWidgetAxisStart(frame, !horizontal);
    const int last = DockWidgetAxisEnd(frame, !horizontal);
    const int minimum = DockWidgetAxisStart(output, !horizontal);
    const int maximum = DockWidgetAxisEnd(output, !horizontal) - length;
    if (maximum < minimum) return {};
    const int start = std::clamp((first + last - length) / 2,
        minimum, maximum);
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
    RECT overlap{};
    if (IntersectRect(&overlap, &bounds, &nearTooltip))
    {
        // Use the closer free slot along the bar when depth is limited.
        const int before = std::min(start, DockWidgetAxisStart(nearTooltip, !horizontal) - gap - length);
        const int after = std::max(start, DockWidgetAxisEnd(nearTooltip, !horizontal) + gap);
        if (before >= minimum && (after > maximum || start - before <= after - start))
            bounds = DockWidgetAxisRect(bounds, !horizontal, before, before + length);
        else if (after <= maximum)
            bounds = DockWidgetAxisRect(bounds, !horizontal, after, after + length);
        else
            return {};
    }
    RECT bridge{};
    UnionRect(&bridge, &frame, &bounds);
    return {bounds, bridge};
}

// Extend only the depth. The tip stays centered on the visible widget even
// when the dots are wider than the widget or shifted at a screen edge.
inline RECT DockStackTooltipAnchor(RECT frame, RECT indicator, DockPosition edge) noexcept
{
    if (IsRectEmpty(&indicator)) return frame;
    RECT anchor{};
    UnionRect(&anchor, &frame, &indicator);
    const bool vertical = !DockStackIndicatorRunsHorizontally(edge);
    return DockWidgetAxisRect(anchor, vertical,
        DockWidgetAxisStart(frame, vertical), DockWidgetAxisEnd(frame, vertical));
}

}
