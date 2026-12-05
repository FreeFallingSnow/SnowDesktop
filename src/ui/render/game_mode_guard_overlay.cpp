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
constexpr wchar_t kOverlayClass[] = L"SnowDesktopExtremeGameMask";
constexpr int kCardWidth = 500;
constexpr int kCardHeight = 208;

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
    wc.lpszClassName = kOverlayClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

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
        const HWND mask = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, kOverlayClass,
            presentation_.title.c_str(), WS_CHILD | WS_CLIPSIBLINGS,
            bounds.left, bounds.top, width, height, desktop, nullptr, instance_, this);
        if (!mask)
        {
            Clear();
            return false;
        }
        windows_.push_back(mask);
        if (!Render(mask, width, height, monitor.dpi))
        {
            Clear();
            return false;
        }
    }
    return !windows_.empty();
}

void Overlay::Show()
{
    for (const HWND window : windows_)
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

bool Overlay::Render(HWND window, int width, int height, UINT dpi) const
{
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* address = nullptr;
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &address, nullptr, 0);
    if (!bitmap)
    {
        DeleteDC(dc);
        return false;
    }
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    if (!oldBitmap || oldBitmap == HGDI_ERROR)
    {
        DeleteObject(bitmap);
        DeleteDC(dc);
        return false;
    }
    auto* pixels = static_cast<DWORD*>(address);
    const DWORD dim = HighContrast() ? 0x80000000 : presentation_.light ? 0x3d3a3a3a : 0x3d000000;
    std::fill_n(pixels, static_cast<std::size_t>(width) * height, dim);

    const int cardWidth = std::min(width, MulDiv(kCardWidth, dpi, USER_DEFAULT_SCREEN_DPI));
    const int cardHeight = std::min(height, MulDiv(kCardHeight, dpi, USER_DEFAULT_SCREEN_DPI));
    const int left = (width - cardWidth) / 2;
    const int top = (height - cardHeight) / 2;
    const int corner = MulDiv(20, dpi, USER_DEFAULT_SCREEN_DPI);
    const HRGN region = CreateRoundRectRgn(left, top, left + cardWidth, top + cardHeight, corner, corner);
    if (region) SelectClipRgn(dc, region);
    SetViewportOrgEx(dc, left, top, nullptr);
    PaintCard(dc, cardWidth, cardHeight);
    GdiFlush();
    // GDI leaves the alpha channel unset. Make the card opaque and preserve
    // the dimming pixels elsewhere in the same premultiplied surface.
    for (int y = top; y < top + cardHeight; ++y)
        for (int x = left; x < left + cardWidth; ++x)
            if (!region || PtInRegion(region, x, y))
                pixels[static_cast<std::size_t>(y) * width + x] |= 0xff000000;
    if (region) DeleteObject(region);
    SelectClipRgn(dc, nullptr);
    SetViewportOrgEx(dc, 0, 0, nullptr);
    POINT source{};
    SIZE size{width, height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool updated = UpdateLayeredWindow(window, nullptr, nullptr, &size,
        dc, &source, 0, &blend, ULW_ALPHA) != FALSE;
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return updated;
}

void Overlay::PaintCard(HDC dc, int width, int height) const
{
    const RECT bounds{0, 0, width, height};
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
