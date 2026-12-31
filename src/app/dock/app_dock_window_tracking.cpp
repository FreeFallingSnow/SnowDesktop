#include "app/app.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_activation_intent.h"
#include "dock/dock_minimize_target_policy.h"
#include "dock/dock_window_thumbnail.h"
#include "dock/dock_window_preview.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_thumbnail_toolbar.h"
#include "platform/runtime_module_policy.h"
#include "platform/window_support/window_support_runtime.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "common/utils.h"
#include "icons/shell_icon_bitmap.h"
#include "icons/icon_render_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_settings.h"
#include "dock/dock_window_order.h"
#include "dock/dock_window_source_cloak.h"
#include "dock_platform_helpers.h"
#include "dock_document_proxies.h"
#include "dock_taskbar_diagnostics.h"
#include "app/shell/initial_icon_bitmap.h"
#include "drag_drop/drag_input_rules.h"
#include "settings/animation_settings.h"
#include "diagnostics/performance_trace.h"
#include "app/navigation/quick_navigation_state.h"

#include <cmath>

// Running-window discovery, visual state and activation behavior.

namespace
{

namespace window_support = snowdesktop::window_support;

constexpr UINT kDockWindowActivationObservationIntervalMs = 100;

HWND FindOriginalWindowForGhost(HWND window)
{
    wchar_t className[16]{};
    if (!GetClassNameW(window, className, static_cast<int>(std::size(className))) ||
        wcscmp(className, L"Ghost") != 0) return nullptr;

    using FindWindowPair = HWND(WINAPI*)(HWND);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    static const auto originalFromGhost = reinterpret_cast<FindWindowPair>(
        GetProcAddress(user32, "HungWindowFromGhostWindow"));
    static const auto ghostFromOriginal = reinterpret_cast<FindWindowPair>(
        GetProcAddress(user32, "GhostWindowFromHungWindow"));
    if (!originalFromGhost || !ghostFromOriginal) return nullptr;
    const HWND original = originalFromGhost(window);
    return original && original != window && ghostFromOriginal(original) == window ? original : nullptr;
}

void IssueDockNativeMinimize(HWND target)
{
    snowdesktop::dock_taskbar_diagnostics::Record(L"before-native-minimize", target);
    snowdesktop::dock_window_rules::DockWindowMinimizeRequestRoute minimizeRoute{};
    const bool minimizeAccepted = RequestDockWindowMinimize(target, &minimizeRoute);
    wchar_t minimizeDiagnostic[128]{};
    swprintf_s(minimizeDiagnostic, L"native-minimize accepted=%d route=%ls",
        minimizeAccepted ? 1 : 0,
        snowdesktop::dock_window_rules::DockWindowMinimizeRequestRouteName(minimizeRoute));
    snowdesktop::dock_taskbar_diagnostics::Record(minimizeDiagnostic, target);
}

bool IsDockConsentActivationProxy(HWND window)
{
    if (!window || !IsWindow(window)) return false;
    wchar_t className[128]{};
    return GetClassNameW(window, className, static_cast<int>(std::size(className))) &&
        wcscmp(className, L"$$$Secure UAP Dummy Window Class For Interim Dialog") == 0;
}

void LogDockWindowActivation(HWND target, const wchar_t* phase,
    int showCommand = 0, BOOL accepted = TRUE, DWORD error = ERROR_SUCCESS)
{
    if (!snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Dock)) return;
    DWORD process = 0, foregroundProcess = 0;
    const DWORD thread = GetWindowThreadProcessId(target, &process);
    const HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread = foreground
        ? GetWindowThreadProcessId(foreground, &foregroundProcess) : 0;
    WINDOWPLACEMENT placement{sizeof(placement)};
    const BOOL placementKnown = GetWindowPlacement(target, &placement);
    wchar_t message[768]{};
    swprintf_s(message,
        L"DockActivation tick=%llu phase=%ls target=%p pid=%lu tid=%lu "
        L"foreground=%p foregroundPid=%lu foregroundTid=%lu "
        L"iconic=%d visible=%d hung=%d placementKnown=%d placement=%u flags=%u "
        L"show=%d accepted=%d error=%lu",
        GetTickCount64(), phase, target, process, thread,
        foreground, foregroundProcess, foregroundThread,
        IsIconic(target), IsWindowVisible(target), IsHungAppWindow(target),
        placementKnown, placement.showCmd, placement.flags, showCommand, accepted, error);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Debug);
}

HWND ResolveDockWindowActivationTarget(HWND target)
{
    if (!target || !IsWindow(target))
        return nullptr;
    HWND popup = GetLastActivePopup(target);
    const bool popupValid = popup && IsWindow(popup);
    if (popup == target || !snowdesktop::dock_window_rules::
            IsDockWindowActivationPopupEligible(
                popupValid,
                popupValid && IsWindowVisible(popup),
                popupValid && IsIconic(popup),
                popupValid &&
                    (GetWindowLongPtrW(
                        popup, GWL_EXSTYLE) &
                        WS_EX_NOACTIVATE) != 0))
    {
        // During restore the task can still report itself as last active
        // after its owned form has become visible again.
        return IsIconic(target) ? target : DockWindowTransition::ResolveImageWindow(target);
    }
    return popup;
}

bool IsDockWindowActivationForeground(
    HWND target, HWND activationTarget)
{
    const HWND foreground = GetForegroundWindow();
    return DockWindowsShareActivationGroup(
            target, foreground) ||
        DockWindowsShareActivationGroup(
            activationTarget, foreground) ||
        (target && foreground && GetWindow(foreground, GW_OWNER) == target &&
            !IsIconic(target) && DockWindowTransition::ResolveImageWindow(target) == foreground);
}

bool ActivateDockWindowForeground(HWND target, HWND activationTarget)
{
    if (!target || !IsWindow(target) ||
        !activationTarget || !IsWindow(activationTarget))
        return false;
    return snowdesktop::dock_window_rules::
        ApplyDockWindowForegroundActivation(
            [target, activationTarget]() {
                return IsDockWindowActivationForeground(
                    target, activationTarget);
            },
            [activationTarget]() {
                SetForegroundWindow(activationTarget);
            });
}

void RequestDockWindowShow(HWND target, bool wasMinimized)
{
    if (!target || !IsWindow(target))
        return;
    const int showCommand = wasMinimized ? DockRestoreShowCommand(target) : SW_SHOW;
    LogDockWindowActivation(target, L"show-request", showCommand);
    SetLastError(ERROR_SUCCESS);
    const BOOL showAccepted = ShowWindowAsync(target, showCommand);
    const DWORD showError = showAccepted ? ERROR_SUCCESS : GetLastError();
    LogDockWindowActivation(target, L"show-result", showCommand, showAccepted, showError);
    const bool restoreFallbackRequired =
        snowdesktop::dock_window_rules::
            NeedsDockRestoreRequestFallback(
                wasMinimized,
                showAccepted != FALSE) &&
        !ShouldSkipSynchronousWindowActivation(target);
    snowdesktop::dock_window_rules::
        ApplyDockRestoreRequestFallback(
            restoreFallbackRequired,
            [target](WPARAM systemCommand) {
                // Elevated windows reject ShowWindowAsync through UIPI.
                // Unlike posting WM_SYSCOMMAND, the default window procedure
                // remains usable from a normal-integrity Dock process.
                LogDockWindowActivation(target, L"before-default-restore");
                DefWindowProcW(
                    target, WM_SYSCOMMAND,
                    systemCommand, 0);
                LogDockWindowActivation(target, L"after-default-restore");
            },
            [target]() {
                return IsIconic(target) != FALSE;
            },
            [target]() {
                LogDockWindowActivation(target, L"before-switch-fallback");
                SwitchToThisWindow(target, FALSE);
                LogDockWindowActivation(target, L"after-switch-fallback");
            });
}

void FinishBackgroundRestore(snowdesktop::dock_window_rules::ActivationIntent& intent)
{
    // A reversal or render failure can still owe a restore even after another
    // app took foreground. Never switch, repeat an accepted SC_RESTORE, or
    // register a foreground retry for this request.
    if (!intent.TakeBackgroundRestore()) return;
    const HWND target = intent.Target();
    const BOOL accepted = ShowWindowAsync(target, SW_SHOWNOACTIVATE);
    const DWORD error = accepted ? ERROR_SUCCESS : GetLastError();
    LogDockWindowActivation(target, L"background-restore", SW_SHOWNOACTIVATE, accepted, error);
}

} // namespace

void DesktopApp::ObserveDockActivationSelection(HWND window, DWORD eventTime, bool press)
{
    const auto intent = dockActivationIntent_.lock();
    if (!intent) return;
    const HWND target = intent->Target();
    const auto observation = dockWindowActivationObservations_.find(target);
    const bool observing = observation != dockWindowActivationObservations_.end();
    // A native SC_RESTORE can hand foreground to another independent root
    // on the same thread. Recognize it before the generic cancellation both
    // on WinEvent delivery and when polling. An explicit press takes priority.
    if (!press && observing && intent->AcceptsEvent(eventTime) &&
        window && window == GetForegroundWindow() && intent->Current() &&
        observation->second.foregroundBeforeNativeRestore &&
        snowdesktop::dock_window_rules::HasDockRestoreForegroundHandoff(
            target, *observation->second.foregroundBeforeNativeRestore))
    {
        intent->Revoke();
        dockActivationIntent_.reset();
        CancelDockWindowActivationObservation(target);
        LogDockWindowActivation(target, L"native-restore-handoff");
        const bool restored = !IsIconic(target);
        UpdateDockWindowActivationState(target, restored, restored);
        return;
    }
    if (!intent->Superseded(window, eventTime, press) || dockActivationIntent_.lock() != intent)
        return;
    intent->CancelActivation(!observing);
    dockActivationIntent_.reset();
    CancelAllDockWindowActivationObservations();
    LogDockWindowActivation(intent->Target(), press ? L"superseded-press" : L"superseded-foreground");
}

bool DesktopApp::StartDockRestore(HWND target, RECT anchor, HWND keepBelow)
{
    if (const auto previous = dockActivationIntent_.lock()) previous->Revoke();
    CancelAllDockWindowActivationObservations();
    const auto intent = std::make_shared<snowdesktop::dock_window_rules::ActivationIntent>(target, controlHwnd_);
    dockActivationIntent_ = intent;
    const bool started = dockWindowTransition_->StartRestore(target, anchor,
        [this, intent](HWND window, DockWindowRestoreTransitionPhase phase) {
            if (window != intent->Target() || !intent->Current()) return;
            if (dockActivationIntent_.lock() == intent)
                ObserveDockActivationSelection(GetForegroundWindow(), 0, false);
            if (dockActivationIntent_.lock() != intent)
            {
                if (phase != DockWindowRestoreTransitionPhase::ActivateRestored)
                    FinishBackgroundRestore(*intent);
                return;
            }
            // A helper fallback may just have queued a non-activating show.
            // Observe completion without dispatching another native restore.
            if (phase == DockWindowRestoreTransitionPhase::ActivateRestored && intent->HelperRestore())
                BeginDockWindowActivationObservation(window, IsIconic(window) != FALSE);
            HandleDockWindowRestoreTransition(window, phase);
        }, keepBelow, intent.get());
    if (!started && dockActivationIntent_.lock() != intent) FinishBackgroundRestore(*intent);
    return started || dockActivationIntent_.lock() != intent;
}

DesktopApp::DockWindowActivationOutcome
DesktopApp::ActivateDockWindowAfterShow(
    HWND target, bool wasMinimized)
{
    DockWindowActivationOutcome outcome;
    if (!target || !IsWindow(target))
        return outcome;
    outcome.restored = !wasMinimized ||
        IsIconic(target) == FALSE;
    if (!outcome.restored || !IsWindow(target))
        return outcome;

    const HWND activationTarget =
        ResolveDockWindowActivationTarget(target);
    outcome.responsive =
        activationTarget &&
        snowdesktop::dock_window_rules::
            IsDockWindowActivationResponsive(
                !ShouldSkipSynchronousWindowActivation(target),
                !ShouldSkipSynchronousWindowActivation(
                    activationTarget));
    const auto intent = dockActivationIntent_.lock();
    if (intent && intent->Target() == target && !intent->Superseded(GetForegroundWindow()) &&
        dockActivationIntent_.lock() == intent && snowdesktop::dock_window_rules::
            ShouldSwitchDockWindowAfterShow(
                wasMinimized, outcome.restored))
    {
        outcome.foreground = ActivateDockWindowForeground(target, activationTarget);
    }
    return outcome;
}

