#include "app/widgets/native_widget_layer.h"
#include "app/app.h"
#include "common/l10n.h"
#include "dock/dock_settings_rules.h"
#include "platform/runtime_module_policy.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "desktop/window_edge_reveal.h"
#include "shell/native_start_menu.h"
#include "theme/taskbar_appearance.h"
#include "dock/dock_external_minimize.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_minimize_target_policy.h"
#include "dock/dock_task_window_actions.h"
#include "taskbar_dynamic/search_visibility_detector.h"
#include "dock/dock_settings.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "app/dock/persistent_dock_host.h"
#include "platform/taskbar_monitor.h"
#include "taskbar_hook/taskbar_native.h"
#include "diagnostics/performance_trace.h"
#include "shell/win_key_start_tap.h"
#include <dwmapi.h>
#include <sstream>
#include <string_view>

// Dock foreground monitoring and Windows taskbar appearance integration.

void DesktopApp::PrepareDockWindowMinimize(HWND window, const wchar_t* origin, DWORD deadline)
{
    if (generalSettings_.dockEnabled && !dockSettings_.minimizeWindowsIntoApplicationIcon)
        dockWindowThumbnails_.PrepareMinimize(window, hwnd_, kBackgroundShellReadyMessage);
    if (snowdesktop::dock_minimize::UsesNativeTransition(window)) return;
    snowdesktop::performance::Scope trace("dock.transition", "minimize.taskbar");
    snowdesktop::dock_taskbar_diagnostics::Begin(window, origin);
    if ((snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize)) && ShouldProtectAutoHideTaskbar(dockSettings_, generalSettings_.dockEnabled,
            IsSystemTaskbarAutoHideEnabled()))
    {
        // CBT is already waiting. Use the published taskbar configuration
        // maintained by the normal observation path instead of scanning here.
        if (!deadline) RefreshSystemTaskbarAppearance(false);
        if (!BeginSystemTaskbarMinimizeProtection(window, false, deadline))
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, L"[TaskbarMinimizeProtection] not all taskbars acknowledged temporary cloaking",
                DiagnosticLogLevel::Warning);
    }
    snowdesktop::dock_taskbar_diagnostics::Record(L"minimize-taskbar-protection-submitted", window);
}

void DesktopApp::StartDockForegroundMonitor()
{
    if (!dockShellHookWindow_)
    {
        dockShellHookMessage_ = RegisterWindowMessageW(L"SHELLHOOK");
        const HWND target = controlHwnd_ && IsWindow(controlHwnd_)
            ? controlHwnd_ : hwnd_;
        if (dockShellHookMessage_ && target && RegisterShellHookWindow(target))
            dockShellHookWindow_ = target;
        else
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, L"Dock attention Shell hook registration failed", DiagnosticLogLevel::Warning);
    }
    dockForegroundNotificationWindow_.store(
        controlHwnd_ && IsWindow(controlHwnd_)
            ? controlHwnd_ : hwnd_);
    if (dockForegroundEventHook_) return;
    const HWND foreground = GetForegroundWindow();
    dockForegroundWindow_.store(foreground);
    dockPreviousForegroundWindow_.store(nullptr);
    dockForegroundChangedTick_.store(GetTickCount());
    dockSystemMinimizeStartedTick_.store(0);
    systemShowDesktopLayerGuardActive_ = false;
    systemShowDesktopLastProtectedForegroundTick_ = 0;
    // A monitor restart must not leave the bar or native widgets in a stale
    // protected band.
    if (nativeWidgets_) nativeWidgets_->EndShowDesktopProtection();
    if (statusBar_) statusBar_->SetSystemShowDesktopActive(false);
    dockForegroundEventHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND, nullptr, &DesktopApp::DockForegroundWinEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);

    const auto addHook = [this](DWORD first, DWORD last) {
        if (HWINEVENTHOOK hook = SetWinEventHook(first, last, nullptr,
            &DesktopApp::DockForegroundWinEventProc, 0, 0,
            WINEVENT_OUTOFCONTEXT))
            systemTaskbarWindowEventHooks_.push_back(hook);
    };
    addHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    addHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER);
    addHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);
    addHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE);
#ifdef EVENT_OBJECT_CLOAKED
    addHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
#endif
    RestartSystemTaskbarShellVisibilityDetectors();
    windowObservationRevision_.fetch_add(1,
        std::memory_order_relaxed);
    dockWindowListChangedTick_.fetch_add(
        1, std::memory_order_relaxed);
}

void DesktopApp::RestartSystemTaskbarShellVisibilityDetectors()
{
    taskbarAppVisibility_.Reset();
    taskbarAppVisibilityAttempted_ = false;
    taskbarSearchVisibility_.reset();
    taskbarSearchVisibility_ = std::make_unique<SearchVisibilityDetector>([] {
        windowObservationRevision_.fetch_add(1,
            std::memory_order_relaxed);
    });
}

