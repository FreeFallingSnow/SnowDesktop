#pragma once

#include "dock/dock_genie_rules.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace snowdesktop::window_edge_slide
{
using dock_genie::Edge;

struct Destination
{
    // One pixel inside the physical display edge. The animation aligns the
    // window's trailing side with the outer side of this rectangle.
    RECT bounds;
    Edge edge;
};

struct Interval
{
    LONG first;
    LONG last;
};

constexpr std::optional<Interval> FindTravelInterval(
    Interval position, Interval band, std::span<const RECT> monitors, bool horizontal)
{
    std::vector<Interval> projections;
    projections.reserve(monitors.size());
    for (const RECT monitor : monitors)
    {
        const Interval plane = horizontal ? Interval{monitor.top, monitor.bottom}
                                          : Interval{monitor.left, monitor.right};
        if (plane.first >= band.last || plane.last <= band.first) continue;
        projections.push_back(horizontal ? Interval{monitor.left, monitor.right}
                                         : Interval{monitor.top, monitor.bottom});
    }
    std::sort(projections.begin(), projections.end(), [](const Interval& a, const Interval& b) {
        return a.first < b.first;
    });

    const LONG size = position.last - position.first;
    for (std::size_t i = 0; i < projections.size();)
    {
        Interval covered = projections[i++];
        // A desktop seam or a gap narrower than the window cannot hide it
        // completely. Keep following the physical displays along this axis.
        while (i < projections.size() && projections[i].first - covered.last < size)
            covered.last = std::max(covered.last, projections[i++].last);
        if (covered.first < position.last && covered.last > position.first)
            return covered;
    }
    return std::nullopt;
}

constexpr std::optional<Destination> ResolveDestination(RECT frame, std::span<const RECT> monitors)
{
    if (frame.left >= frame.right || frame.top >= frame.bottom) return std::nullopt;

    const Interval x{frame.left, frame.right};
    const Interval y{frame.top, frame.bottom};
    const auto horizontal = FindTravelInterval(x, y, monitors, true);
    const auto vertical = FindTravelInterval(y, x, monitors, false);
    std::optional<Destination> destination;
    LONG bestDistance = 0;
    LONG bestTravel = 0;
    const auto consider = [&](RECT bounds, Edge edge, LONG distance, LONG travel) {
        distance = std::max(0L, distance);
        if (destination && (distance > bestDistance || (distance == bestDistance && travel >= bestTravel)))
            return;
        destination = Destination{bounds, edge};
        bestDistance = distance;
        bestTravel = travel;
    };
    if (horizontal)
    {
        const auto [left, right] = *horizontal;
        consider({left, y.first, left + 1, y.last}, Edge::Left, x.first - left, x.last - left);
        consider({right - 1, y.first, right, y.last}, Edge::Right, right - x.last, right - x.first);
    }
    if (vertical)
    {
        const auto [top, bottom] = *vertical;
        consider({x.first, bottom - 1, x.last, bottom}, Edge::Bottom, bottom - y.last, bottom - y.first);
        consider({x.first, top, x.last, top + 1}, Edge::Top, y.first - top, y.last - top);
    }
    return destination;
}
}
