#include "desktop_wallpaper_click.h"

#include "app/app.h"
#include "diagnostics/diagnostic_log.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"

#include <cstdlib>
#include <memory>
#include <type_traits>
#include <utility>

namespace snowdesktop
{
namespace
{
constexpr ULONG_PTR kReplayedWallpaperClick = 0x53445743;
constexpr UINT kReplayRegionLifetimeMs = 50;

struct RegionDeleter
{
    void operator()(HRGN region) const { DeleteObject(region); }
};
using OwnedRegion = std::unique_ptr<std::remove_pointer_t<HRGN>, RegionDeleter>;

bool WithinClickTolerance(POINT first, POINT second)
{
    // Match the desktop's drag-selection threshold in client pixels.
    return std::abs(first.x - second.x) <= 3 && std::abs(first.y - second.y) <= 3;
}
}

DesktopWallpaperClick::~DesktopWallpaperClick()
{
    RestoreReplayRegion();
}

void DesktopWallpaperClick::ObserveMove(POINT point)
{
    if (press_ && !WithinClickTolerance(*press_, point))
        CancelPress();
}

bool DesktopWallpaperClick::EndPress(POINT point)
{
    ObserveMove(point);
    return std::exchange(press_, std::nullopt).has_value();
}

void DesktopWallpaperClick::Defer(UiAnimationScheduler& scheduler, POINT point,
    UiAnimationScheduler::TimerCallback callback)
{
    Cancel(scheduler);
    timer_ = scheduler.ScheduleOnce(GetDoubleClickTime(), std::move(callback));
    if (timer_)
        pending_ = point;
}

std::optional<POINT> DesktopWallpaperClick::TakePending(UiAnimationScheduler& scheduler)
{
    if (timer_)
        scheduler.Cancel(std::exchange(timer_, 0));
    return std::exchange(pending_, std::nullopt);
}

void DesktopWallpaperClick::Cancel(UiAnimationScheduler& scheduler)
{
    CancelPress();
    (void)TakePending(scheduler);
    if (replayTimer_)
        scheduler.Cancel(std::exchange(replayTimer_, 0));
    RestoreReplayRegion();
}

bool DesktopWallpaperClick::IsReplayedButtonMessage(UINT message)
{
    return message >= WM_LBUTTONDOWN && message <= WM_RBUTTONDBLCLK &&
        static_cast<ULONG_PTR>(GetMessageExtraInfo()) == kReplayedWallpaperClick;
}

void DesktopWallpaperClick::RestoreReplayRegion()
{
    const HWND overlay = std::exchange(replayWindow_, nullptr);
    if (!overlay)
        return;

    OwnedRegion original(std::exchange(originalRegion_, nullptr));
    if (IsWindow(overlay) && SetWindowRgn(overlay, original.get(), FALSE))
        (void)original.release();
}

void DesktopWallpaperClick::Forward(UiAnimationScheduler& scheduler, HWND overlay, POINT screenPoint)
{
    // A deferred single click may outlive a cursor move or a new foreground window.
    POINT cursor{};
    if (!overlay || replayWindow_ || !GetCursorPos(&cursor) ||
        !WithinClickTolerance(cursor, screenPoint) || WindowFromPoint(cursor) != overlay)
        return;

    RECT window{};
    if (!GetWindowRect(overlay, &window) || !PtInRect(&window, cursor))
        return;

    const int x = static_cast<int>(cursor.x - window.left);
    const int y = static_cast<int>(cursor.y - window.top);
    OwnedRegion original(CreateRectRgn(0, 0, 0, 0));
    OwnedRegion exposed(CreateRectRgn(0, 0, static_cast<int>(window.right - window.left),
        static_cast<int>(window.bottom - window.top)));
    OwnedRegion clickPoint(CreateRectRgn(x, y, x + 1, y + 1));
    if (!original || !exposed || !clickPoint)
        return;

    if (GetWindowRgn(overlay, original.get()) == ERROR)
        original.reset();
    else if (CombineRgn(exposed.get(), original.get(), nullptr, RGN_COPY) == ERROR)
        return;
    if (CombineRgn(exposed.get(), exposed.get(), clickPoint.get(), RGN_DIFF) == ERROR ||
        !SetWindowRgn(overlay, exposed.get(), FALSE))
        return;
    (void)exposed.release();
    replayWindow_ = overlay;
    originalRegion_ = original.release();

    DWORD receiverPid = 0;
    const HWND receiver = WindowFromPoint(cursor);
    if (!receiver || !GetWindowThreadProcessId(receiver, &receiverPid) ||
        receiverPid == GetCurrentProcessId())
    {
        RestoreReplayRegion();
        return;
    }

    // Let Windows route the complete native input sequence. Other points on
    // the desktop keep their normal input region while the click is queued.
    replayTimer_ = scheduler.ScheduleOnce(kReplayRegionLifetimeMs, [this](UiScheduleToken) {
        replayTimer_ = 0;
        RestoreReplayRegion();
    });
    if (!replayTimer_)
    {
        RestoreReplayRegion();
        return;
    }

    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    INPUT click[2]{};
    click[0].type = click[1].type = INPUT_MOUSE;
    click[0].mi.dwExtraInfo = click[1].mi.dwExtraInfo = kReplayedWallpaperClick;
    click[0].mi.dwFlags = swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    click[1].mi.dwFlags = swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    POINT current{};
    if (!GetCursorPos(&current) || current.x != cursor.x || current.y != cursor.y ||
        WindowFromPoint(cursor) != receiver)
    {
        Cancel(scheduler);
        return;
    }
    const UINT sent = SendInput(2, click, sizeof(INPUT));
    if (sent == 1)
        SendInput(1, &click[1], sizeof(INPUT));
    if (!sent)
        Cancel(scheduler);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
        sent == 2 ? L"Wallpaper click: native press and release inserted" :
                    L"Wallpaper click: native input was rejected or incomplete",
        DiagnosticLogLevel::Debug);
}

} // namespace snowdesktop

