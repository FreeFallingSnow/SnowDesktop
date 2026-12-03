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
#include "ui/input/private_pointer.h"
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
            [this](const RECT& bounds) { return GetDockWindowTransitionOcclusionRects(bounds); },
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

void DesktopApp::BeginWindowEdgeRevealPress(POINT point)
{
    hiddenWindowEdgeRevealPress_.reset();
    wallpaperPressCanShowDesktop_ = false;
    if (!generalSettings_.showDesktopOnWallpaperClick) return;

    POINT screenPoint = point;
    const bool dismissedMenuBeforeDispatch = ClientToScreen(hwnd_, &screenPoint) &&
        snowdesktop::modern_menu::ConsumeOutsidePrimaryPress(
            static_cast<DWORD>(GetMessageTime()), screenPoint);
    const bool dismissibleLuaPanel = !luaWidgetPanelRequest_.widgetId.empty() &&
        luaWidgetPanelAnimation_.IsInteractive() &&
        (luaWidgetPanelRequest_.dismissOnOutside || luaWidgetPanelRequest_.modal);
    const wchar_t* dismissal = nullptr;
    if (dismissedMenuBeforeDispatch) dismissal = L"Wallpaper Show Desktop: press dismissed modern menu";
    else if (HasActiveContextMenuSession()) dismissal = L"Wallpaper Show Desktop: context menu owns press";
    else if (IsCollectionPopupInteractive()) dismissal = L"Wallpaper Show Desktop: collection popup owns press";
    else if (quickNavigation_->open) dismissal = L"Wallpaper Show Desktop: quick navigation owns press";
    else if (dismissibleLuaPanel) dismissal = L"Wallpaper Show Desktop: widget panel owns press";
    if (dismissal)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, dismissal, DiagnosticLogLevel::Debug);
        CancelWindowEdgeRevealClick();
        return;
    }
    wallpaperPressCanShowDesktop_ = true;
}

void DesktopApp::HandleWindowEdgeRevealClick(bool hiddenPress)
{
    CancelWindowEdgeRevealClick();
    // Restoring a Show Desktop group uses the first release, even when the
    // ordinary blank-wallpaper gesture waits to distinguish a double-click.
    const bool restoring = windowEdgeReveal_ && windowEdgeReveal_->CanRestoreFromWallpaper();
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
        restoring ? L"Wallpaper Show Desktop: release restores group" : L"Wallpaper Show Desktop: release without restore group",
        DiagnosticLogLevel::Debug);
    if (restoring || (!hiddenPress && !generalSettings_.doubleClickHideDesktop))
    {
        ToggleWindowEdgeReveal();
        return;
    }
    // Give the existing wallpaper double-click gesture first refusal.
    windowEdgeRevealClickToken_ = uiAnimationScheduler_.ScheduleOnce(GetDoubleClickTime() + 1,
        [this](snowdesktop::UiScheduleToken) {
            windowEdgeRevealClickToken_ = 0;
            ToggleWindowEdgeReveal();
        });
}

void DesktopApp::CancelWindowEdgeRevealClick()
{
    hiddenWindowEdgeRevealPress_.reset();
    wallpaperPressCanShowDesktop_ = false;
    if (windowEdgeRevealClickToken_)
        uiAnimationScheduler_.Cancel(std::exchange(windowEdgeRevealClickToken_, 0));
}

bool DesktopApp::IsWindowEdgeRevealClick(POINT releasedAt, WPARAM buttons) const
{
    return mouseDown_ && !mouseDownHit_ && !marqueeActive_ && mouseDownWidgetIndex_ >= widgets_.size() &&
        IsWindowEdgeRevealClick(mouseDownPoint_, releasedAt, buttons);
}

bool DesktopApp::IsWindowEdgeRevealClick(POINT pressedAt, POINT releasedAt, WPARAM buttons) const
{
    if (!generalSettings_.showDesktopOnWallpaperClick || !customDesktopVisible_ || desktopPassthroughActive_ ||
        IsCollectionPopupInteractive() || IsDesktopPlacementDragActive() ||
        (buttons & (MK_CONTROL | MK_SHIFT | MK_RBUTTON | MK_MBUTTON)) ||
        (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000))
        return false;

    if (std::abs(releasedAt.x - pressedAt.x) > GetSystemMetrics(SM_CXDRAG) ||
        std::abs(releasedAt.y - pressedAt.y) > GetSystemMetrics(SM_CYDRAG))
        return false;

    if (desktopIconsHidden_)
        return !IsPointOnRetainedElement(pressedAt) && !IsPointOnRetainedElement(releasedAt);

    RECT previous{}, next{};
    if (MaxPageOffset() > 0) GetNavHotEdgeRects(previous, next);
    const auto blank = [&](POINT point) {
        return HitTestItem(point) < 0 && !GetDockContainerAtPoint(point) && !IsPointOverWidgetChrome(point) &&
            !PtInRect(&previous, point) && !PtInRect(&next, point);
    };
    return blank(pressedAt) && blank(releasedAt);
}

void DesktopApp::ObserveWindowEdgeRevealEvent(HWND window, DWORD event)
{
    if (!windowEdgeReveal_) return;
    windowEdgeReveal_->ObserveWindow(window, event);
    if (event != EVENT_SYSTEM_MINIMIZESTART) return;

    namespace minimize = snowdesktop::dock_minimize;
    namespace wire = snowdesktop::window_support::protocol;
    const DWORD action = minimize::CurrentShowDesktopAction(controlHwnd_);
    if (!action || !IsDockTaskWindow(window, true)) return;

    if (!IsIconic(window) && generalSettings_.nativeWindowSlideAnimationEnabled &&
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
        windowEdgeReveal_->RecordSystemMinimize(wire::Window(identity), action);
    };
    // A notification received after the native operation can identify windows
    // for wallpaper restore, but must not replay the transition.
    if (IsIconic(window)) record();
    else uiAnimationScheduler_.ScheduleOnce(24, [record](snowdesktop::UiScheduleToken) { record(); });
}
