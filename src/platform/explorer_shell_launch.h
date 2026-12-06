#pragma once

#include <windows.h>
#include <cwchar>
#include <iterator>

namespace snowdesktop
{

inline HWND ExplorerTaskbarWindow() noexcept
{
    return FindWindowW(L"Shell_TrayWnd", nullptr);
}

// The Shell can restart itself between observing its absence and clicking
// the recovery button. Recheck close to CreateProcess to avoid opening a
// folder window in a Shell that is already running.
inline bool LaunchWindowsExplorerIfMissing() noexcept
{
    if (ExplorerTaskbarWindow() || GetShellWindow())
        return true;

    wchar_t explorerPath[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(explorerPath, static_cast<UINT>(std::size(explorerPath)));
    if (!length || length >= std::size(explorerPath))
        return false;
    if (explorerPath[length - 1] != L'\\' && wcscat_s(explorerPath, L"\\") != 0)
        return false;
    if (wcscat_s(explorerPath, L"explorer.exe") != 0)
        return false;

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
