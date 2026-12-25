#pragma once

#include "taskbar_autohide_adapter.h"
#include <string>

namespace snowdesktop::taskbar_hook::show_desktop
{
struct Adapter
{
    AutoHideImageIdentity image;
    AutoHideFunction raiseDesktop;
};

struct Request
{
    HWND receiver = nullptr;
    Adapter adapter;
};

inline constexpr wchar_t kInstallMessage[] = L"SnowDesktop.Shell.ShowDesktop.Install.v1";
inline constexpr wchar_t kPrepareMessage[] = L"SnowDesktop.Shell.ShowDesktop.Prepare.v1";
inline constexpr wchar_t kSyncOrderMessage[] = L"SnowDesktop.Shell.ShowDesktop.SyncOrder.v1";
inline constexpr wchar_t kProtectOrderMessage[] = L"SnowDesktop.Shell.ShowDesktop.ProtectOrder.v1";
inline constexpr wchar_t kReleaseOrderMessage[] = L"SnowDesktop.Shell.ShowDesktop.ReleaseOrder.v1";
inline constexpr wchar_t kHookProperty[] = L"SnowDesktop.Shell.ShowDesktop.Observer.v1";
inline constexpr wchar_t kReceiverProperty[] = L"SnowDesktop.Shell.ShowDesktop.Receiver.v1";
inline constexpr wchar_t kAttemptProperty[] = L"SnowDesktop.Shell.ShowDesktop.InstallAttempt.v1";
inline constexpr wchar_t kPrepareMinimizeAllMessage[] = L"SnowDesktop.Shell.MinimizeAll.Prepare.v1";
inline constexpr wchar_t kMinimizeAllReceiverProperty[] = L"SnowDesktop.Shell.MinimizeAll.Receiver.v1";
inline constexpr char kMinimizeAllHookExport[] = "SnowDesktopMinimizeAllHookProc";
// The Shell wait covers serial source-cloak handoffs for the whole group.
// Return as soon as the group is ready and bound the wait for slow windows.
inline constexpr DWORD kPrepareBudgetMs = 140;
// The desktop raise has already completed when this message runs; only the
// native widget order restore is queued behind Explorer's top-level move.
inline constexpr DWORD kSyncOrderBudgetMs = 60;

inline bool HasObserver(HWND receiver) noexcept
{
    if (!receiver) return false;
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    return taskbar && GetPropW(taskbar, kHookProperty) && GetPropW(taskbar, kReceiverProperty) == receiver;
}

inline bool HasMinimizeAllObserver(HWND receiver) noexcept
{
    if (!receiver) return false;
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    return taskbar && GetPropW(taskbar, kMinimizeAllReceiverProperty) == receiver;
}

inline std::wstring MappingName(DWORD process)
{
    return L"Local\\SnowDesktop.ShowDesktop.Observer.v1." + std::to_wstring(process);
}

inline UINT PrepareMinimizeAllMessage() noexcept
{
    static const UINT value = RegisterWindowMessageW(kPrepareMinimizeAllMessage);
    return value;
}

inline UINT PrepareMessage() noexcept
{
    static const UINT value = RegisterWindowMessageW(kPrepareMessage);
    return value;
}

inline UINT SyncOrderMessage() noexcept
{
    static const UINT value = RegisterWindowMessageW(kSyncOrderMessage);
    return value;
}

inline UINT ProtectOrderMessage() noexcept
{
    static const UINT value = RegisterWindowMessageW(kProtectOrderMessage);
    return value;
}

inline UINT ReleaseOrderMessage() noexcept
{
    static const UINT value = RegisterWindowMessageW(kReleaseOrderMessage);
    return value;
}
}