DesktopApp::DockWindowActivationOutcome
DesktopApp::RequestDockWindowActivation(
    HWND target, bool wasMinimized, bool continuingRestore)
{
    const auto intent = continuingRestore ? dockActivationIntent_.lock() :
        std::make_shared<snowdesktop::dock_window_rules::ActivationIntent>(target);
    if (!intent || intent->Target() != target) return {};
    if (const auto previous = dockActivationIntent_.lock(); previous && previous != intent)
        previous->Revoke();
    dockActivationIntent_ = intent;
    CancelAllDockWindowActivationObservations();
    if (IsDockConsentActivationProxy(target))
    {
        // Restoring this normal-desktop proxy through DefWindowProc only
        // foregrounds an empty window. The task-switch request lets Windows
        // reveal its consent UI. Issue it once for the exact clicked window,
        // outside the UI thread; never treat the proxy's foreground as proof
        // that the secure-desktop dialog was shown.
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(target, &process);
        const HWND requestForeground = GetForegroundWindow();
        const ULONGLONG queuedAt = GetTickCount64();
        const std::wstring key = L"dock-consent-activate:" + std::to_wstring(process) + L":" +
            std::to_wstring(thread) + L":" + std::to_wstring(reinterpret_cast<UINT_PTR>(target));
        const bool queued = shellModelWork_.Submit(key,
            [target, process, thread, requestForeground, queuedAt] {
                DWORD currentProcess = 0;
                const DWORD currentThread = GetWindowThreadProcessId(target, &currentProcess);
                if (!process || !thread || currentProcess != process || currentThread != thread ||
                    !IsDockConsentActivationProxy(target) || !IsWindowVisible(target) ||
                    IsHungAppWindow(target) || GetTickCount64() - queuedAt > 1000 ||
                    GetForegroundWindow() != requestForeground)
                    return false;
                LogDockWindowActivation(target, L"consent-task-switch-request");
                SwitchToThisWindow(target, TRUE);
                LogDockWindowActivation(target, L"consent-task-switch-returned");
                return true;
            }, [](bool) {}, hwnd_, kBackgroundShellReadyMessage);
        LogDockWindowActivation(target, queued ? L"consent-task-switch-queued" : L"consent-task-switch-not-queued");
        DockWindowActivationOutcome outcome;
        outcome.restored = !wasMinimized;
        return outcome;
    }
    snowdesktop::diagnostics::window_order::ObserveDockActivation(
        uiAnimationScheduler_, statusBar_.get(), target, wasMinimized);
    BeginDockWindowActivationObservation(target, wasMinimized);
    if (wasMinimized && IsIconic(target) && DockRestoreShowCommand(target) == SW_RESTORE)
    {
        using namespace snowdesktop::dock_window_rules;
        const HWND previousForeground = ReadDockRestoreForeground();
        SetLastError(ERROR_SUCCESS);
        const BOOL posted = PostMessageW(target, WM_SYSCOMMAND, SC_RESTORE, 0);
        const DWORD error = posted ? ERROR_SUCCESS : GetLastError();
        LogDockWindowActivation(target, L"native-restore-request", SC_RESTORE, posted, error);
        if (posted)
        {
            // Let the window procedure finish restoring and selecting foreground.
            if (auto observation = dockWindowActivationObservations_.find(target);
                observation != dockWindowActivationObservations_.end())
                observation->second.foregroundBeforeNativeRestore = previousForeground;
            return {};
        }
    }
    // SW_SHOW can enqueue a second activation which we cannot retract once
    // the user selects another window. Visible windows need only foreground.
    if (wasMinimized ? IsIconic(target) : !IsWindowVisible(target))
        RequestDockWindowShow(target, wasMinimized);
    if (dockActivationIntent_.lock() != intent) return {};
    const DockWindowActivationOutcome outcome =
        ActivateDockWindowAfterShow(target, wasMinimized);
    UpdateDockWindowActivationObservation(target, outcome);
    return outcome;
}

void DesktopApp::BeginDockWindowActivationObservation(
    HWND target, bool awaitingRestore)
{
    const auto intent = dockActivationIntent_.lock();
    if (!intent || intent->Target() != target || !IsWindow(target))
        return;
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(target, &process);
    if (!process || !thread)
        return;
    dockWindowActivationObservations_[target].Begin(
        awaitingRestore, GetTickCount64(), process, thread);
    if (dockWindowActivationObservationToken_)
        return;
    dockWindowActivationObservationToken_ =
        uiAnimationScheduler_.ScheduleInterval(
            kDockWindowActivationObservationIntervalMs,
            [this, intent](snowdesktop::UiScheduleToken token) {
                if (dockActivationIntent_.lock() == intent)
                    OnDockWindowActivationObservationTimer(token);
            });
    if (!dockWindowActivationObservationToken_)
        dockWindowActivationObservations_.clear();
}

bool DesktopApp::ObserveDockPromotionActivation(HWND foreground)
{
    if (!foreground || foreground != GetForegroundWindow()) return false;
    for (const auto& [target, observation] : dockWindowActivationObservations_)
    {
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(target, &process);
        if (!observation.Matches(process, thread) || IsIconic(target) ||
            !IsDockWindowActivationForeground(target, target)) continue;
        // Stop the activation retry before borrowing foreground back. A live
        // retry otherwise reactivates the app and undoes the successful loss.
        CancelDockWindowActivationObservation(target);
        floatingDockInputDeactivated_ = false;
        RefreshFloatingDockPromotionInputs(true);
        return true;
    }
    return false;
}

void DesktopApp::UpdateDockWindowActivationObservation(
    HWND target,
    const DockWindowActivationOutcome& outcome)
{
    const auto found =
        dockWindowActivationObservations_.find(target);
    if (found == dockWindowActivationObservations_.end() ||
        !outcome.restored)
    {
        return;
    }
    if (outcome.foreground ||
        !outcome.responsive)
    {
        LogDockWindowActivation(target,
            outcome.foreground ? L"foreground-observed" : L"unresponsive");
        if (outcome.foreground)
            (void)ObserveDockPromotionActivation(GetForegroundWindow());
        CancelDockWindowActivationObservation(target);
        return;
    }
    found->second.Restored(GetTickCount64());
}

void DesktopApp::CancelDockWindowActivationObservation(
    HWND target)
{
    if (target)
    {
        HWND root = IsWindow(target)
            ? GetAncestor(target, GA_ROOT) : nullptr;
        dockWindowActivationObservations_.erase(
            root ? root : target);
    }
    if (!dockWindowActivationObservations_.empty() ||
        !dockWindowActivationObservationToken_)
    {
        return;
    }
    const auto token =
        dockWindowActivationObservationToken_;
    dockWindowActivationObservationToken_ = 0;
    uiAnimationScheduler_.Cancel(token);
}

void DesktopApp::CancelAllDockWindowActivationObservations()
{
    dockWindowActivationObservations_.clear();
    if (!dockWindowActivationObservationToken_)
        return;
    const auto token =
        dockWindowActivationObservationToken_;
    dockWindowActivationObservationToken_ = 0;
    uiAnimationScheduler_.Cancel(token);
}

void DesktopApp::OnDockWindowActivationObservationTimer(
    snowdesktop::UiScheduleToken token)
{
    if (!token ||
        token != dockWindowActivationObservationToken_)
    {
        return;
    }

    const ULONGLONG now = GetTickCount64();
    ObserveDockActivationSelection(GetForegroundWindow(), 0, false);
    if (token != dockWindowActivationObservationToken_) return;
    std::vector<HWND> targets;
    targets.reserve(dockWindowActivationObservations_.size());
    for (const auto& [target, observation] :
         dockWindowActivationObservations_)
    {
        (void)observation;
        targets.push_back(target);
    }

    for (HWND target : targets)
    {
        const auto found =
            dockWindowActivationObservations_.find(target);
        if (found == dockWindowActivationObservations_.end())
            continue;
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(target, &process);
        const bool valid = target && IsWindow(target) &&
            found->second.Matches(process, thread);
        const bool foreground = valid &&
            IsDockWindowActivationForeground(target, target);
        const bool rootWindowSafe = valid &&
            !ShouldSkipSynchronousWindowActivation(target);
        const bool iconic = valid && IsIconic(target);
        const bool retryExpired = found->second.Expired(now);
        const auto action =
            snowdesktop::dock_window_rules::
                ResolveDockWindowActivationObservationAction(
                    valid,
                    rootWindowSafe,
                    found->second.awaitingRestore,
                    iconic,
                    foreground,
                    retryExpired);
        if (action == snowdesktop::dock_window_rules::
                DockWindowActivationObservationAction::Stop)
        {
            LogDockWindowActivation(target, retryExpired ? L"observation-timeout" :
                foreground ? L"foreground-observed" :
                !valid ? L"target-changed" : L"observation-cancelled");
            if (foreground) (void)ObserveDockPromotionActivation(GetForegroundWindow());
            CancelDockWindowActivationObservation(target);
            continue;
        }
        if (action == snowdesktop::dock_window_rules::
                DockWindowActivationObservationAction::WaitForRestore)
        {
            continue;
        }

        const DockWindowActivationOutcome outcome =
            ActivateDockWindowAfterShow(target, true);
        UpdateDockWindowActivationState(
            target, outcome.restored, outcome.foreground);
        UpdateDockWindowActivationObservation(target, outcome);
    }
}

DockWindowVisualState DesktopApp::GetDockWindowVisualState(size_t itemIndex) const
{
    if (itemIndex >= items_.size()) return DockWindowVisualState::Closed;
    const auto found = dockRunningWindows_.find(DockItemWindowKey(items_[itemIndex]));
    if (found == dockRunningWindows_.end() || !found->second.running ||
        !found->second.window || !IsWindow(found->second.window))
        return DockWindowVisualState::Closed;
    if (IsIconic(found->second.window))
        return DockWindowVisualState::Minimized;
    // A click on a non-maximized window can move foreground ownership to
    // the desktop/Dock before this handler runs. Keep using the indicator
    // state captured by the window refresh instead of reclassifying that
    // click as Activate.
    if (found->second.foreground)
        return DockWindowVisualState::Foreground;
    return DockWindowVisualState::Running;
}

void DesktopApp::PruneDockWindowAttention(HWND acknowledgedWindow)
{
    // Use actual Windows foreground ownership, not the floating Dock's
    // logical foreground or a click whose activation request may be rejected.
    const HWND foreground = GetForegroundWindow();
    const bool changed = dockWindowAttention_.Retain(
        [foreground, acknowledgedWindow](HWND window,
            snowdesktop::dock_window_attention::WindowIdentity identity) {
            DWORD process = 0;
            const DWORD thread = GetWindowThreadProcessId(window, &process);
            return IsWindow(window) && process == identity.process &&
                thread == identity.thread &&
                !DockWindowsShareActivationGroup(window, foreground) &&
                !DockWindowsShareActivationGroup(window, acknowledgedWindow);
        });
    if (changed) InvalidateDockRects();
}

