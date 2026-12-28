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
struct ExplorerShellState
{
    HWND desktop = nullptr;
    DWORD desktopPid = 0;
    HWND taskbar = nullptr;
    DWORD taskbarPid = 0;

    constexpr bool CanLaunch() const noexcept { return !desktop && !taskbar; }
};

ExplorerShellState InspectExplorerShell() noexcept;
const wchar_t* ExplorerProcessStatus(DWORD processId) noexcept;
bool LaunchWindowsExplorerIfMissing() noexcept;

}
