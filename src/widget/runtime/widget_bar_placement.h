#pragma once

#include <string>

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

    // A bar shortcut is a second view of the same instance. Its desktop
    // card may live in the grid or on the native desktop.
    bool nativeShortcut = false;
    std::string choice;
    // With both bars present the Lua instance records its status slot. The
    // Dock frame references it by id, even when that frame has one member.
    bool dockPrimary = false;
    bool OnStatus() const noexcept { return OnBar() && !IsDockWidgetPosition(position); }
    bool DockReference() const noexcept { return shortcut || (OnStatus() && !dockPrimary); }
    bool Native() const noexcept { return position == WidgetBarPosition::NativeDesktop || (shortcut && nativeShortcut); }
    bool OnBar() const noexcept { return position != WidgetBarPosition::Desktop && position != WidgetBarPosition::NativeDesktop; }
    bool ReplacesDesktop() const noexcept { return Native() || (OnBar() && !shortcut); }
    bool operator==(const WidgetBarPlacement&) const = default;
};

} // namespace snowdesktop