void DesktopApp::HandleDockShellHook(WPARAM event, HWND window)
{
    // AddTab/DeleteTab can change taskbar membership without showing, hiding,
    // or destroying the HWND. Coalesce their Shell notifications into the
    // ordinary discovery pass so an already visible task is reclassified too.
    if (event == HSHELL_WINDOWCREATED || event == HSHELL_WINDOWDESTROYED)
    {
        dockTaskbarMembership_.Retain([window](HWND candidate) { return candidate != window; });
        dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
    }
    if (event == HSHELL_WINDOWDESTROYED)
        RetireDockWindowTitle(window);

    if (event == HSHELL_FLASH)
    {
        if (!window || !IsWindow(window)) return;
        window = GetAncestor(window, GA_ROOT);
        if (!IsDockTaskWindow(window)) return;
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(window, &process);
        if (dockWindowAttention_.Flash(window, {process, thread},
                DockWindowsShareActivationGroup(window, GetForegroundWindow())))
        {
            InvalidateDockRects();
            // A flash can precede discovery. Keep the request while the usual
            // refresh resolves the application's identity and Dock membership.
            dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    else if (event == HSHELL_WINDOWACTIVATED || event == HSHELL_RUDEAPPACTIVATED)
    {
        PruneDockWindowAttention(window);
    }
    else if (event == HSHELL_WINDOWDESTROYED)
    {
        if (dockWindowAttention_.Remove(window)) InvalidateDockRects();
    }
}

void DesktopApp::RefreshDockForegroundState()
{
    PruneDockWindowAttention();
    if (!generalSettings_.dockEnabled)
        return;
    const DWORD observedForegroundTick = dockForegroundChangedTick_.load();
    const HWND foreground = ResolveDockSemanticForegroundWindow();
    const int primaryButton = GetSystemMetrics(SM_SWAPBUTTON)
        ? VK_RBUTTON : VK_LBUTTON;
    if (snowdesktop::dock_window_rules::ShouldDeferDockForegroundFeedback(
            IsDesktopInteractionSurfaceWindow(foreground),
            (GetAsyncKeyState(primaryButton) & 0x8000) != 0))
        return;

    const auto matchesForeground = [this](HWND window, HWND active) {
        return window && IsWindow(window) && IsWindowVisible(window) &&
            !IsIconic(window) &&
            DockWindowsShareActivationGroup(window, active);
    };
    const auto isMinimized = [](HWND window) {
        return window && IsWindow(window) && IsIconic(window) != FALSE;
    };
    bool changed = false;
    for (auto& [key, state] : dockRunningWindows_)
    {
        (void)key;
        changed |= snowdesktop::dock_window_rules::
            RefreshTrackedDockForegroundState(
                state, foreground, matchesForeground, isMinimized);
    }
    for (DockRunningAppInfo& app : dockUnpinnedRunningApps_)
    {
        changed |= snowdesktop::dock_window_rules::
            RefreshTrackedDockForegroundState(
                app, foreground, matchesForeground, isMinimized);
    }
    // Foreground feedback has already updated the tracked model. Do not turn
    // this same notification into another process/identity scan on the timer.
    // Unknown windows and membership changes keep their separate list revision.
    dockRunningWindowsForegroundTick_ = observedForegroundTick;
    // This path only mutates window state: retained drag wrappers, item order,
    // identities and bitmaps remain owned by the periodic discovery model.
    if (changed)
        InvalidateDockRects();
}

void DesktopApp::RefreshDockTaskThumbnails()
{
    if (exitRequested_ || !generalSettings_.dockEnabled || dockSettings_.minimizeWindowsIntoApplicationIcon) return;
    if (dockWindowThumbnails_.Refresh(ResolveDockSemanticForegroundWindow(), hwnd_, kBackgroundShellReadyMessage))
        dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
    if (!dockRunningAnimationFrameToken_ && dockWindowTransition_ &&
        dockWindowTransition_->GetThumbnailMotion(snowdesktop::UiAnimationScheduler::MonotonicMilliseconds()))
        EnsureUiAnimationFrame();
}

void DesktopApp::UpdateDockWindowTitleGeometry()
{
    InvalidateDockContainers();
    InvalidateDragStaticScene(false);
    UpdateFloatingDockWindowBounds(false);
    InvalidateDockRects();
}

void DesktopApp::RetireDockWindowTitle(HWND window)
{
    if (!dockSettings_.showWindowTitles || !dockTaskWindowTitles_.erase(window)) return;
    for (auto& [key, state] : dockRunningWindows_)
    {
        std::erase(state.trackedWindows, window);
        std::erase(state.documentWindows, window);
    }
    for (auto& state : dockUnpinnedRunningApps_)
    {
        std::erase(state.trackedWindows, window);
        std::erase(state.documentWindows, window);
    }
    UpdateDockWindowTitleGeometry();
}

void DesktopApp::HandleDockWindowListChanged(HWND window, DWORD event)
{
    snowdesktop::performance::Scope performanceScope("dock", "running.notification");
    if (!window) return;
    if (event == EVENT_OBJECT_NAMECHANGE)
    {
        if (!dockSettings_.showWindowTitles) return;
        const auto found = dockTaskWindowTitles_.find(window);
        if (found == dockTaskWindowTitles_.end())
        {
            if (IsDockTaskbarDocumentProxyCandidate(window))
                dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const int length = std::clamp(GetWindowTextLengthW(window), 0, 4096);
        if (length <= 0) { dockRunningWindowsRefreshTick_ = 0; return; }
        std::wstring updated(static_cast<size_t>(length) + 1, L'\0');
        updated.resize(static_cast<size_t>(GetWindowTextW(window, updated.data(), length + 1)));
        if (!updated.empty() && updated != found->second)
        {
            found->second = std::move(updated);
            UpdateDockWindowTitleGeometry();
        }
        return;
    }
    const bool windowRemoved = event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY;
    if (event == EVENT_OBJECT_DESTROY ||
        (event == EVENT_OBJECT_HIDE && !IsWindowVisible(window) && !IsIconic(window)))
    {
        if (dockTaskWindowTitles_.contains(window))
            dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
        RetireDockWindowTitle(window);
    }
    // Fallback for programmatic minimization and applications which have not
    // yet acquired a synchronous CBT hook. Existing requests are deduplicated.
    if (event == EVENT_SYSTEM_MINIMIZESTART && IsDockTaskWindow(window) &&
        (snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize)) && ShouldProtectAutoHideTaskbar(dockSettings_, generalSettings_.dockEnabled,
            IsSystemTaskbarAutoHideEnabled()) && !snowdesktop::dock_minimize::UsesNativeTransition(window))
    {
        snowdesktop::dock_taskbar_diagnostics::Begin(window, L"system-minimize");
        RefreshSystemTaskbarAppearance(false);
        if (!BeginSystemTaskbarMinimizeProtection(window, true))
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, L"[TaskbarMinimizeProtection] observed minimize protection was not acknowledged by all taskbars",
                DiagnosticLogLevel::Warning);
        snowdesktop::dock_taskbar_diagnostics::Record(L"system-minimize-taskbar-protection-observed", window);
    }
    auto& previewOrder = snowdesktop::dock_window_order::Current();
    if (event == EVENT_OBJECT_DESTROY)
    {
        dockTaskbarMembership_.Retain([window](HWND candidate) { return candidate != window; });
        previewOrder.Forget(window);
    }
    else
        previewOrder.Observe(window);
    const bool previewContainsWindow = dockWindowPreview_ && dockWindowPreview_->IsShowingWindow(window);
    if (windowRemoved && previewContainsWindow && !IsWindowVisible(window) && !IsIconic(window))
        dockWindowPreview_->RemoveWindow(window);
    else if (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW ||
        (windowRemoved && previewContainsWindow))
        RefreshDockWindowPreviewItems();
    if (dockWindowTransition_)
    {
        if (event == EVENT_SYSTEM_MINIMIZESTART)
            dockWindowTransition_->ObserveNativeMinimize(window);
        else if (event == EVENT_SYSTEM_MINIMIZEEND || event == EVENT_OBJECT_DESTROY)
            dockWindowTransition_->ForgetNativeMinimize(window);
    }
    if (event == EVENT_OBJECT_DESTROY && dockWindowAttention_.Remove(window))
        InvalidateDockRects();
    const auto tracks = [window](const auto& state) {
        return state.window == window ||
            std::find(state.trackedWindows.begin(), state.trackedWindows.end(), window) !=
                state.trackedWindows.end();
    };
    const bool tracked = std::any_of(dockRunningWindows_.begin(), dockRunningWindows_.end(),
            [&](const auto& pair) { return tracks(pair.second); }) ||
        std::any_of(dockUnpinnedRunningApps_.begin(), dockUnpinnedRunningApps_.end(), tracks);
    // Focus/minimize feedback already has a cheap tracked-state path. A new
    // foreground window still gets immediate discovery if its show was missed.
    const bool stateOnly = event == EVENT_SYSTEM_FOREGROUND ||
        event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND;
    if (tracked && stateOnly)
    {
        if (!dockSettings_.minimizeWindowsIntoApplicationIcon && event != EVENT_SYSTEM_FOREGROUND)
        {
            dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
            EnsureUiAnimationFrame();
        }
        return;
    }
    if (!tracked && !IsDockTaskWindowForPresentation(window)) return;

    if (tracked && (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW))
    {
        DWORD process = 0;
        const DWORD thread = GetWindowThreadProcessId(window, &process);
        const auto identity = dockWindowAppIds_.PeekValue(window,
            std::to_wstring(process) + L":" + std::to_wstring(thread));
        // Repeated show events for an already identified task do not change
        // its membership. Unknown metadata can still receive a targeted retry.
        if (identity && !identity->empty())
        {
            RefreshDockForegroundState();
            return;
        }
    }
    dockWindowAppIds_.Invalidate(window);
    dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
    // Maintenance coalesces hide/destroy notifications. A displayed card was reconciled above.
    if (!windowRemoved) RefreshDockRunningWindows();
}

void DesktopApp::RefreshDockRunningWindows(
    bool invalidateChanged, HWND preferredWindow)
{
    PruneDockWindowAttention();
    if (invalidateChanged && dockWindowTransition_ && dockWindowTransition_->IsActive())
    {
        // Background discovery can spend tens of milliseconds in process/Shell queries.
        // Preserve the dirty revisions for the maintenance timer after handoff;
        // animation frames and widget drawing share this thread.
        // Explicit action lookups (invalidateChanged=false) must still resolve
        // missing targets, rather than launching a duplicate application.
        RefreshDockForegroundState();
        snowdesktop::performance::Value("dock", "running.discovery_deferred", {}, 1);
        return;
    }
    // Dock slots own the DockEntryItem/DockRunningItem wrappers retained by a
    // DragSession. The OLE nested loop continues to dispatch maintenance
    // timers after capture and mouseDown_ are cleared, so rebuilding the
    // running-app model here would invalidate those source pointers before
    // native hand-back or synchronous drop completion.
    if (mouseDown_ || snowdesktop::drag_input_rules::ShouldDeferModelReload(
            dragSession_.HasContext(),
            dragDropController_.IsTransportActive()))
    {
        return;
    }
    if (invalidateChanged && generalSettings_.dockEnabled && dockRunningAppsInitialized_ &&
        (quickNavigation_->animation.IsAnimating() || popupAnimation_.IsAnimating() ||
            luaWidgetPanelAnimation_.IsAnimating() || widgetHoverExpansionFrameToken_))
    {
        const double now = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
        if (dockDiscoveryDeferUntil_ == 0.0)
            dockDiscoveryDeferUntil_ = now + 250.0;
        if (now < dockDiscoveryDeferUntil_)
        {
            if (!dockDiscoveryRetryToken_)
            {
                const UINT delay = static_cast<UINT>(std::clamp(
                    std::ceil(dockDiscoveryDeferUntil_ - now), 1.0, 32.0));
                dockDiscoveryRetryToken_ = uiAnimationScheduler_.ScheduleOnce(delay,
                    [this](snowdesktop::UiScheduleToken token) {
                        if (token != dockDiscoveryRetryToken_) return;
                        dockDiscoveryRetryToken_ = 0;
                        RefreshDockRunningWindows();
                    });
            }
            if (dockDiscoveryRetryToken_)
            {
                snowdesktop::performance::Value("dock", "running.discovery_deferred", {}, 1);
                return;
            }
        }
    }
    if (dockDiscoveryRetryToken_)
        uiAnimationScheduler_.Cancel(std::exchange(dockDiscoveryRetryToken_, 0));
    dockDiscoveryDeferUntil_ = 0.0;

    // Process enumeration is independent of HWND eligibility and Dock model
    // updates. Move that snapshot to the Shell worker for routine discovery.
    // User actions resolving a new target still have a synchronous path.
    const bool useBackgroundSnapshot = invalidateChanged && !preferredWindow &&
        generalSettings_.dockEnabled && dockRunningAppsInitialized_ && hwnd_ && !reloading_;
    if (useBackgroundSnapshot)
    {
        constexpr double maxSnapshotAgeMs = 500.0;
        if (dockProcessSnapshot_ && snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() -
                dockProcessSnapshotTime_ > maxSnapshotAgeMs)
            dockProcessSnapshot_.reset();
        if (!dockProcessSnapshot_ && !dockProcessSnapshotPending_)
        {
            const DWORD observedRefresh = dockRunningWindowsRefreshTick_;
            dockProcessSnapshotPending_ = shellVisualWork_.Submit(L"dock-discovery:process-snapshot", [] {
                snowdesktop::performance::Scope snapshotScope("dock", "running.process_snapshot");
                auto snapshot = std::make_shared<DockProcessParentMap>(QueryDockProcessParentMap());
                return std::make_pair(std::move(snapshot), snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
            }, [this, observedRefresh](std::pair<std::shared_ptr<DockProcessParentMap>, double> result) {
                dockProcessSnapshotPending_ = false;
                if (!result.first || exitRequested_ || !generalSettings_.dockEnabled)
                    return;
                if (dockRunningWindowsRefreshTick_ != 0 && dockRunningWindowsRefreshTick_ != observedRefresh &&
                    dockRunningWindowsStateTick_ == dockWindowListChangedTick_.load())
                    return;
                dockProcessSnapshot_ = std::move(result.first);
                dockProcessSnapshotTime_ = result.second;
                RefreshDockRunningWindows();
            }, hwnd_, kBackgroundShellReadyMessage);
        }
        if (!dockProcessSnapshot_ && dockProcessSnapshotPending_)
            return;
    }
    const auto preparedProcessSnapshot = std::exchange(dockProcessSnapshot_, nullptr);
    snowdesktop::performance::Scope performanceScope("dock", "running.discovery");
    // GetBounds reads the running model directly. Retain the currently
    // displayed envelope before replacing it, including the old title chip.
    const auto visualBounds = [this](DockContainer& dock) {
        const RECT content = dock.GetAnimationVisualBounds();
        RECT bounds = snowdesktop::floating_dock_rules::ExpandHostForTitleLayer(
            content, dock.Position());
        // A constrained reserved area can be thinner than its actual icons.
        // Include their paint and the largest running/selection indicator,
        // while excluding scroll slots far outside the displayed Dock.
        for (const auto& slot : dock.GetSlots())
        {
            const RECT base = slot->GetBounds();
            const RECT visual = dock.GetElementVisualRect(base, lastMousePoint_);
            const int size = dock.GetElementIconSize(base, visual);
            RECT icon{
                visual.left + (visual.right - visual.left - size) / 2,
                visual.top + (visual.bottom - visual.top - size) / 2,
                visual.left + (visual.right - visual.left + size) / 2,
                visual.top + (visual.bottom - visual.top + size) / 2};
            const int indicatorPadding = static_cast<int>(std::ceil(
                std::max(3.0f, size * 0.06f) + std::max(6.0f, size * 0.14f)));
            InflateRect(&icon, indicatorPadding, indicatorPadding);
            RECT intersection{};
            if (IntersectRect(&intersection, &icon, &content))
                UnionRect(&bounds, &bounds, &icon);
        }
        if (!IsRectEmpty(&bounds)) InflateRect(&bounds, 4, 4);
        return bounds;
    };
    std::vector<std::pair<DockContainer*, RECT>> desktopDocks;
    bool hasDesktopDock = false;
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get());
            dock && !IsDockHostedByPersistentHost(dock))
        {
            hasDesktopDock = true;
            if (invalidateChanged && hwnd_)
                desktopDocks.emplace_back(dock, visualBounds(*dock));
        }
    const DWORD observedWindowStateTick = dockWindowListChangedTick_.load();
    snowdesktop::dock_window_order::Current().Prune();
    dockWindowAppIds_.Retain([](HWND window) { return IsWindow(window) != FALSE; });
    dockTaskbarMembership_.Retain([](HWND window) { return IsWindow(window) != FALSE; });
    struct DockWindowTarget
    {
        std::wstring key;
        DockAppIdentity identity;
        DockWindowInfo best;
        int score = -1;
        std::vector<HWND> trackedWindows;
    };
    struct RunningWindowCandidate
    {
        std::wstring identityKey;
        std::wstring title;
        std::wstring executablePath;
        std::wstring appUserModelId;
        std::vector<std::wstring>
            ancestorExecutablePaths;
        HWND window = nullptr;
        bool minimized = false;
        bool foreground = false;
        int score = -1;
        std::vector<HWND> trackedWindows;
        bool thumbnail = false;
        std::vector<HWND> documentWindows;
    };

    std::unordered_set<size_t> itemIndices;
    for (const DockEntry& entry : dockEntries_)
    {
        if (entry.type != DockEntryType::DesktopItem) continue;
        const size_t itemIndex = FindItemIndexByKey(entry.reference);
        if (itemIndex < items_.size()) itemIndices.insert(itemIndex);
    }
    for (const size_t itemIndex : GetFrequentDockItemIndices())
        if (itemIndex < items_.size()) itemIndices.insert(itemIndex);

    std::vector<DockWindowTarget> targets;
    targets.reserve(itemIndices.size());
    for (const size_t itemIndex : itemIndices)
    {
        DockAppIdentity identity = ResolveDockAppIdentity(itemIndex);
        if (identity.kind == DockAppIdentityKind::None)
            continue;
        targets.push_back({ DockItemWindowKey(items_[itemIndex]), std::move(identity) });
    }

    std::vector<DockAppIdentity> fixedIdentities;
    bool fixedIdentityPending = false;
    for (const DockEntry& entry : dockEntries_)
    {
        if (entry.type != DockEntryType::DesktopItem) continue;
        const size_t itemIndex = FindItemIndexByKey(entry.reference);
        if (itemIndex >= items_.size()) continue;
        bool pending = false;
        DockAppIdentity identity = ResolveDockAppIdentity(itemIndex, &pending);
        fixedIdentityPending |= pending;
        if (identity.kind != DockAppIdentityKind::None)
            fixedIdentities.push_back(std::move(identity));
    }
    std::vector<RunningWindowCandidate> runningCandidates;
    std::unordered_map<std::wstring, size_t> runningCandidateIndices;
    const bool hasApplicationPins = std::any_of(fixedIdentities.begin(), fixedIdentities.end(),
        [](const auto& identity) { return !identity.appUserModelId.empty(); });

    const HWND preferredRoot = preferredWindow && IsWindow(preferredWindow)
        ? GetAncestor(preferredWindow, GA_ROOT) : nullptr;
    const HWND actualForeground =
        ResolveDockSemanticForegroundWindow();
    const bool separateMinimizedWindows = !dockSettings_.minimizeWindowsIntoApplicationIcon;
    const HWND scoringForeground = preferredRoot ? preferredRoot : actualForeground;
    struct EnumContext
    {
        DesktopApp* owner;
        std::vector<DockWindowTarget>* targets;
        HWND scoringForeground;
        HWND actualForeground;
        const std::vector<DockAppIdentity>* fixedIdentities;
        std::vector<RunningWindowCandidate>* runningCandidates;
        std::unordered_map<std::wstring, size_t>* runningCandidateIndices;
        const DockProcessParentMap* processParents;
        std::unordered_map<DWORD, std::wstring> processPaths;
        std::unordered_map<DWORD,
            std::vector<std::wstring>> processAncestors;
        bool fixedIdentityPending = false;
        bool hasApplicationPins = false;
        std::unordered_map<DWORD, std::wstring> processAppIds;
        bool separateMinimizedWindows = false;
        std::vector<snowdesktop::dock_window_thumbnail::ThumbnailCache::TrackedWindow> thumbnailSources;
        std::unordered_map<HWND, std::wstring> titles;
        snowdesktop::dock_document_proxies::Cohorts documentProxies;
    };
    DockProcessParentMap processParents;
    if (useBackgroundSnapshot && preparedProcessSnapshot)
        processParents = std::move(*preparedProcessSnapshot);
    else if (generalSettings_.dockEnabled)
        processParents = QueryDockProcessParentMap();
    EnumContext context{ this, &targets, scoringForeground, actualForeground, &fixedIdentities,
        &runningCandidates, &runningCandidateIndices,
        &processParents };
    context.fixedIdentityPending = fixedIdentityPending;
    context.hasApplicationPins = hasApplicationPins;
    context.separateMinimizedWindows = separateMinimizedWindows;

    if (generalSettings_.dockEnabled)
    {
        EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
            auto* context = reinterpret_cast<EnumContext*>(parameter);
            snowdesktop::dock_source_cloak::RecoverStale(window);
            const bool taskWindow = context->owner->IsDockTaskWindowForPresentation(window);
            const bool documentProxy = !taskWindow && context->owner->dockSettings_.showWindowTitles &&
                snowdesktop::dock_document_proxies::IsUncloakedProxy(window);
            if (!taskWindow && !documentProxy) return TRUE;

            DWORD processId = 0;
            const DWORD threadId = GetWindowThreadProcessId(window, &processId);
            const bool ownedByCurrentProcess =
                processId == GetCurrentProcessId();
            const bool applicationLevelWindow =
                context->owner &&
                context->owner->IsSettingsApplicationWindow(window);
            if (!processId ||
                !snowdesktop::dock_window_rules::
                    IsTaskWindowProcessEligible(
                        ownedByCurrentProcess,
                        applicationLevelWindow))
            {
                return TRUE;
            }
            snowdesktop::dock_window_order::Current().Observe(window);
            if (documentProxy)
            {
                context->documentProxies.Add(window, processId, snowdesktop::dock_document_proxies::ReadCaption(window));
                return TRUE;
            }
            auto [pathIt, inserted] = context->processPaths.try_emplace(processId);
            if (inserted)
                pathIt->second = QueryDockWindowExecutablePath(window);
            auto [ancestorIt, ancestorsInserted] =
                context->processAncestors.try_emplace(
                    processId);
            if (ancestorsInserted &&
                context->processParents)
            {
                ancestorIt->second =
                    QueryDockProcessAncestorExecutablePaths(
                        processId,
                        *context->processParents);
            }
            std::wstring appUserModelId = context->owner->GetDockWindowAppUserModelIdAsync(window);
            if (appUserModelId.empty() &&
                (context->hasApplicationPins || context->fixedIdentityPending))
            {
                // Package identity is available directly from the process;
                // do not wait for the Shell window property query to pin it.
                auto [idIt, newProcess] = context->processAppIds.try_emplace(processId);
                if (newProcess) idIt->second = QueryDockProcessAppUserModelId(processId);
                appUserModelId = idIt->second;
            }

            int score = DockWindowsShareActivationGroup(
                window, context->scoringForeground) ? 1000 : 0;
            const bool minimized = IsIconic(window) != FALSE;
            score += 100;
            if (!minimized) score += 20;
            if (!GetWindow(window, GW_OWNER)) score += 10;

            for (DockWindowTarget& target : *context->targets)
            {
                const bool identityMatches =
                    snowdesktop::dock_app_identity_rules::
                        MatchesRunningApp(
                            target.identity.kind,
                            target.identity.executablePath,
                            target.identity.appUserModelId,
                            target.identity.steamInstallDirectory,
                            pathIt->second,
                            appUserModelId,
                            ancestorIt->second, target.identity.validatedPayloadPaths);
                if (!identityMatches)
                    continue;
                target.trackedWindows.push_back(window);
                if (score <= target.score)
                    continue;
                target.best = { window, minimized, true,
                    DockWindowsShareActivationGroup(window, context->actualForeground) };
                target.score = score;
            }

            const snowdesktop::dock_window_thumbnail::WindowIdentity source{window, processId, threadId};
            if (context->separateMinimizedWindows) context->thumbnailSources.push_back({source, minimized});
            const bool showThumbnail = context->separateMinimizedWindows && minimized;
            const bool pinned = std::ranges::any_of(*context->fixedIdentities, [&](const auto& identity) {
                return snowdesktop::dock_app_identity_rules::MatchesRunningApp(
                    identity.kind, identity.executablePath, identity.appUserModelId,
                    identity.steamInstallDirectory, pathIt->second, appUserModelId,
                    ancestorIt->second, identity.validatedPayloadPaths);
            });
            if (pinned && !showThumbnail && !context->owner->dockSettings_.showWindowTitles) return TRUE;
            const int maximumTitle = context->owner->dockSettings_.showWindowTitles
                ? std::clamp(GetWindowTextLengthW(window), 511, 4096) : 511;
            std::wstring title(static_cast<size_t>(maximumTitle) + 1, L'\0');
            title.resize(static_cast<size_t>(GetWindowTextW(window, title.data(), maximumTitle + 1)));
            if (title.empty())
                title = PathFindFileNameW(pathIt->second.c_str());
            if (context->owner->dockSettings_.showWindowTitles)
                context->titles.emplace(window, title);
            if (pinned && !showThumbnail) return TRUE;

            const bool foreground = !minimized && DockWindowsShareActivationGroup(window, context->actualForeground);
            const auto addCandidate = [&](std::wstring identityKey, bool thumbnail) {
                if (identityKey.empty()) return;
                auto [candidateIt, candidateInserted] = context->runningCandidateIndices->try_emplace(
                    identityKey, context->runningCandidates->size());
                if (candidateInserted)
                {
                    context->runningCandidates->push_back({std::move(identityKey), title, pathIt->second,
                        appUserModelId, ancestorIt->second, window, minimized, foreground, score,
                        {window}, thumbnail, {}});
                    return;
                }
                RunningWindowCandidate& candidate =
                    (*context->runningCandidates)[candidateIt->second];
                candidate.trackedWindows.push_back(window);
                if (score > candidate.score)
                {
                    candidate.title = title;
                    candidate.ancestorExecutablePaths = ancestorIt->second;
                    candidate.window = window;
                    candidate.minimized = minimized;
                    candidate.foreground = foreground;
                    candidate.score = score;
                }
            };
            if (!pinned)
                addCandidate(snowdesktop::dock_app_identity_rules::RunningWindowIdentity(
                    pathIt->second, appUserModelId, reinterpret_cast<UINT_PTR>(window), processId, threadId), false);
            if (showThumbnail) addCandidate(source.Key(), true);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&context));
    }
    dockWindowThumbnails_.SetTrackedWindows(context.thumbnailSources);
    if (dockSettings_.showWindowTitles)
    {
        const auto collectDocuments = [&](std::span<const HWND> hosts, std::vector<HWND>& documents) {
            if (hosts.empty()) return;
            for (const auto& document : context.documentProxies.Preferred(hosts))
            {
                documents.push_back(document.window);
                context.titles.emplace(document.window, document.title);
            }
            snowdesktop::dock_window_order::Current().SortWindows(documents);
        };
        for (auto& target : targets) collectDocuments(target.trackedWindows, target.best.documentWindows);
        for (auto& candidate : runningCandidates)
            if (!candidate.thumbnail) collectDocuments(candidate.trackedWindows, candidate.documentWindows);
    }
    const bool titleChanged = dockTaskWindowTitles_ != context.titles;
    dockTaskWindowTitles_ = std::move(context.titles);

    std::unordered_map<std::wstring, DockWindowInfo> updated;
    for (DockWindowTarget& target : targets)
    {
        // Steam keeps Apps\<id>\Running set while it reports the app as
        // running, including when that app has no task window. The Dock
        // indicator follows a matched window only.
        if (!target.best.window)
            continue;
        if (dockSettings_.showWindowTitles)
            snowdesktop::dock_window_order::Current().SortWindows(target.trackedWindows);
        target.best.trackedWindows = std::move(target.trackedWindows);
        updated[target.key] = std::move(target.best);
    }

    bool pinnedMembershipChanged = updated.size() != dockRunningWindows_.size();
    bool changed = pinnedMembershipChanged;
    if (!pinnedMembershipChanged)
    {
        for (const auto& [key, state] : updated)
        {
            const auto old = dockRunningWindows_.find(key);
            if (old == dockRunningWindows_.end())
            {
                pinnedMembershipChanged = changed = true;
                continue;
            }
            if (dockSettings_.showWindowTitles && (old->second.trackedWindows != state.trackedWindows ||
                old->second.documentWindows != state.documentWindows))
                pinnedMembershipChanged = true;
            if (old->second.window != state.window ||
                old->second.minimized != state.minimized ||
                old->second.running != state.running ||
                old->second.foreground != state.foreground)
            {
                changed = true;
            }
        }
    }
    dockRunningWindows_ = std::move(updated);

    // EnumWindows does not promise a stable order. Keep surviving applications
    // in their existing Dock positions and append only genuinely new ones.
    if (runningCandidates.size() > 1 && !dockUnpinnedRunningApps_.empty())
    {
        std::vector<RunningWindowCandidate> stableCandidates;
        stableCandidates.reserve(runningCandidates.size());
        std::vector<bool> consumed(runningCandidates.size(), false);
        for (const DockRunningAppInfo& existing : dockUnpinnedRunningApps_)
        {
            const auto found = runningCandidateIndices.find(existing.identityKey);
            size_t index = found != runningCandidateIndices.end() ? found->second : runningCandidates.size();
            if (!existing.minimizedThumbnail && index == runningCandidates.size())
                for (size_t candidateIndex = 0; candidateIndex < runningCandidates.size(); ++candidateIndex)
                {
                    const auto& candidate = runningCandidates[candidateIndex];
                    if (!candidate.thumbnail && !consumed[candidateIndex] && candidate.executablePath == existing.executablePath &&
                        std::find(existing.trackedWindows.begin(), existing.trackedWindows.end(), candidate.window) !=
                            existing.trackedWindows.end())
                    {
                        index = candidateIndex;
                        break;
                    }
                }
            if (index >= runningCandidates.size() || consumed[index]) continue;
            consumed[index] = true;
            stableCandidates.push_back(std::move(runningCandidates[index]));
        }
        for (size_t i = 0; i < runningCandidates.size(); ++i)
        {
            if (!consumed[i])
                stableCandidates.push_back(std::move(runningCandidates[i]));
        }
        runningCandidates = std::move(stableCandidates);
    }

    std::vector<DockRunningAppInfo> runningApps;
    runningApps.reserve(runningCandidates.size());
    const int requiredIconSize = GetMaximumShellIconBitmapSize();
    const double animationNow = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
    const bool animatePresence = dockRunningAppsInitialized_ &&
        snowdesktop::animation::RuntimeAnimationsEnabled();
    std::vector<bool> reused(dockUnpinnedRunningApps_.size(), false);
    for (RunningWindowCandidate& candidate : runningCandidates)
    {
        DockRunningAppInfo info;
        info.identityKey = std::move(candidate.identityKey);
        info.title = std::move(candidate.title);
        info.executablePath = std::move(candidate.executablePath);
        info.appUserModelId = std::move(candidate.appUserModelId);
        info.ancestorExecutablePaths =
            std::move(candidate.ancestorExecutablePaths);
        info.window = candidate.window;
        info.minimized = candidate.minimized;
        info.foreground = candidate.foreground;
        if (dockSettings_.showWindowTitles && !candidate.thumbnail)
            snowdesktop::dock_window_order::Current().SortWindows(candidate.trackedWindows);
        info.trackedWindows = std::move(candidate.trackedWindows);
        info.documentWindows = std::move(candidate.documentWindows);
        info.windowMonitors.reserve(info.trackedWindows.size() + info.documentWindows.size());
        for (const HWND window : info.trackedWindows)
            info.windowMonitors.emplace_back(window, MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
        for (const HWND document : info.documentWindows)
        {
            const HWND frame = snowdesktop::dock_document_proxies::ResolveFrame(document, info.trackedWindows);
            if (const auto host = std::ranges::find(info.windowMonitors, frame, &std::pair<HWND, HMONITOR>::first);
                host != info.windowMonitors.end())
                info.windowMonitors.emplace_back(document, host->second);
        }
        if (candidate.thumbnail)
            info.minimizedThumbnail = dockWindowThumbnails_.Find(info.window);
        bool refineIdentityArtwork = false;
        for (size_t i = 0; i < dockUnpinnedRunningApps_.size(); ++i)
        {
            DockRunningAppInfo& old = dockUnpinnedRunningApps_[i];
            const bool sameWindow = !candidate.thumbnail && !old.minimizedThumbnail &&
                (old.executablePath == info.executablePath ||
                old.executablePath.empty() || info.executablePath.empty()) &&
                std::find(old.trackedWindows.begin(), old.trackedWindows.end(), info.window) !=
                    old.trackedWindows.end();
            if (reused[i] || (old.identityKey != info.identityKey && !sameWindow)) continue;
            if (animatePresence && dockSettings_.runningAreaCurrentMonitorOnly &&
                old.identityKey == info.identityKey && old.presence.Visible() &&
                old.windowMonitors != info.windowMonitors)
                for (const auto& container : containers_)
                    if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                        dock->AnimateRunningMonitorChange(old, info, animationNow);
            info.presence = old.presence;
            info.thumbnailMotion = old.thumbnailMotion;
            refineIdentityArtwork = (old.appUserModelId != info.appUserModelId &&
                !info.appUserModelId.empty()) ||
                (old.executablePath.empty() && !info.executablePath.empty());
            if (old.iconBitmap &&
                (old.iconRequestedSize >= requiredIconSize ||
                 snowdesktop::icon_render_rules::
                    SourceLongEdgeCoversTarget(
                        old.iconBitmapSize.cx,
                        old.iconBitmapSize.cy,
                        requiredIconSize)))
            {
                info.iconBitmap = old.iconBitmap;
                info.iconBitmapSize = old.iconBitmapSize;
                info.iconRequestedSize =
                    old.iconRequestedSize;
                old.iconBitmap = nullptr;
            }
            info.selected = old.selected;
            reused[i] = true;
            break;
        }
        if (!info.thumbnailMotion)
            info.presence.SetVisible(true, animationNow, animatePresence,
                snowdesktop::animation::RuntimeDurationScale());
        if (!info.iconBitmap || refineIdentityArtwork)
        {
            const int requestSize = std::max(requiredIconSize, info.iconRequestedSize);
            info.iconRequestedSize = requestSize;
            const auto key = info.identityKey;
            const auto path = info.executablePath;
            const auto appId = info.appUserModelId;
            const auto window = info.window;
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            const auto queuedAt = GetTickCount64();
            dockIconWork_.Submit(L"dock-running:" + key + L"\n" +
                std::to_wstring(requestSize), [path, appId, window, process, requestSize, queuedAt] {
                const auto started = GetTickCount64();
                auto result = std::make_shared<snowdesktop::BackgroundBitmap>();
                result->bitmap = snowdesktop::initial_icon_bitmap::ReadRunning(!appId.empty(),
                    [&] { return GetLocalIconResourceBitmap(path, result->size, requestSize); },
                    [&]() -> HBITMAP {
                        DWORD current = 0;
                        GetWindowThreadProcessId(window, &current);
                        if (!process || current != process) return nullptr;
                        return CreateDockWindowProvidedIconBitmap(window, result->size, requestSize);
                    });
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, (L"Dock local running icon: queueMs=" + std::to_wstring(started - queuedAt) +
                    L" readMs=" + std::to_wstring(GetTickCount64() - started) + L" bitmap=" +
                    std::to_wstring(result->bitmap ? 1 : 0) + L" path=" + path).c_str());
                return result;
            }, [window, process, path, appId, requestSize, queuedAt] {
                const auto started = GetTickCount64();
                auto result = std::make_shared<snowdesktop::BackgroundBitmap>();
                DWORD current = 0;
                GetWindowThreadProcessId(window, &current);
                if (current == process)
                    result->bitmap = CreateDockWindowIconBitmap(window, path, appId,
                        result->size, requestSize);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, (L"Dock Shell running icon: queueMs=" + std::to_wstring(started - queuedAt) +
                    L" readMs=" + std::to_wstring(GetTickCount64() - started) + L" bitmap=" +
                    std::to_wstring(result->bitmap ? 1 : 0) + L" path=" + path).c_str());
                return result;
            }, [this, key, path, appId, requestSize](auto result, bool refined) {
                if (!result || !result->bitmap) return;
                for (auto& app : dockUnpinnedRunningApps_)
                {
                    if (!app.presence.Visible()) continue;
                    if (app.identityKey != key || app.executablePath != path ||
                        app.appUserModelId != appId || app.iconRequestedSize > requestSize) continue;
                    // A slow local completion must not replace a refined icon.
                    if (!refined && app.iconBitmap) return;
                    snowdesktop::performance::Scope iconApply("dock", "running.icon.apply");
                    if (app.iconBitmap) { EraseD2DIconCacheForBitmap(app.iconBitmap); DeleteObject(app.iconBitmap); }
                    app.iconBitmap = std::exchange(result->bitmap, nullptr);
                    app.iconBitmapSize = result->size;
                    app.iconRequestedSize = requestSize;
                    InvalidateDragStaticScene(false); // The replacement changes pixels within the same slot.
                    InvalidateDockRects();
                    break;
                }
            }, hwnd_, kBackgroundShellReadyMessage);
        }
        runningApps.push_back(std::move(info));
    }

    // Keep an exiting presentation at its old position until its axis share is
    // zero. It owns the bitmap but no longer owns an actionable window.
    for (size_t i = 0; i < dockUnpinnedRunningApps_.size(); ++i)
    {
        if (reused[i]) continue;
        auto& old = dockUnpinnedRunningApps_[i];
        DockRunningAppInfo exiting = old;
        exiting.presence.SetVisible(false, animationNow, animatePresence,
            snowdesktop::animation::RuntimeDurationScale());
        if (exiting.presence.IsHidden()) continue;
        old.iconBitmap = nullptr;
        exiting.window = nullptr;
        exiting.trackedWindows.clear();
        exiting.foreground = exiting.selected = false;
        runningApps.insert(runningApps.begin() + static_cast<std::ptrdiff_t>(
            std::min(i, runningApps.size())), std::move(exiting));
    }
    std::stable_partition(runningApps.begin(), runningApps.end(),
        [](const auto& app) { return !app.minimizedThumbnail; });

    bool runningLayoutChanged = titleChanged || runningApps.size() != dockUnpinnedRunningApps_.size() ||
        (dockSettings_.showWindowTitles && pinnedMembershipChanged);
    bool runningVisualChanged = runningLayoutChanged;
    if (!runningLayoutChanged)
    {
        for (size_t i = 0; i < runningApps.size(); ++i)
        {
            const DockRunningAppInfo& old = dockUnpinnedRunningApps_[i];
            const DockRunningAppInfo& current = runningApps[i];
            if (old.identityKey != current.identityKey ||
                (dockSettings_.runningAreaCurrentMonitorOnly && old.windowMonitors != current.windowMonitors) ||
                (dockSettings_.showWindowTitles && (old.trackedWindows != current.trackedWindows ||
                    old.documentWindows != current.documentWindows)))
                runningLayoutChanged = true;
            if (old.presence.Amount() != current.presence.Amount())
                runningLayoutChanged = true;
            if (old.window != current.window || old.minimized != current.minimized ||
                old.foreground != current.foreground || old.title != current.title)
                runningVisualChanged = true;
        }
    }
    for (DockRunningAppInfo& old : dockUnpinnedRunningApps_)
    {
        if (!old.iconBitmap) continue;
        EraseD2DIconCacheForBitmap(old.iconBitmap);
        DeleteObject(old.iconBitmap);
        old.iconBitmap = nullptr;
    }
    dockUnpinnedRunningApps_ = std::move(runningApps);
    RefreshDockTaskThumbnails();
    dockRunningAppsInitialized_ = true;
    EnsureUiAnimationFrame();

    if (runningLayoutChanged)
    {
        InvalidateDockContainers();
        InvalidateDragStaticScene(hasDesktopDock);
        // Startup discovers running apps after the persistent hosts are laid
        // out. Refresh their HWND regions before repainting the wider Dock;
        // painting alone updates the glass but retains the old content clip.
        // This also applies to reloads that suppress desktop invalidation.
        UpdateFloatingDockWindowBounds(false);
    }

    if ((changed || runningVisualChanged || runningLayoutChanged) && invalidateChanged && hwnd_)
    {
        // Titles also change the host's input/visible region. Preserve its
        // existing asynchronous content presentation even at identical bounds.
        if (!runningLayoutChanged) UpdateFloatingDockWindowBounds(false);
        for (const auto& [dock, previous] : desktopDocks)
        {
            const RECT current = visualBounds(*dock);
            const BOOL erase = runningLayoutChanged ? TRUE : FALSE;
            if (!IsRectEmpty(&previous)) InvalidateRect(hwnd_, &previous, erase);
            if (!IsRectEmpty(&current)) InvalidateRect(hwnd_, &current, erase);
        }
    }
    dockRunningWindowsForegroundTick_ =
        dockForegroundChangedTick_.load();
    dockRunningWindowsStateTick_ = observedWindowStateTick;
    dockRunningWindowsRefreshTick_ = GetTickCount();
    UpdateDockExternalMinimizeTargets();
    RefreshDockWindowPreviewItems();
}

