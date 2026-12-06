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
    const auto place = [&](RECT anchor) {
        RECT bounds = DockWidgetAxisRect(anchor, !horizontal, start, start + length);
        switch (edge)
        {
        case DockPosition::Top:    bounds.top = anchor.bottom + gap; bounds.bottom = bounds.top + thickness; break;
        case DockPosition::Bottom: bounds.bottom = anchor.top - gap; bounds.top = bounds.bottom - thickness; break;
        case DockPosition::Left:   bounds.left = anchor.right + gap; bounds.right = bounds.left + thickness; break;
        case DockPosition::Right:  bounds.right = anchor.left - gap; bounds.left = bounds.right - thickness; break;
        }
        return bounds;
    };
    const auto fits = [&](RECT bounds) {
        return bounds.left >= output.left && bounds.top >= output.top &&
            bounds.right <= output.right && bounds.bottom <= output.bottom;
    };
    RECT bounds = place(frame);
    if (!IsRectEmpty(&nearTooltip))
    {
        RECT expanded{};
        UnionRect(&expanded, &frame, &nearTooltip);
        const RECT farther = place(expanded);
        if (fits(farther))
            bounds = farther;
        else
        {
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
        }
    }
    if (!fits(bounds)) return {};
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
