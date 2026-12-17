#pragma once

#include <windows.h>

namespace snowdesktop::desktop_layer_recovery
{
enum class Status { Unchanged, Deferred, Restored, Failed };
enum class InputTarget { Unknown, Overlay, Explorer };

struct Conditions
{
    bool customDesktopVisible = false;
    bool presentationReady = false;
    bool interactionActive = false;
};

struct Result
{
    Status status = Status::Unchanged;
    HWND previous = nullptr;
    HWND insertAfter = nullptr;
    DWORD error = ERROR_SUCCESS;
};

inline DWORD WindowProcessId(HWND window) noexcept
{
    DWORD processId = 0;
    if (window)
        GetWindowThreadProcessId(window, &processId);
    return processId;
}

inline bool IsVisibleHost(HWND host, DWORD explorerProcessId) noexcept
{
    return explorerProcessId && WindowProcessId(host) == explorerProcessId &&
        IsWindowVisible(host);
}

inline bool IsHostReady(HWND host, HWND desktopView, DWORD explorerProcessId) noexcept
{
    return IsVisibleHost(host, explorerProcessId) &&
        (!desktopView || (GetAncestor(desktopView, GA_PARENT) == host &&
            WindowProcessId(desktopView) == explorerProcessId));
}

// Classic Explorer transfers the entire DefView tree between Progman and
// WorkerW on Show Desktop. A child of the view follows without SetParent.
// Keep the sibling placement for layered views and partial desktop areas.
inline HWND OverlayParent(HWND host, HWND view) noexcept
{
    if (!host || !view || (GetWindowLongPtrW(host, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) ||
        (GetWindowLongPtrW(view, GWL_EXSTYLE) & WS_EX_LAYERED) ||
        !(GetWindowLongPtrW(view, GWL_STYLE) & WS_VISIBLE) ||
        GetAncestor(view, GA_PARENT) != host || WindowProcessId(view) != WindowProcessId(host))
        return host;

    RECT area{}, bounds{};
    return GetWindowRect(host, &area) && GetWindowRect(view, &bounds) &&
        !IsRectEmpty(&area) && EqualRect(&area, &bounds) ? view : host;
}

inline HWND OverlayParent(HWND host) noexcept
{
    return host ? OverlayParent(host, FindWindowExW(host, nullptr, L"SHELLDLL_DefView", nullptr)) : nullptr;
}

inline bool HasChildStyle(HWND render) noexcept
{
    return (GetWindowLongPtrW(render, GWL_STYLE) & (WS_CHILD | WS_POPUP)) == WS_CHILD;
}

inline bool IsOverlayAttachedToHost(HWND render, HWND host) noexcept
{
    return render && host && host != GetDesktopWindow() &&
        GetAncestor(render, GA_PARENT) == host && HasChildStyle(render);
}

inline bool IsOverlayVisibleOnHost(HWND render, HWND host) noexcept
{
    return IsOverlayAttachedToHost(render, host) && IsWindowVisible(render);
}

// Synchronize an existing visible child without reapplying its styles or Z order.
inline bool SyncOverlayHost(HWND render, HWND host, const RECT& bounds) noexcept
{
    if (GetAncestor(render, GA_PARENT) != host && !SetParent(render, host))
        return false;
    RECT current{};
    if (!IsOverlayVisibleOnHost(render, host) || !GetWindowRect(render, &current))
        return false;
    if (EqualRect(&current, &bounds))
        return true;

    POINT origin{bounds.left, bounds.top};
    return ScreenToClient(host, &origin) &&
        SetWindowPos(render, nullptr, origin.x, origin.y,
            bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}

inline bool CancelHiddenDesktopListCapture(HWND desktopView, HWND listView) noexcept
{
    if (!desktopView || !listView || GetParent(listView) != desktopView || IsWindowVisible(listView))
        return false;

    GUITHREADINFO input{sizeof(input)};
    if (!GetGUIThreadInfo(GetCurrentThreadId(), &input) || input.hwndCapture != listView ||
        (input.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE)))
        return false;

    const DWORD explorerProcess = WindowProcessId(desktopView);
    if (!explorerProcess || WindowProcessId(listView) != explorerProcess) return false;

    constexpr int mouseButtons[]{VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (const int button : mouseButtons)
        if (GetAsyncKeyState(button) & 0x8000) return false;

    // The desktop list shares the input queue across the Explorer attachment.
    // Its owning thread can cancel the old capture without blocking our UI.
    return PostMessageW(listView, WM_CANCELMODE, 0, 0) != FALSE;
}

inline bool IsAbove(HWND window, HWND sibling) noexcept
{
    // Bound the walk because Explorer owns the sibling list and can change it.
    HWND current = GetWindow(window, GW_HWNDNEXT);
    for (unsigned remaining = 256; current && remaining; --remaining)
    {
        if (current == sibling) return true;
        current = GetWindow(current, GW_HWNDNEXT);
    }
    return false;
}

// On classic Show Desktop restore Explorer can lower the DefView WorkerW
// directly onto Progman before lowering its wallpaper WorkerW. The next
// synchronous restore callback then keeps the wallpaper in front for the
// entire animation setup. Only lower the empty wallpaper, never raise the
// desktop above an application or change the order of a live wallpaper.
inline bool LowerObscuringWallpaper(HWND render, HWND host, HWND view, HWND progman) noexcept
{
    if (!progman || !host || !view || host == progman || GetWindow(host, GW_HWNDNEXT) != progman ||
        GetShellWindow() != progman || GetForegroundWindow() != host ||
        !IsOverlayVisibleOnHost(render, view) || GetAncestor(view, GA_PARENT) != host)
        return false;

    const DWORD thread = GetWindowThreadProcessId(progman, nullptr);
    const auto worker = [thread](HWND window) {
        wchar_t name[32]{};
        return thread && GetWindowThreadProcessId(window, nullptr) == thread &&
            GetClassNameW(window, name, 32) && lstrcmpW(name, L"WorkerW") == 0;
    };
    if (!worker(host) || GetWindowThreadProcessId(view, nullptr) != thread) return false;

    // Hidden tooltip and IME windows may separate the two workers.
    HWND wall = GetWindow(host, GW_HWNDPREV);
    for (unsigned i = 0; wall && i < 64; ++i, wall = GetWindow(wall, GW_HWNDPREV))
    {
        if (GetWindow(wall, GW_OWNER) != progman || !worker(wall) || !IsWindowVisible(wall)) continue;
        RECT desktop{}, wallpaper{};
        if (GetWindow(wall, GW_CHILD) || !GetWindowRect(host, &desktop) || IsRectEmpty(&desktop) ||
            !GetWindowRect(wall, &wallpaper) || !EqualRect(&desktop, &wallpaper) ||
            (GetWindowLongPtrW(wall, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
            GetWindow(host, GW_HWNDNEXT) != progman || !IsAbove(wall, host))
            return false;
        return SetWindowPos(wall, host, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE |
            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS) != FALSE;
    }
    return false;
}

inline InputTarget ProbeInputTarget(HWND render, HWND host, HWND desktopView, POINT point) noexcept
{
    const HWND parent = OverlayParent(host, desktopView);
    RECT bounds{};
    if (!desktopView || !IsOverlayVisibleOnHost(render, parent) ||
        !IsWindowEnabled(render) || !IsWindowVisible(desktopView) ||
        GetAncestor(desktopView, GA_PARENT) != host ||
        (parent != desktopView && !IsAbove(render, desktopView)) ||
        !GetWindowRect(render, &bounds) || !PtInRect(&bounds, point))
        return InputTarget::Unknown;

    const HWND hit = WindowFromPoint(point);
    if (hit == render || IsChild(render, hit)) return InputTarget::Overlay;
    if (hit == desktopView || (IsChild(desktopView, hit) &&
        WindowProcessId(hit) == WindowProcessId(desktopView))) return InputTarget::Explorer;
    return InputTarget::Unknown;
}

// Only repair the application's child relative to the native desktop view.
// No foreground activation, parent promotion, wallpaper host creation or
// changes to Explorer-owned windows are needed for this same-host drift.
inline Result TryRestore(HWND render, HWND host, HWND desktopView,
    Conditions conditions) noexcept
{
    Result result;
    if (!conditions.customDesktopVisible || !conditions.presentationReady ||
        conditions.interactionActive || GetCapture() != nullptr)
    {
        result.status = Status::Deferred;
        return result;
    }
    if (!render || !host || !desktopView || render == desktopView ||
        !IsWindow(render) || !IsWindow(host) || !IsWindow(desktopView) ||
        GetWindowThreadProcessId(render, nullptr) != GetCurrentThreadId() ||
        GetParent(render) != host || GetParent(desktopView) != host ||
        !IsWindowVisible(render) || !IsWindowVisible(desktopView) ||
        !IsAbove(desktopView, render))
        return result;

    RECT renderRect{}, viewRect{}, overlap{};
    if (!GetWindowRect(render, &renderRect) ||
        !GetWindowRect(desktopView, &viewRect) ||
        !IntersectRect(&overlap, &renderRect, &viewRect))
        return result;

    result.previous = GetWindow(render, GW_HWNDPREV);
    // Insert immediately before DefView, preserving any other sibling above it.
    result.insertAfter = GetWindow(desktopView, GW_HWNDPREV);
    SetLastError(ERROR_SUCCESS);
    const bool moved = SetWindowPos(render,
        result.insertAfter ? result.insertAfter : HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
    const DWORD error = moved ? ERROR_SUCCESS : GetLastError();
    if (moved && GetParent(render) == host &&
        GetParent(desktopView) == host && IsAbove(render, desktopView))
    {
        result.status = Status::Restored;
    }
    else
    {
        result.status = Status::Failed;
        result.error = error ? error : ERROR_RETRY;
    }
    return result;
}
}
