#include "game_mode_guard_overlay.h"

#include "common/types.h"
#include "common/utils.h"
#include "platform/game_mode_guard.h"

#include <shellscalingapi.h>
#include <algorithm>

namespace snowdesktop::game_mode_guard
{
namespace
{
constexpr wchar_t kDimClass[] = L"SnowDesktopExtremeGameDim";
constexpr wchar_t kCardClass[] = L"SnowDesktopExtremeGameCard";
constexpr int kCardId = 2;
constexpr int kCardWidth = 440;
constexpr int kCardHeight = 174;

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

bool HighContrast()
{
    HIGHCONTRASTW settings{sizeof(settings)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
        (settings.dwFlags & HCF_HIGHCONTRASTON) != 0;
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
}

bool Overlay::Prepare()
{
    Clear();
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    for (const auto* name : {kDimClass, kCardClass})
    {
        wc.lpszClassName = name;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
    }

    const HWND desktop = FindDesktopWindows().host;
    if (!desktop) return false;
    std::vector<MonitorArea> monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
            reinterpret_cast<LPARAM>(&monitors)))
        return false;

    // Children of the Explorer desktop sit behind application windows.
    for (const auto& monitor : monitors)
    {
        RECT bounds = monitor.bounds;
        MapWindowPoints(nullptr, desktop, reinterpret_cast<POINT*>(&bounds), 2);
        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        if (width <= 0 || height <= 0) continue;
        const HWND dim = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, kDimClass,
            presentation_.title.c_str(), WS_CHILD | WS_CLIPSIBLINGS,
            bounds.left, bounds.top, width, height, desktop, nullptr, instance_, this);
        if (!dim)
        {
            Clear();
            return false;
        }
        windows_.push_back(dim);
        if (!SetLayeredWindowAttributes(dim, 0, HighContrast() ? 128 : 61, LWA_ALPHA))
        {
            Clear();
            return false;
        }

        const int cardWidth = std::min(width, MulDiv(kCardWidth, monitor.dpi, USER_DEFAULT_SCREEN_DPI));
        const int cardHeight = std::min(height, MulDiv(kCardHeight, monitor.dpi, USER_DEFAULT_SCREEN_DPI));
        const HWND card = CreateWindowExW(WS_EX_NOACTIVATE, kCardClass,
            presentation_.dismiss.c_str(), WS_CHILD | WS_CLIPSIBLINGS,
            bounds.left + (width - cardWidth) / 2, bounds.top + (height - cardHeight) / 2,
            cardWidth, cardHeight, desktop, reinterpret_cast<HMENU>(kCardId), instance_, this);
        if (!card)
        {
            Clear();
            return false;
        }
        windows_.push_back(card);
    }
    return !windows_.empty();
}

void Overlay::Show()
{
    for (const HWND window : windows_)
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

void Overlay::PaintCard(HWND window, HDC dc) const
{
    RECT bounds{};
    GetClientRect(window, &bounds);
    const int width = bounds.right;
    const int height = bounds.bottom;
    const bool contrast = HighContrast();
    const COLORREF background = contrast ? GetSysColor(COLOR_WINDOW)
        : presentation_.light ? RGB(245, 245, 245) : RGB(36, 36, 36);
    const COLORREF ink = contrast ? GetSysColor(COLOR_WINDOWTEXT)
        : presentation_.light ? RGB(32, 32, 32) : RGB(242, 242, 242);
    const HBRUSH brush = CreateSolidBrush(background);
    FillRect(dc, &bounds, brush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);

    const auto y = [&](int value) { return MulDiv(value, height, kCardHeight); };
    const auto line = [&](const std::wstring& text, int top, int bottom, int fontSize, int weight) {
        RECT area{8, y(top), width - 8, y(bottom)};
        const HFONT font = CreateFontW(-y(fontSize), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Segoe UI");
        const HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
        DrawTextW(dc, text.c_str(), -1, &area,
            DT_VCENTER | DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (old) SelectObject(dc, old);
        if (font) DeleteObject(font);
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
    line(presentation_.reason, 79, 105, 16, FW_NORMAL);
    line(presentation_.shortcut, 105, 132, 16, FW_NORMAL);
    line(presentation_.dismiss, 137, 166, 16, FW_SEMIBOLD);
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
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        if (GetDlgCtrlID(window) == kCardId)
            self->PaintCard(window, dc);
        else if (HighContrast())
            FillRect(dc, &paint.rcPaint, GetSysColorBrush(COLOR_WINDOW));
        else
            FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(
                GetStockObject(self->presentation_.light ? WHITE_BRUSH : BLACK_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    default:
        return DefWindowProcW(window, message, wp, lp);
    }
}
}
