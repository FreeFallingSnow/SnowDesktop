#include "bar_settings_rules.h"
#include "dock/dock_settings_types.h"
#include "system/status_bar/status_bar_settings_types.h"

#include <algorithm>

namespace snowdesktop
{

void SetBarMonitorVisibility(int selected, DockMonitorScope& legacyScope, int& visibility, bool& enabled)
{
    enabled = selected != 0;
    if (!enabled) return; // Keep the saved selection for the enable switch.
    for (const auto scope : {DockMonitorScope::First, DockMonitorScope::Last, DockMonitorScope::All})
    {
        if (selected != BarMonitorVisibility(scope, kDefaultBarMonitorVisibility)) continue;
        legacyScope = scope;
        visibility = kDefaultBarMonitorVisibility;
        return;
    }
    visibility = selected;
}

BarSettingsAvailability ResolveBarSettingsAvailability(bool dockEnabled,
    const DockSettings& dock, const StatusBarSettings& bar, int monitorCount)
{
    BarSettingsAvailability result;
    monitorCount = std::max(1, monitorCount);
    int docks = 0, bars = 0, merged = 0;
    const auto includeReservation = [](BarExceptionAccess& access, BarMonitorRole role,
        const auto& settings, const auto& layout) {
        if (access == BarExceptionAccess::Available) return;
        if (layout.reserveScreenSpace && !layout.showOnlyWhenSummoned)
        {
            access = BarExceptionAccess::Available;
            return;
        }
        // Prefer the shared switches if changing them can enable any copy.
        if (access == BarExceptionAccess::SharedSetting) return;
        const auto& overrides = role == BarMonitorRole::Last
            ? settings.lastMonitorOverride : settings.otherMonitorOverride;
        const bool blockedByOverride = role != BarMonitorRole::First &&
            (overrides.showOnlyWhenSummoned.value_or(false) || !overrides.reserveScreenSpace.value_or(true));
        access = blockedByOverride ? BarExceptionAccess::MonitorOverride : BarExceptionAccess::SharedSetting;
    };
    for (int index = 0; index < monitorCount; ++index)
    {
        const auto role = GetBarMonitorRole(static_cast<size_t>(index), static_cast<size_t>(monitorCount));
        const bool hasDock = dockEnabled && BarMonitorVisible(dock.monitorScope, dock.monitorVisibility, role, monitorCount);
        const bool hasBar = bar.enabled && BarMonitorVisible(bar.monitorScope, bar.monitorVisibility, role, monitorCount);
        docks += hasDock; bars += hasBar;
        const auto dockLayout = dock.MonitorLayout(role);
        const auto barLayout = bar.MonitorLayout(role);
        if (hasDock && hasBar && dockLayout.edgeAttached && dockLayout.position == barLayout.position)
            ++merged;
        else
        {
            if (hasDock) includeReservation(result.dockExceptions, role, dock, dockLayout);
            if (hasBar) includeReservation(result.statusExceptions, role, bar, barLayout);
        }
        if (index == monitorCount - 1) result.dockOnLastMonitor = hasDock;
    }
    result.anyMerged = merged > 0;
    result.allDockMerged = docks > 0 && merged == docks;
    result.allStatusMerged = bars > 0 && merged == bars;
    return result;
}

int TaskbarDisplayMode(const DockSettings& dock)
{
    return dock.suppressSystemTaskbar ? (dock.suppressSystemTaskbarAllMonitors ? 3 : 2) :
        dock.systemTaskbarAutoHide ? 1 : 0;
}

bool CanSelectTaskbarDisplayMode(int mode, bool dockEnabled, bool taskbarAllowed) noexcept
{
    return mode >= 0 && mode <= 3 && (mode < 2 || taskbarAllowed) &&
        (mode != 2 || dockEnabled);
}

void SetTaskbarDisplayMode(DockSettings& dock, int mode)
{
    mode = std::clamp(mode, 0, 3);
    dock.suppressSystemTaskbar = mode >= 2;
    dock.suppressSystemTaskbarAllMonitors = mode == 3;
    dock.systemTaskbarAutoHide = mode != 0;
}

} // namespace snowdesktop
