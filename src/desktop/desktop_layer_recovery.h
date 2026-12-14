#pragma once

#include <windows.h>

namespace snowdesktop::desktop_layer_recovery
{
enum class Status { Unchanged, Deferred, Restored, Failed };
enum class InputTarget { Unknown, Overlay, Explorer };

inline constexpr wchar_t kClassicPresentationClass[] = L"SnowDesktopClassicPresentationHost";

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

inline bool IsOverlayAttachedToHost(HWND render, HWND host) noexcept
{
    return render && host && GetAncestor(render, GA_PARENT) == host;
}

inline bool IsOverlayVisibleOnHost(HWND render, HWND host) noexcept
{
    return IsOverlayAttachedToHost(render, host) && IsWindowVisible(render);
}

inline HWND ClassicPresentationHost(HWND render) noexcept
{
    const HWND parent = render ? GetAncestor(render, GA_PARENT) : nullptr;
    wchar_t name[64]{};
    return parent && WindowProcessId(parent) == GetCurrentProcessId() &&
        GetClassNameW(parent, name, 64) && lstrcmpW(name, kClassicPresentationClass) == 0
        ? parent : nullptr;
}

inline HWND PresentationParent(HWND render, HWND shellHost) noexcept
{
    const HWND presentation = ClassicPresentationHost(render);
    const DWORD shellProcess = WindowProcessId(shellHost);
    return presentation && shellProcess && WindowProcessId(GetWindow(presentation, GW_OWNER)) == shellProcess
        ? presentation : shellHost;
}

inline void ShowOverlay(HWND render, int command) noexcept
{
    const HWND presentation = ClassicPresentationHost(render);
    if (command == SW_HIDE && presentation && IsWindowVisible(presentation))
        ShowWindow(presentation, SW_HIDE);
    ShowWindow(render, command);
    if (command != SW_HIDE && presentation && !IsWindowVisible(presentation))
        ShowWindow(presentation, SW_SHOWNOACTIVATE);
}

inline HWND FindClassicDesktopWorker(HWND shellHost, const RECT& bounds) noexcept
{
    const DWORD explorer = WindowProcessId(shellHost);
    if (!explorer) return nullptr;

    HWND match = nullptr;
    bool ambiguous = false;
    for (HWND worker = nullptr; (worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr));)
    {
        if (WindowProcessId(worker) != explorer || GetWindow(worker, GW_OWNER) ||
            !(GetWindowLongPtrW(worker, GWL_STYLE) & WS_POPUP) ||
            !(GetWindowLongPtrW(worker, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
            continue;
        RECT area{};
        if (!GetWindowRect(worker, &area) || !EqualRect(&area, &bounds)) continue;
        // The live DefView parent identifies the desktop even if another
        // desktop-sized WorkerW coexists while Explorer is starting.
        if (worker == shellHost && FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr))
            return worker;
        if (match) ambiguous = true;
        match = worker;
    }
    return ambiguous ? nullptr : match;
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

// Keep the desktop below the restored source and its animation before either
// is exposed. Never move the application, break the pair or reorder Explorer.
inline void PlaceClassicDesktopBelowRestore(HWND source, HWND image) noexcept
{
    const HWND presentation = FindWindowW(kClassicPresentationClass, nullptr);
    if (!presentation || GetWindowThreadProcessId(presentation, nullptr) != GetCurrentThreadId() ||
        !IsWindowVisible(presentation) || !source || !image || IsIconic(source) ||
        GetWindow(source, GW_HWNDNEXT) != image || !IsAbove(presentation, source))
        return;

    const HWND worker = GetWindow(presentation, GW_OWNER);
    const HWND shell = GetShellWindow();
    if (!worker || !shell || WindowProcessId(worker) != WindowProcessId(shell)) return;
    if ((IsWindowVisible(worker) && !IsAbove(image, worker)) ||
        (IsWindowVisible(shell) && !IsAbove(image, shell)))
        return;
    SetWindowPos(presentation, image, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

inline InputTarget ProbeInputTarget(HWND render, HWND host, HWND desktopView, POINT point) noexcept
{
    RECT bounds{};
    if (!desktopView || !IsOverlayVisibleOnHost(render, host) ||
        !IsWindowEnabled(render) || !IsWindowVisible(desktopView) ||
        GetAncestor(desktopView, GA_PARENT) != host || !IsAbove(render, desktopView) ||
        !GetWindowRect(render, &bounds) || !PtInRect(&bounds, point))
        return InputTarget::Unknown;

    const HWND hit = WindowFromPoint(point);
    if (hit == render || IsChild(render, hit)) return InputTarget::Overlay;
    if (hit == desktopView || IsChild(desktopView, hit)) return InputTarget::Explorer;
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
