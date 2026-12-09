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
    sample.pointerOnDesktop = sample.autoRestore && sample.desktopHidden && desktopIdleHide_.AutoHidden() &&
        !sample.suspended && !sample.interactionBusy && sample.pointerValid &&
        IsBaseDesktopHoverSurfaceWindow(snowdesktop::private_pointer::WindowAtPoint(pointer));
    LASTINPUTINFO input{sizeof(input)};
    sample.inputKnown = !sample.desktopHidden && !sample.suspended &&
        !sample.interactionBusy && sample.pointerValid && GetLastInputInfo(&input) != FALSE;
    sample.now = GetTickCount64();
    if (sample.inputKnown)
    {
        // Unsigned subtraction preserves tick wraparound. A timestamp
        // ahead of this sample (e.g. from SendInput) counts as activity.
        const DWORD elapsed = static_cast<DWORD>(sample.now) - input.dwTime;
        sample.inputIdleMs = elapsed <= MAXLONG ? elapsed : 0;
    }
    const Action action = desktopIdleHide_.Update(sample);
    if (action != Action::None)
        ToggleDesktopIconsVisibility(true);
}