void DesktopApp::StopDockForegroundMonitor()
{
    if (dockStartMenu_) dockStartMenu_->Cancel();
    if (dockShellHookWindow_)
        DeregisterShellHookWindow(dockShellHookWindow_);
    dockShellHookWindow_ = nullptr;
    dockShellHookMessage_ = 0;
    // Desktop/Explorer recovery also stops this monitor. Preserve pending
    // requests across that rebind; the normal refresh prunes expired windows.
    dockExternalMinimize_.reset();
    snowdesktop::dock_taskbar_diagnostics::Stop();
    dockForegroundNotificationWindow_.store(nullptr);
    if (dockForegroundEventHook_)
    {
        UnhookWinEvent(dockForegroundEventHook_);
        dockForegroundEventHook_ = nullptr;
    }
    for (HWINEVENTHOOK hook : systemTaskbarWindowEventHooks_)
        if (hook) UnhookWinEvent(hook);
    systemTaskbarWindowEventHooks_.clear();
    dockForegroundWindow_.store(nullptr);
    dockPreviousForegroundWindow_.store(nullptr);
    dockForegroundChangedTick_.store(0);
    dockSystemMinimizeStartedTick_.store(0);
    systemShowDesktopLayerGuardActive_ = false;
    systemShowDesktopLastProtectedForegroundTick_ = 0;
    // The bar and native widgets outlive this monitor across Explorer/topology
    // recovery; drop their protection instead of leaving a stale TOPMOST guard.
    if (nativeWidgets_) nativeWidgets_->EndShowDesktopProtection();
    if (statusBar_) statusBar_->SetSystemShowDesktopActive(false);
    windowObservationRevision_.store(0);
    dockWindowListChangedTick_.store(0);
    observedWindowRevision_ = 0;
    windowObservationTick_ = 0;
    resizeObservationDeferredSince_.reset();
    taskbarObservedShellRevision_ = 0;
    {
        std::scoped_lock lock(
            windowPlacementMutex_);
        observedWindowPlacements_.clear();
    }
    dockRunningWindowsForegroundTick_ = 0;
    desktopHoverForegroundObservedTick_ = 0;
    dockRunningWindowsStateTick_ = 0;
    dockRunningWindowsRefreshTick_ = 0;
    observedMonitorWindows_.clear();
    ++monitorSceneRevision_;
    UpdateDesktopWidgetCoverage({});
    systemTaskbarWindows_.clear();
    taskbarAppVisibility_.Reset();
    taskbarAppVisibilityAttempted_ = false;
    taskbarSearchVisibility_.reset();
}

bool DesktopApp::IsShellDesktopForegroundWindow(HWND window) const
{
    if (!window || !IsWindow(window))
        return false;
    if (window == desktopWindows_.progman ||
        window == desktopWindows_.host)
        return true;

    wchar_t className[96]{};
    GetClassNameW(window, className,
        static_cast<int>(std::size(className)));
    return _wcsicmp(className, L"Progman") == 0 ||
        _wcsicmp(className, L"WorkerW") == 0;
}

void DesktopApp::HandleDockForegroundInteractionChanged(HWND window, DWORD eventTime)
{
    if (nativeWidgets_)
    {
        if (window && IsShellDesktopForegroundWindow(window)) nativeWidgets_->SyncDesktopOrder();
        else if (window && !IsClassicSystemTaskbar())
            nativeWidgets_->ReleaseShowDesktopTransitionProtection();
        nativeWidgets_->CheckOrder();
    }
    if (!dockActivationIntent_.expired() && window && window == GetForegroundWindow())
        ObserveDockActivationSelection(window, eventTime, false);
    if (window)
        snowdesktop::diagnostics::window_order::ObserveForeground(
            uiAnimationScheduler_, statusBar_.get(), window, eventTime);
    RefreshGameMode();
    DismissTouchPopupsOnExternalActivation(window, eventTime);
    if (window && statusBar_) statusBar_->ObserveForeground(window, eventTime);
    ClearSelectionForExternalWindow(GetForegroundWindow());
    ReconcileDesktopHoverState();
    const bool showDesktopWasActive = systemShowDesktopLayerGuardActive_;
    UpdateSystemShowDesktopLayerGuard();
    if (IsShellDesktopForegroundWindow(window))
    {
        // Explorer can raise its desktop view without changing our parent.
        // Recheck the pointer surface after the Shell's foreground settles.
        uiAnimationScheduler_.ScheduleOnce(64, [this](snowdesktop::UiScheduleToken) {
            if (IsShellDesktopForegroundWindow(GetForegroundWindow()))
                WatchDesktopHost();
        });
    }
    else if (window && (showDesktopWasActive || snowdesktop::dock_minimize::CurrentShowDesktopAction(controlHwnd_)))
    {
        // Repair the pointer target as soon as the restored window takes
        // foreground. The delayed check covers subsequent Shell rearranging.
        if (window == GetForegroundWindow()) WatchDesktopHost();
        uiAnimationScheduler_.ScheduleOnce(200, [this](snowdesktop::UiScheduleToken) { WatchDesktopHost(); });
    }
    RefreshDockForegroundState();
    ScheduleReservedLayerCheck();

    namespace minimize = snowdesktop::dock_minimize;
    const DWORD desktopAction = minimize::CurrentShowDesktopAction(controlHwnd_);
    if (!windowEdgeReveal_ || (!desktopAction && !windowEdgeReveal_->HasRestorableWindows()) ||
        !window || window != GetForegroundWindow()) return;
    const HWND task = GetAncestor(window, GA_ROOTOWNER);
    if (!IsDockTaskWindow(task) || IsIconic(task)) return;

    namespace wire = snowdesktop::window_support::protocol;
    const auto clear = [this, window, identity = wire::Capture(task), desktopAction](snowdesktop::UiScheduleToken) {
        if (!windowEdgeReveal_ || exitRequested_ || window != GetForegroundWindow() || !wire::Current(identity)) return;
        const DWORD current = minimize::CurrentShowDesktopAction(controlHwnd_);
        if ((current && current != desktopAction) || IsIconic(wire::Window(identity)) ||
            !IsDockTaskWindow(wire::Window(identity))) return;
        if (!windowEdgeReveal_->ClearPendingRestore(desktopAction)) return;
        if (generalSettings_.dockEnabled) InvalidateDockRects();
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
            L"Show Desktop: pending restore cleared by foreground application", DiagnosticLogLevel::Debug);
    };
    // Explorer can briefly foreground the next member while minimizing the
    // group. A surviving application foreground ends the pending restore state.
    if (desktopAction) uiAnimationScheduler_.ScheduleOnce(120, clear);
    else clear(0);
}

