#pragma once

#include <windows.h>

namespace snowdesktop
{

// Notification-area hosts can publish their own Shell_TrayWnd. Follow the
// registered desktop window when observing the shell's lifetime.
inline DWORD ShellDesktopProcessId() noexcept
{
    DWORD processId = 0;
    if (const HWND desktop = GetShellWindow())
        GetWindowThreadProcessId(desktop, &processId);
    return processId;
}

HWND ExplorerTaskbarWindow(DWORD desktopProcessId) noexcept;
bool IsWindowsExplorerProcess(HANDLE process) noexcept;
bool CanLaunchWindowsExplorer() noexcept;
bool LaunchWindowsExplorerIfMissing() noexcept;

}