std::optional<RECT> DesktopApp::ResolveDockThumbnailTransitionAnchor(HWND window,
    std::optional<RECT> requestedAnchor, bool restoring) const
{
    if (dockSettings_.minimizeWindowsIntoApplicationIcon || !dockWindowThumbnails_.Find(window))
        return std::nullopt;
    const HMONITOR preferredMonitor = requestedAnchor
        ? MonitorFromRect(&*requestedAnchor, MONITOR_DEFAULTTONEAREST)
        : MonitorFromWindow(DockWindowTransition::ResolveImageWindow(window), MONITOR_DEFAULTTONEAREST);
    std::optional<RECT> fallback;
    for (const auto& container : containers_)
    {
        const auto* dock = dynamic_cast<const DockContainer*>(container.get());
        if (!dock) continue;
        const auto* host = FindPersistentDockHost(dock);
        if ((!host || !host->active) && (!customDesktopVisible_ || desktopIconsHidden_)) continue;
        RECT anchor = dock->GetMinimizedThumbnailAnchor(window, lastMousePoint_, restoring);
        if (IsRectEmpty(&anchor)) continue;
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
        if (dock->GetMonitor() == preferredMonitor) return anchor;
        if (!fallback) fallback = anchor;
    }
    return fallback;
}

bool DesktopApp::ActivateOrToggleDockItem(
    size_t itemIndex,
    std::optional<snowdesktop::dock_window_rules::DockClickAction>
        pressedAction,
    HWND pressedTarget,
    std::optional<RECT> pressedAnchorScreen)
{
    CancelDockDocumentSelection();
    DismissDockWindowPreviewUntilLeave();
    if (itemIndex >= items_.size()) return false;
    const DockAppIdentity requestedIdentity =
        ResolveDockAppIdentity(itemIndex);

    using snowdesktop::dock_window_rules::DockClickAction;
    if (TryActivateDockTray(requestedIdentity, itemIndex, pressedAnchorScreen)) return true;
    DockClickAction action =
        pressedAction.value_or(DockClickAction::None);
    if (action == DockClickAction::Launch)
        return LaunchDesktopItem(itemIndex);

    HWND preferredWindow = nullptr;
    if (pressedTarget && IsWindow(pressedTarget))
    {
        preferredWindow = GetAncestor(pressedTarget, GA_ROOT);
        if (!preferredWindow)
            preferredWindow = pressedTarget;
    }
    if (!preferredWindow)
    {
        const DockAppIdentity identity =
            ResolveDockAppIdentity(itemIndex);
        if (identity.kind == DockAppIdentityKind::None)
            return LaunchDesktopItem(itemIndex);
    }

    const std::wstring key = DockItemWindowKey(items_[itemIndex]);
    auto found = dockRunningWindows_.find(key);
    if (preferredWindow)
    {
        if (found == dockRunningWindows_.end())
        {
            found = dockRunningWindows_.emplace(
                key, DockWindowInfo{
                    preferredWindow,
                    IsIconic(preferredWindow) != FALSE,
                    true,
                    false }).first;
        }
        else
        {
            found->second.window = preferredWindow;
            found->second.running = true;
        }
    }
    else if (found == dockRunningWindows_.end() ||
        !IsWindow(found->second.window))
    {
        // Button-down already records the exact window for normal Dock
        // clicks. Only fall back to the expensive all-window scan when that
        // cached target is genuinely unavailable or stale.
        RefreshDockRunningWindows(false);
        found = dockRunningWindows_.find(key);
    }
    if (found == dockRunningWindows_.end() || !IsWindow(found->second.window))
    {
        if (action == DockClickAction::Minimize)
            return false;
        return LaunchDesktopItem(itemIndex);
    }

    HWND target = preferredWindow
        ? preferredWindow : found->second.window;
    if (dockWindowTransition_ &&
        dockWindowTransition_->IsActive() &&
        !dockWindowTransition_->IsActiveFor(
            target))
    {
        // Cancel can synchronously deliver the previous restore's fallback.
        ObserveDockActivationSelection(target, 0, true);
        dockWindowTransition_->Cancel();
    }
    found->second.window = target;
    found->second.minimized = IsIconic(target) != FALSE;
    const bool transitionActiveForTarget =
        dockWindowTransition_ &&
        dockWindowTransition_->IsActiveFor(
            target);
    const auto activeTransitionDirection =
        transitionActiveForTarget
        ? dockWindowTransition_->GetDirection()
        : DockWindowTransitionDirection::Minimize;
    action = snowdesktop::dock_window_rules::ResolveDockTransitionClickAction(
        action, transitionActiveForTarget,
        activeTransitionDirection == DockWindowTransitionDirection::Restore);
    if (action == DockClickAction::None)
    {
        action =
            snowdesktop::dock_window_rules::ResolveDockClickAction(
                found->second.running,
                found->second.minimized,
                found->second.foreground);
    }
    if (pressedAnchorScreen &&
        (action == DockClickAction::Restore ||
         (action == DockClickAction::Minimize && dockSettings_.summonOnAppMinimize)))
        KeepDockTopmostForAction(*pressedAnchorScreen);
    if (pressedAnchorScreen && (action == DockClickAction::Minimize || action == DockClickAction::Restore))
        if (const auto card = ResolveDockThumbnailTransitionAnchor(
                target, pressedAnchorScreen, action == DockClickAction::Restore))
            pressedAnchorScreen = card;
    const HWND transitionKeepBelowWindow =
        floatingDockHost_ &&
            IsPersistentDockHostEffectivelyFloating(
                *floatingDockHost_) &&
            floatingDockHwnd_ &&
            IsWindowVisible(floatingDockHwnd_)
        ? floatingDockHwnd_ : nullptr;

    // The action comes from the indicator under the pointer at button-down.
    // Do not infer it again from GetForegroundWindow() during button-up.
    if (action == DockClickAction::Minimize)
    {
        const bool reverseRestore =
            transitionActiveForTarget &&
            activeTransitionDirection ==
                DockWindowTransitionDirection::Restore;
        const bool shouldMinimize =
            !IsIconic(target) || reverseRestore;
        bool transitionStarted = false;
        if (shouldMinimize)
        {
            window_support::WindowSupport().ObserveWindowAction(window_support::WindowAction::Minimize, target);
            PrepareDockWindowMinimize(target, L"dock-minimize");
            CancelDockWindowActivationObservation(target);
        }
        if (shouldMinimize &&
            dockWindowTransition_ &&
            pressedAnchorScreen)
        {
            transitionStarted = dockWindowTransition_->StartMinimize(
                target, *pressedAnchorScreen,
                transitionKeepBelowWindow, IssueDockNativeMinimize);
            if (transitionStarted && !dockSettings_.minimizeWindowsIntoApplicationIcon)
                EnsureUiAnimationFrame();
            if (transitionStarted && !dockSettings_.summonOnAppMinimize)
                KeepDockTopmostForAction(*pressedAnchorScreen, false);
        }
        if (shouldMinimize && !transitionStarted)
            IssueDockNativeMinimize(target);
        found->second.minimized = true;
        found->second.foreground = false;
    }
    else
    {
        const bool minimized = IsIconic(target) != FALSE;
        ObserveDockCloakAfterActivation(target);
        const bool reverseMinimize =
            transitionActiveForTarget &&
            activeTransitionDirection ==
                DockWindowTransitionDirection::Minimize;
        if (minimized || reverseMinimize)
            window_support::WindowSupport().ObserveWindowAction(window_support::WindowAction::Restore, target);
        if (action == DockClickAction::Restore &&
            (minimized || reverseMinimize) &&
            dockWindowTransition_ &&
            pressedAnchorScreen &&
            StartDockRestore(target, *pressedAnchorScreen, transitionKeepBelowWindow))
        {
            if (!dockSettings_.minimizeWindowsIntoApplicationIcon)
                EnsureUiAnimationFrame();
            InvalidateDockRects();
            return true;
        }
        const DockWindowActivationOutcome outcome =
            RequestDockWindowActivation(target, minimized);
        found->second.minimized = !outcome.restored;
        found->second.foreground = outcome.foreground;
    }

    InvalidateDockRects();
    return true;
}