void DesktopApp::UpdateSystemShowDesktopLayerGuard(bool preparingClassicDesktop)
{
    using GuardAction = snowdesktop::floating_dock_rules::
        SystemShowDesktopLayerGuardAction;
    using Foreground = snowdesktop::floating_dock_rules::
        SystemShowDesktopForeground;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG evidenceTick = dockSystemMinimizeStartedTick_.load();
    // Also called by the periodic guard timer: sample Windows directly so a
    // missed/delayed WinEvent cannot keep a stale desktop foreground alive.
    const HWND foreground = GetForegroundWindow();
    Foreground foregroundKind = Foreground::Unavailable;
    if (foreground && IsWindow(foreground) &&
        IsWindowVisible(foreground) && !IsIconic(foreground))
    {
        if (IsShellDesktopForegroundWindow(foreground))
            foregroundKind = Foreground::ShellDesktop;
        else if (IsDesktopInteractionSurfaceWindow(foreground) ||
            foreground == floatingDockInputHwnd_ ||
            foreground == snowdesktop::modern_menu::ActiveRootWindow() ||
            (shellPopupMenuLayerDepth_ > 0 &&
                foreground == shellPopupTrackerOwnerHwnd_.load()))
            foregroundKind = Foreground::DesktopSurface;
        else
            foregroundKind = Foreground::Application;
    }
    // The synchronous Show Desktop request precedes Explorer raising WorkerW.
    // The renderer or its keyboard proxy can still own focus, or the worker
    // can already be hidden. Only this request can start protection early.
    if (preparingClassicDesktop && foreground &&
        (foreground == hwnd_ || foreground == inputHwnd_ ||
            foreground == GetAncestor(hwnd_, GA_ROOT) ||
            IsShellDesktopForegroundWindow(foreground)))
        foregroundKind = Foreground::ShellDesktop;
    if (foregroundKind == Foreground::ShellDesktop ||
        foregroundKind == Foreground::DesktopSurface)
        systemShowDesktopLastProtectedForegroundTick_ = now;
    // One Shell transition protects every presented surface: the Dock layer,
    // native desktop widgets and an independent status bar that Explorer would
    // otherwise take with the other top-level windows.
    const bool statusBarPresentation =
        statusBar_ && statusBar_->HasIndependentPresentation();
    const bool nativeWidgetPresentation =
        IsClassicSystemTaskbar() && nativeWidgets_ && nativeWidgets_->HasPresentedWindows();
    const bool protectedSurface =
        (generalSettings_.dockEnabled && floatingDockHostActive_) ||
        statusBarPresentation || nativeWidgetPresentation;
    GuardAction action =
        snowdesktop::floating_dock_rules::
            ResolveSystemShowDesktopLayerGuardAction(
                systemShowDesktopLayerGuardActive_,
                protectedSurface,
                foregroundKind,
                evidenceTick,
                now,
                systemShowDesktopLastProtectedForegroundTick_);
    const HWND receiver = controlHwnd_ && IsWindow(controlHwnd_) ? controlHwnd_ : hwnd_;
    // A confirmed preparation is stronger than the age of the minimize
    // notification. If the UI thread was busy past the deadline, transfer
    // only the same pending action and only to the actual Shell foreground.
    if (action == GuardAction::None && !systemShowDesktopLayerGuardActive_ &&
        !preparingClassicDesktop && foregroundKind == Foreground::ShellDesktop &&
        generalSettings_.dockEnabled && floatingDockHostActive_ && evidenceTick)
    {
        const HANDLE marker = GetPropW(receiver, snowdesktop::dock_minimize::kShowDesktopActionProperty);
        if (marker && std::ranges::any_of(persistentDockHosts_, [marker](const auto& host) {
                return host && host->active && ULongToHandle(host->preparingShowDesktopAction) == marker;
            }))
            action = GuardAction::Start;
    }
    if (action == GuardAction::None)
    {
        if (!systemShowDesktopLayerGuardActive_ && nativeWidgets_)
            nativeWidgets_->ReconcileShowDesktopProtection(
                snowdesktop::dock_minimize::CurrentShowDesktopAction(receiver));
        return;
    }
    // Once an application owns the foreground, the transition images can
    // finish independently. They must not prolong the Dock's topmost guard.
    systemShowDesktopLayerGuardActive_ =
        action == GuardAction::Start;
    if (action == GuardAction::Stop)
    {
        systemShowDesktopLastProtectedForegroundTick_ = 0;
        // Returning to the desktop after an application switch must require
        // new minimize evidence, not reuse the start that owned this guard.
        ULONGLONG consumedEvidence = evidenceTick;
        dockSystemMinimizeStartedTick_.compare_exchange_strong(
            consumedEvidence, 0);
    }
    if (nativeWidgets_)
    {
        if (action == GuardAction::Start)
        {
            // Only the classic taskbar needs the widget topmost handoff.
            // Windows 11 can keep the desktop foreground while an application
            // is restored, which would strand widgets above application windows.
            // The synchronous preparation owns this handoff until it has
            // aligned the outgoing images, including any helper windows.
            if (IsClassicSystemTaskbar() && !preparingClassicDesktop)
                nativeWidgets_->BeginShowDesktopProtection(
                    snowdesktop::dock_minimize::CurrentShowDesktopAction(receiver));
        }
        else if (action == GuardAction::Stop)
            nativeWidgets_->EndShowDesktopProtection();
    }
    wchar_t guardTrace[256]{};
    swprintf_s(guardTrace,
        L"System Show Desktop layer guard %ls foreground=%p "
        L"foregroundKind=%d evidenceTick=%llu now=%llu",
        systemShowDesktopLayerGuardActive_ ? L"started" : L"completed",
        static_cast<void*>(foreground),
        static_cast<int>(foregroundKind),
        evidenceTick, now);
    snowdesktop::dock_taskbar_diagnostics::Record(
        guardTrace, foreground);
    ApplyFloatingDockLayerPolicy();
    if (statusBar_)
        statusBar_->SetSystemShowDesktopActive(
            systemShowDesktopLayerGuardActive_);
    // The guard timer can detect Show Desktop without the taskbar hook or
    // a foreground notification. Coalesce with either when they did arrive.
    if (action == GuardAction::Start) ScheduleReservedLayerCheck();
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, guardTrace);
}

