#pragma once

#include "dock/dock_layout_settings.h"

namespace snowdesktop
{

enum class WidgetBarPosition
{
    Desktop,
    StatusLeading,
    StatusTrailing,
    DockLeading,
    DockTrailing,
    StatusMixed,
    NativeDesktop,
};

constexpr bool IsDockWidgetPosition(WidgetBarPosition position) noexcept
{
    return position == WidgetBarPosition::DockLeading ||
        position == WidgetBarPosition::DockTrailing;
}

constexpr bool IsTrailingWidgetPosition(WidgetBarPosition position) noexcept
{
    return position == WidgetBarPosition::DockTrailing ||
        position == WidgetBarPosition::StatusTrailing;
}

struct WidgetBarPlacement
{
    WidgetBarPosition position = WidgetBarPosition::Desktop;
    int order = 0;
    int visibility = kAllBarMonitorRoles;
    bool shortcut = false;

    bool Native() const noexcept { return position == WidgetBarPosition::NativeDesktop; }
    bool OnBar() const noexcept { return position != WidgetBarPosition::Desktop && !Native(); }
    bool ReplacesDesktop() const noexcept { return Native() || (OnBar() && !shortcut); }
    bool operator==(const WidgetBarPlacement&) const = default;
};

} // namespace snowdesktop
