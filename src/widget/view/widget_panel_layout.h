#pragma once

#include "widget/runtime/widget_host_requests.h"
#include "ui/render/smooth_corner_geometry.h"

#include <algorithm>
#include <cmath>

struct WidgetBarPresentation;

namespace snowdesktop::widget_panel_layout
{
LuaWidgetPanelRequest StatusPanel(const WidgetBarPresentation& presentation, UINT dpi, DockPosition edge);

inline RECT Content(const LuaWidgetPanelRequest& request, const RECT& panel)
{
    if (IsRectEmpty(&panel)) return {};
    const bool showHeader = request.showHeader;
    const bool compact = request.surface == "popover" || !showHeader;
    const int defaultSide = compact ? 14 : 18;
    const LONG horizontalSpace = panel.right - panel.left - 1;
    const LONG verticalSpace = panel.bottom - panel.top - 1;
    const auto& padding = request.padding;
    const auto pixels = [&request](int value) { return request.LayoutPixels(value); };
    const LONG header = std::min<LONG>(showHeader ? pixels(50) : 0, verticalSpace);
    const LONG left = std::min<LONG>(pixels(padding.left.value_or(defaultSide)), horizontalSpace);
    const LONG right = std::min<LONG>(pixels(padding.right.value_or(defaultSide)), horizontalSpace - left);
    const LONG top = header + std::min<LONG>(pixels(padding.top.value_or(showHeader ? 6 : 14)), verticalSpace - header);
    const LONG bottom = std::min<LONG>(pixels(padding.bottom.value_or(defaultSide)), verticalSpace - top);
    return {panel.left + left, panel.top + top, panel.right - right, panel.bottom - bottom};
}

inline RECT CloseButton(const LuaWidgetPanelRequest& request, const RECT& panel)
{
    if (!request.showHeader || IsRectEmpty(&panel)) return {};
    const auto pixels = [&request](int value) { return request.LayoutPixels(value); };
    const auto radius = static_cast<float>(request.CornerRadius(panel));
    const smooth_corners::Corner corner(radius,
        static_cast<float>(std::min(panel.right - panel.left, panel.bottom - panel.top)) * .5f);
    const LONG inset = std::max<LONG>(pixels(14),
        static_cast<LONG>(std::ceil(corner.Inset(static_cast<float>(pixels(12))))));
    return {panel.right - inset - pixels(36), panel.top + pixels(12),
        panel.right - inset, panel.top + pixels(48)};
}

inline RECT Title(const LuaWidgetPanelRequest& request, const RECT& panel, const RECT& close)
{
    const LONG inset = panel.right - close.right;
    return {panel.left + inset + request.LayoutPixels(8), panel.top + request.LayoutPixels(13),
        close.left - request.LayoutPixels(8), panel.top + request.LayoutPixels(49)};
}

// Preserve Lua content metrics while letting outer tracks use host gutters.
inline RECT Scrollbars(const LuaWidgetPanelRequest& request, const RECT& panel, RECT content)
{
    const int gap = request.LayoutPixels(4);
    content.right = std::max(content.left + 1, panel.right - gap);
    content.bottom = std::max(content.top + 1, panel.bottom - gap);
    return content;
}
} // namespace snowdesktop::widget_panel_layout
