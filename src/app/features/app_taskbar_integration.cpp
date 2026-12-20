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
#include "platform/taskbar_monitor.h"
#include "taskbar_hook/taskbar_native.h"
#include "diagnostics/performance_trace.h"
#include "shell/win_key_start_tap.h"
#include <dwmapi.h>
#include <sstream>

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
    // A monitor restart must not leave the bar in a stale protected band.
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
    // The bar outlives this monitor across Explorer/topology recovery; drop its
    // protection instead of leaving a stale TOPMOST/visible guard behind.
    if (statusBar_) statusBar_->SetSystemShowDesktopActive(false);
    windowObservationRevision_.store(0);
    dockWindowListChangedTick_.store(0);
    observedWindowRevision_ = 0;
    windowObservationTick_ = 0;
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
    // One Shell transition protects every presented surface: the Dock layer and
    // an independent status bar that Explorer would otherwise take with the
    // other top-level windows.
    const bool statusBarPresentation =
        statusBar_ && statusBar_->HasIndependentPresentation();
    const bool protectedSurface =
        (generalSettings_.dockEnabled && floatingDockHostActive_) ||
        statusBarPresentation;
    const GuardAction action =
        snowdesktop::floating_dock_rules::
            ResolveSystemShowDesktopLayerGuardAction(
                systemShowDesktopLayerGuardActive_,
                protectedSurface,
                foregroundKind,
                evidenceTick,
                now,
                systemShowDesktopLastProtectedForegroundTick_);
    if (action == GuardAction::None)
        return;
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
    bool forceWindowScan, bool skipUnchangedWindowState)
{
    snowdesktop::performance::Scope trace("shared.taskbar", "refresh");
    const bool autoHide = IsSystemTaskbarAutoHideEnabled();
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
    // Native auto-hide alone has no suppression target and needs no hook.
    if (ReconcileSystemTaskbarAutoHide(!exitRequested_ &&
            (dockSettings_.systemTaskbarAutoHide || dockSettings_.suppressSystemTaskbar), autoHide))
        ShowBalloonNotification(_LW("settings.taskbar.autoHide.restoredTitle"),
            _LW("settings.taskbar.autoHide.restoredMessage"));
    const bool protectActivation = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) &&
        ((snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize) &&
            ShouldProtectAutoHideTaskbar(dockSettings_, generalSettings_.dockEnabled, autoHide)) ||
        (snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::StartMenu) &&
         snowdesktop::dock_settings_rules::ProtectDockStart(generalSettings_.dockEnabled,
            dockSettings_.startMenuKeepTaskbarHidden, autoHide || dockSettings_.suppressSystemTaskbar)));
    const bool suppressionRequested = ShouldSuppressSystemTaskbar(dockSettings_, generalSettings_.dockEnabled);
    const bool hookRequired = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) && (appearanceRequired || protectActivation || suppressionRequested);
    const bool dockScoped = suppressionRequested && !dockSettings_.suppressSystemTaskbarAllMonitors;
    struct RecoveryCheck
    {
        ULONGLONG after = 0, nextProbe = 0, nextDeferredLog = 0;
        bool lastSample = false, failed = false;
        std::vector<UINT_PTR> identity;
    };
    static thread_local RecoveryCheck verification;
    if (!hookRequired || !suppressionRequested || exitRequested_) verification = {};
    const auto deferred = [&](const wchar_t* reason) {
        const auto tick = GetTickCount64();
        if (tick >= verification.nextDeferredLog)
        {
            verification.nextDeferredLog = tick + 15000;
            const auto message = std::wstring(L"TaskbarRecovery phase=deferred scope=dock reason=") + reason +
                L" areas=" + std::to_wstring(dockAreas_.size());
            WriteDiagnosticLogEntry(message.c_str(), DiagnosticLogLevel::Info);
        }
        return false;
    };
    // A nested Shell callback can see the old containers with the new virtual
    // origin, or an empty tree. Do not publish a temporary loss of all targets.
    if (hookRequired && dockScoped && !exitRequested_ &&
        ((updatingDisplayTopology_ && displayTopologyWindowSyncPending_) ||
            desktopHostRecoveryInProgress_ || ExplorerRecoveryActive()))
        return deferred(desktopHostRecoveryInProgress_ ? L"host-recovery" :
            displayTopologyWindowSyncPending_ ? L"window-sync" : L"explorer-recovery");
    if (!hookRequired)
    {
        snowdesktop::performance::Value("shared.taskbar", "refresh.disabled", {}, 1);
        applyClassicSystemTheme(false, dockSettings_.systemTaskbarAppearance);
        ApplySystemTaskbarBackdrop(false, false,
            ResolveSystemTaskbarAppearance(dockSettings_));
        systemTaskbarBackdropRefreshTick_ = GetTickCount();
        return true;
    }

    if (forceWindowScan || windowObservationTick_ == 0 ||
        windowObservationRevision_.load() != observedWindowRevision_)
        RefreshWindowObservations();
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

    struct TaskbarEnumerationContext
    {
        std::vector<HWND> windows;
    } context;
    const auto appendTaskbar = [&context](HWND window) {
        if (!window || !IsWindow(window)) return;
        wchar_t className[64]{};
        GetClassNameW(window, className,
            static_cast<int>(std::size(className)));
        if (_wcsicmp(className, L"Shell_TrayWnd") != 0 &&
            _wcsicmp(className, L"Shell_SecondaryTrayWnd") != 0)
            return;
        if (std::find(context.windows.begin(), context.windows.end(),
            window) == context.windows.end())
            context.windows.push_back(window);
    };
    // Keep valid handles discovered before a shell surface temporarily
    // reparents every taskbar (Task View does this on all monitors).
    for (HWND taskbar : systemTaskbarWindows_)
        appendTaskbar(taskbar);
    // Shell surfaces temporarily reparent the primary taskbar while Start,
    // Search or Task View is open. It then disappears from EnumWindows even
    // though Shell_TrayWnd remains valid and visible. Always seed it directly.
    appendTaskbar(FindWindowW(L"Shell_TrayWnd", nullptr));
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        wchar_t className[64]{};
        GetClassNameW(window, className, static_cast<int>(std::size(className)));
        if (_wcsicmp(className, L"Shell_TrayWnd") == 0 ||
            _wcsicmp(className, L"Shell_SecondaryTrayWnd") == 0)
        {
            auto& windows =
                reinterpret_cast<TaskbarEnumerationContext*>(value)->windows;
            if (std::find(windows.begin(), windows.end(), window) ==
                windows.end())
                windows.push_back(window);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));
    systemTaskbarWindows_ = context.windows;

    const PersonalizationSettings defaultAppearance =
        ResolveSystemTaskbarAppearance(dockSettings_);
    std::vector<HMONITOR> dockMonitors;
    if (dockScoped)
    {
        // The control timer can run before the debounced remap, or between
        // failed attempts. Never project an old Dock onto the nearest live
        // monitor. Use the committed layout again after the next valid sample.
        if (displayTopologySignature_.empty() || CaptureDisplayTopologySignature() != displayTopologySignature_)
            return deferred(L"topology");
        for (const auto& container : containers_)
        {
            const auto* dock = dynamic_cast<DockContainer*>(container.get());
            if (!dock) continue;
            // SynchronizeDockContainerAreas binds these in the same order.
            // An incomplete rebuild must not remove or move a live target.
            if (dockMonitors.size() >= dockAreas_.size()) return deferred(L"missing-area");
            RECT area = dockAreas_[dockMonitors.size()];
            OffsetRect(&area, virtualLeft_, virtualTop_);
            const HMONITOR monitor = MonitorFromRect(&area, MONITOR_DEFAULTTONULL);
            if (!monitor || monitor != dock->GetMonitor()) return deferred(L"area-monitor");
            dockMonitors.push_back(monitor);
        }
        if (dockMonitors.size() != dockAreas_.size()) return deferred(L"missing-container");
    }
    std::vector<SystemTaskbarTargetAppearance> targets;
    targets.reserve(context.windows.size());
    for (HWND taskbar : context.windows)
    {
        const HMONITOR monitor = snowdesktop::taskbar_monitor::ResolveTaskbar(taskbar, nullptr, true);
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
    // The apply is asynchronous. Sample again on the normal control refresh
    // after Explorer has had time to process both the move and the request.
    const bool settled = updatingDisplayTopology_ && !displayTopologyWindowSyncPending_ && forceWindowScan;
    const auto now = GetTickCount64();
    // Check the live cloak/attachment independently of the edge evidence.
    // Keep the foreground observation fast path free of mapping and DWM reads.
    if (suppressionRequested && !exitRequested_ && (settled ||
        (!skipUnchangedWindowState && now >= verification.nextProbe)))
    {
        verification.nextProbe = now + 1000;
        DWORD explorer = 0;
        if (primaryTaskbar) GetWindowThreadProcessId(primaryTaskbar, &explorer);
        std::vector<UINT_PTR> identity{explorer, reinterpret_cast<UINT_PTR>(primaryTaskbar),
            static_cast<UINT_PTR>(dockScoped), dockMonitors.size()};
        for (const auto monitor : dockMonitors) identity.push_back(reinterpret_cast<UINT_PTR>(monitor));
        for (const auto& target : targets)
        {
            identity.push_back(reinterpret_cast<UINT_PTR>(target.taskbar));
            identity.push_back(reinterpret_cast<UINT_PTR>(target.monitor));
            identity.push_back(target.suppressTaskbar);
        }
        const bool changed = verification.identity != identity;
        if (changed) verification.identity = std::move(identity);
        const auto count = std::ranges::count_if(targets, [](const auto& t) { return t.suppressTaskbar; });
        const bool missing = !count || std::ranges::any_of(dockMonitors, [&](HMONITOR monitor) {
            return std::ranges::none_of(targets, [monitor](const auto& target) {
                return target.suppressTaskbar && target.monitor == monitor;
            });
        });
        const bool panel = std::ranges::any_of(targets, [](const auto& t) {
            return t.suppressTaskbar && t.shellPanelVisible;
        });
        const auto runtime = GetSystemTaskbarSuppressionRuntimeState();
        const bool controlled = runtime == SystemTaskbarBackdropRuntimeState::Active;
        const bool failed = missing || !accepted || !primaryTaskbar || !controlled;
        const bool recovered = !failed && verification.failed && verification.lastSample && !verification.after;
        if (changed || (failed && !verification.failed))
        {
            verification.lastSample = false;
            if (!verification.after) verification.after = now + 5000;
        }
        verification.failed = failed;
        if (settled || recovered || (verification.after && now >= verification.after))
        {
            const auto status = GetSystemTaskbarAutoHideStatus();
            const auto* nativeState = status == SystemTaskbarAutoHideStatus::Effective ? L"effective" :
                status == SystemTaskbarAutoHideStatus::Disabled ? L"disabled" :
                status == SystemTaskbarAutoHideStatus::RequiresBottom ? L"requires-bottom" :
                status == SystemTaskbarAutoHideStatus::NotEffective ? L"not-effective" : L"unavailable";
            const bool waiting = !settled && !verification.lastSample && failed;
            verification.after = settled ? now + 5000 : waiting ? now + 12000 : 0;
            verification.lastSample = !settled && failed;
            const auto message = std::wstring(L"TaskbarRecovery phase=") +
                (settled ? L"settled" : waiting ? L"waiting" : L"verify") +
                L" scope=" + (dockScoped ? L"dock" : L"all") +
                L" explorerPid=" + std::to_wstring(explorer) +
                L" primary=" + std::to_wstring(reinterpret_cast<UINT_PTR>(primaryTaskbar)) +
                L" docks=" + std::to_wstring(dockMonitors.size()) + L" bars=" + std::to_wstring(targets.size()) +
                L" targets=" + std::to_wstring(count) + L" missing=" + std::to_wstring(missing) +
                L" panel=" + std::to_wstring(panel) + L" accepted=" + std::to_wstring(accepted) +
                L" runtime=" + std::to_wstring(static_cast<int>(runtime)) +
                L" autoHide=" + nativeState + L" controlled=" + std::to_wstring(controlled);
            WriteDiagnosticLogEntry(message.c_str(), !settled && !waiting && failed
                ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
            for (const auto& target : targets)
                if (missing || target.suppressTaskbar) LogTaskbarTarget(target);
        }
    }
    taskbarAppliedMonitorSceneRevision_ = monitorSceneRevision_;
    systemTaskbarBackdropRefreshTick_ = GetTickCount();
    return true;
}
