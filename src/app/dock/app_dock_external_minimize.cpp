#include "app/app.h"
#include "dock/dock_window_transition.h"
#include "data/data_paths.h"
#include "desktop/window_edge_reveal.h"
#include "shell/win_key_start_tap.h"
#include "platform/runtime_module_policy.h"
#include "platform/runtime_module_status.h"
#include "diagnostics/diagnostic_log.h"
#include "dock/dock_settings.h"
#include "dock/dock_external_minimize.h"
#include "dock_platform_helpers.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_minimize_target_policy.h"
#include "diagnostics/performance_trace.h"
#include "platform/deployment_context.h"
#include "platform/hook_entry_protocol.h"
#include "settings/animation_settings.h"
#include "taskbar_hook/taskbar_symbol_resolver.h"
#include "platform/window_support/window_support_runtime.h"

#include <utility>

namespace
{
constexpr wchar_t kShowDesktopObserverFailedAt[] = L"SnowDesktop.Shell.ShowDesktop.InstallFailedAt";
constexpr DWORD kShowDesktopObserverRetryMs = 10000;

DWORD ConnectShowDesktopObserver(HWND taskbar, HWND receiver,
    const snowdesktop::taskbar_hook::show_desktop::Adapter& adapter)
{
    namespace show = snowdesktop::taskbar_hook::show_desktop;
    namespace entry = snowdesktop::hook_entry;
    const auto owner = GetCurrentProcessId();
    DWORD receiverProcess = 0;
    if (taskbar != FindWindowW(L"Shell_TrayWnd", nullptr) ||
        !GetWindowThreadProcessId(receiver, &receiverProcess) || receiverProcess != owner ||
        !GetPropW(receiver, snowdesktop::dock_minimize::kShowDesktopSlideEnabledProperty))
        return ERROR_CANCELLED;
    DWORD shellProcess = 0;
    const DWORD shellThread = GetWindowThreadProcessId(taskbar, &shellProcess);
    DWORD desktopProcess = 0;
    if (!shellThread || !GetWindowThreadProcessId(GetShellWindow(), &desktopProcess) ||
        shellProcess != desktopProcess)
        return ERROR_INVALID_WINDOW_HANDLE;
    struct Handle { HANDLE value; ~Handle() { if (value) CloseHandle(value); } };
    const Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
        static_cast<DWORD>(sizeof(show::Request)), show::MappingName(owner).c_str())};
    if (!mapping.value) return GetLastError();
    if (GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
    auto* shared = static_cast<show::Request*>(MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, sizeof(show::Request)));
    if (!shared) return GetLastError();
    *shared = {receiver, adapter};
    UnmapViewOfFile(shared);

    const auto path = snowdesktop::deployment::GetTaskbarHookPath();
    const HMODULE module = path.empty() ? nullptr : LoadLibraryW(path.c_str());
    if (!module) return GetLastError() ? GetLastError() : ERROR_MOD_NOT_FOUND;
    struct Module { HMODULE value; ~Module() { FreeLibrary(value); } } retained{module};
    const auto procedure = reinterpret_cast<HOOKPROC>(GetProcAddress(module, "SnowDesktopTaskbarHookProc"));
    if (!procedure) return ERROR_PROC_NOT_FOUND;
    if (!SetPropW(taskbar, entry::kOwnerProperty, ULongToHandle(owner))) return GetLastError();
    const HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, procedure, module, shellThread);
    if (!hook) return GetLastError();
    struct Hook { HHOOK value; ~Hook() { UnhookWindowsHookEx(value); } } attached{hook};
    const UINT message = RegisterWindowMessageW(show::kInstallMessage);
    DWORD_PTR ignored = 0;
    if (!message || !SendMessageTimeoutW(taskbar, message, owner, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &ignored))
        return GetLastError() ? GetLastError() : ERROR_TIMEOUT;
    return show::HasObserver(receiver) ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED;
}

class MinimizeAllObserver
{
public:
    ~MinimizeAllObserver() { Detach(); }