bool DesktopApp::ActivateOrToggleDockWindow(
    HWND window,
    std::optional<snowdesktop::dock_window_rules::DockClickAction>
        pressedAction,
    HWND pressedTarget,
    std::optional<RECT> pressedAnchorScreen)
{
    CancelDockDocumentSelection();
    DismissDockWindowPreviewUntilLeave();
    HWND requestedTarget =
        pressedTarget && IsWindow(pressedTarget)
            ? pressedTarget : window;
    if (!requestedTarget || !IsWindow(requestedTarget))
        return false;
    HWND target = GetAncestor(requestedTarget, GA_ROOT);
    if (!target) target = requestedTarget;
    if (IsDockConsentActivationProxy(target))
    {
        RequestDockWindowActivation(target, IsIconic(target) != FALSE);
        return true;
    }
    if (dockWindowTransition_ &&
        dockWindowTransition_->IsActive() &&
        !dockWindowTransition_->IsActiveFor(
            target))
    {
        ObserveDockActivationSelection(target, 0, true);
        dockWindowTransition_->Cancel();
    }

    using snowdesktop::dock_window_rules::DockClickAction;
    const bool minimized = IsIconic(target) != FALSE;
    DockClickAction action =
        pressedAction.value_or(DockClickAction::None);
    const bool transitionActiveForTarget =
        dockWindowTransition_ &&
        dockWindowTransition_->IsActiveFor(
            target);
    const auto activeTransitionDirection =
        transitionActiveForTarget
        ? dockWindowTransition_->GetDirection()
        : DockWindowTransitionDirection::Minimize;
    action = snowdesktop::dock_window_rules::ResolveDockTransitionClickAction(
        action, transitionActiveForTarget,
        activeTransitionDirection == DockWindowTransitionDirection::Restore);
    if (action == DockClickAction::None)
    {
        const HWND foreground =
            ResolveDockSemanticForegroundWindow();
        action =
            snowdesktop::dock_window_rules::ResolveDockClickAction(
                true, minimized,
                DockWindowsShareApplicationIdentity(
                    target, foreground));
    }
    if (pressedAnchorScreen &&
        (action == DockClickAction::Restore ||
         (action == DockClickAction::Minimize && dockSettings_.summonOnAppMinimize)))
        KeepDockTopmostForAction(*pressedAnchorScreen);
    if (pressedAnchorScreen && (action == DockClickAction::Minimize || action == DockClickAction::Restore))
        if (const auto card = ResolveDockThumbnailTransitionAnchor(
                target, pressedAnchorScreen, action == DockClickAction::Restore))
            pressedAnchorScreen = card;
    const HWND transitionKeepBelowWindow =
        floatingDockHost_ &&
            IsPersistentDockHostEffectivelyFloating(
                *floatingDockHost_) &&
            floatingDockHwnd_ &&
            IsWindowVisible(floatingDockHwnd_)
        ? floatingDockHwnd_ : nullptr;
    bool nowMinimized = false;
    bool nowForeground = false;
    if (action == DockClickAction::Minimize)
    {
        const bool reverseRestore =
            transitionActiveForTarget &&
            activeTransitionDirection ==
                DockWindowTransitionDirection::Restore;
        const bool shouldMinimize =
            !minimized || reverseRestore;
        bool transitionStarted = false;
        if (shouldMinimize)
        {
            window_support::WindowSupport().ObserveWindowAction(window_support::WindowAction::Minimize, target);
            PrepareDockWindowMinimize(target, L"dock-minimize");
            CancelDockWindowActivationObservation(target);
        }
        if (shouldMinimize &&
            dockWindowTransition_ &&
            pressedAnchorScreen)
        {
            transitionStarted = dockWindowTransition_->StartMinimize(
                target, *pressedAnchorScreen,
                transitionKeepBelowWindow, IssueDockNativeMinimize);
            if (transitionStarted && !dockSettings_.minimizeWindowsIntoApplicationIcon)
                EnsureUiAnimationFrame();
            if (transitionStarted && !dockSettings_.summonOnAppMinimize)
                KeepDockTopmostForAction(*pressedAnchorScreen, false);
        }
        if (shouldMinimize && !transitionStarted)
            IssueDockNativeMinimize(target);
        nowMinimized = true;
    }
    else
    {
        const bool reverseMinimize =
            transitionActiveForTarget &&
            activeTransitionDirection ==
                DockWindowTransitionDirection::Minimize;
        ObserveDockCloakAfterActivation(target);
        if (minimized || reverseMinimize)
            window_support::WindowSupport().ObserveWindowAction(window_support::WindowAction::Restore, target);
        const bool animateRestore =
            snowdesktop::dock_window_rules::
                ShouldAnimateDockWindowRestore(
                    minimized || reverseMinimize,
                    dockWindowTransition_ != nullptr,
                    pressedAnchorScreen.has_value());
        if (action == DockClickAction::Restore &&
            animateRestore &&
            StartDockRestore(target, *pressedAnchorScreen, transitionKeepBelowWindow))
        {
            if (!dockSettings_.minimizeWindowsIntoApplicationIcon)
                EnsureUiAnimationFrame();
            InvalidateDockRects();
            return true;
        }
        const DockWindowActivationOutcome outcome =
            RequestDockWindowActivation(target, minimized);
        nowMinimized = !outcome.restored;
        nowForeground = outcome.foreground;
    }

    for (DockRunningAppInfo& app : dockUnpinnedRunningApps_)
    {
        const bool matchesTarget = app.minimizedThumbnail ? app.window == target :
            DockWindowsShareApplicationIdentity(app.window, target);
        if (nowForeground) app.foreground = matchesTarget;
        if (matchesTarget)
        {
            app.minimized = nowMinimized;
            app.foreground = nowForeground;
        }
    }
    InvalidateDockRects();
    return true;
}