namespace
{
bool AppearanceRequiresTaskbarHook(const DockSettings& settings)
{
    const auto ruleNeedsHook = [](const SystemTaskbarDynamicRule& rule) {
        return rule.enabled &&
            rule.themeMode != SystemTaskbarThemeMode::Native;
    };
    return settings.systemTaskbarBackdropEnabled ||
        ruleNeedsHook(settings.systemTaskbarVisibleWindow) ||
        ruleNeedsHook(settings.systemTaskbarMaximizedWindow) ||
        ruleNeedsHook(settings.systemTaskbarShellUi);
}
}

bool DesktopApp::IsSystemTaskbarHookRequired(const DockSettings& settings) const
{
    namespace modules = snowdesktop::runtime_modules;
    return modules::Allowed(modules::Module::Taskbar) &&
        (ShouldSuppressSystemTaskbar(settings, generalSettings_.dockEnabled) ||
         AppearanceRequiresTaskbarHook(settings) ||
         (modules::Allowed(modules::Module::StartMenu) &&
          snowdesktop::dock_settings_rules::ProtectDockStart(generalSettings_.dockEnabled,
             settings.startMenuKeepTaskbarHidden, settings.systemTaskbarAutoHide || settings.suppressSystemTaskbar)) ||
         (modules::Allowed(modules::Module::WindowMinimize) &&
          ShouldProtectAutoHideTaskbar(settings, generalSettings_.dockEnabled, settings.systemTaskbarAutoHide)));
}

PersonalizationSettings DesktopApp::ResolveSystemTaskbarDynamicAppearance(
    const SystemTaskbarDynamicRule& rule) const
{
    return snowdesktop::ResolveTaskbarRuleAppearance(rule, CurrentPersonalization());
}

