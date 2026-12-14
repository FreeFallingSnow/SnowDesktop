#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "desktop/window_edge_reveal.h"
#include "diagnostics/diagnostic_log.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_external_minimize.h"
#include "dock/dock_task_window_actions.h"
#include "dock/dock_window_transition.h"
#include "platform/runtime_module_policy.h"
#include "platform/window_support/window_support_protocol.h"
#include "settings/animation_settings.h"
#include "shell/power_user_menu.h"
#include "shell/win_key_start_tap.h"
#include "taskbar_hook/show_desktop_hook_protocol.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "ui/menu/modern_menu.h"

#include <cstdlib>
#include <utility>

void DesktopApp::ApplyWindowEdgeRevealSettings()
{
    if (!generalSettings_.showDesktopOnWallpaperClick)
        CancelWindowEdgeRevealClick();
    if (!windowEdgeReveal_)
    {
        windowEdgeReveal_ = std::make_unique<snowdesktop::WindowEdgeReveal>(
            instance_, uiAnimationScheduler_,
            [this](const RECT& bounds) { return GetDockWindowTransitionOcclusionRects(bounds, true); },
            [this](const wchar_t* message) {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Debug);
            },
            [this](HWND window) -> std::optional<snowdesktop::WindowEdgeReveal::DockAnimationTarget> {
                if (!generalSettings_.dockEnabled || !dockWindowTransition_) return {};
                const auto target = dockWindowTransition_->ResolveMinimizeTarget(window);
                if (!target) return {};
                const HMONITOR monitor = MonitorFromRect(&target->anchor, MONITOR_DEFAULTTONEAREST);
                const int effect = DockWindowEffectForMonitor(monitor);
                if (!effect) return {};
                return snowdesktop::WindowEdgeReveal::DockAnimationTarget{
                    target->anchor, effect, static_cast<int>(DockLayoutForMonitor(monitor).position)};
            },
            [this](HWND window) {
                namespace modules = snowdesktop::runtime_modules;
                return modules::Allowed(modules::Module::WindowMinimize) &&
                    dockExternalMinimize_ && dockExternalMinimize_->OwnsTarget(window) &&
                    (!dockWindowTransition_ || !dockWindowTransition_->IsActiveFor(window));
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
    if (!generalSettings_.showDesktopOnWallpaperClick || !windowEdgeReveal_ || exitRequested_ || reloading_ ||
        mouseDown_ || marqueeActive_ || IsDesktopPlacementDragActive() ||
        !controlHwnd_)
        return;
    if (!windowEdgeReveal_->CanToggleFromWallpaper())
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, L"Wallpaper Show Desktop: no eligible windows",
            DiagnosticLogLevel::Debug);
        return;
    }
    // The Shell can wait for an app's window hook. Keep the receiving UI
    // thread free to acknowledge that hook while Explorer does the toggle.
    const bool queued = shellModelWork_.Submit(L"show-desktop", [receiver = controlHwnd_] {
        snowdesktop::dock_minimize::ArmShowDesktopAction(receiver);
        return snowdesktop::power_user_menu::ToggleDesktop();
    },
        [](DWORD result) {
            if (!ShouldWriteDiagnosticLog(DiagnosticLogModule::Input, DiagnosticLogLevel::Debug)) return;
            const auto message = L"Wallpaper Show Desktop: Shell result=" + std::to_wstring(result);
            WriteDiagnosticLogEntry(message.c_str(), DiagnosticLogLevel::Debug);
        }, controlHwnd_, kBackgroundShellReadyMessage);
    if (!queued)
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, L"Wallpaper Show Desktop: request not queued",
            DiagnosticLogLevel::Debug);
}

bool DesktopApp::BeginWindowEdgeRevealPress(POINT point, WPARAM buttons)
{
    if (!generalSettings_.showDesktopOnWallpaperClick || snowdesktop::touch_input::routingTouch ||
        snowdesktop::private_pointer::Capture() || !IsDesktopWallpaperPoint(point, buttons))
        return false;

    const auto pressTime = static_cast<DWORD>(GetMessageTime());
    POINT screenPoint = point;
    if (ClientToScreen(hwnd_, &screenPoint) && snowdesktop::modern_menu::ConsumeOutsideMiddlePress(pressTime, screenPoint))
        return false;

    snowdesktop::private_pointer::SetPointerCapture(hwnd_);
    if (snowdesktop::private_pointer::Capture() != hwnd_) return false;
    windowEdgeRevealPress_ = point;
    if (!snowdesktop::private_pointer::Active())
        snowdesktop::ObserveWallpaperMiddlePress(pressTime);
    return true;
}

