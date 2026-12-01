#pragma once

#include "widget/runtime/widget_bar_placement.h"

#include <windows.h>

#include <cstddef>
#include <functional>
#include <string>

struct ID2D1DeviceContext;

namespace snowdesktop
{
struct StatusBarWidgetItem
{
    std::wstring id, title, glyph;
    WidgetBarPosition position = WidgetBarPosition::StatusLeading;
    int length = 0;
    std::function<void(ID2D1DeviceContext*, RECT)> render;
};

struct BarWidgetDropTarget
{
    WidgetBarPosition position = WidgetBarPosition::StatusLeading;
    std::size_t index = 0;
    RECT marker{};
    std::wstring neighbor;
    bool afterNeighbor = false;
    std::string mixedNeighbor;
};
}
