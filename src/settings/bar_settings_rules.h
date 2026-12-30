#pragma once

#include "dock/dock_layout_settings.h"

struct DockSettings;

namespace snowdesktop
{

struct StatusBarSettings;

// One list per bar. Search should point at the setting that can unlock it
// when no visible copy currently reserves space. Merged bars use the Dock list.
enum class BarExceptionAccess { Unavailable, MonitorOverride, SharedSetting, Available };

struct BarSettingsAvailability
{
    bool anyMerged = false;
    bool allDockMerged = false;
    bool allStatusMerged = false;
    bool dockOnLastMonitor = false;
    BarExceptionAccess dockExceptions = BarExceptionAccess::Unavailable;
    BarExceptionAccess statusExceptions = BarExceptionAccess::Unavailable;
};

BarSettingsAvailability ResolveBarSettingsAvailability(bool dockEnabled,
    const DockSettings& dock, const StatusBarSettings& bar, int monitorCount);
bool MigrateMergedDockReservation(DockSettings& dock, const StatusBarSettings& bar, int monitorCount);
void SetBarMonitorVisibility(int selected, DockMonitorScope& legacyScope, int& visibility, bool& enabled);
int TaskbarDisplayMode(const DockSettings& dock);
bool CanSelectTaskbarDisplayMode(int mode, bool dockEnabled, bool taskbarAllowed) noexcept;
void SetTaskbarDisplayMode(DockSettings& dock, int mode);

} // namespace snowdesktop