    void Sync(HWND receiver)
    {
        namespace show = snowdesktop::taskbar_hook::show_desktop;
        const HWND taskbar = receiver ? FindWindowW(L"Shell_TrayWnd", nullptr) : nullptr;
        if (taskbar != taskbar_ || receiver != receiver_)
        {
            Detach();
            taskbar_ = taskbar;
            receiver_ = receiver;
            retryAfter_ = 0;
        }
        if (!taskbar_ || hook_ || GetTickCount64() < retryAfter_) return;
        retryAfter_ = GetTickCount64() + kShowDesktopObserverRetryMs;

        DWORD shellProcess = 0, desktopProcess = 0;
        const DWORD shellThread = GetWindowThreadProcessId(taskbar_, &shellProcess);
        if (!shellThread || !GetWindowThreadProcessId(GetShellWindow(), &desktopProcess) || shellProcess != desktopProcess)
            return;
        const auto path = snowdesktop::deployment::GetTaskbarHookPath();
        module_ = path.empty() ? nullptr : LoadLibraryW(path.c_str());
        if (!module_) return;
        const auto procedure = reinterpret_cast<HOOKPROC>(GetProcAddress(module_, show::kMinimizeAllHookExport));
        if (procedure) hook_ = SetWindowsHookExW(WH_GETMESSAGE, procedure, module_, shellThread);
        if (!hook_ || !SetPropW(taskbar_, show::kMinimizeAllReceiverProperty, receiver_))
        {
            Detach();
            return;
        }
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
            L"Minimize All: Explorer hotkey observer connected", DiagnosticLogLevel::Debug);
    }

private:
    void Detach() noexcept
    {
        namespace show = snowdesktop::taskbar_hook::show_desktop;
        if (hook_)
        {
            if (GetPropW(taskbar_, show::kMinimizeAllReceiverProperty) == receiver_)
                RemovePropW(taskbar_, show::kMinimizeAllReceiverProperty);
            UnhookWindowsHookEx(std::exchange(hook_, nullptr));
        }
        if (module_) FreeLibrary(std::exchange(module_, nullptr));
    }

    HWND taskbar_ = nullptr;
    HWND receiver_ = nullptr;
    HMODULE module_ = nullptr;
    HHOOK hook_ = nullptr;
    ULONGLONG retryAfter_ = 0;
};
}

