#pragma once

#include "dock/dock_genie_rules.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace snowdesktop::window_edge_slide
{
using dock_genie::Edge;

struct Destination
{
    // One pixel inside the selected side, used as the initial restore host.
    RECT bounds;
    Edge edge;
    RECT outsideFrame{};
    double tangent = 0.0;
};

struct Preferences
{
    std::array<unsigned, 4> edgeUses{};
    std::optional<Edge> preferredEdge;
    std::optional<double> preferredTangent;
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

constexpr bool OverlapAlongRay(double low, double high, double speed, double& first, double& last)
{
    if (speed == 0.0) return low < 0.0 && high > 0.0;
    if (speed < 0.0) std::swap(low, high);
    first = std::max(first, low / speed);
    last = std::min(last, high / speed);
    return first < last;
}

constexpr std::optional<RECT> ResolveOutsideFrame(RECT frame, std::span<const RECT> monitors,
    Edge edge, double tangent)
{
    const bool horizontal = edge == Edge::Left || edge == Edge::Right;
    const double outward = edge == Edge::Left || edge == Edge::Top ? -1.0 : 1.0;
    const double vx = horizontal ? outward : tangent;
    const double vy = horizontal ? tangent : outward;
    const double crossSpeed = tangent < 0.0 ? -tangent : tangent;
    const double pixelMargin = crossSpeed > 0.0 ? 1.0 + 1.0 / crossSpeed : 1.0;

    struct TravelSpan { double first; double last; };
    std::vector<TravelSpan> spans;
    spans.reserve(monitors.size());
    for (const RECT monitor : monitors)
    {
        double first = -(std::numeric_limits<double>::max)();
        double last = (std::numeric_limits<double>::max)();
        if (OverlapAlongRay(static_cast<double>(monitor.left) - frame.right,
                static_cast<double>(monitor.right) - frame.left, vx, first, last) &&
            OverlapAlongRay(static_cast<double>(monitor.top) - frame.bottom,
                static_cast<double>(monitor.bottom) - frame.top, vy, first, last) && last > 0.0)
            spans.push_back({first, last});
    }
    std::sort(spans.begin(), spans.end(), [](const TravelSpan& a, const TravelSpan& b) {
        return a.first < b.first;
    });

    // Each span is where any part of the moving window overlaps a monitor.
    // Follow the connected spans, including gaps shorter than a rounded pixel.
    double exit = 0.0;
    for (const auto& span : spans)
    {
        if (span.first > exit + (exit > 0.0 ? pixelMargin : 0.0)) break;
        exit = std::max(exit, span.last);
    }
    if (exit <= 0.0) return std::nullopt;
    const LONG dx = static_cast<LONG>((exit + pixelMargin) * vx);
    const LONG dy = static_cast<LONG>((exit + pixelMargin) * vy);
    return RECT{frame.left + dx, frame.top + dy, frame.right + dx, frame.bottom + dy};
}

constexpr double ResolveTangent(RECT frame, std::span<const RECT> monitors, Edge edge,
    const Preferences& preferences)
{
    if (preferences.preferredEdge == edge && preferences.preferredTangent)
        return *preferences.preferredTangent;

    RECT sourceMonitor{};
    double largestOverlap = 0.0;
    for (const RECT monitor : monitors)
    {
        const double width = std::min<double>(monitor.right, frame.right) - std::max<double>(monitor.left, frame.left);
        const double height = std::min<double>(monitor.bottom, frame.bottom) - std::max<double>(monitor.top, frame.top);
        if (width > 0.0 && height > 0.0 && width * height > largestOverlap)
        {
            largestOverlap = width * height;
            sourceMonitor = monitor;
        }
    }
    if (!largestOverlap) return 0.0;

    const bool horizontal = edge == Edge::Left || edge == Edge::Right;
    const double tangentPosition = horizontal
        ? (static_cast<double>(frame.top) + frame.bottom - sourceMonitor.top - sourceMonitor.bottom) /
            (static_cast<double>(sourceMonitor.bottom) - sourceMonitor.top)
        : (static_cast<double>(frame.left) + frame.right - sourceMonitor.left - sourceMonitor.right) /
            (static_cast<double>(sourceMonitor.right) - sourceMonitor.left);
    const double tangent = std::clamp(tangentPosition, -1.0, 1.0) * 0.65;
    if (tangent <= -0.18 || tangent >= 0.18) return tangent;
    if (tangent != 0.0) return tangent < 0.0 ? -0.18 : 0.18;

    const auto uses = preferences.edgeUses[static_cast<std::size_t>(edge)];
    const bool clockwise = (edge == Edge::Top || edge == Edge::Right) != (uses % 2 != 0);
    return clockwise ? 0.24 : -0.24;
}

constexpr std::optional<Destination> ResolveDestination(RECT frame, std::span<const RECT> monitors,
    const Preferences& preferences = {})
{
    if (frame.left >= frame.right || frame.top >= frame.bottom) return std::nullopt;

    const Interval x{frame.left, frame.right};
    const Interval y{frame.top, frame.bottom};
    const auto horizontal = FindTravelInterval(x, y, monitors, true);
    const auto vertical = FindTravelInterval(y, x, monitors, false);
    const double centerX = (static_cast<double>(x.first) + x.last) * 0.5;
    const double centerY = (static_cast<double>(y.first) + y.last) * 0.5;
    std::optional<Destination> destination;
    double bestScore = 0.0;
    LONG bestDistance = 0;
    LONG bestTravel = 0;
    // Prefer the near side, but spread overlapping windows in the same group.
    // A returning window reuses its departure side when that edge is available.
    const auto consider = [&](RECT bounds, Edge edge, double relativeDistance, LONG distance, LONG travel) {
        distance = std::max(0L, distance);
        const auto uses = preferences.edgeUses[static_cast<std::size_t>(edge)];
        const double score = relativeDistance + 0.35 * uses;
        if (destination && preferences.preferredEdge == destination->edge) return;
        if (destination && preferences.preferredEdge != edge)
        {
            if (score > bestScore) return;
            if (score == bestScore &&
                (distance > bestDistance || (distance == bestDistance && travel >= bestTravel))) return;
        }
        destination = Destination{bounds, edge};
        bestScore = score;
        bestDistance = distance;
        bestTravel = travel;
    };
    if (horizontal)
    {
        const auto [left, right] = *horizontal;
        const double length = static_cast<double>(right) - left;
        consider({left, y.first, left + 1, y.last}, Edge::Left,
            (centerX - left) / length, x.first - left, x.last - left);
        consider({right - 1, y.first, right, y.last}, Edge::Right,
            (right - centerX) / length, right - x.last, right - x.first);
    }
    if (vertical)
    {
        const auto [top, bottom] = *vertical;
        const double length = static_cast<double>(bottom) - top;
        consider({x.first, bottom - 1, x.last, bottom}, Edge::Bottom,
            (bottom - centerY) / length, bottom - y.last, bottom - y.first);
        consider({x.first, top, x.last, top + 1}, Edge::Top,
            (centerY - top) / length, y.first - top, y.last - top);
    }
    if (!destination) return std::nullopt;
    destination->tangent = ResolveTangent(frame, monitors, destination->edge, preferences);
    const auto outsideFrame = ResolveOutsideFrame(frame, monitors, destination->edge, destination->tangent);
    if (!outsideFrame) return std::nullopt;
    destination->outsideFrame = *outsideFrame;
    return destination;
}
}
