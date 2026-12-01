#pragma once
#include "dock/dock_layout_settings.h"
#include <windows.h>
#include <algorithm>
#include <cmath>

namespace snowdesktop
{
enum class SystemPanelAlignment { IconRight, IconCenter, ScreenRight };
inline constexpr float kSystemPanelGap = 6.f;
inline constexpr float kSystemPanelSideInset = 8.f;

inline LONG SystemPanelAvailableDepth(RECT anchor, RECT work, DockPosition edge)
{
    switch (edge)
    {
    case DockPosition::Left: return work.right - (std::max)(work.left, anchor.right);
    case DockPosition::Right: return (std::min)(work.right, anchor.left) - work.left;
    case DockPosition::Bottom: return (std::min)(work.bottom, anchor.top) - work.top;
    default: return work.bottom - (std::max)(work.top, anchor.bottom);
    }
}

inline float FitSystemPanelScale(float preferred, float widthPixels, float depthPixels,
    float panelWidth, float panelHeight)
{
    // Leave one physical pixel for rounding the surface and its edge gap.
    return (std::min)({preferred, (widthPixels - 1.f) / (std::max)(1.f, panelWidth),
        (depthPixels - 1.f) / (panelHeight + kSystemPanelGap)});
}

inline RECT PlaceSystemPanel(RECT anchor, SIZE size, RECT work, DockPosition edge,
    float scale, SystemPanelAlignment alignment)
{
    if (edge == DockPosition::Left || edge == DockPosition::Right)
    {
        const RECT placed = PlaceSystemPanel(
            {anchor.top, anchor.left, anchor.bottom, anchor.right}, {size.cy, size.cx},
            {work.top, work.left, work.bottom, work.right},
            edge == DockPosition::Right ? DockPosition::Bottom : DockPosition::Top, scale, alignment);
        return {placed.top, placed.left, placed.bottom, placed.right};
    }
    const LONG gap = static_cast<LONG>(std::lround(kSystemPanelGap * scale));
    // Keep both screen edges inset, even when the panel follows an edge icon.
    const LONG inset = (std::min)(static_cast<LONG>(std::lround(kSystemPanelSideInset * scale)),
        (std::max)(0L, (work.right - work.left - size.cx) / 2));
    LONG left = alignment == SystemPanelAlignment::ScreenRight ? work.right - inset - size.cx :
        alignment == SystemPanelAlignment::IconCenter ? (anchor.left + anchor.right - size.cx) / 2 : anchor.right - size.cx;
    const LONG depth = SystemPanelAvailableDepth(anchor, work, edge);
    LONG top = edge == DockPosition::Bottom ? work.top + depth - size.cy - gap : work.bottom - depth + gap;
    left = std::clamp(left, work.left + inset,
        (std::max)(work.left + inset, work.right - inset - size.cx));
    top = std::clamp(top, work.top, (std::max)(work.top, work.bottom - size.cy));
    return {left, top, left + size.cx, top + size.cy};
}
}