void DesktopApp::UpdateDockExternalMinimizeTargets()
{
    namespace show = snowdesktop::taskbar_hook::show_desktop;
    const bool protectTaskbar = (snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize)) && ShouldProtectAutoHideTaskbar(dockSettings_, generalSettings_.dockEnabled,
        IsSystemTaskbarAutoHideEnabled());
    const bool moduleAllowed = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize);
    const bool animate = moduleAllowed && generalSettings_.dockEnabled && dockWindowTransition_ &&
        snowdesktop::animation::RuntimeAnimationsEnabled() &&
        HasDockWindowAnimation();
    const bool nativeSlide = moduleAllowed && generalSettings_.nativeWindowSlideAnimationEnabled && windowEdgeReveal_ &&
        snowdesktop::animation::RuntimeAnimationsEnabled();
    const bool showDesktopHandoff = nativeSlide || (animate && windowEdgeReveal_);
    const HWND receiver = controlHwnd_ && IsWindow(controlHwnd_) ? controlHwnd_ : hwnd_;
    const bool minimizeAllEnabled = animate && windowEdgeReveal_;
    static MinimizeAllObserver minimizeAllObserver;
    if (receiver)
    {
        constexpr auto property = snowdesktop::dock_minimize::kShowDesktopSlideEnabledProperty;
        if (minimizeAllEnabled)
            SetPropW(receiver, snowdesktop::dock_minimize::kMinimizeAllEnabledProperty, ULongToHandle(1));
        else
        {
            RemovePropW(receiver, snowdesktop::dock_minimize::kMinimizeAllEnabledProperty);
            RemovePropW(receiver, snowdesktop::dock_minimize::kMinimizeAllActionProperty);
        }
        if (showDesktopHandoff)
        {
            using Mode = snowdesktop::dock_minimize::ShowDesktopMode;
            SetPropW(receiver, property, ULongToHandle(static_cast<ULONG>(
                nativeSlide ? Mode::ScreenEdge : Mode::FollowMinimize)));
            const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
            const DWORD failedAt = HandleToULong(GetPropW(receiver, kShowDesktopObserverFailedAt));
            const bool retryDue = failedAt && GetTickCount() - failedAt >= kShowDesktopObserverRetryMs;
            if (taskbar && !show::HasObserver(receiver) &&
                (GetPropW(receiver, show::kAttemptProperty) != taskbar || retryDue))
            {
                const auto cache = std::filesystem::path(GetDataDirectoryPath()) / L"ShellHookSymbols";
                // An obsolete request may still be finishing for the previous
                // Explorer window. Deduplicate work for each taskbar separately.
                const auto requestKey = L"show-desktop-shell-observer:" +
                    std::to_wstring(reinterpret_cast<UINT_PTR>(taskbar));
                if (shellModelWork_.Submit(requestKey, [taskbar, receiver, cache] {
                    wchar_t executable[32768]{};
                    const auto capacity = static_cast<DWORD>(std::size(executable));
                    const DWORD length = GetModuleFileNameW(nullptr, executable, capacity);
                    if (!length || length >= capacity) return static_cast<DWORD>(ERROR_BAD_PATHNAME);
                    const auto resolved = snowdesktop::taskbar_hook::RunTaskbarSymbolHelper(
                        executable, cache, nullptr, snowdesktop::taskbar_hook::SymbolFile::Explorer,
                        [taskbar, receiver] {
                            return !IsWindow(receiver) || taskbar != FindWindowW(L"Shell_TrayWnd", nullptr) ||
                                !GetPropW(receiver, snowdesktop::dock_minimize::kShowDesktopSlideEnabledProperty);
                        });
                    return resolved.error ? resolved.error : ConnectShowDesktopObserver(taskbar, receiver, resolved.showDesktop);
                }, [taskbar, receiver](DWORD result) {
                    if (GetPropW(receiver, show::kAttemptProperty) == taskbar)
                    {
                        if (result == ERROR_CANCELLED || show::HasObserver(receiver))
                            RemovePropW(receiver, show::kAttemptProperty);
                        else
                        {
                            const DWORD now = GetTickCount();
                            SetPropW(receiver, kShowDesktopObserverFailedAt, ULongToHandle(now ? now : MAXDWORD));
                        }
                    }
                    const auto message = L"Desktop slide: Explorer observer result=" + std::to_wstring(result);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message.c_str(), DiagnosticLogLevel::Debug);
                }, receiver, kBackgroundShellReadyMessage))
                {
                    RemovePropW(receiver, kShowDesktopObserverFailedAt);
                    SetPropW(receiver, show::kAttemptProperty, taskbar);
                }
            }
        }
        else
        {
            RemovePropW(receiver, property);
            RemovePropW(receiver, show::kAttemptProperty);
            RemovePropW(receiver, kShowDesktopObserverFailedAt);
        }
    }
    minimizeAllObserver.Sync(minimizeAllEnabled ? receiver : nullptr);
    snowdesktop::SyncWinKeyShowDesktopObserver(
        showDesktopHandoff || generalSettings_.showDesktopOnWallpaperClick ? receiver : nullptr);
    if (!moduleAllowed || (!protectTaskbar && !animate && !nativeSlide))
    {
        snowdesktop::window_support::protocol::Request clear;
        clear.command = snowdesktop::window_support::protocol::Command::ConfigureTargets;
        snowdesktop::window_support::WindowSupport().Submit(clear);
        dockExternalMinimize_.reset();
        snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::WindowMinimize, 0);
        snowdesktop::runtime_modules::SetWindowMinimizeTargets({}, {});
        return;
    }
    // The current target already owns its hook. Process-bitness checks, hook
    // synchronization and stale-lease recovery can wait for the next idle tick.
    if ((dockWindowTransition_ && dockWindowTransition_->IsActive()) ||
        (windowEdgeReveal_ && windowEdgeReveal_->IsAnimating())) return;
    if (!receiver) return;
    if (!dockExternalMinimize_)
    {
        auto monitor = std::make_unique<DockExternalMinimize>();
        if (!monitor->Start(receiver,
                snowdesktop::deployment::GetInjectableRuntimeFilePath(L"SnowDesktopDockMinimizeHook.dll"),
                snowdesktop::deployment::GetInjectableRuntimeFilePath(L"SnowDesktopDockMinimizeHost32.exe"),
                snowdesktop::deployment::GetInjectableRuntimeFilePath(L"SnowDesktopDockMinimizeHook32.dll")))
        {
            snowdesktop::runtime_modules::SetError(snowdesktop::runtime_modules::Module::WindowMinimize, GetLastError() ? GetLastError() : ERROR_GEN_FAILURE);
            return;
        }
        snowdesktop::runtime_modules::SetError(snowdesktop::runtime_modules::Module::WindowMinimize, ERROR_SUCCESS);
        dockExternalMinimize_ = std::move(monitor);
    }
    std::vector<HWND> windows;
    for (const auto& [key, state] : dockRunningWindows_)
    {
        (void)key;
        if (!state.running) continue;
        windows.push_back(state.window);
        windows.insert(windows.end(), state.trackedWindows.begin(), state.trackedWindows.end());
    }
    for (const auto& state : dockUnpinnedRunningApps_)
    {
        windows.push_back(state.window);
        windows.insert(windows.end(), state.trackedWindows.begin(), state.trackedWindows.end());
    }
    if (protectTaskbar || showDesktopHandoff)
    {
        // Protection also covers applications omitted from the Dock model,
        // including screens without a Dock and configurations without animations.
        EnumWindows([](HWND window, LPARAM value) -> BOOL {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            if (process != GetCurrentProcessId() && IsDockTaskWindow(window))
                reinterpret_cast<std::vector<HWND>*>(value)->push_back(window);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&windows));
    }
    std::sort(windows.begin(), windows.end(), std::less<HWND>{});
    windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
    namespace support = snowdesktop::window_support;
    namespace wire = support::protocol;
    wire::Request helperTargets;
    helperTargets.command = wire::Command::ConfigureTargets;
    helperTargets.target = wire::Capture(receiver);
    std::vector<HWND> nativeTargets;
    std::vector<HWND> animatedTargets;
    std::vector<HWND> administratorTargets;
    std::vector<HWND> fullscreenSkipped;
    for (const HWND window : windows)
    {
        if (snowdesktop::dock_minimize::UsesNativeTransition(window))
        {
            fullscreenSkipped.push_back(window);
            continue;
        }
        if (support::WindowSupport().Resolve(support::Capability::MinimizeAnimation, window).provider != support::Provider::Helper)
        {
            nativeTargets.push_back(window);
            const auto target = animate && dockWindowTransition_->SupportsRetainedHandoff()
                ? dockWindowTransition_->ResolveMinimizeTarget(window) : std::nullopt;
            const auto& imageApi = snowdesktop::dock_thumbnail::WindowImageApi();
            if (imageApi.create && imageApi.querySize && ((target && DockWindowEffectForMonitor(target->monitor) != 0) ||
                (nativeSlide && dcompDevice_ && show::HasObserver(receiver))))
                animatedTargets.push_back(window);
            continue;
        }
        if (helperTargets.targetCount == helperTargets.targets.size()) continue;
        wire::Target target;
        target.identity = wire::Capture(window);
        target.speed = static_cast<std::uint32_t>(snowdesktop::animation::RuntimeSpeedPreset(
            snowdesktop::animation::SpeedScene::WindowTransition));
        target.frameLimit = static_cast<std::uint32_t>(snowdesktop::animation::detail::frameLimit.load());
        if (dockWindowTransition_)
            if (const auto resolved = dockWindowTransition_->ResolveMinimizeTarget(window))
            {
                target.anchor = resolved->anchor;
                target.keepBelow = reinterpret_cast<UINT_PTR>(resolved->dock);
                const auto monitor = MonitorFromRect(&target.anchor, MONITOR_DEFAULTTONEAREST);
                target.effect = static_cast<std::uint32_t>(DockWindowEffectForMonitor(monitor));
                target.dockPosition = static_cast<std::uint32_t>(DockLayoutForMonitor(monitor).position);
                target.animate = animate && target.effect ? 1u : 0u;
            }
        helperTargets.targets[helperTargets.targetCount++] = target;
        administratorTargets.push_back(window);
        if (dockWindowTransition_) dockWindowTransition_->ObserveNativeMinimize(window);
    }
    support::WindowSupport().Submit(helperTargets);
    dockExternalMinimize_->UpdateTargets(nativeTargets, animatedTargets);
    snowdesktop::runtime_modules::SetWindowMinimizeTargets(administratorTargets, fullscreenSkipped);
    const auto registrations = dockExternalMinimize_->RegistrationStatistics();
    const auto cloakRegistrations = dockExternalMinimize_->CloakStatistics();
    const auto active = dockExternalMinimize_->HookCount();
    snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::WindowMinimize, static_cast<unsigned>(active));
    const auto activeCloak = dockExternalMinimize_->CloakHookCount();
    static std::uint64_t reportedAttempts = 0, reportedCloakAttempts = 0;
    static std::size_t reportedActive = 0;
    if (reportedAttempts != registrations.attempts || reportedCloakAttempts != cloakRegistrations.attempts || reportedActive != active)
    {
        wchar_t message[320]{};
        swprintf_s(message, L"[DockHookRegistration] nativeActiveCBT=%zu cloakActive=%zu attempts=%llu failures=%llu lastError=%lu cloakAttempts=%llu cloakFailures=%llu",
            active, activeCloak, registrations.attempts, registrations.failures, registrations.lastError,
            cloakRegistrations.attempts, cloakRegistrations.failures);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, registrations.lastError ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
        reportedAttempts = registrations.attempts; reportedCloakAttempts = cloakRegistrations.attempts; reportedActive = active;
    }
}