bool IsSystemTaskbarShellUiWindow(HWND window)
{
    if (!window) return false;
    wchar_t className[96]{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    if (_wcsicmp(className, L"ControlCenterWindow") == 0 ||
        _wcsicmp(className, L"WindowsDashboard") == 0)
        return true;

    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (!processId) return false;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
        processId);
    if (!process) return false;
    wchar_t path[MAX_PATH]{};
    DWORD pathLength = static_cast<DWORD>(std::size(path));
    const bool queried = QueryFullProcessImageNameW(process, 0, path,
        &pathLength) != FALSE;
    CloseHandle(process);
    if (!queried) return false;

    const wchar_t* fileName = wcsrchr(path, L'\\');
    fileName = fileName ? fileName + 1 : path;
    return _wcsicmp(fileName, L"SearchHost.exe") == 0 ||
        _wcsicmp(fileName, L"SearchApp.exe") == 0 ||
        _wcsicmp(fileName, L"WidgetBoard.exe") == 0 ||
        (_wcsicmp(fileName, L"ShellExperienceHost.exe") == 0 &&
            _wcsicmp(className, L"Windows.UI.Core.CoreWindow") == 0);
}

bool DesktopApp::RefreshSystemTaskbarShellUiState()
{
    const bool previousShellUiActive = systemTaskbarShellUiActive_;
    const HMONITOR previousShellUiMonitor = systemTaskbarShellUiMonitor_;
    {
        snowdesktop::performance::Scope shellTrace("shared.taskbar", "scan.shell_ui");
        bool launcherVisible = false;
        if (!taskbarAppVisibilityAttempted_)
        {
            taskbarAppVisibilityAttempted_ = true;
            CoCreateInstance(CLSID_AppVisibility, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&taskbarAppVisibility_));
        }
        if (taskbarAppVisibility_)
        {
            BOOL visible = FALSE;
            if (SUCCEEDED(taskbarAppVisibility_->IsLauncherVisible(&visible)))
                launcherVisible = visible != FALSE;
        }

        const HWND foreground = GetForegroundWindow();
        // ShellViewCoordinator is the preferred event source. On newer Windows
        // 11 builds it may keep reporting Hidden for Search and the system
        // sidebars, so retain their foreground identities as a narrow fallback.
        const bool shellViewVisible =
            (taskbarSearchVisibility_ &&
                taskbarSearchVisibility_->IsVisible()) ||
            IsSystemTaskbarShellUiWindow(foreground);
        // A Dock-origin Start session owns its taskbar guard. Do not cache Start
        // as a reason to unhide the bar immediately after that guard is released.
        systemTaskbarShellUiActive_ = snowdesktop::dock_settings_rules::ShellPanelVisibility(
            launcherVisible, IsDockStartMenuActive(), shellViewVisible);
        systemTaskbarShellUiMonitor_ = systemTaskbarShellUiActive_
            ? MonitorFromWindow(foreground, MONITOR_DEFAULTTOPRIMARY)
            : nullptr;
    }
    return previousShellUiActive != systemTaskbarShellUiActive_ ||
        previousShellUiMonitor != systemTaskbarShellUiMonitor_;
}

namespace
{
struct TaskbarRecoveryLog
{
    std::wstring_view reason;
    HWND primary = nullptr;
    ULONGLONG nextDetail = 0;

    bool Changed(std::wstring_view current, HWND window, bool failure)
    {
        const auto now = GetTickCount64();
        if (reason == current && primary == window && (!failure || now < nextDetail)) return false;
        reason = current;
        primary = window;
        nextDetail = now + 30000;
        return true;
    }
};

const wchar_t* AutoHideEvidenceName(HWND window)
{
    using namespace snowdesktop::taskbar_hook::native;
    switch (static_cast<AutoHideEvidence>(reinterpret_cast<UINT_PTR>(GetPropW(window, kAutoHideEvidenceProperty))))
    {
    case AutoHideEvidence::Disabled: return L"disabled";
    case AutoHideEvidence::InvalidGeometry: return L"invalid-geometry";
    case AutoHideEvidence::Hidden: return L"observed-hide";
    case AutoHideEvidence::FreeEdge: return L"free-edge";
    case AutoHideEvidence::Registered: return L"registered";
    case AutoHideEvidence::NoOwner: return L"no-owner-or-error";
    case AutoHideEvidence::OtherOwner: return L"other-owner";
    case AutoHideEvidence::MonitorChanged: return L"monitor-changed";
    case AutoHideEvidence::HostReserved: return L"host-reserved";
    default: return L"unknown";
    }
}

void LogTaskbarTarget(const SystemTaskbarTargetAppearance& target)
{
    using namespace snowdesktop::taskbar_hook::native;
    const HWND window = target.taskbar;
    RECT rect{};
    MONITORINFO info{sizeof(info)};
    const auto monitor = snowdesktop::taskbar_monitor::ResolveTaskbar(window, target.monitor);
    const bool valid = GetWindowRect(window, &rect) && GetMonitorInfoW(monitor, &info);
    DWORD cloak = 0;
    const bool cloakKnown = SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak)));
    std::wostringstream line;
    line << L"TaskbarRecoveryTarget hwnd=" << reinterpret_cast<UINT_PTR>(window)
         << L" expectedMonitor=" << reinterpret_cast<UINT_PTR>(target.monitor)
         << L" monitor=" << reinterpret_cast<UINT_PTR>(monitor)
         << L" requested=" << target.suppressTaskbar
         << L" readiness=" << static_cast<UINT_PTR>(ReadAutoHideState(window))
         << L" attached=" << (GetPropW(window, kAttachedProperty) != nullptr)
         << L" panel=" << target.shellPanelVisible << L" evidence=" << AutoHideEvidenceName(window)
         << L" cloak=" << (cloakKnown ? static_cast<LONG>(cloak) : -1) << L" geometry=" << valid;
    if (valid)
    {
        const auto bounds = [&line](const RECT& r) {
            line << r.left << L',' << r.top << L',' << r.right << L',' << r.bottom;
        };
        line << L" rect="; bounds(rect);
        line << L" screen="; bounds(info.rcMonitor);
        line << L" work="; bounds(info.rcWork);
    }
    WriteDiagnosticLogEntry(line.str().c_str(), DiagnosticLogLevel::Info);
}
}

