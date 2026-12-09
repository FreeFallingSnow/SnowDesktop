#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include <utility>

bool DesktopApp::IsDesktopPlacementDragActive() const
{
    return dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        widgetAction_ == WidgetAction::Move || barWidgetPointer_.dragging ||
        restoreDesktopIconsHiddenAfterDrag_.has_value();
}

void DesktopApp::RevealDesktopIconsForDrag()
{
    if (!desktopIconsHidden_ || !customDesktopVisible_ || desktopPassthroughActive_)
        return;

    restoreDesktopIconsHiddenAfterDrag_ = !desktopIdleHide_.AutoHidden();
    desktopIdleHide_.Reset(GetTickCount64());
    SetDesktopIconsHidden(false);
}

void DesktopApp::RestoreDesktopIconsAfterDrag()
{
    const auto restoreHidden = std::exchange(restoreDesktopIconsHiddenAfterDrag_, std::nullopt);
    if (!restoreHidden.has_value())
        return;

    desktopIdleHide_.Reset(GetTickCount64());
    if (*restoreHidden && customDesktopVisible_)
        SetDesktopIconsHidden(true);
}

void DesktopApp::ObserveDesktopIdleHideInput(const MSG& message)
{
    if (desktopIconsHidden_ || !message.hwnd)
        return;

    const UINT id = message.message;
    const bool mouse = id >= WM_MOUSEFIRST && id <= WM_MOUSELAST;
    const bool keyboard = (id >= WM_KEYFIRST && id <= WM_KEYLAST) || id == WM_IME_COMPOSITION;
    const bool touch = id == WM_POINTERDOWN || id == WM_POINTERUP || id == WM_TOUCH ||
        (id == WM_POINTERUPDATE && IS_POINTER_INCONTACT_WPARAM(message.wParam));
    if (!mouse && !keyboard && !touch)
        return;
    if (id == WM_MOUSEMOVE && desktopIdleHide_.IsLastPointerPosition(message.pt.x, message.pt.y))
        return;
    if (message.hwnd != hwnd_ && message.hwnd != inputHwnd_ &&
        !IsDesktopInteractionSurfaceWindow(message.hwnd))
        return;

    const auto now = GetTickCount64();
    const DWORD age = static_cast<DWORD>(now) - message.time;
    if (age <= MAXLONG && age <= now)
        desktopIdleHide_.ObserveActivity(now - age);
}

void DesktopApp::UpdateDesktopIdleHide()
{
    using namespace snowdesktop::desktop_idle_hide;
    Sample sample;
    sample.enabled = generalSettings_.desktopIdleHideEnabled;
    sample.autoRestore = generalSettings_.desktopIdleHideAutoRestore;
    sample.delaySeconds = generalSettings_.desktopIdleHideDelaySeconds;
    sample.desktopHidden = desktopIconsHidden_;
    if (!sample.enabled)
    {
        sample.now = GetTickCount64();
        if (desktopIdleHide_.Update(sample) == Action::Show)
            ToggleDesktopIconsVisibility(true);
        return;
    }
    sample.suspended = !customDesktopVisible_ || desktopPassthroughActive_ ||
        reloading_ || !desktopItemsReady_ || !hwnd_ || !IsWindow(hwnd_);
    sample.interactionBusy = mouseDown_ || IsDesktopPlacementDragActive() ||
        widgetAction_ != WidgetAction::None || largeIconGesture_ ||
        middleButtonWidgetMove_ || detailColumnResizeActive_ ||
        widgetScrollbarDragging_ || popupScrollbarDragging_ || renameController_.IsActive() ||
        HasActiveContextMenuSession() || shellPopupMenuLayerDepth_ > 0 ||
        quickNavigation_->open || popupAnimation_.IsAnimating() ||
        !luaWidgetPanelRequest_.widgetId.empty();

    if (!sample.suspended && generalSettings_.desktopIdleHidePauseWithWindows)
    {
        sample.suspended = observedMonitorWindows_.empty() ||
            std::any_of(observedMonitorWindows_.begin(),
                observedMonitorWindows_.end(),
                [](const auto& entry) { return entry.second.visible; });
    }

    POINT pointer{};
    sample.pointerValid = snowdesktop::private_pointer::CursorPosition(&pointer) != FALSE;
    sample.pointerX = pointer.x;
    sample.pointerY = pointer.y;
    sample.pointerOnDesktop = (!sample.desktopHidden || (sample.autoRestore && desktopIdleHide_.AutoHidden())) &&
        !sample.suspended && !sample.interactionBusy && sample.pointerValid &&
        !desktopIdleHide_.IsLastPointerPosition(pointer.x, pointer.y) &&
        IsBaseDesktopHoverSurfaceWindow(snowdesktop::private_pointer::WindowAtPoint(pointer));
    sample.now = GetTickCount64();
    const Action action = desktopIdleHide_.Update(sample);
    if (action != Action::None)
        ToggleDesktopIconsVisibility(true);
}