void DesktopApp::CancelDockDocumentSelection()
{
    if (dockDocumentSelectionToken_)
        uiAnimationScheduler_.Cancel(std::exchange(dockDocumentSelectionToken_, 0));
}

void DesktopApp::QueueDockDocumentSelection(HWND proxy, HWND frame)
{
    CancelDockDocumentSelection();
    using namespace snowdesktop::dock_document_proxies;
    using snowdesktop::dock_window_thumbnail::WindowIdentity;
    const auto document = WindowIdentity::Capture(proxy);
    const auto host = WindowIdentity::Capture(frame);
    if (!document.IsCurrent() || !host.IsCurrent() || document.process != host.process) return;
    dockDocumentSelectionToken_ = uiAnimationScheduler_.StartAnimation(snowdesktop::UiAnimationSurface::FloatingDock,
        [this, document, host, deadline = ULONGLONG{0}](double) mutable {
            const HWND documentWindow = document.window;
            const HWND frameWindow = host.window;
            if (!document.IsCurrent() || !host.IsCurrent() || !IsDockTaskbarDocumentProxyCandidate(documentWindow))
            {
                dockDocumentSelectionToken_ = 0;
                return false;
            }
            if (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(frameWindow)) return true;
            const auto now = GetTickCount64();
            if (!deadline) deadline = now + 1000;
            if (now >= deadline)
            {
                dockDocumentSelectionToken_ = 0;
                return false;
            }
            const HWND foreground = ResolveDockSemanticForegroundWindow();
            if (IsIconic(frameWindow) || !IsWindowVisible(frameWindow) ||
                !DockWindowsShareActivationGroup(frameWindow, foreground))
                return true;

            // Restoration can already reopen the requested document. Let the
            // application settle its foreground frame before requesting a tab switch.
            dockDocumentSelectionToken_ = 0;
            if (!IsActiveDocument(frameWindow, documentWindow)) SelectDocument(documentWindow, frameWindow);
            return false;
        });
}

