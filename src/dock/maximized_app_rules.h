#pragma once

#include "dock_fullscreen_policy.h"
#include "dock_process_discovery.h"
#include "dock_task_window_actions.h"
#include "floating_dock_rules.h"
#include <algorithm>

namespace snowdesktop
{
inline bool MaximizedApplicationCovers(HMONITOR monitor, const RECT& bounds)
{
    // The desktop-band pair sits below ordinary applications, so any
    // maximized application on this monitor that does not avoid the strip
    // covers it completely. Recognized at summon/dismissal moments only,
    // with the cheap zoom test ahead of the per-window task queries.
    struct OcclusionScan
    {
        HMONITOR monitor = nullptr;
        const RECT* strip = nullptr;
        bool occluded = false;
    } scan{monitor, &bounds};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL
    {
        auto& scan = *reinterpret_cast<OcclusionScan*>(parameter);
        if (IsZoomed(window) &&
            MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) == scan.monitor)
        {
            RECT frame{};
            if (GetWindowRect(window, &frame) && IsDockTaskWindow(window) &&
                snowdesktop::floating_dock_rules::
                    MaximizedWindowCoversDock(frame, *scan.strip))
            {
                scan.occluded = true;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&scan));
    return scan.occluded;
}

inline bool MatchesMaximizedApplication(DWORD process, const std::vector<std::wstring>& exceptions)
{
    if (!process || exceptions.empty()) return false;
    const auto path = dock_fullscreen::NormalizeExecutable(dock_process_discovery::ProcessImage::Open(process).ReadPath());
    return !path.empty() && std::any_of(exceptions.begin(), exceptions.end(),
        [&](const auto& app) { return dock_fullscreen::SameExecutable(app, path); });
}
}
