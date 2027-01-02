#pragma once

#include "widget/runtime/widget_instance.h"

class WidgetEngine;

// Host overlays are painted after the component, using the same
// viewport, hover and drag rules for the live surface and offline previews.
void DrawLuaScrollbars(ID2D1DeviceContext* context, const RECT& frame,
    WidgetEngine& engine, const std::wstring& widgetId,
    const std::vector<LuaWidget::HostControl>& controls,
    bool hovered, bool lightTheme, float cellScale, std::string_view surface);
