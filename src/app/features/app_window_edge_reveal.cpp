#include "app/app.h"
#include "desktop/window_edge_reveal.h"
#include "ui/input/private_pointer.h"

#include <cstdlib>
#include <utility>

void DesktopApp::ApplyWindowEdgeRevealSettings()
{
    if (!generalSettings_.windowEdgeRevealEnabled)
    {
        CancelWindowEdgeRevealClick();
        windowEdgeReveal_.reset();
        return;
    }
    if (!windowEdgeReveal_)
    {
        windowEdgeReveal_ = std::make_unique<snowdesktop::WindowEdgeReveal>(
            instance_, uiAnimationScheduler_,
            [this](const RECT& bounds) { return GetDockWindowTransitionOcclusionRects(bounds); });
    }
    windowEdgeReveal_->ConfigureHotkey(controlHwnd_, generalSettings_.windowEdgeRevealHotkeyModifiers,
        generalSettings_.windowEdgeRevealHotkeyVirtualKey);
}

void DesktopApp::ResetWindowEdgeReveal()
{
    CancelWindowEdgeRevealClick();
    if (windowEdgeReveal_) windowEdgeReveal_->RestoreImmediately();
}

void DesktopApp::ToggleWindowEdgeReveal()
{
    CancelWindowEdgeRevealClick();
    if (windowEdgeReveal_ && !exitRequested_ && !reloading_ && !mouseDown_ && !marqueeActive_ &&
        !dragSession_.HasContext() && !dragDropController_.IsTransportActive())
        windowEdgeReveal_->Toggle(d2dDevice_.Get(), dcompDevice_.Get());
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

bool DesktopApp::MatchesWindowEdgeRevealHotkey(UINT modifiers, UINT virtualKey) const
{
    return windowEdgeReveal_ && windowEdgeReveal_->MatchesHotkey(modifiers, virtualKey);
}

bool DesktopApp::IsWindowEdgeRevealClick(POINT releasedAt, WPARAM buttons) const
{
    if (!windowEdgeReveal_ || !customDesktopVisible_ || desktopIconsHidden_ || desktopPassthroughActive_ || !mouseDown_ ||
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

bool DesktopApp::OwnsWindowEdgeMinimize(HWND window) const
{
    return windowEdgeReveal_ && windowEdgeReveal_->OwnsMinimize(window);
}