void DesktopApp::ActivateDockWindowFromPreviewAnimated(HWND window)
{
    ActivateOrToggleDockTaskWindow(window, dockWindowPreviewActionAnchorScreen_);
}

void DesktopApp::ActivateOrToggleDockTaskWindow(HWND window, RECT anchorScreen)
{
    if (!window || !IsWindow(window))
        return;
    if (IsDockTaskbarDocumentProxyCandidate(window))
    {
        using namespace snowdesktop::dock_document_proxies;
        using snowdesktop::dock_window_rules::DockClickAction;
        std::vector<HWND> trackedFrames;
        const auto collectFrames = [&](const auto& state) {
            if (std::ranges::find(state.documentWindows, window) != state.documentWindows.end())
                trackedFrames.insert(trackedFrames.end(), state.trackedWindows.begin(), state.trackedWindows.end());
        };
        for (const auto& pinned : dockRunningWindows_) collectFrames(pinned.second);
        for (const auto& running : dockUnpinnedRunningApps_) collectFrames(running);
        const HWND frame = ResolveFrame(window, trackedFrames);
        if (!frame)
        {
            ActivateDockWindowFromPreview(window);
            return;
        }
        const auto anchor = IsRectEmpty(&anchorScreen) ? std::nullopt : std::optional{anchorScreen};
        const bool transitioning = dockWindowTransition_ && dockWindowTransition_->IsActiveFor(frame);
        if (transitioning && dockWindowTransition_->GetDirection() == DockWindowTransitionDirection::Restore)
        {
            // A second document click while the frame is restoring replaces only the pending tab.
            QueueDockDocumentSelection(window, frame);
            return;
        }
        if (IsIconic(frame) || transitioning)
        {
            if (ActivateOrToggleDockWindow(frame, DockClickAction::Restore, nullptr, anchor))
                QueueDockDocumentSelection(window, frame);
            return;
        }
        if (ResolveDockSemanticForegroundWindow() == frame)
        {
            if (IsActiveDocument(frame, window))
                ActivateOrToggleDockWindow(frame, DockClickAction::Minimize, nullptr, anchor);
            else QueueDockDocumentSelection(window, frame);
            return;
        }
        if (ActivateOrToggleDockWindow(frame, DockClickAction::Activate, nullptr, anchor))
            QueueDockDocumentSelection(window, frame);
        return;
    }
    // Window titles and preview cards resolve foreground state per window.
    HWND target = GetAncestor(window, GA_ROOT);
    if (!target)
        target = window;
    namespace windowRules = snowdesktop::dock_window_rules;
    const auto action = dockWindowTransition_ && dockWindowTransition_->IsActiveFor(target)
        ? windowRules::ResolveDockTransitionClickAction(windowRules::DockClickAction::None, true,
            dockWindowTransition_->GetDirection() == DockWindowTransitionDirection::Restore)
        : windowRules::ResolveDockWindowPreviewClickAction(
            IsIconic(target) != FALSE,
            ResolveDockSemanticForegroundWindow() == target && !DockPreviewCloakSource(target));
    const auto anchor = IsRectEmpty(&anchorScreen) ? std::nullopt : std::optional{anchorScreen};
    if (!ActivateOrToggleDockWindow(window, action, nullptr, anchor))
        ActivateDockWindowFromPreview(window);
}

void DesktopApp::ActivateDockWindowFromPreview(HWND window)
{
    CancelDockDocumentSelection();
    if (!window || !IsWindow(window))
        return;
    HWND target = GetAncestor(window, GA_ROOT);
    if (!target)
        target = window;
    const bool restoring = IsIconic(target) != FALSE;
    DismissDockWindowPreviewUntilLeave();

    if (IsDockTaskbarDocumentProxyCandidate(target))
    {
        SetForegroundWindow(target);
        return;
    }

    const bool minimized = restoring;
    ObserveDockCloakAfterActivation(target);
    if (minimized)
        window_support::WindowSupport().ObserveWindowAction(window_support::WindowAction::Restore, target);
    const DockWindowActivationOutcome outcome =
        RequestDockWindowActivation(target, minimized);
    UpdateDockWindowActivationState(
        target, outcome.restored, outcome.foreground);
}

void DesktopApp::HandleDockWindowRestoreTransition(
    HWND window,
    DockWindowRestoreTransitionPhase phase)
{
    if (!window || !IsWindow(window))
        return;
    HWND target = GetAncestor(window, GA_ROOT);
    if (!target)
        target = window;

    if (phase == DockWindowRestoreTransitionPhase::
            FallbackWithoutAnimation)
    {
        const auto outcome = RequestDockWindowActivation(target, IsIconic(target) != FALSE, true);
        UpdateDockWindowActivationState(target, outcome.restored, outcome.foreground);
        return;
    }
    if (phase == DockWindowRestoreTransitionPhase::RequestRestore)
    {
        // The transition normally restores on the source thread before
        // expansion. A second SW_RESTORE can undo maximized placement.
        const bool minimized = IsIconic(target) != FALSE;
        const auto intent = dockActivationIntent_.lock();
        const DockWindowActivationOutcome outcome = minimized
            ? RequestDockWindowActivation(target, true, true)
            : ActivateDockWindowAfterShow(target, true);
        if (dockActivationIntent_.lock() != intent) return;
        if (!minimized)
        {
            CancelAllDockWindowActivationObservations();
            BeginDockWindowActivationObservation(target, false);
            UpdateDockWindowActivationObservation(target, outcome);
        }
        UpdateDockWindowActivationState(
            target, outcome.restored,
            outcome.foreground);
        return;
    }

    const DockWindowActivationOutcome outcome =
        ActivateDockWindowAfterShow(target, true);
    UpdateDockWindowActivationState(
        target, outcome.restored, outcome.foreground);
    UpdateDockWindowActivationObservation(target, outcome);
}

