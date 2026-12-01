#pragma once

#include "dock/dock_layout_settings.h"

#include <string_view>

namespace snowdesktop
{

constexpr int MonitorRoleMask(BarMonitorRole role, std::size_t monitorCount) noexcept
{
    return monitorCount == 1
        ? BarMonitorRoleBit(BarMonitorRole::First) | BarMonitorRoleBit(BarMonitorRole::Last)
        : BarMonitorRoleBit(role);
}

constexpr int AvailableBarMonitorRoles(DockMonitorScope scope, int selection, std::size_t monitorCount) noexcept
{
    int result = 0;
    for (std::size_t index = 0; index < monitorCount; ++index)
    {
        const auto role = GetBarMonitorRole(index, monitorCount);
        if (BarMonitorVisible(scope, selection, role, monitorCount))
            result |= MonitorRoleMask(role, monitorCount);
    }
    return result;
}

constexpr bool ResolveBarItemMonitorVisibility(
    int selection, int monitorRoles, int availableRoles, bool firstAvailable) noexcept
{
    return (selection & monitorRoles) != 0 || ((selection & availableRoles) == 0 && firstAvailable);
}

constexpr bool CanChangeBarItemMonitorVisibility(int current, int requested, int availableRoles) noexcept
{
    return requested > 0 && requested <= kAllBarMonitorRoles &&
        ((requested & availableRoles) != 0 || (current & availableRoles) == 0);
}

struct StatusBarItemMonitorVisibility
{
    int menu = kAllBarMonitorRoles;
    int cpu = kAllBarMonitorRoles;
    int memory = kAllBarMonitorRoles;
    int gpu = kAllBarMonitorRoles;
    int processorPower = kAllBarMonitorRoles;
    int traffic = kAllBarMonitorRoles;
    int diskIo = kAllBarMonitorRoles;
    int tray = kAllBarMonitorRoles;
    int controlCenter = kAllBarMonitorRoles;
    int clock = kAllBarMonitorRoles;
    int notifications = kAllBarMonitorRoles;
    int quickSearch = kAllBarMonitorRoles;
    int taskView = kAllBarMonitorRoles;
    int foregroundAppName = kAllBarMonitorRoles;
    int showDesktop = kAllBarMonitorRoles;

    bool operator==(const StatusBarItemMonitorVisibility&) const = default;
};

struct StatusBarItemMonitorVisibilityField
{
    const char* key;
    const char* label;
    int StatusBarItemMonitorVisibility::* member;
};

inline constexpr StatusBarItemMonitorVisibilityField kStatusBarItemMonitorVisibilityFields[]{
    {"menu", "statusBar.menu", &StatusBarItemMonitorVisibility::menu},
    {"quickSearch", "statusBar.quickSearch", &StatusBarItemMonitorVisibility::quickSearch},
    {"taskView", "statusBar.taskView", &StatusBarItemMonitorVisibility::taskView},
    {"foregroundAppName", "statusBar.foregroundAppName", &StatusBarItemMonitorVisibility::foregroundAppName},
    {"cpu", "statusBar.cpu", &StatusBarItemMonitorVisibility::cpu},
    {"memory", "statusBar.memoryAndVram", &StatusBarItemMonitorVisibility::memory},
    {"gpu", "statusBar.gpu", &StatusBarItemMonitorVisibility::gpu},
    {"processorPower", "statusBar.processorPower", &StatusBarItemMonitorVisibility::processorPower},
    {"traffic", "statusBar.traffic", &StatusBarItemMonitorVisibility::traffic},
    {"diskIo", "statusBar.diskIo", &StatusBarItemMonitorVisibility::diskIo},
    {"tray", "statusBar.tray", &StatusBarItemMonitorVisibility::tray},
    {"controlCenter", "statusBar.controlCenter", &StatusBarItemMonitorVisibility::controlCenter},
    {"clock", "statusBar.clock", &StatusBarItemMonitorVisibility::clock},
    {"notifications", "statusBar.notifications", &StatusBarItemMonitorVisibility::notifications},
    {"showDesktop", "statusBar.showDesktopTip", &StatusBarItemMonitorVisibility::showDesktop},
};

constexpr bool StatusBarItemMonitorVisible(const StatusBarItemMonitorVisibility& settings,
    std::string_view key, int monitorRoles, int availableRoles, bool firstAvailable) noexcept
{
    if (key == "inputMethod" || key == "inputMethodLayout") key = "controlCenter";
    for (const auto& field : kStatusBarItemMonitorVisibilityFields)
        if (key == field.key)
            return ResolveBarItemMonitorVisibility(settings.*(field.member), monitorRoles, availableRoles, firstAvailable);
    return true;
}

} // namespace snowdesktop