bool DesktopApp::CanForwardWallpaperLeftClick(HWND window, POINT point, WPARAM buttons) const
{
    return window == hwnd_ && generalSettings_.wallpaperLeftClickForwardingEnabled &&
        !exitRequested_ && !reloading_ && !snowdesktop::private_pointer::Active() &&
        !snowdesktop::touch_input::routingTouch && !snowdesktop::touch_input::IsPromotedTouch() &&
        !(buttons & MK_MBUTTON) && IsDesktopWallpaperPoint(point, buttons & ~WPARAM(MK_LBUTTON));
}

void DesktopApp::FinishWallpaperLeftClick(POINT point, WPARAM buttons)
{
    if (!CanForwardWallpaperLeftClick(hwnd_, point, buttons) ||
        GetCapture() != nullptr || IsDesktopPassthroughPointerDown() || !ClientToScreen(hwnd_, &point))
        return;

    if (generalSettings_.doubleClickHideDesktop || desktopIconsHidden_)
    {
        desktopWallpaperClick_.Defer(uiAnimationScheduler_, point,
            [this](snowdesktop::UiScheduleToken) { ForwardPendingWallpaperLeftClick(); });
        return;
    }
    desktopWallpaperClick_.Forward(uiAnimationScheduler_, hwnd_, point);
}

void DesktopApp::ForwardPendingWallpaperLeftClick()
{
    const auto screenPoint = desktopWallpaperClick_.TakePending(uiAnimationScheduler_);
    if (!screenPoint || !hwnd_)
        return;

    POINT point = *screenPoint;
    if (GetCapture() == nullptr && !IsDesktopPassthroughPointerDown() && ScreenToClient(hwnd_, &point) &&
        CanForwardWallpaperLeftClick(hwnd_, point, 0))
        desktopWallpaperClick_.Forward(uiAnimationScheduler_, hwnd_, *screenPoint);
}
