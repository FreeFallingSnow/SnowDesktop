#pragma once
#include "dock/dock_settings.h"
#include "settings/general_settings.h"
#include <algorithm>
#include <optional>
#include <string_view>

namespace snowdesktop
{
inline auto DesktopStyleBarField(std::wstring_view key, bool status = false) -> PresetBarVisibility DesktopStyleOptions::*
{
    if (key == L"island") return status ? &DesktopStyleOptions::islandStatus : &DesktopStyleOptions::island;
    if (key == L"side") return status ? &DesktopStyleOptions::sideStatus : &DesktopStyleOptions::side;
    if (!status && key == L"taskbar-dock") return &DesktopStyleOptions::companion;
    if (!status && key == L"merged") return &DesktopStyleOptions::merged;
    return nullptr;
}

// Host-private presets edit only the fields advertised by the settings page.
// Layout and animation are deliberately separate actions.
inline bool ApplyDesktopStylePreset(std::wstring_view key, GeneralSettings& general, DockSettings& dock,
    const DesktopStyleOptions& options)
{
    const auto reservation = DesktopStyleBarField(key);
    if (key != L"native" && !reservation) return false;
    const auto companionPosition = options.companionPosition;
    if (key == L"taskbar-dock" && companionPosition != DockPosition::Bottom &&
        companionPosition != DockPosition::Top && companionPosition != DockPosition::Left &&
        companionPosition != DockPosition::Right) return false;
    dock.suppressSystemTaskbarAllMonitors = false;
    if (key == L"native")
    {
        general.dockEnabled = false;
        general.statusBar.enabled = false;
        dock.suppressSystemTaskbar = false;
        dock.systemTaskbarAutoHide = false;
        dock.systemTaskbarBackdropEnabled = true;
        return true;
    }
    general.dockEnabled = true;
    dock.reserveScreenSpace = (options.*reservation).reserveScreenSpace;
    dock.showOnlyWhenSummoned = (options.*reservation).showOnlyWhenSummoned;
    if (const auto status = DesktopStyleBarField(key, true))
    {
        general.statusBar.reserveScreenSpace = (options.*status).reserveScreenSpace;
        general.statusBar.showOnlyWhenSummoned = (options.*status).showOnlyWhenSummoned;
    }
    dock.systemTaskbarAutoHide = true;
    if (key == L"taskbar-dock")
    {
        general.statusBar.enabled = false;
        dock.suppressSystemTaskbar = false;
        dock.floatingEdgeSwipeEnabled = true;
        dock.position = companionPosition;
        dock.edgeAttached = options.companionAttached;
        return true;
    }
    general.statusBar.enabled = true;
    general.statusBar.position = key == L"merged" ? DockPosition::Bottom : DockPosition::Top;
    general.statusBar.monitorScope = dock.monitorScope;
    general.statusBar.monitorVisibility = dock.monitorVisibility;
    dock.position = key == L"side" ? DockPosition::Left : DockPosition::Bottom;
    dock.edgeAttached = key != L"island";
    if (!dock.showOnlyWhenSummoned) dock.allowDesktopContentOverlap = false;
    dock.suppressSystemTaskbar = true;
    return true;
}

inline bool ApplyDesktopStyleAnimations(std::wstring_view key, DockSettings& dock)
{
    if (key != L"island" && key != L"merged" && key != L"side") return false;
    dock.hoverEffect = key == L"island" ? 2 : 1;
    dock.launchEffect = key == L"island" ? 1 : 2;
    return true;
}

inline bool HasDesktopStyleMonitorOverrides(const GeneralSettings& general, const DockSettings& dock)
{
    const auto& bar = general.statusBar;
    return dock.lastMonitorOverride != DockMonitorOverride{} || dock.otherMonitorOverride != DockMonitorOverride{} ||
        bar.lastMonitorOverride != StatusBarMonitorOverride{} || bar.otherMonitorOverride != StatusBarMonitorOverride{} ||
        dock.monitorVisibility != kDefaultBarMonitorVisibility || bar.monitorVisibility != kDefaultBarMonitorVisibility;
}

inline std::optional<BarMonitorRole> DesktopStyleMonitorTarget(const GeneralSettings& general, const DockSettings& dock,
    std::optional<BarMonitorRole> requested)
{
    if (requested) return requested;
    return HasDesktopStyleMonitorOverrides(general, dock) ? std::optional{BarMonitorRole::First} : std::nullopt;
}

// A shared edit can fall back to First. An explicit all-monitor edit instead
// applies each connected role's saved choices, once for all intermediate displays.
template<class Apply>
bool ApplyDesktopStyleTargets(std::optional<BarMonitorRole> role, std::size_t count, bool allMonitors, Apply apply)
{
    if (!allMonitors) return apply(role);
    return apply(BarMonitorRole::First) &&
        (count < 2 || apply(BarMonitorRole::Last)) &&
        (count < 3 || apply(BarMonitorRole::Other));
}

template <typename T, typename Override>
void SetDesktopStyleMonitorField(BarMonitorRole role, T& shared, Override& last, Override& other,
    std::optional<T> Override::* member, T previous, T next, std::size_t applyingToAll = 0)
{
    if (previous == next) return;
    if (role == BarMonitorRole::First)
    {
        // Freeze inherited values only for roles outside this edit.
        if (applyingToAll < 2 && !(last.*member)) last.*member = previous;
        if (applyingToAll < 3 && !(other.*member)) other.*member = previous;
        shared = next;
    }
    else
        (role == BarMonitorRole::Last ? last : other).*member = next;
}

inline void SetDesktopStyleMonitorVisibility(BarMonitorRole role, bool visible,
    DockMonitorScope scope, bool& enabled, int& visibility, std::size_t monitorCount)
{
    const int bit = BarMonitorRoleBit(role);
    const int affected = monitorCount == 1 && role == BarMonitorRole::First
        ? bit | BarMonitorRoleBit(BarMonitorRole::Last) : bit;
    const int before = enabled ? BarMonitorVisibility(scope, visibility) : 0;
    const int after = visible ? before | bit : before & ~affected;
    if (after == before) return;
    enabled = after != 0;
    if (!enabled) return;
    visibility = after == BarMonitorVisibility(scope, kDefaultBarMonitorVisibility)
        ? kDefaultBarMonitorVisibility : after;
}

inline bool DesktopStyleDockVisible(const GeneralSettings& general, const DockSettings& dock,
    std::optional<BarMonitorRole> target, std::size_t monitorCount)
{
    return general.dockEnabled && (!target ||
        BarMonitorVisible(dock.monitorScope, dock.monitorVisibility, *target,
            *target == BarMonitorRole::First ? monitorCount : std::max<std::size_t>(2, monitorCount)));
}

inline bool ApplyScopedDesktopStylePreset(std::wstring_view key, GeneralSettings& general, DockSettings& dock,
    std::optional<DockPosition> companionPosition, std::optional<bool> companionAttached, std::optional<BarMonitorRole> requested,
    std::size_t monitorCount, bool allMonitors = false)
{
    const auto role = DesktopStyleMonitorTarget(general, dock, requested);
    auto options = dock.desktopStylePresets.For(role.value_or(BarMonitorRole::First));
    if (companionPosition) options.companionPosition = *companionPosition;
    if (companionAttached) options.companionAttached = *companionAttached;
    if (!role)
        return ApplyDesktopStylePreset(key, general, dock, options);
    // Last and Other can be configured before their displays are connected.
    if (*role != BarMonitorRole::First) monitorCount = std::max<std::size_t>(2, monitorCount);
    const auto oldDock = dock.MonitorLayout(*role);
    const auto oldBar = general.statusBar.MonitorLayout(*role);
    auto presetDock = dock;
    static_cast<DockLayoutSettings&>(presetDock) = oldDock;
    auto presetGeneral = general;
    presetGeneral.statusBar.position = oldBar.position;
    if (!ApplyDesktopStylePreset(key, presetGeneral, presetDock, options))
        return false;

    const auto applyingToAll = allMonitors ? monitorCount : 0;
    const auto setDock = [&](auto& shared, auto member, auto previous, auto next) {
        SetDesktopStyleMonitorField(*role, shared, dock.lastMonitorOverride, dock.otherMonitorOverride, member, previous, next, applyingToAll);
    };
    setDock(dock.position, &DockMonitorOverride::position, oldDock.position, presetDock.position);
    setDock(dock.edgeAttached, &DockMonitorOverride::edgeAttached, oldDock.edgeAttached, presetDock.edgeAttached);
    if (presetGeneral.dockEnabled)
    {
        setDock(dock.reserveScreenSpace, &DockMonitorOverride::reserveScreenSpace, oldDock.reserveScreenSpace, presetDock.reserveScreenSpace);
        setDock(dock.showOnlyWhenSummoned, &DockMonitorOverride::showOnlyWhenSummoned, oldDock.showOnlyWhenSummoned, presetDock.showOnlyWhenSummoned);
    }
    setDock(dock.allowDesktopContentOverlap, &DockMonitorOverride::allowDesktopContentOverlap, oldDock.allowDesktopContentOverlap, presetDock.allowDesktopContentOverlap);
    auto& bar = general.statusBar;
    SetDesktopStyleMonitorField(*role, bar.position, bar.lastMonitorOverride, bar.otherMonitorOverride,
        &StatusBarMonitorOverride::position, oldBar.position, presetGeneral.statusBar.position, applyingToAll);
    if (DesktopStyleBarField(key, true))
    {
        SetDesktopStyleMonitorField(*role, bar.reserveScreenSpace, bar.lastMonitorOverride, bar.otherMonitorOverride,
            &StatusBarMonitorOverride::reserveScreenSpace, oldBar.reserveScreenSpace, presetGeneral.statusBar.reserveScreenSpace, applyingToAll);
        SetDesktopStyleMonitorField(*role, bar.showOnlyWhenSummoned, bar.lastMonitorOverride, bar.otherMonitorOverride,
            &StatusBarMonitorOverride::showOnlyWhenSummoned, oldBar.showOnlyWhenSummoned, presetGeneral.statusBar.showOnlyWhenSummoned, applyingToAll);
    }
    if (DesktopStyleDockVisible(general, dock, role, monitorCount) != presetGeneral.dockEnabled)
        SetDesktopStyleMonitorVisibility(*role, presetGeneral.dockEnabled,
            dock.monitorScope, general.dockEnabled, dock.monitorVisibility, monitorCount);
    if ((bar.enabled && BarMonitorVisible(bar.monitorScope, bar.monitorVisibility, *role, monitorCount)) != presetGeneral.statusBar.enabled)
        SetDesktopStyleMonitorVisibility(*role, presetGeneral.statusBar.enabled, bar.monitorScope, bar.enabled, bar.monitorVisibility, monitorCount);
    return true;
}

inline bool ApplyScopedDesktopStyleAnimations(std::wstring_view key, const GeneralSettings& general,
    DockSettings& dock, std::optional<BarMonitorRole> requested, std::size_t applyingToAll = 0)
{
    const auto role = DesktopStyleMonitorTarget(general, dock, requested);
    if (!role) return ApplyDesktopStyleAnimations(key, dock);
    const auto old = dock.MonitorLayout(*role);
    auto recommended = dock;
    if (!ApplyDesktopStyleAnimations(key, recommended)) return false;
    SetDesktopStyleMonitorField(*role, dock.hoverEffect, dock.lastMonitorOverride, dock.otherMonitorOverride,
        &DockMonitorOverride::hoverEffect, old.hoverEffect, recommended.hoverEffect, applyingToAll);
    SetDesktopStyleMonitorField(*role, dock.launchEffect, dock.lastMonitorOverride, dock.otherMonitorOverride,
        &DockMonitorOverride::launchEffect, old.launchEffect, recommended.launchEffect, applyingToAll);
    return true;
}

inline bool NeedsDesktopStyleAnimations(std::wstring_view key, const DockSettings& current, BarMonitorRole role)
{
    auto recommended = current;
    const auto layout = current.MonitorLayout(role);
    return ApplyDesktopStyleAnimations(key, recommended) &&
        (animation::NormalizeHoverEffect(layout.hoverEffect) != recommended.hoverEffect ||
            animation::NormalizeLaunchEffect(layout.launchEffect) != recommended.launchEffect);
}
}
