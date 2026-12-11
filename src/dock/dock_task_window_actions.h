#pragma once

#include "dock_window_rules.h"
#include "dock_window_source_cloak.h"
#include "dock_window_visibility_handoff.h"
#include "platform/window_support/window_support_runtime.h"

#include <dwmapi.h>
#include <windows.h>

#include <cwchar>
#include <iterator>

inline bool IsDockTaskWindow(HWND window, bool includeCloaked = false)
{
    if (!window || (!IsWindowVisible(window) && !snowdesktop::dock_visibility_handoff::HideInProgress(window)) ||
        GetAncestor(window, GA_ROOT) != window ||
        snowdesktop::dock_window_rules::IsTaskWindowExplicitlyExcluded(window))
        return false;
    wchar_t className[64]{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    if (_wcsicmp(className, L"Progman") == 0 ||
        _wcsicmp(className, L"WorkerW") == 0 ||
        _wcsicmp(className, L"Shell_TrayWnd") == 0 ||
        _wcsicmp(className, L"Shell_SecondaryTrayWnd") == 0)
        return false;
    const LONG_PTR exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(
            exStyle, GetWindow(window, GW_OWNER) != nullptr))
        return false;

    // Only ask DWM about windows that can otherwise appear in the Dock.
    DWORD cloaked = 0;
    const bool isCloaked = !includeCloaked &&
        SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED,
            &cloaked, sizeof(cloaked))) &&
        snowdesktop::dock_source_cloak::TaskWindowCloakFlags(window, cloaked) != 0;
    return snowdesktop::dock_window_rules::
        IsTaskWindowPresentationEligible(true, false, isCloaked);
}

inline int DockRestoreShowCommand(HWND window)
{
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!window ||
        !GetWindowPlacement(window, &placement))
        return SW_RESTORE;
    return snowdesktop::dock_window_rules::
        ResolveDockRestoreShowCommand(
            placement.flags, placement.showCmd);
}

/**
 * @brief 异步请求应用处理最小化，并保留高完整性窗口的失败回退。
 */
inline bool RequestDockWindowMinimize(HWND window,
    snowdesktop::dock_window_rules::DockWindowMinimizeRequestRoute* route = nullptr)
{
    using Route = snowdesktop::dock_window_rules::DockWindowMinimizeRequestRoute;
    if (route)
        *route = Route::None;
    if (!window || !IsWindow(window))
        return false;
    auto& support = snowdesktop::window_support::WindowSupport();
    if (support.Resolve(snowdesktop::window_support::Capability::WindowControl, window).provider == snowdesktop::window_support::Provider::Helper)
    {
        snowdesktop::window_support::protocol::Request request;
        request.command = snowdesktop::window_support::protocol::Command::MinimizeWindow;
        request.target = snowdesktop::window_support::protocol::Capture(window);
        if (support.Submit(request)) return true;
    }
    const Route dispatched = snowdesktop::dock_window_rules::ApplyDockMinimizeRequest(
        [window](WPARAM command) {
            // Match the system minimize command path so the application can
            // handle foreground succession. A successful post is not completion.
            return PostMessageW(window, WM_SYSCOMMAND, command, 0) != FALSE;
        },
        [window](int showCommand) {
            return ShowWindowAsync(window, showCommand) != FALSE;
        },
        [window](WPARAM command) {
            DefWindowProcW(window, WM_SYSCOMMAND, command, 0);
        });
    if (route)
        *route = dispatched;
    return dispatched != Route::DefaultSystemCommandFallback ||
        IsIconic(window) != FALSE;
}
