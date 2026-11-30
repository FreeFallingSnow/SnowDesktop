#pragma once

#include "ui/menu/modern_menu.h"

#include <algorithm>

namespace snowdesktop::tray_context_menu
{

enum class TrayEdge
{
    Bottom,
    Top,
    Left,
    Right,
};

inline int TrayMenuGap(UINT dpi)
{
    return std::max(1, MulDiv(8, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI));
}

inline TrayEdge ResolveVerticalTrayEdge(const RECT& bounds, const RECT& work)
{
    const LONG aboveSpace = std::max(0L, std::min(bounds.top, work.bottom) - work.top);
    const LONG belowSpace = std::max(0L, work.bottom - std::max(bounds.bottom, work.top));
    return aboveSpace >= belowSpace ? TrayEdge::Bottom : TrayEdge::Top;
}

inline TrayEdge ResolveTrayEdge(
    const RECT& surface, const MONITORINFO& monitorInfo)
{
    const int surfaceWidth = surface.right - surface.left;
    const int surfaceHeight = surface.bottom - surface.top;
    const int monitorWidth =
        monitorInfo.rcMonitor.right - monitorInfo.rcMonitor.left;
    const int monitorHeight =
        monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top;
    if (surfaceWidth >= monitorWidth / 2 &&
        surfaceWidth >= surfaceHeight)
    {
        return surface.top + surface.bottom >=
                monitorInfo.rcMonitor.top + monitorInfo.rcMonitor.bottom
            ? TrayEdge::Bottom : TrayEdge::Top;
    }
    if (surfaceHeight >= monitorHeight / 2 &&
        surfaceHeight > surfaceWidth)
    {
        return surface.left + surface.right >=
                monitorInfo.rcMonitor.left + monitorInfo.rcMonitor.right
            ? TrayEdge::Right : TrayEdge::Left;
    }

    // The hidden-icons flyout need not follow the reserved taskbar edge
    // (for example with a relocated or auto-hidden taskbar). Its actual
    // bounds decide which side has room, otherwise an above-only viewport
    // can collapse to a single row beside a flyout at the top of the screen.
    const RECT& work = monitorInfo.rcWork;
    if (work.top == monitorInfo.rcMonitor.top &&
        work.bottom == monitorInfo.rcMonitor.bottom &&
        (work.left > monitorInfo.rcMonitor.left ||
            work.right < monitorInfo.rcMonitor.right))
    {
        const LONG leftSpace = std::max(0L,
            std::min(surface.left, work.right) - work.left);
        const LONG rightSpace = std::max(0L,
            work.right - std::max(surface.right, work.left));
        return leftSpace >= rightSpace ? TrayEdge::Right : TrayEdge::Left;
    }
    return ResolveVerticalTrayEdge(surface, work);
}

inline void PlaceMenuAwayFromTrayBounds(
    snowdesktop::modern_menu::Options& options,
    POINT screenPoint,
    const RECT& bounds,
    const RECT& work,
    TrayEdge trayEdge,
    int gap)
{
    switch (trayEdge)
    {
    case TrayEdge::Bottom:
    {
        const int edge = std::min(
            bounds.top, work.bottom) - gap;
        options.rootPlacement =
            snowdesktop::modern_menu::RootPlacement::AboveAnchorRect;
        options.anchorRect = {
            screenPoint.x, edge, screenPoint.x + 1, edge };
        break;
    }
    case TrayEdge::Top:
    {
        const int edge = std::max(
            bounds.bottom, work.top) + gap;
        options.rootPlacement =
            snowdesktop::modern_menu::RootPlacement::BelowAnchorRect;
        options.anchorRect = {
            screenPoint.x, edge, screenPoint.x + 1, edge };
        break;
    }
    case TrayEdge::Right:
    {
        const int edge = std::min(
            bounds.left, work.right) - gap;
        options.rootPlacement =
            snowdesktop::modern_menu::RootPlacement::LeftOfAnchorRect;
        options.anchorRect = {
            edge, screenPoint.y, edge, screenPoint.y + 1 };
        break;
    }
    case TrayEdge::Left:
    {
        const int edge = std::max(
            bounds.right, work.left) + gap;
        options.rootPlacement =
            snowdesktop::modern_menu::RootPlacement::RightOfAnchorRect;
        options.anchorRect = {
            edge, screenPoint.y, edge, screenPoint.y + 1 };
        break;
    }
    }
}

inline void PlaceMenuAwayFromTraySurface(
    snowdesktop::modern_menu::Options& options, POINT screenPoint,
    const RECT& surface, const MONITORINFO& monitorInfo, int gap)
{
    PlaceMenuAwayFromTrayBounds(options, screenPoint, surface, monitorInfo.rcWork,
        ResolveTrayEdge(surface, monitorInfo), gap);
}

inline void ConfigureTrayRowMenu(
    snowdesktop::modern_menu::Options& options, POINT screenPoint, const RECT& row)
{
    options.topmost = true;
    const HMONITOR monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (!GetMonitorInfoW(monitor, &monitorInfo)) return;

    const RECT& work = monitorInfo.rcWork;
    PlaceMenuAwayFromTrayBounds(options, screenPoint, row, work,
        ResolveVerticalTrayEdge(row, work), TrayMenuGap(options.dpi));
}

} // namespace snowdesktop::tray_context_menu
