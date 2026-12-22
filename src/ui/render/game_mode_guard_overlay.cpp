#include "game_mode_guard_overlay.h"
#include "desktop_mask_card.h"

#include "common/types.h"
#include "common/utils.h"
#include "platform/game_mode_guard.h"

#include <shellscalingapi.h>
#include <algorithm>

namespace snowdesktop::game_mode_guard
{
namespace
{
constexpr wchar_t kOverlayClass[] = L"SnowDesktopExtremeGameMask";

struct MonitorArea
{
    RECT bounds;
    UINT dpi;
};

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT bounds, LPARAM data)
{
    UINT dpiX = USER_DEFAULT_SCREEN_DPI;
    UINT dpiY = USER_DEFAULT_SCREEN_DPI;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
    reinterpret_cast<std::vector<MonitorArea>*>(data)->push_back({*bounds, dpiX});
    return TRUE;
}

}

Overlay::Overlay(HINSTANCE instance, HWND controller, UINT restoreMessage,
    const Presentation& presentation)
    : instance_(instance), controller_(controller), restoreMessage_(restoreMessage),
      presentation_(presentation) {}

Overlay::~Overlay() { Clear(); }

void Overlay::Clear()
{
    for (const HWND window : windows_)
        if (IsWindow(window)) DestroyWindow(window);
    windows_.clear();
    desktop_ = nullptr;
}

bool Overlay::Prepare()
{
    Clear();
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kOverlayClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    const HWND host = FindDesktopWindows().host;
    desktop_ = host ? GetAncestor(host, GA_ROOT) : nullptr;
    if (!desktop_)
    {
        SetLastError(ERROR_NOT_READY);
        return false;
    }
    std::vector<MonitorArea> monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
            reinterpret_cast<LPARAM>(&monitors)))
        return false;

    // Submit the entire scene as an owned top-level layered window. Explorer's
    // child-window redirection can clip or omit the layered bitmap.
    for (const auto& monitor : monitors)
    {
        const RECT bounds = monitor.bounds;
        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        if (width <= 0 || height <= 0) continue;
        const HWND mask = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            kOverlayClass, presentation_.title.c_str(), WS_POPUP,
            bounds.left, bounds.top, width, height, desktop_, nullptr, instance_, this);
        if (!mask)
        {
            const DWORD error = GetLastError();
            Clear();
            SetLastError(error);
            return false;
        }
        windows_.push_back(mask);
        if (!Render(mask, width, height, monitor.dpi))
        {
            const DWORD error = GetLastError();
            Clear();
            SetLastError(error);
            return false;
        }
    }
    return !windows_.empty();
}

void Overlay::Show()
{
    if (!desktop_ || !IsWindow(desktop_))
        return;
    // Keep the masks immediately above the desktop, rather than promoting
    // them ahead of the user's fullscreen game or other application windows.
    HWND preceding = GetWindow(desktop_, GW_HWNDPREV);
    while (preceding && std::find(windows_.begin(), windows_.end(), preceding) != windows_.end())
        preceding = GetWindow(preceding, GW_HWNDPREV);
    if (!preceding || (GetWindowLongPtrW(preceding, GWL_EXSTYLE) & WS_EX_TOPMOST))
        preceding = HWND_TOP;
    for (const HWND window : windows_)
    {
        SetWindowPos(window, preceding, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        preceding = window;
    }
}

bool Overlay::Render(HWND window, int width, int height, UINT dpi) const
{
    DesktopMaskCard surface;
    return surface.Present(window, width, height, dpi, presentation_.light,
        [this](HDC dc, int w, int h, bool) { PaintCard(dc, w, h); });
}

void Overlay::PaintCard(HDC dc, int width, int height) const
{
    const auto ink = GetTextColor(dc);
    const auto y = [height](int value) { return MulDiv(value, height, DesktopMaskCard::Height); };
    const auto line = [&](const std::wstring& text, int top, int bottom, int fontSize, int weight) {
        DesktopMaskCard::Line(dc, width, height, text, top, bottom, fontSize, weight);
    };

    const int center = width / 2;
    const HPEN pen = CreatePen(PS_SOLID, std::max(1, y(2)), ink);
    const HGDIOBJ previousPen = SelectObject(dc, pen);
    const HGDIOBJ previousBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, center - y(19), y(13), center + y(19), y(37), y(16), y(16));
    MoveToEx(dc, center - y(9), y(20), nullptr);
    LineTo(dc, center - y(9), y(31));
    MoveToEx(dc, center - y(14), y(25), nullptr);
    LineTo(dc, center - y(3), y(25));
    Ellipse(dc, center + y(4), y(24), center + y(8), y(28));
    Ellipse(dc, center + y(10), y(20), center + y(14), y(24));
    SelectObject(dc, previousBrush);
    SelectObject(dc, previousPen);
    DeleteObject(pen);

    line(presentation_.title, 43, 78, 25, FW_SEMIBOLD);
    line(presentation_.reason, 79, 106, 16, FW_NORMAL);
    line(presentation_.shortcut, 106, 133, 16, FW_NORMAL);
    line(presentation_.dismiss, 138, 166, 16, FW_SEMIBOLD);
    line(presentation_.launchHint, 169, 196, 15, FW_NORMAL);
}

LRESULT CALLBACK Overlay::WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto* self = reinterpret_cast<Overlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    switch (message)
    {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
        PostMessageW(self->controller_, self->restoreMessage_, 0, 0);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(window, message, wp, lp);
    }
}
}
