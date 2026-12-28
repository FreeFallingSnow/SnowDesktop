#pragma once

#include <windows.h>
#include <shellapi.h>
#include <cwchar>

namespace snowdesktop::taskbar_monitor
{
inline HMONITOR Resolve(HWND taskbar) noexcept
{
    if (!taskbar || !IsWindow(taskbar)) return nullptr;
    // Auto-hide can move the taskbar wholly beyond a monitor edge. A null
    // intersection must not discard that taskbar's panel and Dock scope rules.
    return MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST);
}

inline constexpr wchar_t kBoundMonitor[] = L"SnowDesktop.Taskbar.BoundMonitor.v1";
// On a SnowDesktop AppBar only while it has a negotiated work-area reservation.
inline constexpr wchar_t kReservedMonitor[] = L"SnowDesktop.AppBar.ReservedMonitor.v1";

// A sliding bar can intersect the neighbouring screen more than its own.
// Only consider an adjacent edge if the bar also spans that monitor.
constexpr bool MatchesEdge(LONG start, LONG end, LONG across, LONG spanEnd,
    LONG edge, LONG first, LONG last, LONG tolerance) noexcept
{
    return start <= edge + tolerance && end >= edge - tolerance &&
        across >= first - tolerance && across <= first + tolerance &&
        spanEnd >= last - tolerance && spanEnd <= last + tolerance;
}

inline HMONITOR ResolveTaskbar(HWND window, HMONITOR expected = nullptr, bool queryOwner = false) noexcept
{
    const auto nearest = Resolve(window);
    RECT bar{};
    if (!nearest || GetSystemMetrics(SM_CMONITORS) < 2 ||
        !GetWindowRect(window, &bar) || IsRectEmpty(&bar)) return nearest;
    const bool horizontal = bar.right - bar.left >= bar.bottom - bar.top;
    const LONG start = horizontal ? bar.top : bar.left;
    const LONG end = horizontal ? bar.bottom : bar.right;
    const LONG across = horizontal ? bar.left : bar.top;
    const LONG spanEnd = horizontal ? bar.right : bar.bottom;
    const LONG center = across + (spanEnd - across) / 2;
    const LONG tolerance = static_cast<LONG>((2 * GetDpiForWindow(window) + 95) / 96) + 1;
    const auto candidate = [&](bool before, MONITORINFO& info) {
        const LONG location = before ? start - tolerance : end + tolerance;
        const auto monitor = MonitorFromPoint(horizontal ? POINT{center, location} : POINT{location, center},
            MONITOR_DEFAULTTONULL);
        if (!monitor || !GetMonitorInfoW(monitor, &info)) return HMONITOR{};
        const auto& r = info.rcMonitor;
        const auto edge = horizontal ? (before ? r.bottom : r.top) : (before ? r.right : r.left);
        return MatchesEdge(start, end, across, spanEnd, edge, horizontal ? r.left : r.top,
            horizontal ? r.right : r.bottom, tolerance) ? monitor : HMONITOR{};
    };
    MONITORINFO a{sizeof(a)}, b{sizeof(b)};
    const auto before = candidate(true, a);
    const auto after = candidate(false, b);
    if (!before && !after) return nearest;
    wchar_t name[64]{};
    GetClassNameW(window, name, 64);
    const bool primary = wcscmp(name, L"Shell_TrayWnd") == 0;
    const bool useA = before && primary == ((a.dwFlags & MONITORINFOF_PRIMARY) != 0);
    const bool useB = after && primary == ((b.dwFlags & MONITORINFOF_PRIMARY) != 0);
    if (useA != useB) return useA ? before : after;
    if (!useA) return nearest;
    // For two equally plausible secondary displays the latest host binding
    // wins over the HWND property. Only the host may query the Shell.
    if (expected == before || expected == after) return expected;
    if (queryOwner)
    {
        APPBARDATA data{sizeof(data)};
        data.rc = a.rcMonitor;
        data.uEdge = horizontal ? ABE_BOTTOM : ABE_RIGHT;
        if (SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data) == reinterpret_cast<UINT_PTR>(window)) return before;
        data.rc = b.rcMonitor;
        data.uEdge = horizontal ? ABE_TOP : ABE_LEFT;
        if (SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data) == reinterpret_cast<UINT_PTR>(window)) return after;
    }
    // Registration can lag behind a display change. Keep a plausible
    // binding until a control pass observes the new owner.
    const auto bound = reinterpret_cast<HMONITOR>(GetPropW(window, kBoundMonitor));
    if (bound == before || bound == after) return bound;
    return nearest;
}
}
