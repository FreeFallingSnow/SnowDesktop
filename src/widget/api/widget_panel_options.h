#pragma once

#include <optional>
#include <string>

namespace snowdesktop::widget_api
{
struct WidgetPanelPadding
{
    std::optional<int> left, top, right, bottom;
    bool operator==(const WidgetPanelPadding&) const = default;
};

struct WidgetPanelOverrides
{
    std::optional<std::string> title;
    std::optional<int> width, height;
    std::optional<bool> showHeader, dismissOnOutside, dismissOnEscape;
    WidgetPanelPadding padding;
};
}
