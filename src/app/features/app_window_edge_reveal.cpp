#include "app/app.h"
#include "desktop/window_edge_reveal.h"
#include "diagnostics/diagnostic_log.h"
#include "dock/dock_minimize_protocol.h"
#include "settings/animation_settings.h"
#include "shell/power_user_menu.h"
#include "ui/input/private_pointer.h"

#include <cstdlib>
#include <utility>

void DesktopApp::ApplyWindowEdgeRevealSettings()
{
    if (!generalSettings_.showDesktopOnWallpaperClick)
        CancelWindowEdgeRevealClick();
    if (!generalSettings_.nativeWindowSlideAnimationEnabled)
        windowEdgeReveal_.reset();
    else if (!windowEdgeReveal_)
    {
        windowEdgeReveal_ = std::make_unique<snowdesktop::WindowEdgeReveal>(
            instance_, uiAnimationScheduler_,
            [this](const RECT& bounds) { return GetDockWindowTransitionOcclusionRects(bounds); },
            [this](const wchar_t* message) {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Debug);
            });
    }
    UpdateDockExternalMinimizeTargets();
}

void DesktopApp::ResetWindowEdgeReveal()
{
    CancelWindowEdgeRevealClick();
    if (windowEdgeReveal_) windowEdgeReveal_->Reset();
}

void DesktopApp::ToggleWindowEdgeReveal()
{
    CancelWindowEdgeRevealClick();
    if (!generalSettings_.showDesktopOnWallpaperClick || exitRequested_ || reloading_ ||
        mouseDown_ || marqueeActive_ || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() || !controlHwnd_)
        return;
    // The Shell can wait for an app's window hook. Keep the receiving UI
    // thread free to acknowledge that hook while Explorer does the toggle.
    const bool animate = windowEdgeReveal_ && snowdesktop::animation::RuntimeAnimationsEnabled();
    shellModelWork_.Submit(L"show-desktop", [receiver = controlHwnd_, animate] {
        if (animate) snowdesktop::dock_minimize::ArmShowDesktopAction(receiver);
        return snowdesktop::power_user_menu::ToggleDesktop();
    },
        [](DWORD) {}, controlHwnd_, kBackgroundShellReadyMessage);
}

void DesktopApp::HandleWindowEdgeRevealClick()
{
    if (!generalSettings_.doubleClickHideDesktop)
    {
        ToggleWindowEdgeReveal();
        return;
    }
    // Give the existing wallpaper double-click gesture first refusal.
    CancelWindowEdgeRevealClick();
    windowEdgeRevealClickToken_ = uiAnimationScheduler_.ScheduleOnce(GetDoubleClickTime() + 1,
        [this](snowdesktop::UiScheduleToken) {
            windowEdgeRevealClickToken_ = 0;
            ToggleWindowEdgeReveal();
        });
}

void DesktopApp::CancelWindowEdgeRevealClick()
{
    if (windowEdgeRevealClickToken_)
        uiAnimationScheduler_.Cancel(std::exchange(windowEdgeRevealClickToken_, 0));
}

bool DesktopApp::IsWindowEdgeRevealClick(POINT releasedAt, WPARAM buttons) const
{
    if (!generalSettings_.showDesktopOnWallpaperClick ||
        !customDesktopVisible_ || desktopIconsHidden_ || desktopPassthroughActive_ || !mouseDown_ ||
        mouseDownHit_ || marqueeActive_ || mouseDownWidgetIndex_ < widgets_.size() ||
        IsCollectionPopupInteractive() || (buttons & (MK_CONTROL | MK_SHIFT | MK_RBUTTON | MK_MBUTTON)) ||
        (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000))
        return false;

    if (std::abs(releasedAt.x - mouseDownPoint_.x) > GetSystemMetrics(SM_CXDRAG) ||
        std::abs(releasedAt.y - mouseDownPoint_.y) > GetSystemMetrics(SM_CYDRAG))
        return false;

    RECT previous{}, next{};
    if (MaxPageOffset() > 0) GetNavHotEdgeRects(previous, next);
    const auto blank = [&](POINT point) {
        return HitTestItem(point) < 0 && !GetDockContainerAtPoint(point) && !IsPointOverWidgetChrome(point) &&
            !PtInRect(&previous, point) && !PtInRect(&next, point);
    };
    return blank(mouseDownPoint_) && blank(releasedAt);
}

void DesktopApp::ObserveWindowEdgeRevealEvent(HWND window, DWORD event)
{
    if (windowEdgeReveal_) windowEdgeReveal_->ObserveWindow(window, event);
}
