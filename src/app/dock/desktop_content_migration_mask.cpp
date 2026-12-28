#include "desktop_content_migration_mask.h"
#include "common/l10n.h"
#include "platform/shell_overlay_window.h"
#include "ui/render/desktop_mask_card.h"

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

    struct Lease
    {
        std::weak_ptr<Progress> owner;
        DesktopMaskCard surface;
        SIZE size{};
        UINT dpi{};
    };

    bool Paint(HWND window) const
    {
        auto* lease = reinterpret_cast<Lease*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!lease) return false;
        if (!lease->dpi) lease->dpi = GetDpiForWindow(window);
        return lease->surface.Present(window, lease->size.cx, lease->size.cy, lease->dpi, light,
            [this](HDC dc, int w, int h, bool contrast) {
                const auto px = [h](int value) { return MulDiv(value, h, DesktopMaskCard::Height); };
                const int x = w / 2;
                const auto accent = contrast ? GetSysColor(COLOR_HIGHLIGHT) :
                    (light ? RGB(0, 103, 192) : RGB(96, 193, 255));
                const auto pen = CreatePen(PS_SOLID, std::max(1, px(2)), GetTextColor(dc));
                const auto oldPen = SelectObject(dc, pen);
                const auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                // Folder tab above the rounded front pocket.
                const POINT tab[]{{x - px(18), px(38)}, {x - px(18), px(29)}, {x - px(6), px(29)},
                    {x - px(1), px(34)}, {x + px(16), px(34)}, {x + px(16), px(38)}};
                Polyline(dc, tab, static_cast<int>(std::size(tab)));
                RoundRect(dc, x - px(18), px(38), x + px(19), px(59), px(7), px(7));
                SelectObject(dc, oldPen);
                DeleteObject(pen);
                DesktopMaskCard::Line(dc, w, h, title, 72, 107, 25, FW_SEMIBOLD);
                DesktopMaskCard::Line(dc, w, h, std::to_wstring(completed) + L" / " + std::to_wstring(total),
                    111, 138, 16, FW_NORMAL);
                SelectObject(dc, GetStockObject(NULL_PEN));
                SelectObject(dc, GetStockObject(DC_BRUSH));
                const int half = std::min(x, px(150));
                const auto track = [&](int length, COLORREF color) {
                    if (!length) return;
                    SetDCBrushColor(dc, color);
                    RoundRect(dc, x - half, px(158), x - half + length, px(163), px(5), px(5));
                };
                track(2 * half, contrast ? GetSysColor(COLOR_GRAYTEXT) : light ? RGB(215, 215, 215) : RGB(71, 71, 71));
                track(MulDiv(2 * half, completed, total), accent);
                SelectObject(dc, oldBrush);
                SelectObject(dc, oldPen);
            });
    }

    static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        // Keep only a weak reference here. A discarded Shell completion or
        // shutdown can release the batch without calling into another thread.
        if (message == WM_NCCREATE)
        {
            auto* source = static_cast<std::shared_ptr<Progress>*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* lease = new (std::nothrow) Lease{*source, {}, {create->cx, create->cy}, 0};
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
                BeginPaint(window, &paint);
                EndPaint(window, &paint);
                return 0;
            }
            if (message == WM_TIMER)
            {
                const auto progress = lease->owner.lock();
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
        if (!progress->Paint(window) || !SetTimer(window, 1, 180, nullptr))
        {
            DestroyWindow(window);
            return TRUE;
        }
        progress->windows.push_back(window);
        progress->Place(window);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&progress_));
}

void DesktopContentMigrationMask::Update(bool storing, int finished)
{
    if (!progress_) return;
    progress_->title = storing ? _LW("settings.desktopContentStorage.migratingIn") :
        _LW("settings.desktopContentStorage.migratingOut");
    progress_->completed = std::clamp(finished, 0, progress_->total);
    for (const auto window : progress_->windows)
    {
        if (!IsWindow(window)) continue;
        progress_->Paint(window);
    }
}
}
