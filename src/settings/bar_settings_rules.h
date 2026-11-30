#pragma once

#include "dock/dock_layout_settings.h"

struct DockSettings;

namespace snowdesktop
{

struct StatusBarSettings;

struct BarSettingsAvailability
{
    bool anyMerged = false;
    bool allDockMerged = false;
    bool allStatusMerged = false;
    bool dockOnLastMonitor = false;
};

BarSettingsAvailability ResolveBarSettingsAvailability(bool dockEnabled,
    const DockSettings& dock, const StatusBarSettings& bar, int monitorCount);
void SetBarMonitorVisibility(int selected, DockMonitorScope& legacyScope, int& visibility, bool& enabled);
int TaskbarDisplayMode(const DockSettings& dock);
bool CanSelectTaskbarDisplayMode(int mode, bool dockEnabled, bool taskbarAllowed) noexcept;
void SetTaskbarDisplayMode(DockSettings& dock, int mode);

} // namespace snowdesktop
