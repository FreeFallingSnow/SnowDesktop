#include "explorer_shell_launch.h"

#include <cwchar>
#include <iterator>

namespace snowdesktop
{
namespace
{
bool WindowsExplorerPath(wchar_t (&path)[MAX_PATH]) noexcept
{
    const UINT length = GetWindowsDirectoryW(path, static_cast<UINT>(std::size(path)));
    if (!length || length >= std::size(path))
        return false;
    if (path[length - 1] != L'\\' && wcscat_s(path, L"\\") != 0)
        return false;
    return wcscat_s(path, L"explorer.exe") == 0;
}

HWND FindExplorerTaskbar(DWORD desktopProcessId) noexcept
{
    const HWND desktop = GetDesktopWindow();
    HWND taskbar = nullptr;
    while ((taskbar = FindWindowExW(desktop, taskbar, L"Shell_TrayWnd", nullptr)))
    {
        DWORD processId = 0;
        if (!GetWindowThreadProcessId(taskbar, &processId)) continue;
        if (desktopProcessId)
        {
            if (processId == desktopProcessId) return taskbar;
            continue;
        }

        // The native taskbar can briefly exist before the desktop registers.
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
        if (!process) continue;
        const bool isExplorer = IsWindowsExplorerProcess(process);
        CloseHandle(process);
        if (isExplorer) return taskbar;
    }
    return nullptr;
}
}

HWND ExplorerTaskbarWindow(DWORD desktopProcessId) noexcept
{
    return desktopProcessId ? FindExplorerTaskbar(desktopProcessId) : nullptr;
}

bool IsWindowsExplorerProcess(HANDLE process) noexcept
{
    wchar_t explorerPath[MAX_PATH]{};
    wchar_t imagePath[MAX_PATH]{};
    DWORD length = static_cast<DWORD>(std::size(imagePath));
    return WindowsExplorerPath(explorerPath) &&
        QueryFullProcessImageNameW(process, 0, imagePath, &length) &&
        _wcsicmp(imagePath, explorerPath) == 0;
}

ExplorerShellState InspectExplorerShell() noexcept
{
    ExplorerShellState state;
    state.desktop = GetShellWindow();
    if (state.desktop) GetWindowThreadProcessId(state.desktop, &state.desktopPid);
    // When the Shell desktop is missing, distinguish an actual Explorer
    // taskbar from the notification proxy published by another application.
    state.taskbar = FindExplorerTaskbar(state.desktopPid);
    if (state.taskbar) GetWindowThreadProcessId(state.taskbar, &state.taskbarPid);
    return state;
}

const wchar_t* ExplorerProcessStatus(DWORD processId) noexcept
{
    if (!processId) return L"unknown";
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, processId);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER ? L"gone" : L"unknown";
    const DWORD state = WaitForSingleObject(process, 0);
    const bool explorer = state == WAIT_TIMEOUT && IsWindowsExplorerProcess(process);
    CloseHandle(process);
    return state == WAIT_OBJECT_0 ? L"gone" : explorer ? L"running" : L"unknown";
}

bool LaunchWindowsExplorerIfMissing() noexcept
{
    wchar_t explorerPath[MAX_PATH]{};
    if (!WindowsExplorerPath(explorerPath)) return false;

    // Explorer may have recovered while the user was clicking the button.
    if (!InspectExplorerShell().CanLaunch() || GetShellWindow()) return true;

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    PROCESS_INFORMATION processInfo{};
    if (!CreateProcessW(explorerPath, nullptr, nullptr, nullptr, FALSE, 0,
            nullptr, nullptr, &startupInfo, &processInfo))
        return false;
    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return true;
}

}
