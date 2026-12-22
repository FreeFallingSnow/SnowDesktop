#include "desktop_content_migration_mask.h"
#include "common/l10n.h"
#include "platform/shell_overlay_window.h"

#include <algorithm>
#include <new>
#include <string>
#include <vector>

namespace snowdesktop
{
struct DesktopContentMigrationMask::Progress
{
    static constexpr wchar_t ClassName[] = L"SnowDesktop.ContentMigration";
    HWND desktop = nullptr;
    bool light = false;
    int completed = 0, total = 0;
    std::wstring title;
    std::vector<HWND> windows;

    static RECT Panel(HWND window)
    {
        RECT client{};
        GetClientRect(window, &client);
        const auto dpi = GetDpiForWindow(window);
        const LONG width = std::min<LONG>(client.right, MulDiv(460, dpi, 96));
        const LONG height = std::min<LONG>(client.bottom, MulDiv(108, dpi, 96));
        const LONG x = (client.right - width) / 2, y = (client.bottom - height) / 2;
        return {x, y, x + width, y + height};
    }

    void Paint(HWND window, HDC dc, RECT damage) const
    {
        const auto dpi = GetDpiForWindow(window);
        const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
        HIGHCONTRASTW contrast{sizeof(contrast)};
        const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON);
        const COLORREF paper = high ? GetSysColor(COLOR_WINDOW) : light ? RGB(243, 244, 247) : RGB(25, 27, 33);
        const COLORREF text = high ? GetSysColor(COLOR_WINDOWTEXT) : light ? RGB(26, 30, 38) : RGB(245, 246, 249);
        const auto fill = [&](RECT area, COLORREF color) {
            SetDCBrushColor(dc, color);
            FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        };
        fill(damage, paper);
        const RECT panel = Panel(window);
        RECT line = panel;
        line.bottom = panel.top + px(40);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, text);
        const auto label = [&](const std::wstring& value, int size, int weight) {
            const HFONT font = CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH, L"Segoe UI");
            const auto previous = font ? SelectObject(dc, font) : nullptr;
            DrawTextW(dc, value.c_str(), -1, &line,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            if (font) { SelectObject(dc, previous); DeleteObject(font); }
        };
        label(title, 20, FW_SEMIBOLD);
        RECT bar = panel;
        const LONG pad = (std::max)(0L, (panel.right - panel.left - px(284)) / 2);
        bar.left += pad;
        bar.right -= pad;
        bar.top += px(54);
        bar.bottom = bar.top + px(4);
        fill(bar, high ? GetSysColor(COLOR_GRAYTEXT) : light ? RGB(210, 215, 226) : RGB(69, 75, 87));
        bar.right = bar.left + MulDiv(bar.right - bar.left, completed, total);
        fill(bar, high ? GetSysColor(COLOR_HIGHLIGHT) : light ? RGB(0, 99, 190) : RGB(119, 188, 255));
        line.top = panel.top + px(67);
        line.bottom = panel.bottom;
        label(std::to_wstring(completed) + L" / " + std::to_wstring(total), 14, FW_NORMAL);
    }

    static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        // Keep only a weak reference here. A discarded Shell completion or
        // shutdown can release the batch without calling into another thread.
        using Lease = std::weak_ptr<Progress>;
        if (message == WM_NCCREATE)
        {
            auto* source = static_cast<std::shared_ptr<Progress>*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            auto* lease = new (std::nothrow) Lease(*source);
            if (!lease) return FALSE;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(lease));
        }
        auto* lease = reinterpret_cast<Lease*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCDESTROY)
        {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            delete lease;
        }
        else if (lease)
        {
            if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
            if (message == WM_ERASEBKGND) return TRUE;
            if (message == WM_PAINT)
            {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(window, &paint);
                if (const auto progress = lease->lock()) progress->Paint(window, dc, paint.rcPaint);
                EndPaint(window, &paint);
                return 0;
            }
            if (message == WM_TIMER)
            {
                const auto progress = lease->lock();
                if (!progress || !IsWindow(progress->desktop)) DestroyWindow(window);
                else
                {
                    // Win+D can reorder the entire desktop band. Stay below
                    // the native cards, Dock, taskbar and all ordinary apps.
                    progress->Place(window);
                }
                return 0;
            }
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    void Place(HWND window) const
    {
        // The masks form a contiguous band above Explorer, one per monitor.
        auto after = GetWindow(desktop, GW_HWNDPREV);
        for (auto current = after; current; current = GetWindow(current, GW_HWNDPREV))
        {
            if (current == window)
            {
                if (!IsWindowVisible(window))
                    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                        SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                return;
            }
            if (std::find(windows.begin(), windows.end(), current) == windows.end()) break;
        }
        if (!after || (GetWindowLongPtrW(after, GWL_EXSTYLE) & WS_EX_TOPMOST)) after = HWND_NOTOPMOST;
        SetWindowPos(window, after, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
};

thread_local std::weak_ptr<DesktopContentMigrationMask::Progress> DesktopContentMigrationMask::current_;

int DesktopContentMigrationMask::VisibleCount()
{
    const auto progress = current_.lock();
    if (!progress) return 0;
    return static_cast<int>(std::count_if(progress->windows.begin(), progress->windows.end(),
        [](HWND window) { return IsWindowVisible(window) && !IsIconic(window); }));
}

void DesktopContentMigrationMask::Hide()
{
    if (!progress_) return;
    for (const auto window : progress_->windows)
        if (IsWindow(window)) DestroyWindow(window);
    progress_.reset();
}

void DesktopContentMigrationMask::Show(HINSTANCE instance, HWND desktop, bool light, bool storing, int total)
{
    if (!IsWindow(desktop) || total <= 0) return;
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = Progress::Proc;
    wc.hCursor = LoadCursorW(nullptr, IDC_APPSTARTING);
    wc.lpszClassName = Progress::ClassName;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    progress_ = std::make_shared<Progress>();
    current_ = progress_;
    progress_->desktop = GetAncestor(desktop, GA_ROOT);
    progress_->light = light;
    progress_->total = total;
    Update(storing, 0);
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        auto& progress = *reinterpret_cast<std::shared_ptr<Progress>*>(data);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info) || IsRectEmpty(&info.rcWork)) return TRUE;
        const auto& r = info.rcWork;
        const HWND window = CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
            Progress::ClassName, L"", WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top,
            nullptr, nullptr, GetModuleHandleW(nullptr), &progress);
        if (!window) return TRUE;
        if (!SetLayeredWindowAttributes(window, 0, 240, LWA_ALPHA) || !SetTimer(window, 1, 180, nullptr))
        {
            DestroyWindow(window);
            return TRUE;
        }
        progress->windows.push_back(window);
        progress->Place(window);
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&progress_));
}

void DesktopContentMigrationMask::Update(bool storing, int finished)
{
    if (!progress_) return;
    progress_->title = storing ? _LW("settings.desktopContentStorage.migratingIn") :
        _LW("settings.desktopContentStorage.migratingOut");
    progress_->completed = finished;
    for (const auto window : progress_->windows)
    {
        if (!IsWindow(window)) continue;
        const RECT damage = Progress::Panel(window);
        InvalidateRect(window, &damage, FALSE);
    }
}
}
