#include "desktop_wallpaper_click.h"

#include "app/app.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"

#include <cstdlib>
#include <limits>
#include <utility>

namespace snowdesktop
{
void DesktopWallpaperClick::ObserveMove(POINT point)
{
    // Match the desktop's drag-selection threshold in client pixels.
    if (press_ &&
        (std::abs(point.x - press_->x) > 3 || std::abs(point.y - press_->y) > 3))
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
}

bool DesktopWallpaperClick::IsForwardingHitTest(POINT point) const
{
    return hitTestPoint_ && point.x == hitTestPoint_->x && point.y == hitTestPoint_->y;
}

void DesktopWallpaperClick::Forward(HWND overlay, POINT screenPoint)
{
    if (!overlay || hitTestPoint_ || WindowFromPoint(screenPoint) != overlay)
        return;

    // WindowFromPoint calls the overlay's hit test on this UI thread. Skip
    // the overlay at this point for that query, then resume normal hit tests.
    hitTestPoint_ = screenPoint;
    const HWND target = WindowFromPoint(screenPoint);
    hitTestPoint_.reset();

    DWORD targetPid = 0;
    if (!target || target == GetDesktopWindow() ||
        !GetWindowThreadProcessId(target, &targetPid) || targetPid == GetCurrentProcessId() ||
        !IsWindowEnabled(target))
        return;

    POINT clientPoint = screenPoint;
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(nullptr, target, &clientPoint, 1) && GetLastError() != ERROR_SUCCESS)
        return;

    RECT client{};
    if (!GetClientRect(target, &client) || !PtInRect(&client, clientPoint) ||
        clientPoint.x > (std::numeric_limits<short>::max)() ||
        clientPoint.y > (std::numeric_limits<short>::max)())
        return;

    const LPARAM position = MAKELPARAM(clientPoint.x, clientPoint.y);
    if (PostMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, position))
        PostMessageW(target, WM_LBUTTONUP, 0, position);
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
        GetCapture() != nullptr || !ClientToScreen(hwnd_, &point))
        return;

    if (generalSettings_.doubleClickHideDesktop || desktopIconsHidden_)
    {
        desktopWallpaperClick_.Defer(uiAnimationScheduler_, point,
            [this](snowdesktop::UiScheduleToken) { ForwardPendingWallpaperLeftClick(); });
        return;
    }
    desktopWallpaperClick_.Forward(hwnd_, point);
}

void DesktopApp::ForwardPendingWallpaperLeftClick()
{
    const auto screenPoint = desktopWallpaperClick_.TakePending(uiAnimationScheduler_);
    if (!screenPoint || !hwnd_)
        return;

    POINT point = *screenPoint;
    if (GetCapture() == nullptr && ScreenToClient(hwnd_, &point) &&
        CanForwardWallpaperLeftClick(hwnd_, point, 0))
        desktopWallpaperClick_.Forward(hwnd_, *screenPoint);
}
