#pragma once

#include "layout/item_location.h"

#include <windows.h>
#include <shlobj.h>
#include <optional>
#include <string>

struct ShellChangeNotification
{
    LONG event = 0;
    std::wstring source;
    std::wstring target;
};

inline ULONG RegisterDesktopShellNotifications(HWND window, UINT message,
    PCIDLIST_ABSOLUTE desktop, PCIDLIST_ABSOLUTE recycleBin)
{
    // A null PIDL subscribes to every path, not to the desktop. Startup can
    // register before its first asynchronous desktop snapshot initializes it.
    const ITEMIDLIST desktopRoot{};
    const SHChangeNotifyEntry entries[] = {
        {desktop ? desktop : &desktopRoot, FALSE}, {recycleBin, TRUE}};
    return SHChangeNotifyRegister(window,
        SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
        SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR |
            SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER | SHCNE_UPDATEITEM |
            SHCNE_UPDATEDIR | SHCNE_ATTRIBUTES | SHCNE_ASSOCCHANGED,
        message, recycleBin ? 2 : 1, entries);
}

inline std::optional<ShellChangeNotification> ReadShellChangeNotification(
    WPARAM wp, LPARAM lp)
{
    // SHCNRF_NewDelivery: wParam is the shared-memory handle, lParam is
    // the originating process ID. Unlock the HLOCK returned by Lock.
    PIDLIST_ABSOLUTE* pidls = nullptr;
    LONG event = 0;
    const HANDLE lock = wp ? SHChangeNotification_Lock(
        reinterpret_cast<HANDLE>(wp), static_cast<DWORD>(lp), &pidls, &event) : nullptr;
    if (!lock)
        return std::nullopt;
    struct Unlock
    {
        HANDLE value;
        ~Unlock() { SHChangeNotification_Unlock(value); }
    } unlock{lock};
    ShellChangeNotification result;
    result.event = event;
    constexpr LONG pathEvents = SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER |
        SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR |
        SHCNE_UPDATEITEM | SHCNE_UPDATEDIR | SHCNE_ATTRIBUTES;
    if (pidls && (event & pathEvents) != 0)
    {
        const auto notificationPath = [](PCIDLIST_ABSOLUTE id) -> std::wstring {
            if (!id) return {};
            wchar_t path[MAX_PATH]{};
            if (SHGetPathFromIDListW(id, path)) return path;

            PWSTR parsingName = nullptr;
            if (FAILED(SHGetNameFromIDList(id, SIGDN_DESKTOPABSOLUTEPARSING, &parsingName)) ||
                !parsingName) return {};
            std::wstring address(parsingName);
            CoTaskMemFree(parsingName);
            return snowdesktop::item_location::IsLibraryAddress(address) ? address : std::wstring{};
        };
        result.source = notificationPath(pidls[0]);
        if ((event & (SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER)) != 0)
            result.target = notificationPath(pidls[1]);
    }
    return result;
}