bool DesktopApp::RefreshSystemTaskbarAppearance(
    bool forceWindowScan, bool skipUnchangedWindowState, bool observedThisTick)
{
    snowdesktop::performance::Scope trace("shared.taskbar", "refresh");
    if (exitRequested_) return false;
    // Throttle deferred attempts too. Foreground-only updates must neither
    // trigger a Shell retry nor postpone the next one-second control pass.
    if (!skipUnchangedWindowState) systemTaskbarBackdropRefreshTick_ = GetTickCount();
    const auto [liveAutoHide, notify, disableFailed] = skipUnchangedWindowState
        ? SystemTaskbarAutoHideSample{}
        : ReconcileSystemTaskbarAutoHide(dockSettings_.systemTaskbarAutoHide || dockSettings_.suppressSystemTaskbar);
    // Keep protection installed while the selected mode is being repaired.
    const bool autoHide = dockSettings_.systemTaskbarAutoHide || liveAutoHide;
    if (notify)
        ShowBalloonNotification(_LW("settings.taskbar.autoHide.restoredTitle"),
            _LW("settings.taskbar.autoHide.restoredMessage"));
    if (disableFailed)
    {
        WriteDiagnosticLogEntry(L"TaskbarRecovery phase=disable-unconfirmed", DiagnosticLogLevel::Warning);
        ShowBalloonNotification(_LW("settings.nav.taskbar"), _LW("settings.taskbar.autoHide.disableFailed"));
    }
    {
        namespace modules = snowdesktop::runtime_modules;
        const bool protectWinKey = modules::Allowed(modules::Module::StartMenu) &&
            modules::Allowed(modules::Module::Taskbar) &&
            snowdesktop::dock_settings_rules::ProtectWinKeyStart(
                generalSettings_.dockEnabled,
                ShowDockWindowsButton(dockSettings_),
                dockSettings_.startMenuKeepTaskbarHidden,
                dockSettings_.startMenuKeepTaskbarHiddenOnWinKey,
                dockSettings_.suppressSystemTaskbar || autoHide,
                desktopPassthroughActive_);
        const HWND target = controlHwnd_ && IsWindow(controlHwnd_) ? controlHwnd_ : nullptr;
        snowdesktop::SyncWinKeyStartTap(target, protectWinKey);
    }
    const auto applyClassicSystemTheme = [this](bool enabled,
        const PersonalizationSettings& appearance) {
        if (!IsClassicSystemTaskbar()) return;
        const auto light = snowdesktop::dock_settings_rules::
            ResolveClassicTaskbarSystemLightTheme(
                dockSettings_.classicTaskbarSystemTheme, enabled, appearance.contentTheme);
        if (light && IsWindowsSystemLightThemeEnabled() != *light)
            (void)RequestWindowsSystemLightThemeEnabled(*light);
    };
    const bool appearanceRequired = AppearanceRequiresTaskbarHook(dockSettings_);
    const bool protectActivation = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) &&
        ((snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize) &&
            ShouldProtectAutoHideTaskbar(dockSettings_, generalSettings_.dockEnabled, autoHide)) ||
        (snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::StartMenu) &&
         snowdesktop::dock_settings_rules::ProtectDockStart(generalSettings_.dockEnabled,
            dockSettings_.startMenuKeepTaskbarHidden, autoHide || dockSettings_.suppressSystemTaskbar)));
    const bool suppressionRequested = ShouldSuppressSystemTaskbar(dockSettings_, generalSettings_.dockEnabled);
    const bool hookRequired = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) && (appearanceRequired || protectActivation || suppressionRequested);
    const bool dockScoped = suppressionRequested && !dockSettings_.suppressSystemTaskbarAllMonitors;
    // Only log a transition or a persistent problem. Diagnostics never
    // schedule another control pass or maintain a second copy of the targets.
    static thread_local TaskbarRecoveryLog recoveryLog;
    if (!hookRequired || !suppressionRequested) recoveryLog = {};
    const auto deferred = [&](const wchar_t* reason) {
        if (recoveryLog.Changed(reason, nullptr, true))
        {
            const auto message = std::wstring(L"TaskbarRecovery phase=deferred scope=dock reason=") + reason +
                L" areas=" + std::to_wstring(dockAreas_.size());
            WriteDiagnosticLogEntry(message.c_str(), DiagnosticLogLevel::Info);
        }
        return false;
    };
    // Desktop topology owns the debounce and both stability samples. Keep the
    // last publication until the committed pages and Dock windows agree.
    if (hookRequired && dockScoped)
    {
        if (desktopHostRecoveryInProgress_ || ExplorerRecoveryActive()) return deferred(L"explorer-recovery");
        if (displayTopologyWindowSyncPending_ || displayTopologySignature_.empty())
            return deferred(L"topology");
    }
    if (!hookRequired)
    {
        snowdesktop::performance::Value("shared.taskbar", "refresh.disabled", {}, 1);
        applyClassicSystemTheme(false, dockSettings_.systemTaskbarAppearance);
        ApplySystemTaskbarBackdrop(false, false,
            ResolveSystemTaskbarAppearance(dockSettings_));
        return true;
    }

    // WinEvents can arrive while enumerating windows. In a guard callback
    // consume the snapshot we just took and leave newer revisions pending.
    const bool pendingWindowChange = windowObservationRevision_.load() != observedWindowRevision_;
    if (forceWindowScan || windowObservationTick_ == 0 || (pendingWindowChange && !observedThisTick))
        RefreshWindowObservations();
    else if (pendingWindowChange)
        snowdesktop::performance::Value("shared.taskbar", "guard.scan_reused", {}, 1);
    bool shellChanged = false;
    if (forceWindowScan || taskbarObservedShellRevision_ != observedWindowRevision_)
    {
        shellChanged = RefreshSystemTaskbarShellUiState();
        taskbarObservedShellRevision_ = observedWindowRevision_;
    }
    if (skipUnchangedWindowState && !shellChanged &&
        taskbarAppliedMonitorSceneRevision_ == monitorSceneRevision_)
    {
        snowdesktop::performance::Value("shared.taskbar", "refresh.window_state_unchanged", {}, 1);
        return false;
    }

    const PersonalizationSettings defaultAppearance =
        ResolveSystemTaskbarAppearance(dockSettings_);
    std::vector<HMONITOR> dockMonitors;
    if (dockScoped)
    {
        // Verify that the Dock containers agree with the committed layout.
        for (const auto& container : containers_)
        {
            const auto* dock = dynamic_cast<DockContainer*>(container.get());
            if (!dock) continue;
            // SynchronizeDockContainerAreas binds these in the same order.
            // An incomplete rebuild must not remove or move a live target.
            if (dockMonitors.size() >= dockAreaTargets_.size()) return deferred(L"missing-area");
            const auto [monitor, pageIndex] = dockAreaTargets_[dockMonitors.size()];
            if (pageIndex >= gridPages_.size()) return deferred(L"missing-page");
            const auto& page = gridPages_[pageIndex];
            RECT bounds = page.bounds;
            OffsetRect(&bounds, virtualLeft_, virtualTop_);
            // Check the specific page captured at layout, including an
            // HMONITOR reused for another display after hot-plug.
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!monitor || monitor != dock->GetMonitor() || !GetMonitorInfoW(monitor, &info) ||
                !EqualRect(&bounds, &info.rcMonitor) || page.monitorId != info.szDevice ||
                page.isPrimary != ((info.dwFlags & MONITORINFOF_PRIMARY) != 0))
            {
                if (!skipUnchangedWindowState) ScheduleDisplayTopologyRefresh();
                return deferred(L"area-monitor");
            }
            dockMonitors.push_back(monitor);
        }
        if (dockMonitors.size() != dockAreas_.size()) return deferred(L"missing-container");
    }
    std::vector<SystemTaskbarTargetAppearance> targets;
    const bool settled = updatingDisplayTopology_ && !displayTopologyWindowSyncPending_ && forceWindowScan;
    const auto windows = FindSystemTaskbarWindows(systemTaskbarWindows_);
    systemTaskbarWindows_ = windows;
    targets.reserve(windows.size());
    for (HWND taskbar : windows)
    {
        const auto monitor = snowdesktop::taskbar_monitor::ResolveTaskbar(taskbar, nullptr, !skipUnchangedWindowState);
        const bool hasDock = monitor &&
            std::find(dockMonitors.begin(), dockMonitors.end(), monitor) != dockMonitors.end();
        const auto stateIt = observedMonitorWindows_.find(monitor);
        const snowdesktop::window_observation::MonitorState state =
            stateIt == observedMonitorWindows_.end()
            ? snowdesktop::window_observation::MonitorState{} : stateIt->second;

        const bool shellPanelVisible = snowdesktop::dock_settings_rules::
            ShouldRevealTaskbarForShellPanel(systemTaskbarTaskViewActive_,
                systemTaskbarShellUiActive_, monitor == systemTaskbarShellUiMonitor_) ||
            GetPropW(taskbar, snowdesktop::taskbar_hook::native::kContextMenuProperty) != nullptr;
        const SystemTaskbarDynamicRule* selectedRule = nullptr;
        if (dockSettings_.systemTaskbarShellUi.enabled && shellPanelVisible)
            selectedRule = &dockSettings_.systemTaskbarShellUi;
        else if (dockSettings_.systemTaskbarMaximizedWindow.enabled &&
            state.MaximizedOrFullscreen())
            selectedRule = &dockSettings_.systemTaskbarMaximizedWindow;
        else if (dockSettings_.systemTaskbarVisibleWindow.enabled &&
            state.visible)
            selectedRule = &dockSettings_.systemTaskbarVisibleWindow;

        SystemTaskbarTargetAppearance target;
        target.taskbar = taskbar;
        target.monitor = monitor;
        // Panel access remains available even with all appearance rules off.
        target.shellPanelVisible = shellPanelVisible;
        ConfigureSystemTaskbarTargetProtection(
            target, suppressionRequested, protectActivation, hasDock,
            dockSettings_.suppressSystemTaskbarAllMonitors);
        if (selectedRule)
        {
            target.enabled =
                selectedRule->themeMode != SystemTaskbarThemeMode::Native;
            target.appearance =
                ResolveSystemTaskbarDynamicAppearance(*selectedRule);
        }
        else
        {
            target.enabled = dockSettings_.systemTaskbarBackdropEnabled;
            target.appearance = defaultAppearance;
        }
        targets.push_back(std::move(target));
    }

    // Windows 10 has one global shell theme. Resolve it once from the primary
    // taskbar's active scene, never let differently styled monitors compete.
    const HWND primaryTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const auto primary = std::find_if(targets.begin(), targets.end(),
        [primaryTaskbar](const auto& target) { return target.taskbar == primaryTaskbar; });
    if (primary != targets.end())
        applyClassicSystemTheme(primary->enabled, primary->appearance);

    const bool suppressTaskbar = std::any_of(targets.begin(), targets.end(),
        [](const auto& target) { return target.suppressTaskbar; });
    const bool accepted = ApplySystemTaskbarBackdrop(true,
        dockSettings_.systemTaskbarBackdropEnabled, defaultAppearance, targets, appearanceRequired, suppressTaskbar);
    if (suppressionRequested && !skipUnchangedWindowState)
    {
        const auto count = std::ranges::count_if(targets, [](const auto& t) { return t.suppressTaskbar; });
        const bool missing = !count || std::ranges::any_of(dockMonitors, [&](HMONITOR monitor) {
            return std::ranges::none_of(targets, [monitor](const auto& t) {
                return t.suppressTaskbar && t.monitor == monitor;
            });
        });
        const auto runtime = GetSystemTaskbarSuppressionRuntimeState();
        const bool controlled = runtime == SystemTaskbarBackdropRuntimeState::Active;
        const auto* reason = !primaryTaskbar ? L"shell" : missing ? L"missing-target" :
            controlled ? L"active" : runtime == SystemTaskbarBackdropRuntimeState::Failed ?
                L"failed" : !accepted ? L"connecting" : L"applying";
        const bool failure = !primaryTaskbar || missing || !controlled;
        if (recoveryLog.Changed(reason, primaryTaskbar, failure) || settled)
        {
            const auto status = GetSystemTaskbarAutoHideStatus();
            const auto* nativeState = status == SystemTaskbarAutoHideStatus::Effective ? L"effective" :
                status == SystemTaskbarAutoHideStatus::Disabled ? L"disabled" :
                status == SystemTaskbarAutoHideStatus::RequiresBottom ? L"requires-bottom" :
                status == SystemTaskbarAutoHideStatus::NotEffective ? L"not-effective" : L"unavailable";
            DWORD explorer = 0;
            if (primaryTaskbar) GetWindowThreadProcessId(primaryTaskbar, &explorer);
            const bool panel = std::ranges::any_of(targets, [](const auto& t) {
                return t.suppressTaskbar && t.shellPanelVisible;
            });
            std::wostringstream line;
            line << L"TaskbarRecovery phase=" << (settled ? L"settled" : L"verify")
                 << L" reason=" << reason << L" scope=" << (dockScoped ? L"dock" : L"all")
                 << L" explorerPid=" << explorer << L" primary=" << reinterpret_cast<UINT_PTR>(primaryTaskbar)
                 << L" docks=" << dockMonitors.size() << L" bars=" << targets.size()
                 << L" targets=" << count << L" missing=" << missing << L" panel=" << panel
                 << L" accepted=" << accepted << L" autoHide=" << nativeState << L" controlled=" << controlled;
            WriteDiagnosticLogEntry(line.str().c_str(), runtime == SystemTaskbarBackdropRuntimeState::Failed
                ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
            for (const auto& target : targets)
                if (missing || target.suppressTaskbar) LogTaskbarTarget(target);
        }
    }
    taskbarAppliedMonitorSceneRevision_ = monitorSceneRevision_;
    return true;
}