bool DesktopApp::HandleDockExternalMinimize(HWND window, DWORD deadline)
{
    snowdesktop::performance::Scope trace("dock.transition", "minimize.external");
    const auto expired = [window, deadline](const wchar_t* stage) {
        if (snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount())) return false;
        if (ShouldWriteDiagnosticLog(DiagnosticLogModule::Dock, DiagnosticLogLevel::Debug))
        {
            wchar_t message[192]{};
            swprintf_s(message, L"Dock animation aborted: hwnd=%p direction=minimize provider=host "
                L"stage=%ls hr=0x800705B4 remainingMs=0", static_cast<void*>(window), stage);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Debug);
        }
        return true;
    };
    if (expired(L"external-message") ||
        !dockExternalMinimize_ || !dockExternalMinimize_->OwnsTarget(window) ||
        !IsWindowVisible(window) || IsIconic(window) ||
        snowdesktop::dock_minimize::UsesNativeTransition(window)) return false;
    const HWND receiver = controlHwnd_ && IsWindow(controlHwnd_) ? controlHwnd_ : hwnd_;
    namespace minimize = snowdesktop::dock_minimize;
    namespace show = snowdesktop::taskbar_hook::show_desktop;
    const DWORD minimizeAll = minimize::CurrentMinimizeAllAction(receiver);
    const DWORD groupAction = minimizeAll ? minimizeAll : minimize::CurrentShowDesktopAction(receiver);
    const bool animateGroup = groupAction && GetPropW(receiver,
        minimizeAll ? minimize::kMinimizeAllEnabledProperty : minimize::kShowDesktopSlideEnabledProperty);
    if (animateGroup && !(minimizeAll ? show::HasMinimizeAllObserver(receiver) : show::HasObserver(receiver)))
        return false;
    floatingDockOutsidePress_.Cancel(window);
    dockSystemMinimizeStartedTick_.store(GetTickCount64());
    if (animateGroup && windowEdgeReveal_)
    {
        const bool started = !reloading_ && !graphicsDeviceRecovery_.Pending() &&
            !dragSession_.HasContext() && (!dockWindowTransition_ || !dockWindowTransition_->IsActiveFor(window)) &&
            windowEdgeReveal_->Start(window, snowdesktop::WindowEdgeReveal::Phase::BeforeMinimize,
                deadline, groupAction, d2dDevice_.Get(), dcompDevice_.Get(),
                !minimizeAll && generalSettings_.nativeWindowSlideAnimationEnabled);
        // Prepare the outgoing image before the taskbar can use the CBT time
        // budget. Its own protection still observes the same deadline.
        if (!expired(L"native-slide-taskbar"))
            PrepareDockWindowMinimize(window, L"application-minimize", deadline);
        // Group preparation owns the selected animation for this action.
        return started;
    }
    PrepareDockWindowMinimize(window, L"application-minimize", deadline);
    if (expired(L"external-taskbar") ||
        !generalSettings_.dockEnabled || reloading_ || dragSession_.HasContext() ||
        graphicsDeviceRecovery_.Pending() || !dockExternalMinimize_ ||
        !dockExternalMinimize_->OwnsTarget(window) || !dockWindowTransition_ ||
        dockWindowTransition_->IsActive() || !IsWindowVisible(window) || IsIconic(window) ||
        !snowdesktop::animation::RuntimeAnimationsEnabled() ||
        !HasDockWindowAnimation())
        return false;

    const auto target = [&] {
        snowdesktop::performance::Scope anchorTrace("dock.transition", "minimize.anchor");
        return dockWindowTransition_->ResolveMinimizeTarget(window);
    }();
    if (expired(L"external-anchor") || !target) return false;
    const RECT anchor = target->anchor;
    if (DockWindowEffectForMonitor(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST)) == 0)
        return false;
    HWND keepBelow = target->dock && IsWindowVisible(target->dock) ? target->dock : nullptr;
    if (dockSettings_.summonOnAppMinimize)
        if (const HWND promotedDock = KeepDockTopmostForAction(anchor))
            keepBelow = promotedDock;
    DismissDockWindowPreviewUntilLeave();
    CancelDockWindowActivationObservation(window);
    const bool started = dockWindowTransition_->StartExternalMinimize(window, anchor, deadline, keepBelow);
    if (started && !dockSettings_.summonOnAppMinimize)
        KeepDockTopmostForAction(anchor, false);
    return started;
}
