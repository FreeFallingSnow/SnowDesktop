#pragma once

#include <algorithm>
#include <optional>
#include <string>

namespace snowdesktop::widget_api
{
// Lua panel corner radii are physical pixels, independent of content DPI.
inline constexpr int kPanelCornerRadius = 18;
inline constexpr int kMaxPanelCornerRadius = 2048;

inline constexpr int ResolvePanelCornerRadius(int requested, int width, int height) noexcept
{
    return (std::max)(0, (std::min)(requested, (std::min)(width, height) / 2));
}

struct WidgetPanelPadding
{
    std::optional<int> left, top, right, bottom;
    bool operator==(const WidgetPanelPadding&) const = default;
};

struct WidgetPanelOverrides
{
    std::optional<std::string> title;
    std::optional<int> width, height, cornerRadius;
    std::optional<bool> showHeader, dismissOnOutside, dismissOnEscape;
    WidgetPanelPadding padding;
};
}