void DesktopApp::UpdateDockWindowActivationState(
    HWND target, bool restored, bool foreground)
{
    if (!target || !IsWindow(target))
        return;
    for (auto& [key, state] : dockRunningWindows_)
    {
        (void)key;
        if (!state.window || !IsWindow(state.window))
            continue;
        const bool matchesTarget =
            state.window == target ||
            DockWindowsShareApplicationIdentity(
                state.window, target);
        if (foreground)
            state.foreground = matchesTarget;
        else if (matchesTarget)
            state.foreground = false;
        if (matchesTarget)
        {
            state.window = target;
            state.running = true;
            state.minimized = !restored;
        }
    }
    for (DockRunningAppInfo& app :
         dockUnpinnedRunningApps_)
    {
        if (!app.window || !IsWindow(app.window))
            continue;
        const bool matchesTarget =
            app.window == target || (!app.minimizedThumbnail &&
            DockWindowsShareApplicationIdentity(
                app.window, target));
        if (foreground)
            app.foreground = matchesTarget;
        else if (matchesTarget)
            app.foreground = false;
        if (matchesTarget)
        {
            app.window = target;
            app.minimized = !restored;
        }
    }
    InvalidateDockRects();
}

bool DesktopApp::IsDockTaskWindowForPresentation(HWND window)
{
    if (IsDockTaskWindow(window))
    {
        // The system may expose both the hung source and its replacement.
        // Preserve the replacement when the original has no Dock entry.
        const HWND original = FindOriginalWindowForGhost(window);
        return !original || !IsDockTaskWindow(original);
    }
    using namespace snowdesktop;
    if (!runtime_modules::Allowed(runtime_modules::Module::Taskbar) || !IsDockTaskWindow(window, true))
        return false;

    DWORD cloak = 0;
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak))) ||
        !cloak || (cloak & ~(DWM_CLOAKED_APP | DWM_CLOAKED_INHERITED))) return false;

    using thumbnail_toolbar::Capture;
    const auto source = Capture(window);
    const auto shell = Capture(FindWindowW(L"Shell_TrayWnd", nullptr));
    if (!source.processCreation || !shell.processCreation) return false;
    const auto stamp = [](const thumbnail_toolbar::Target& target) {
        return std::to_wstring(target.window) + L":" + std::to_wstring(target.process) +
            L":" + std::to_wstring(target.thread) + L":" + std::to_wstring(target.processCreation);
    };
    const auto version = stamp(source) + L":" + stamp(shell);
    const auto request = dockTaskbarMembership_.ReadOrSubmit(window, version,
        [this, window, source, shell, version](std::uint64_t ticket) {
            shellVisualWork_.Submit(L"dock-taskbar-member:" + version + L":" + std::to_wstring(ticket),
                [source, shell] { return thumbnail_toolbar::QueryTaskbarMembership(shell, source); },
                [this, window, source, shell, ticket](std::optional<bool> listed) {
                    if (Capture(window) != source || Capture(FindWindowW(L"Shell_TrayWnd", nullptr)) != shell)
                        return;
                    const auto changed = dockTaskbarMembership_.PublishWithLifetimeChanged(
                        window, ticket, listed.value_or(false), listed ? std::chrono::seconds(2) : std::chrono::seconds(5));
                    if (changed.value_or(false))
                    {
                        dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
                        RefreshDockWindowPreviewItems();
                    }
                }, hwnd_, kBackgroundShellReadyMessage);
        });
    return request.sameSourceVersion && request.value.value_or(false);
}

std::wstring DesktopApp::GetDockWindowAppUserModelIdAsync(HWND window, bool* pending)
{
    if (pending) *pending = false;
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &process);
    if (!process || !thread) return {};
    const auto version = std::to_wstring(process) + L":" + std::to_wstring(thread);
    const auto request = dockWindowAppIds_.ReadOrSubmit(window, version,
        [this, window, process, thread, version](std::uint64_t ticket) {
            shellVisualWork_.Submit(L"window-appid:" + std::to_wstring(reinterpret_cast<UINT_PTR>(window)) +
            L":" + version + L":" + std::to_wstring(ticket), [window, process, thread] {
                DWORD current = 0;
                const DWORD currentThread = GetWindowThreadProcessId(window, &current);
                return current == process && currentThread == thread
                    ? QueryDockWindowAppUserModelId(window) : std::wstring{};
            }, [this, window, process, thread, ticket](std::wstring id) {
                DWORD current = 0;
                const DWORD currentThread = GetWindowThreadProcessId(window, &current);
                if (current != process || currentThread != thread) return;
                const bool firstCompletion = !dockWindowAppIds_.PeekValue(
                    window, std::to_wstring(process) + L":" + std::to_wstring(thread)).has_value();
                const auto lifetime = id.empty() ? std::chrono::seconds(5)
                    : std::chrono::seconds(30);
                const auto changed = dockWindowAppIds_.PublishWithLifetimeChanged(
                    window, ticket, std::move(id), lifetime);
                // Identical completions must not invalidate the ten-second
                // fallback clock and form an enumerate/query/enumerate loop.
                if (changed && (*changed || firstCompletion)) dockRunningWindowsRefreshTick_ = 0;
            }, hwnd_, kBackgroundShellReadyMessage);
        });
    if (pending) *pending = !request.sameSourceVersion && !request.fresh;
    return request.sameSourceVersion ? request.value.value_or(L"") : std::wstring{};
}

bool DesktopApp::AdvanceDockRunningAnimations(double nowMilliseconds)
{
    snowdesktop::performance::Scope performanceScope("dock", "running.animation");
    // Item wrappers may also be retained between button down and the drag
    // threshold. Rebuilding animated slots in that interval invalidates them.
    if (mouseDown_ || snowdesktop::drag_input_rules::ShouldDeferModelReload(
            dragSession_.HasContext(), dragDropController_.IsTransportActive()))
        return true;

    RECT desktopDirty{};
    bool hasDesktopDock = false;
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get());
            dock && !IsDockHostedByPersistentHost(dock))
        {
            hasDesktopDock = true;
            RECT bounds = snowdesktop::floating_dock_rules::ExpandHostForTitleLayer(
                dock->GetAnimationVisualBounds(), dock->Position());
            UnionRect(&desktopDirty, &desktopDirty, &bounds);
        }
    const auto windowMotion = generalSettings_.dockEnabled &&
        !dockSettings_.minimizeWindowsIntoApplicationIcon && dockWindowTransition_
        ? dockWindowTransition_->GetThumbnailMotion(nowMilliseconds) : std::nullopt;
    const bool restoring = windowMotion && windowMotion->direction == DockWindowTransitionDirection::Restore;
    const HWND movingWindow = windowMotion ? windowMotion->window : nullptr;
    const auto tracksWindow = [movingWindow](const auto& state) {
        return state.window == movingWindow || std::ranges::find(state.trackedWindows, movingWindow) !=
            state.trackedWindows.end();
    };
    bool changed = false;
    if (movingWindow && !restoring &&
        std::ranges::none_of(dockUnpinnedRunningApps_, [movingWindow](const auto& app) {
            return app.minimizedThumbnail && app.window == movingWindow;
        }))
    {
        // Full Shell discovery is deferred until after the window animation.
        // Start only this tracked card, using its existing thumbnail and icon.
        if (auto thumbnail = dockWindowThumbnails_.Find(movingWindow))
        {
            DockRunningAppInfo card;
            card.minimizedThumbnail = std::move(thumbnail);
            card.window = movingWindow;
            card.minimized = true;
            card.identityKey = snowdesktop::dock_window_thumbnail::WindowIdentity::Capture(movingWindow).Key();
            card.trackedWindows.push_back(movingWindow);
            card.windowMonitors.emplace_back(movingWindow, MonitorFromWindow(movingWindow, MONITOR_DEFAULTTONEAREST));
            wchar_t title[512]{};
            GetWindowTextW(movingWindow, title, static_cast<int>(std::size(title)));
            card.title = title;
            const auto group = std::ranges::find_if(dockUnpinnedRunningApps_, [&](const auto& app) {
                return !app.minimizedThumbnail && tracksWindow(app);
            });
            HBITMAP icon = nullptr;
            if (group != dockUnpinnedRunningApps_.end())
            {
                card.executablePath = group->executablePath;
                card.appUserModelId = group->appUserModelId;
                card.ancestorExecutablePaths = group->ancestorExecutablePaths;
                card.iconBitmapSize = group->iconBitmapSize;
                icon = group->iconBitmap;
            }
            else
            {
                for (const auto& entry : dockEntries_)
                {
                    if (entry.type != DockEntryType::DesktopItem) continue;
                    const size_t index = FindItemIndexByKey(entry.reference);
                    if (index >= items_.size()) continue;
                    const auto state = dockRunningWindows_.find(DockItemWindowKey(items_[index]));
                    if (state == dockRunningWindows_.end() || !tracksWindow(state->second)) continue;
                    icon = items_[index].iconBitmap;
                    if (icon)
                    {
                        BITMAP bitmap{};
                        if (GetObjectW(icon, sizeof(bitmap), &bitmap))
                            card.iconBitmapSize = {bitmap.bmWidth, bitmap.bmHeight};
                    }
                    break;
                }
            }
            if (icon) card.iconBitmap = static_cast<HBITMAP>(CopyImage(icon, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
            dockUnpinnedRunningApps_.push_back(std::move(card));
            changed = true;
        }
    }

    bool keep = windowMotion.has_value();
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
        {
            changed |= dock->IsEntryRemovalAnimating();
            keep |= dock->AdvanceEntryRemovalAnimation(nowMilliseconds);
        }
    const bool animationsEnabled = snowdesktop::animation::RuntimeAnimationsEnabled();
    for (auto& app : dockUnpinnedRunningApps_)
    {
        const float previousAmount = app.presence.Amount();
        if (movingWindow && app.minimizedThumbnail && app.window == movingWindow)
        {
            if (!app.thumbnailMotion || app.thumbnailMotion->restoring != restoring)
                app.thumbnailMotion = DockRunningAppInfo::ThumbnailMotion{
                    restoring, app.presence.Amount()};
            const auto smooth = [](double progress) {
                const auto t = static_cast<float>(std::clamp(progress, 0.0, 1.0));
                return t * t * (3.0f - 2.0f * t);
            };
            const float target = restoring ? 0.0f : 1.0f;
            const double progress = windowMotion->progress;
            // Make room before landing, and finish collapsing with the
            // restored window. The thumbnail picture and card scale together.
            const float amount = std::lerp(app.thumbnailMotion->fromAmount, target,
                smooth(restoring ? progress : progress / 0.82));
            // The helper can clear its clock before the host receives its
            // inactive status. Keep the already displayed size on that tick.
            app.presence.SetTransitionAmount(restoring ? std::min(previousAmount, amount)
                                                       : std::max(previousAmount, amount));
        }
        else if (app.thumbnailMotion)
        {
            const bool minimized = generalSettings_.dockEnabled &&
                !dockSettings_.minimizeWindowsIntoApplicationIcon && IsIconic(app.window);
            app.presence.SetVisible(minimized, nowMilliseconds, animationsEnabled,
                snowdesktop::animation::RuntimeDurationScale());
            app.thumbnailMotion.reset();
            changed = true;
            dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
        }
        else if (animationsEnabled)
            app.presence.Advance(nowMilliseconds);
        else
            app.presence.SetVisible(app.presence.Visible(), nowMilliseconds, false);
        keep |= app.presence.IsAnimating();
        changed |= previousAmount != app.presence.Amount() || app.presence.IsHidden();
        if (app.presence.IsHidden() && app.iconBitmap)
        {
            EraseD2DIconCacheForBitmap(app.iconBitmap);
            DeleteObject(app.iconBitmap);
            app.iconBitmap = nullptr;
        }
    }
    std::erase_if(dockUnpinnedRunningApps_, [](const auto& app) { return app.presence.IsHidden(); });
    if (!changed) return keep;
    InvalidateDockContainers();
    // Persistent hosts reconcile their own glass. Only a desktop-owned Dock
    // can change the desktop backdrop geometry during the running animation.
    InvalidateDragStaticScene(hasDesktopDock);
    for (const auto& container : containers_)
        if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
        {
            if (IsDockHostedByPersistentHost(dock))
                RequestDockAnimationPresentation(*dock);
            else
            {
                RECT bounds = snowdesktop::floating_dock_rules::ExpandHostForTitleLayer(
                    dock->GetAnimationVisualBounds(), dock->Position());
                UnionRect(&desktopDirty, &desktopDirty, &bounds);
            }
        }
    if (!IsRectEmpty(&desktopDirty) && hwnd_ && IsWindow(hwnd_))
    {
        InflateRect(&desktopDirty, 4, 4);
        RequestDesktopDockAnimationPresentation(desktopDirty);
    }
    return keep;
}