bool DesktopApp::FinishWindowEdgeRevealPress(POINT point, WPARAM buttons)
{
    if (!windowEdgeRevealPress_) return false;
    const POINT pressedAt = *windowEdgeRevealPress_;
    const bool click = snowdesktop::private_pointer::Capture() == hwnd_ &&
        std::abs(point.x - pressedAt.x) <= GetSystemMetrics(SM_CXDRAG) &&
        std::abs(point.y - pressedAt.y) <= GetSystemMetrics(SM_CYDRAG) &&
        IsDesktopWallpaperPoint(point, buttons);
    CancelWindowEdgeRevealClick();
    if (click) ToggleWindowEdgeReveal();
    return true;
}

void DesktopApp::CancelWindowEdgeRevealClick()
{
    if (!std::exchange(windowEdgeRevealPress_, std::nullopt)) return;
    if (snowdesktop::private_pointer::Capture() == hwnd_)
        ReleaseCapturePreservingPointerState();
}

bool DesktopApp::IsDesktopWallpaperPoint(POINT point, WPARAM buttons, bool allowAlt) const
{
    // Folder previews reserve their displayed bounds for input. Alt passthrough
    // still waits until the popup closes before exposing the system desktop.
    const bool popupOwnsOutsidePress = IsCollectionPopupInteractive() && (allowAlt || !dockFolderPopupOpen_);
    RECT client{};
    if (!customDesktopVisible_ || desktopPassthroughActive_ || !GetClientRect(hwnd_, &client) ||
        !PtInRect(&client, point) || IsPointInUsageGuide(point) || HasActiveContextMenuSession() ||
        popupOwnsOutsidePress || IsPointOccludedByOpenPopup(point) || quickNavigation_->open ||
        mouseDown_ || marqueeActive_ ||
        IsDesktopPlacementDragActive() || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        (buttons & (MK_CONTROL | MK_SHIFT | MK_LBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2)) ||
        (!allowAlt && (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000)))
        return false;

    if (!luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelAnimation_.IsInteractive())
    {
        const RECT panel = GetLuaWidgetPanelRect();
        if (luaWidgetPanelRequest_.dismissOnOutside || luaWidgetPanelRequest_.modal || LuaWidgetPanelContains(panel, point))
            return false;
    }

    if (desktopIconsHidden_)
        return !IsPointOnRetainedElement(point);

    RECT previous{}, next{};
    if (MaxPageOffset() > 0) GetNavHotEdgeRects(previous, next);
    return HitTestItem(point) < 0 && !GetDockContainerAtPoint(point) && !IsPointOverWidgetChrome(point) &&
        !PtInRect(&previous, point) && !PtInRect(&next, point);
}

void DesktopApp::ObserveWindowEdgeRevealEvent(HWND window, DWORD event)
{
    if (!windowEdgeReveal_) return;
    if (windowEdgeReveal_->ObserveWindow(window, event) && generalSettings_.dockEnabled)
        InvalidateDockRects();
    if (event != EVENT_SYSTEM_MINIMIZESTART) return;

    namespace minimize = snowdesktop::dock_minimize;
    namespace wire = snowdesktop::window_support::protocol;
    const DWORD action = minimize::CurrentShowDesktopAction(controlHwnd_);
    if (!action || !IsDockTaskWindow(window, true)) return;

    if (!IsIconic(window) && generalSettings_.nativeWindowSlideAnimationEnabled &&
        snowdesktop::taskbar_hook::show_desktop::HasObserver(controlHwnd_) &&
        !reloading_ && !graphicsDeviceRecovery_.Pending() && !dragSession_.HasContext() &&
        (!dockWindowTransition_ || !dockWindowTransition_->IsActiveFor(window)))
    {
        DWORD deadline = GetTickCount() + minimize::kRequestTimeoutMs;
        if (!deadline) --deadline;
        windowEdgeReveal_->Start(window, snowdesktop::WindowEdgeReveal::Phase::BeforeMinimize,
            deadline, action, d2dDevice_.Get(), dcompDevice_.Get());
    }

    const auto record = [this, action, identity = wire::Capture(window)] {
        if (!windowEdgeReveal_ || exitRequested_ || minimize::CurrentShowDesktopAction(controlHwnd_) != action ||
            !wire::Current(identity)) return;
        if (windowEdgeReveal_->RecordSystemMinimize(wire::Window(identity), action) && generalSettings_.dockEnabled)
            InvalidateDockRects();
    };
    // A notification received after the native operation can identify windows
    // for wallpaper restore, but must not replay the transition.
    if (IsIconic(window)) record();
    else uiAnimationScheduler_.ScheduleOnce(24, [record](snowdesktop::UiScheduleToken) { record(); });
}
