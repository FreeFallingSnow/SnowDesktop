#include "ui/input/private_pointer.h"
#include "ui/input/touch_simulator.h"
#include "platform/force_restart_hotkey.h"
#include "platform/window_support/window_support_runtime.h"
#include "app/app.h"
#include "desktop/window_edge_reveal.h"
#include "explorer_recovery_overlay.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_window_preview.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_window_source_cloak.h"
#include "common/l10n.h"
#include "taskbar_dynamic/search_visibility_detector.h"
#include "shell/native_start_menu.h"
#include "shell/win_key_start_tap.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "widget/data/widget_system_data_provider.h"
#include "common/utils.h"
#include "dock/dock_settings.h"
#include "dock/dock_window_rules.h"
#include "system/panel/system_panel.h"
#include "dock/dock_appbar.h"
#include "dock/dock_external_minimize.h"
#include "widget/view/widget_accessibility_provider.h"
#include "widget/view/widget_surface_renderer.h"
#include "icons/large_icon_assets.h"
#include "steam/steam_entitlement.h"
#include "steam/steam_presence.h"
#include "settings/settings_window.h"
#include "settings/settings_controller.h"
#include "app/features/recycle_bin_poll_state.h"
#include "app/features/steam_workshop_subscription_poll_state.h"
#include "app/dock/persistent_dock_host.h"
#include "app/features/app_control_runtime.h"
#include "app/input/software_desktop_hotkey.h"
#include "app/popup/categorized_popup_scope.h"
#include "app/dock/dock_platform_helpers.h"
#include "desktop/desktop_keyboard_rules.h"
#include "desktop/desktop_input_activation.h"
#include "desktop/desktop_layer_recovery.h"
#include "desktop/windows_desktop_layout.h"
#include "desktop/windows_desktop_layout_exit.h"
#include "diagnostics/debug_profile.h"
#include "platform/explorer_shell_launch.h"
#include "widget/settings/widget_engine_settings_backend.h"
#include "widget/settings/widget_settings_service.h"
#include "platform/http_runtime.h"
#include "platform/shell_overlay_window.h"
#include "platform/foreground_fullscreen.h"
#include "platform/owned_window_shutdown.h"
#include "shell/shell_extension_service.h"

#include <algorithm>
#include <dwmapi.h>

namespace
{
namespace layer = snowdesktop::desktop_layer_recovery;

struct DesktopInputRecoveryCheck
{
    enum class Phase { Observe, Recreating, Verify, WaitForHealthy };

    HWND control = nullptr;
    HWND view = nullptr;
    POINT point{};
    double checkAfterMilliseconds = 0.0;
    Phase phase = Phase::Observe;
};

// The product host is unique on its UI thread. Its control window outlives
// the renderer, so the same observation can verify the replacement.
thread_local DesktopInputRecoveryCheck desktopInputCheck;
thread_local snowdesktop::UiScheduleToken desktopInputProbeToken = 0;

bool DesktopInputRecoveryIdle()
{
    GUITHREADINFO gui{sizeof(gui)};
    if (!GetGUIThreadInfo(0, &gui) || gui.hwndCapture ||
        (gui.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE)))
        return false;

    for (const int button : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2})
        if (GetAsyncKeyState(button) & 0x8000) return false;
    return true;
}

LRESULT CALLBACK ClassicDesktopHostProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PARENTNOTIFY && LOWORD(wp) == WM_DESTROY &&
        lp == GetWindowLongPtrW(window, GWLP_USERDATA))
        PostMessageW(window, WM_CLOSE, 0, 0);
    return DefWindowProcW(window, message, wp, lp);
}

HWND ClassicDesktopOwner(HWND host, const RECT& bounds)
{
    if (const HWND worker = layer::FindClassicDesktopWorker(host, bounds))
        return worker;
    // At sign-in Explorer may not create its full-screen WorkerW until
    // the very first Show Desktop. Keep the renderer out of DefView's
    // sibling list even then, so Explorer cannot move it with the icons.
    return host && host == GetShellWindow() &&
        FindWindowExW(host, nullptr, L"SHELLDLL_DefView", nullptr) ? host : nullptr;
}

HWND CreateClassicDesktopHost(HINSTANCE instance, HWND owner, const RECT& bounds)
{
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = ClassicDesktopHostProc;
    windowClass.lpszClassName = layer::kClassicPresentationClass;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return nullptr;

    // An owned popup follows its Shell owner in Z order. Its render children
    // keep their own visibility when Explorer hides the worker itself.
    return snowdesktop::CreateShellOverlayWindowEx(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        layer::kClassicPresentationClass, L"", WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        owner, nullptr, instance, nullptr);
}

// Explorer can restore an application between the owned popup and the desktop.
// Hidden helpers in that gap are normal and must not cause repeated restacking.
HWND CoveredClassicApplication(HWND presentation, HWND anchor, const RECT& bounds)
{
    HWND window = GetWindow(anchor, GW_HWNDPREV);
    for (unsigned remaining = 256; window && window != presentation && remaining; --remaining)
    {
        const HWND candidate = window;
        window = GetWindow(candidate, GW_HWNDPREV);
        if (!IsWindowVisible(candidate) || IsIconic(candidate)) continue;
        const LONG_PTR style = GetWindowLongPtrW(candidate, GWL_EXSTYLE);
        // Owned dialogs also need to stay above the desktop. Test only the
        // styles here, including the taskbar's explicit APPWINDOW override.
        if (!snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(style, false)) continue;
        RECT area{}, overlap{};
        if (!GetWindowRect(candidate, &area) || !IntersectRect(&overlap, &bounds, &area)) continue;
        wchar_t name[64]{};
        if (!GetClassNameW(candidate, name, 64) ||
            lstrcmpW(name, L"Progman") == 0 || lstrcmpW(name, L"WorkerW") == 0)
            continue;
        DWORD cloak = 0;
        // An app temporarily cloaked by our restore animation already owns
        // its final stack slot. Shell-cloaked desktops must stay excluded.
        if (SUCCEEDED(DwmGetWindowAttribute(candidate, DWMWA_CLOAKED, &cloak, sizeof(cloak))) &&
            cloak && snowdesktop::dock_source_cloak::TaskWindowCloakFlags(candidate, cloak))
            continue;
        if (layer::IsAbove(presentation, candidate)) return candidate;
    }
    return nullptr;
}

// A click trace also samples the first external window behind the hit, even
// when it falls below the Shell anchor and cannot be fixed by moving our HWND.
void TraceClassicOrder(HWND presentation, HWND anchor, HWND covered, const POINT* press,
    const wchar_t* trigger, HWND after, DWORD error)
{
    if (!error && !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Input)) return;
    static thread_local ULONGLONG nextPress = 0, nextRepair = 0;
    auto& next = press ? nextPress : nextRepair;
    const auto now = GetTickCount64();
    if (now < next) return;
    next = now + (press ? 350 : 1000);
    HWND sample = covered;
    if (press && !covered)
    {
        HWND window = GetWindow(presentation, GW_HWNDNEXT);
        for (unsigned remaining = 256; window && remaining; --remaining)
        {
            RECT area{};
            if (window != anchor && IsWindowVisible(window) && !IsIconic(window) &&
                GetWindowRect(window, &area) && PtInRect(&area, *press) &&
                layer::WindowProcessId(window) != GetCurrentProcessId() &&
                !snowdesktop::fullscreen::IsShellWindow(window))
            {
                sample = window;
                break;
            }
            window = GetWindow(window, GW_HWNDNEXT);
        }
    }
    RECT rect{};
    DWORD cloak = 0;
    const auto style = sample ? GetWindowLongPtrW(sample, GWL_EXSTYLE) : 0;
    const HRESULT cloakHr = sample
        ? DwmGetWindowAttribute(sample, DWMWA_CLOAKED, &cloak, sizeof(cloak)) : S_FALSE;
    if (sample) GetWindowRect(sample, &rect);
    wchar_t line[640]{};
    swprintf_s(line, L"ClassicDesktopOrder trigger=%ls tick=%llu point=%ld,%ld host=%p owner=%p "
        L"anchor=%p covered=%p insertAfter=%p error=%lu hostAboveAnchor=%d sample=%p pid=%lu sampleOwner=%p "
        L"rect=%ld,%ld,%ld,%ld ex=0x%08lX styleEligible=%d cloak=%lu cloakHr=0x%08X "
        L"sampleAboveHost=%d sampleAboveAnchor=%d foreground=%p capture=%p",
        trigger, now, press ? press->x : LONG_MIN, press ? press->y : LONG_MIN,
        presentation, GetWindow(presentation, GW_OWNER), anchor, covered, after, error,
        anchor && layer::IsAbove(presentation, anchor), sample, layer::WindowProcessId(sample),
        sample ? GetWindow(sample, GW_OWNER) : nullptr,
        rect.left, rect.top, rect.right, rect.bottom, static_cast<DWORD>(style),
        sample && snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(style, false),
        cloak, static_cast<unsigned>(cloakHr), sample && layer::IsAbove(sample, presentation),
        sample && anchor && layer::IsAbove(sample, anchor), GetForegroundWindow(), GetCapture());
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, line,
        error ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Debug);
}

bool PositionClassicDesktopHost(HWND presentation, HWND shellHost, const RECT& bounds, bool newlyCreated,
    const POINT* press = nullptr, bool* lowered = nullptr)
{
    HWND anchor = GetAncestor(shellHost, GA_ROOT);
    HWND worker = GetWindow(presentation, GW_OWNER);
    if (!lowered && worker && worker != shellHost && worker == GetShellWindow() &&
        layer::FindClassicDesktopWorker(shellHost, bounds) == shellHost)
    {
        // Change only the top-level popup owner. The render child and its
        // composition target remain attached throughout the first Win+D.
        SetWindowLongPtrW(presentation, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(shellHost));
        worker = GetWindow(presentation, GW_OWNER);
    }
    if (!IsWindowVisible(anchor)) anchor = nullptr;
    if (worker && IsWindowVisible(worker) && (!anchor || layer::IsAbove(worker, anchor)))
        anchor = worker;
    if (!anchor && newlyCreated) return false;

    RECT area{};
    const bool sameBounds = GetWindowRect(presentation, &area) && EqualRect(&area, &bounds);
    const bool anchored = !newlyCreated && (!anchor || layer::IsAbove(presentation, anchor));
    const HWND covered = anchored && anchor ? CoveredClassicApplication(presentation, anchor, bounds) : nullptr;
    const bool placed = anchored && !covered;
    const wchar_t* trigger = press ? L"press" : (lowered ? L"observation" : L"host");
    // An input or observation checkpoint may only lower an existing host.
    // Leave geometry, reattachment and promotion to the lifecycle owner.
    if ((sameBounds && placed) || (lowered && !covered))
    {
        if (press) TraceClassicOrder(presentation, anchor, nullptr, press, trigger, nullptr, 0);
        return true;
    }

    HWND after = nullptr;
    UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (sameBounds || lowered) flags |= SWP_NOMOVE | SWP_NOSIZE;
    if (placed)
        flags |= SWP_NOZORDER;
    else
    {
        after = GetWindow(anchor, GW_HWNDPREV);
        if (after == presentation) after = GetWindow(after, GW_HWNDPREV);
        if (!after || (GetWindowLongPtrW(after, GWL_EXSTYLE) & WS_EX_TOPMOST))
            after = HWND_NOTOPMOST;
    }
    const bool moved = SetWindowPos(presentation, after, bounds.left, bounds.top,
        bounds.right - bounds.left, bounds.bottom - bounds.top, flags) != FALSE;
    DWORD error = moved ? ERROR_SUCCESS : GetLastError();
    if (!moved && !error) error = ERROR_RETRY;
    if (lowered && moved && covered) *lowered = layer::IsAbove(covered, presentation);
    TraceClassicOrder(presentation, anchor, covered, press, trigger, after, error);
    return moved;
}
}

// Desktop host lifecycle.

bool DesktopApp::CheckClassicDesktopOrder(const POINT* press)
{
    if (!hwnd_ || !customDesktopVisible_ || desktopPassthroughActive_ || exitRequested_ ||
        desktopStartupPresentationPending_ || desktopHostRecoveryInProgress_ || ExplorerRecoveryActive() ||
        updatingDisplayTopology_ || compositionPaintInProgress_ || !IsClassicSystemTaskbar())
        return false;
    const HWND host = desktopWindows_.host;
    const HWND presentation = layer::ClassicPresentationHost(hwnd_);
    if (!presentation || !IsWindowVisible(presentation) || !host ||
        layer::PresentationParent(hwnd_, host) != presentation)
        return false;
    const RECT bounds{virtualLeft_, virtualTop_, virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_};
    bool lowered = false;
    PositionClassicDesktopHost(presentation, host, bounds, false, press, &lowered);
    return lowered;
}

DesktopApp::DesktopApp()
    : quickNavigation_(std::make_unique<snowdesktop::quick_navigation::State>()),
      steamWorkshopSubscriptionPollState_(
        std::make_shared<SteamWorkshopSubscriptionPollState>()),
      recycleBinPollState_(std::make_shared<RecycleBinPollState>())
{
}

DesktopApp::~DesktopApp()
{
    CancelWindowEdgeRevealClick();
    windowEdgeReveal_.reset();
    clipboardOcrLifetime_.reset();
    snowdesktop::touch_simulation::Stop();
    snowdesktop::StopWinKeyStartTap();
    UnregisterScreenTimeNotifications();
    // Closed draw lists retain images and fonts. Join before releasing any
    // graphics/runtime caches, not just before the final device teardown.
    widgetSurfaceRenderer_.reset();
    applicationControl_.Stop();
    if (applicationControlRuntime_) applicationControlRuntime_->Stop();
    filePreview_.Stop();
    snowdesktop::window_support::WindowSupport().Stop();
    FlushQueuedLayoutSave();
    snowdesktop::EmergencyRestartHotkey().Stop();
    StopRecycleBinWatcher();
    dockExternalMinimize_.reset();
    snowdesktop::SoftwareDesktopHotkey().Unregister();
    dataCleanupWorker_.Stop();
    if(systemDataProvider_)systemDataProvider_->Controls()->SetWake({});
    systemPanel_.reset();
    CancelStatusBarActivation();
    nativeDesktopLayoutLifetime_.request_stop();
    dockAppBars_.reset();
    statusBar_.reset();
    dockTrayService_.reset();
    // The shared service is constructed before the caches its asynchronous
    // scans use. Stop it before CRT static destruction reverses that order.
    snowdesktop::shell_extensions::SharedMenuService().Shutdown();
    if (largeIconAssets_) largeIconAssets_->Stop();
    uiAnimationScheduler_.CancelAll();
    desktopInputProbeToken = 0;
    desktopInputCheck = {};
    DestroyTouchEdgeWindows();
    widgetHoverExpansionFrameToken_ = 0;
    widgetHoverExpansion_.clear();
    floatingDockPromotionInputToken_ = 0;
    floatingDockInputDeactivated_ = false;
    dockWindowActivationObservationToken_ = 0;
    dockWindowActivationObservations_.clear();
    popupAnimationFrameToken_ = 0;
    popupFanScrollFrameToken_ = 0;
    luaPanelAnimationFrameToken_ = 0;
    quickNavigation_->animationFrameToken = 0;
    dockBounceAnimationFrameToken_ = 0;
    pageNotifyAnimationFrameToken_ = 0;
    navHotEdgeHintToken_ = 0;
    pointerRecoveryFrameToken_ = 0;
    floatingDockHoverTailToken_ = 0;
    desktopPointerPresentPending_ = false;
    floatingDockPointerPresentPending_ = false;
    pageNotifyFadeOutToken_ = 0;
    shellLaunchWorker_.Stop();
    shellElevationWorker_.Stop();
    StopShellFileOperationWorker();
    StopUrlDropDownloadWorker();
    StopWebsiteIconWorker();
    StopSteamWorkshopWatcher();
    EndDesktopPassthrough(false);
    UnregisterDesktopPassthroughHotkey();
    ApplySystemTaskbarBackdrop(false, false,
        ResolveSystemTaskbarAppearance(dockSettings_));
    if (dockWindowTransition_)
    {
        dockWindowTransition_->SetPresentationCallback({});
        dockWindowTransition_->SetOcclusionRectsProvider({});
        dockWindowTransition_->SetDiagnosticCallback({});
    }
    dockWindowTransition_.reset();
    dockWindowPreview_.reset();
    UnregisterFloatingDockHotkey();
    DestroyDragPreviewWindow();
    DestroyFloatingDockWindow();
    quickNavigation_->everythingSearch.Stop();
    StopQuickNavigationAppIndexing();
    StopDemoIconLoader();
    StopIconLoader();
    ClearQuickNavigationEverythingResults();
    widgetAccessibilityProvider_.reset();
    ShutdownSettingsInfrastructure();
    if (widgetEngine_) WidgetEngine::SetWidgetPackageCatalogChangeCallback({});
    luaFloatingWindows_.reset();
    widgetEngine_.reset();
    for (DockRunningAppInfo& app : dockUnpinnedRunningApps_)
    {
        if (!app.iconBitmap) continue;
        EraseD2DIconCacheForBitmap(app.iconBitmap);
        DeleteObject(app.iconBitmap);
        app.iconBitmap = nullptr;
    }
    dockUnpinnedRunningApps_.clear();
    items_oo_.clear();
    containers_.clear();
    fileDropLayouts_.clear();
    pendingLandingCaches_.clear();
    ClearMenuIcons();
    if (faFontHandle_)
    {
        RemoveFontMemResourceEx(faFontHandle_);
        faFontHandle_ = nullptr;
    }
    if (fluentIconFontHandle_)
    {
        RemoveFontMemResourceEx(fluentIconFontHandle_);
        fluentIconFontHandle_ = nullptr;
    }
    if (oleDragDropAdapter_)
        oleDragDropAdapter_->Detach();
    // Startup can fail before the control window exists. Retire every host
    // window before the startup failure dialog starts another message loop.
    HWND classicHost = layer::ClassicPresentationHost(hwnd_);
    snowdesktop::RetireOwnedWindows({ &inputHwnd_, &hwnd_, &classicHost, &controlHwnd_ });
}

void DesktopApp::ShutdownSettingsInfrastructure() noexcept
{
    shellModelWork_.Cancel(L"settings-auto-start");
    settingsWindowOpening_ = false;
    settingsWindowOpenRequest_.Cancel();
    steamEntitlementService_.reset();
    steamPresenceService_.reset();
    settingsWindow_.reset();
    if (widgetSettingsService_)
    {
        widgetSettingsService_->CloseAll();
        widgetSettingsService_.reset();
    }
    widgetSettingsBackend_.reset();
    if (settingsController_)
        (void)settingsController_->CloseSession();
    settingsController_.reset();
    settingsHostActions_.reset();
}

/**
 * @brief 隐藏资源管理器桌面图标层
 *
 * 通过 ShowWindow(SW_HIDE) 隐藏桌面的 ListView 窗口（即图标层），
 * 并用窗口属性 kHiddenBySnowDesktopProp 标记此操作为 SnowDesktop 所为，
 * 以便后续恢复时判断。
 */
void DesktopApp::HideExplorerIcons()
{
    // Shell COM calls can dispatch host-watch messages during bootstrap.
    // Never remove the usable native desktop before our first frame is ready.
    if (desktopStartupPresentationPending_)
        return;
    explorerIconVisibility_.Hide(FindDesktopWindows().listView);
}

/**
 * @brief 恢复显示资源管理器桌面图标
 *
 * 重新查找 Explorer 当前的图标层；切回原生桌面时明确请求显示图标。
 * 确认图标层可见且 Explorer 的显示开关已开启后才清除恢复请求。
 */
void DesktopApp::RestoreExplorerIcons(bool force)
{
    using Result = snowdesktop::ExplorerIconVisibility::RestoreResult;
    explorerIconVisibility_.RequestRestore(force);
    const auto desktop = FindDesktopWindows();
    const auto result = explorerIconVisibility_.TryRestore(desktop.listView);
    const DWORD showError = result == Result::ShowFailed ? GetLastError() : ERROR_SUCCESS;
    if (result == Result::NoRequest ||
        !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Shell))
        return;

    static ULONGLONG nextPendingLog = 0;
    const ULONGLONG now = GetTickCount64();
    if (!force && result != Result::Restored && now < nextPendingLog)
        return;
    nextPendingLog = now + 30000;

    const wchar_t* outcome = L"restored";
    switch (result)
    {
    case Result::MissingListView: outcome = L"missing-list-view"; break;
    case Result::WaitingForVisibility: outcome = L"waiting-for-visibility"; break;
    case Result::ShowFailed: outcome = L"show-failed"; break;
    case Result::ShowSettingNotEnabled: outcome = L"show-setting-not-enabled"; break;
    default: break;
    }
    const HWND viewParent = desktop.defView ? GetAncestor(desktop.defView, GA_PARENT) : nullptr;
    wchar_t message[384]{};
    swprintf_s(message, L"ExplorerIconRestore result=%ls host=%p defView=%p defViewParent=%p "
        L"parentVisible=%d defViewVisible=%d listView=%p listViewVisible=%d error=%lu",
        outcome, desktop.host, desktop.defView, viewParent,
        viewParent && IsWindowVisible(viewParent), desktop.defView && IsWindowVisible(desktop.defView),
        desktop.listView, desktop.listView && IsWindowVisible(desktop.listView), showError);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message, DiagnosticLogLevel::Debug);
}

void DesktopApp::RestoreExplorerIconsOnExit()
{
    if (!explorerIconVisibility_.RestoreWhenReady(
            [] { return FindDesktopWindows().listView; }))
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"Explorer icon restoration incomplete at exit: visibility or Shell setting not restored",
            DiagnosticLogLevel::Warning);
}

/**
 * @brief 注册 OLE 拖放目标
 *
 * 调用 RegisterDragDrop 将主窗口注册为 OLE 拖放目标，
 * 使外部文件可拖放至桌面覆盖层。仅在首次成功时执行一次。
 */
OleDragDropAdapter* DesktopApp::EnsureOleDragDropAdapter()
{
    if (!oleDragDropAdapter_)
    {
        oleDragDropAdapter_.Attach(
            new (std::nothrow) OleDragDropAdapter(this));
    }
    return oleDragDropAdapter_.Get();
}

void DesktopApp::RegisterOleDropTarget()
{
    if (!hwnd_ || !IsWindow(hwnd_) || dropTargetRegistered_)
        return;
    OleDragDropAdapter* adapter = EnsureOleDragDropAdapter();
    if (!adapter) return;
    dropTargetRegistered_ = SUCCEEDED(RegisterDragDrop(
        hwnd_, static_cast<IDropTarget*>(adapter)));
}

void DesktopApp::ResetDesktopWindowResources()
{
    const HWND classicHost = layer::ClassicPresentationHost(hwnd_);
    // Dock hosts are application-owned top-level windows. Recreating the
    // desktop overlay must not retire their monitor-local reveal state
    // or reset the shared strip to hidden. Device recovery and exit still
    // release every Dock window and its composition resources.
    // WM_DESTROY can arrive before TaskbarCreated marks the replacement.
    const DWORD currentExplorerProcessId = snowdesktop::ShellDesktopProcessId();
    const bool replacingExplorer = explorerDesktopRecreatePending_ ||
        (desktopHostExplorerProcessId_ &&
            currentExplorerProcessId != desktopHostExplorerProcessId_);
    // The old HWND has already been cleared by WM_DESTROY when the host
    // recovery performs its own cleanup before creating the replacement.
    const bool replacingLostInputWindow = controlHwnd_ &&
        desktopInputCheck.control == controlHwnd_ && desktopHostRecoveryInProgress_ &&
        desktopInputCheck.phase == DesktopInputRecoveryCheck::Phase::Recreating;
    const bool preserveDockHosts = (replacingExplorer || replacingLostInputWindow) &&
        !exitRequested_ && !graphicsDeviceRecovery_.Pending();
    ResetWindowEdgeReveal();
    if (widgetAccessibilityProvider_ && hwnd_)
        widgetAccessibilityProvider_->DetachWindow(hwnd_);
    EndDesktopPassthrough(false);
    UnregisterDesktopPassthroughHotkey();
    desktopBackdropCompositor_.Reset();
    if (dockWindowTransition_)
        dockWindowTransition_->Cancel();
    CancelAllDockWindowActivationObservations();
    CancelPendingExternalOleDragLeave();
    CancelCollectionPopupDwell();
    CancelPopupHover();
    CancelCollectionGroupTabDwell();
    nativeGlassPanelReadyLogged_ = false;
    if (hwnd_ && IsWindow(hwnd_))
    {
        UnregisterNavigationHotkey();
        UnregisterFloatingDockHotkey();
        KillTimer(hwnd_, kShellChangeTimerId);
        KillTimer(hwnd_, kDisplayTopologyRefreshTimerId);
        KillTimer(hwnd_, kRecycleBinPollTimerId);
        KillTimer(hwnd_, kWidgetRefreshTimerId);
        StopRecycleBinWatcher();
        StopSteamWorkshopWatcher();
        KillTimer(hwnd_, kOleDragUiPumpTimerId);
        CancelUiAnimationFrame();
        if (pageNotifyFadeOutToken_)
            uiAnimationScheduler_.Cancel(pageNotifyFadeOutToken_);
        pageNotifyFadeOutToken_ = 0;
        if (navHotEdgeHintToken_)
            uiAnimationScheduler_.Cancel(navHotEdgeHintToken_);
        navHotEdgeHintToken_ = 0;
        navHotEdgeHintVisible_ = false;
        navHotEdgeHover_ = false;
        navHoverSide_ = 0;
        KillTimer(hwnd_, kTaskbarRevealGuardTimerId);
        for (const auto& [timerId, _] : widgetTimerIds_)
            uiAnimationScheduler_.Cancel(timerId);
        if (popupAnimation_.IsClosing())
            FinalizeCloseCollectionPopup();
        else if (popupWidgetIndex_ < widgets_.size() ||
                 dockFolderPopupOpen_)
            popupAnimation_.ShowImmediately();
        else
            popupAnimation_.ResetHidden();
        if (!luaWidgetPanelRequest_.widgetId.empty())
            FinalizeCloseLuaWidgetPanel(false);
        else
        {
            pendingLuaWidgetPanelOpen_.reset();
            luaWidgetPanelAnimation_.ResetHidden();
        }
        if (dropTargetRegistered_)
            RevokeDragDrop(hwnd_);
    }
    StopDockForegroundMonitor();
    widgetTimerIds_.clear();
    dockLaunchBounces_.clear();
    dropTargetRegistered_ = false;

    folderNotifications_.Clear();

    if (shellChangeRegId_ != 0)
    {
        SHChangeNotifyDeregister(shellChangeRegId_);
        shellChangeRegId_ = 0;
    }

    DestroyDragHintWindow();
    DestroyDragPreviewWindow();
    DestroyFloatingPopupWindow();
    if (!preserveDockHosts)
        DestroyFloatingDockWindow();
    DestroyQuickNavigationWindow();
    if (inputHwnd_ && IsWindow(inputHwnd_))
        DestroyWindow(inputHwnd_);
    inputHwnd_ = nullptr;
    dragRenderCache_.Reset();
    ResetCollectionPopupAnimationCache();
    ResetLuaWidgetPanelAnimationCache();
    ResetPageNotify();
    pageNotifyTooltip_.Close();
    navHotEdgeTooltip_.Close();
    dockTitleTooltip_.Close();
    luaWidgetTooltip_.Close();
    operationHint_.Close();
    operationHintKind_ = OperationHint::None;
    popupAnimationOverlay_ = {};
    luaWidgetPanelAnimationOverlay_ = {};
    drawing_.Reset();
    placeholderIconCache_.clear();
    dockFolderBitmapCache_.Retain([](const auto&) { return false; });
    ResetDesktopWidgetComposition();
    ResetDesktopOutputComposition();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    hwnd_ = nullptr;
    if (classicHost)
    {
        ShowWindow(classicHost, SW_HIDE);
        PostMessageW(classicHost, WM_CLOSE, 0, 0);
    }
}

/**
 * @brief 将桌面覆盖层窗口附加到指定桌面宿主窗口
 *
 * @param host 目标桌面宿主窗口句柄（通常是 WorkerW 或 Progman）
 *
 * 将主窗口样式改为 WS_CHILD 并设置 parent 为 host，
 * 同时调整位置到虚拟屏幕原点；启动首帧就绪前保持窗口隐藏。
 */
void DesktopApp::AttachWindowToDesktopHost(HWND host)
{
    if (!hwnd_ || !IsWindow(hwnd_) || !host || !IsWindow(host))
        return;

    const HWND previousPresentation = layer::ClassicPresentationHost(hwnd_);
    if (host == previousPresentation) host = desktopWindows_.host;
    if (!host || !IsWindow(host)) return;

    const RECT bounds{virtualLeft_, virtualTop_,
        virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_};
    HWND parent = layer::PresentationParent(hwnd_, host);
    if (parent == host && IsClassicSystemTaskbar())
        if (const HWND owner = ClassicDesktopOwner(host, bounds))
            if (const HWND presentation = CreateClassicDesktopHost(instance_, owner, bounds))
                parent = presentation;

    if (parent != host && !PositionClassicDesktopHost(parent, host, bounds, parent != previousPresentation))
    {
        if (parent != previousPresentation) DestroyWindow(parent);
        parent = host;
    }
    if (GetAncestor(hwnd_, GA_PARENT) != parent)
    {
        SetParent(hwnd_, parent);
        if (GetAncestor(hwnd_, GA_PARENT) != parent && parent != host)
        {
            if (parent != previousPresentation) DestroyWindow(parent);
            parent = host;
            SetParent(hwnd_, parent);
        }
    }
    if (GetAncestor(hwnd_, GA_PARENT) != parent) return;
    if (parent != host) SetWindowLongPtrW(parent, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(hwnd_));

    LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    const bool showDesktop =
        !desktopStartupPresentationPending_ && customDesktopVisible_ && !ExplorerRecoveryActive();
    style &= ~(WS_POPUP | WS_VISIBLE);
    style |= WS_CHILD | (showDesktop ? WS_VISIBLE : 0);
    SetWindowLongPtrW(hwnd_, GWL_STYLE, style);

    POINT origin{ virtualLeft_, virtualTop_ };
    ScreenToClient(parent, &origin);
    SetWindowPos(hwnd_, HWND_TOP, origin.x, origin.y, virtualWidth_, virtualHeight_,
        SWP_FRAMECHANGED | SWP_NOACTIVATE |
            (showDesktop ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    desktopBackdropCompositor_.Reattach(hwnd_);
    if (parent != host) layer::ShowOverlay(hwnd_, showDesktop ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (previousPresentation && previousPresentation != parent)
        DestroyWindow(previousPresentation);
    if (inputHwnd_ && IsWindow(inputHwnd_))
        AttachInputWindowToDesktopHost(host);
    else
        CreateDesktopInputWindow(host);
}

/**
 * @brief 创建独立的键盘输入窗口。
 *
 * 输入窗口是 SnowDesktop 自己拥有的 1x1 顶层工具窗口。它平时位于
 * 屏幕之外，不参与 DirectComposition 渲染，只负责键盘焦点和全局热键。
 * 不把它挂成 Explorer 桌面宿主的跨进程子窗口，确保激活窗口与键盘焦点
 * 属于同一输入队列。
 */
bool DesktopApp::CreateDesktopInputWindow(HWND host)
{
    if (inputHwnd_ && IsWindow(inputHwnd_))
    {
        AttachInputWindowToDesktopHost(host);
        return true;
    }

    inputHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW,
        kInputWindowClassName, L"SnowDesktopInput",
        WS_POPUP | WS_VISIBLE,
        -32000, -32000, 1, 1,
        nullptr, nullptr, instance_, this);
    if (!inputHwnd_)
        return false;

    AttachInputWindowToDesktopHost(host);
    {
        wchar_t buf[192];
        wsprintfW(buf, L"Input window=%p parent=%p style=0x%08X exStyle=0x%08X",
            inputHwnd_, GetParent(inputHwnd_),
            static_cast<unsigned>(GetWindowLongPtrW(inputHwnd_, GWL_STYLE)),
            static_cast<unsigned>(GetWindowLongPtrW(inputHwnd_, GWL_EXSTYLE)));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, buf);
    }
    return true;
}

/**
 * @brief 保持独立输入窗口为 SnowDesktop 顶层工具窗口。
 */
void DesktopApp::AttachInputWindowToDesktopHost(HWND host)
{
    if (!inputHwnd_ || !IsWindow(inputHwnd_) || !host || !IsWindow(host))
        return;

    LONG_PTR style = GetWindowLongPtrW(inputHwnd_, GWL_STYLE);
    style &= ~WS_CHILD;
    style |= WS_POPUP | WS_VISIBLE;
    SetWindowLongPtrW(inputHwnd_, GWL_STYLE, style);
    SetWindowPos(inputHwnd_, HWND_TOP, -32000, -32000, 1, 1,
        SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
}

/**
 * @brief 将键盘焦点从分层渲染窗口转移到普通输入窗口。
 */
void DesktopApp::FocusDesktopInputWindow()
{
    const HWND target = inputHwnd_ && IsWindow(inputHwnd_)
        ? inputHwnd_
        : nullptr;
    if (!target)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Desktop input proxy unavailable; render child activation refused",
            DiagnosticLogLevel::Warning);
        return;
    }
    (void)FocusKeyboardWindow(
        target, true, L"Desktop input proxy");
}

bool DesktopApp::FocusKeyboardWindow(
    HWND target, bool requestForeground,
    const wchar_t* diagnosticLabel, bool deliberateFullscreenExit)
{
    if (!target || !IsWindow(target))
        return false;

    // Private input owns logical focus only. Do not call the foreground-focus
    // retry machinery, AttachThreadInput or SetActiveWindow for this device.
    if (snowdesktop::private_pointer::Active())
    {
        if (requestForeground) (void)snowdesktop::private_pointer::SetInputForeground(target);
        (void)snowdesktop::private_pointer::SetInputFocus(target);
        return snowdesktop::private_pointer::FocusWindow() == target;
    }

    HWND activationWindow = GetAncestor(target, GA_ROOT);
    if (!activationWindow)
        activationWindow = target;
    // Only the popup presenter may reveal this host after a usable frame.
    // Generic Shell/focus requests must not revive a closed or failed popup.
    if (activationWindow == floatingPopupHwnd_ &&
        !IsWindowVisible(activationWindow))
        return false;
    const DWORD currentThread = GetCurrentThreadId();

    struct FocusObservation
    {
        HWND foreground = nullptr;
        HWND foregroundFocus = nullptr;
        DWORD foregroundThread = 0;
        bool foregroundFocusKnown = false;
        bool ready = false;
    };
    const auto observeFocus = [target, activationWindow,
                                  currentThread, requestForeground]() {
        FocusObservation observation;
        observation.foreground = snowdesktop::private_pointer::ForegroundWindow();
        observation.foregroundThread = observation.foreground
            ? GetWindowThreadProcessId(
                observation.foreground, nullptr)
            : 0;
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (observation.foregroundThread != 0 &&
            GetGUIThreadInfo(
                observation.foregroundThread, &info))
        {
            observation.foregroundFocusKnown = true;
            observation.foregroundFocus = info.hwndFocus;
        }
        else if (observation.foregroundThread == currentThread)
        {
            observation.foregroundFocusKnown = true;
            observation.foregroundFocus = snowdesktop::private_pointer::FocusWindow();
        }
        observation.ready = snowdesktop::desktop_keyboard_rules::
            IsForegroundFocusReady(
                observation.foregroundFocusKnown,
                observation.foregroundFocus == target,
                requestForeground,
                observation.foreground == activationWindow);
        return observation;
    };
    bool foregroundAttempted = false, foregroundAccepted = false;
    const HWND previousActive = GetActiveWindow(), previousFocus = snowdesktop::private_pointer::FocusWindow();
    const auto requestFocus = [this, target, activationWindow,
                                  requestForeground, deliberateFullscreenExit,
                                  &foregroundAttempted, &foregroundAccepted]() {
        const bool deliberateExitAllowed = deliberateFullscreenExit &&
            !FullscreenBlocksDockReveal(DockRevealSource::Hotkey,
                floatingDockHost_ ? floatingDockHost_->monitor :
                    MonitorFromWindow(activationWindow, MONITOR_DEFAULTTONULL));
        return snowdesktop::fullscreen::GuardFocusRequest(deliberateExitAllowed,
            snowdesktop::fullscreen::ObserveForeground, [=, &foregroundAttempted, &foregroundAccepted]() {
                if (requestForeground)
                {
                    ShowWindow(target, SW_SHOWNOACTIVATE);
                    foregroundAttempted = true;
                    foregroundAccepted = snowdesktop::private_pointer::SetInputForeground(activationWindow) != FALSE;
                    // Local activation/focus cannot grant global foreground.
                    // Do not leave the background queue focused on a rejected proxy.
                    if (snowdesktop::private_pointer::ForegroundWindow() != activationWindow) return;
                    (void)SetActiveWindow(activationWindow);
                }
                (void)snowdesktop::private_pointer::SetInputFocus(target);
            });
    };

    FocusObservation observation = observeFocus();
    if (observation.ready)
    {
        TraceDesktopInteraction(L"focus-already-ready", target);
        return true;
    }
    TraceDesktopInteraction(L"focus-request", target);
    if (!requestFocus())
    {
        TraceDesktopInteraction(L"focus-suppressed-fullscreen", target);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Keyboard focus request suppressed: foreground fullscreen");
        return false;
    }
    observation = observeFocus();
    TraceDesktopInteraction(L"focus-result", target);
    if (observation.ready)
        return true;

    // Activation permission and cross-thread delivery belong to User32. A
    // failed/queued foreground request must not couple our input queue to an
    // unrelated application: synchronous activation can then block both.

    wchar_t message[544]{};
    swprintf_s(
        message,
        L"%ls focus FAILED target=%p activation=%p foreground=%p "
        L"foregroundThread=%lu foregroundFocus=%p focusKnown=%d "
        L"localFocus=%p requested=%d accepted=%d callerThread=%lu targetThread=%lu "
        L"previousActive=%p previousFocus=%p",
        diagnosticLabel ? diagnosticLabel : L"Keyboard window",
        target, activationWindow, observation.foreground,
        observation.foregroundThread,
        observation.foregroundFocus,
        observation.foregroundFocusKnown ? 1 : 0,
        snowdesktop::private_pointer::FocusWindow(), foregroundAttempted ? 1 : 0, foregroundAccepted ? 1 : 0,
        currentThread, GetWindowThreadProcessId(target, nullptr), previousActive, previousFocus);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message, DiagnosticLogLevel::Warning);
    return false;
}

bool DesktopApp::EnsureFloatingDockInputWindow()
{
    if (floatingDockInputHwnd_ &&
        IsWindow(floatingDockInputHwnd_))
        return true;
    if (!instance_)
        return false;

    floatingDockInputHwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kInputWindowClassName,
        L"SnowDesktopFloatingDockInput",
        WS_POPUP,
        -32000, -32000, 1, 1,
        nullptr, nullptr, instance_, this);
    return floatingDockInputHwnd_ != nullptr;
}

void DesktopApp::BeginFloatingDockKeyboardSession(bool deliberateFullscreenExit)
{
    for (const auto& host : persistentDockHosts_) if (host) host->promotionInputBorrowedFocus = false;
    floatingDockInputDeactivated_ = false;
    if (deliberateFullscreenExit && FullscreenBlocksDockReveal(DockRevealSource::Hotkey,
        floatingDockHost_ ? floatingDockHost_->monitor : nullptr)) return;
    if (!deliberateFullscreenExit && snowdesktop::fullscreen::ObserveForeground())
        return;
    if (floatingDockKeyboardSessionActive_)
    {
        RefocusFloatingDockKeyboardSession(deliberateFullscreenExit);
        return;
    }

    floatingDockInputForegroundSeen_ = false;

    HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
    if (foreground)
    {
        if (HWND root = GetAncestor(foreground, GA_ROOT))
            foreground = root;
    }
    DWORD foregroundProcess = 0;
    if (foreground)
        GetWindowThreadProcessId(
            foreground, &foregroundProcess);
    if (foreground &&
        foregroundProcess != GetCurrentProcessId() &&
        IsDockTaskWindow(foreground))
    {
        floatingDockLogicalForegroundWindow_ = foreground;
    }
    else
    {
        HWND previous = dockPreviousForegroundWindow_.load();
        if (previous)
        {
            if (HWND root = GetAncestor(previous, GA_ROOT))
                previous = root;
        }
        DWORD previousProcess = 0;
        if (previous)
            GetWindowThreadProcessId(
                previous, &previousProcess);
        floatingDockLogicalForegroundWindow_ =
            shellFileOperationInFlight_ > 0 &&
                previous &&
                previousProcess != GetCurrentProcessId() &&
                IsDockTaskWindow(previous)
            ? previous : nullptr;
    }

    if (!EnsureFloatingDockInputWindow())
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"Floating Dock input proxy creation FAILED", DiagnosticLogLevel::Warning);
        return;
    }
    floatingDockKeyboardSessionActive_ = true;
    ShowWindow(
        floatingDockInputHwnd_, SW_SHOWNOACTIVATE);
    RefocusFloatingDockKeyboardSession(deliberateFullscreenExit);
}

void DesktopApp::RefocusFloatingDockKeyboardSession(bool deliberateFullscreenExit)
{
    if (deliberateFullscreenExit && FullscreenBlocksDockReveal(DockRevealSource::Hotkey,
        floatingDockHost_ ? floatingDockHost_->monitor : nullptr)) return;
    // Menu/file-operation completions must not reclaim the keyboard after the
    // user returned to a fullscreen application. Only an allowed explicit
    // Dock hotkey can deliberately exit fullscreen at the start of a session.
    if (!deliberateFullscreenExit && snowdesktop::fullscreen::ObserveForeground())
        return;
    if (!snowdesktop::floating_dock_rules::
            ShouldRefocusFloatingDockKeyboardSession(
                floatingDockVisible_,
                floatingDockKeyboardSessionActive_,
                shellFileOperationInFlight_,
                shellPopupMenuLayerDepth_) ||
        !EnsureFloatingDockInputWindow())
        return;

    // Capture a genuine external switch before the input proxy becomes the
    // real foreground window again. Internal/menu foreground changes resolve
    // back to the existing logical snapshot.
    ResolveDockSemanticForegroundWindow();

    (void)FocusKeyboardWindow(floatingDockInputHwnd_, true,
        L"Floating Dock input proxy", deliberateFullscreenExit);
    if (floatingDockKeyboardSessionActive_ && snowdesktop::private_pointer::ForegroundWindow() == floatingDockInputHwnd_)
        floatingDockInputForegroundSeen_ = true;
}

void DesktopApp::EndFloatingDockKeyboardSession(
    FloatingDockCloseFocusPolicy focusPolicy)
{
    for (const auto& host : persistentDockHosts_) if (host) host->promotionInputBorrowedFocus = false;
    floatingDockInputDeactivated_ = false;
    floatingDockInputForegroundSeen_ = false;
    if (!floatingDockKeyboardSessionActive_)
    {
        floatingDockLogicalForegroundWindow_ = nullptr;
        return;
    }

    const HWND currentForeground = snowdesktop::private_pointer::ForegroundWindow();
    DWORD currentForegroundProcess = 0;
    if (currentForeground)
        GetWindowThreadProcessId(currentForeground, &currentForegroundProcess);
    const bool mayRestore = currentForegroundProcess == GetCurrentProcessId();
    HWND restoreWindow =
        focusPolicy ==
                FloatingDockCloseFocusPolicy::RestorePrevious
            ? ResolveDockSemanticForegroundWindow()
            : nullptr;
    DWORD restoreProcess = 0;
    if (restoreWindow)
        GetWindowThreadProcessId(
            restoreWindow, &restoreProcess);
    if (!restoreWindow ||
        restoreProcess == GetCurrentProcessId() ||
        !IsDockTaskWindow(restoreWindow))
    {
        restoreWindow = nullptr;
    }
    floatingDockKeyboardSessionActive_ = false;
    if (floatingDockInputHwnd_ &&
        IsWindow(floatingDockInputHwnd_))
    {
        ShowWindow(floatingDockInputHwnd_, SW_HIDE);
    }
    floatingDockLogicalForegroundWindow_ = nullptr;

    if (focusPolicy ==
            FloatingDockCloseFocusPolicy::RestorePrevious &&
        mayRestore && restoreWindow && IsWindow(restoreWindow) &&
        !IsIconic(restoreWindow))
    {
        snowdesktop::fullscreen::GuardFocusRequest(false,
            snowdesktop::fullscreen::ObserveForeground,
            [restoreWindow]() { snowdesktop::private_pointer::SetInputForeground(restoreWindow); });
    }
}

void DesktopApp::RestoreInteractionInputFocus(bool pointerPress)
{
    snowdesktop::desktop_input_activation::RestoreInteractionFocus(
        systemPanel_ && systemPanel_->IsOpen(), pointerPress,
        [this] { systemPanel_->Hide(); },
        [this] {
            if (floatingDockKeyboardSessionActive_ &&
                floatingDockVisible_)
                RefocusFloatingDockKeyboardSession();
            else
                FocusDesktopInputWindow();
        });
}

HWND DesktopApp::ResolveDockSemanticForegroundWindow()
{
    HWND actual = snowdesktop::private_pointer::ForegroundWindow();
    if (!actual || !IsWindow(actual))
        actual = dockForegroundWindow_.load();
    if (actual)
    {
        if (HWND root = GetAncestor(actual, GA_ROOT))
            actual = root;
    }
    if (!floatingDockKeyboardSessionActive_)
        return actual;

    DWORD processId = 0;
    if (actual)
        GetWindowThreadProcessId(actual, &processId);
    const bool ownedByCurrentProcess =
        processId != 0 &&
        processId == GetCurrentProcessId();
    const bool taskWindow =
        actual && IsDockTaskWindow(actual);
    if (snowdesktop::floating_dock_rules::
            ShouldUseFloatingDockLogicalForeground(
                true,
                ownedByCurrentProcess,
                shellFileOperationInFlight_ > 0,
                taskWindow))
    {
        return floatingDockLogicalForegroundWindow_ &&
                IsWindow(
                    floatingDockLogicalForegroundWindow_)
            ? floatingDockLogicalForegroundWindow_
            : nullptr;
    }

    if (actual && !ownedByCurrentProcess && taskWindow)
        floatingDockLogicalForegroundWindow_ = actual;
    return actual;
}

/**
 * @brief 将隐藏输入窗口和 IMM 窗口锚定到宿主绘制的文本光标。
 *
 * 输入窗口平时位于屏幕外。宿主输入框获得焦点时，将这个 1x1 窗口移到
 * DirectWrite 光标位置，兼容依赖焦点窗口原点的输入法；同时显式设置组合
 * 窗口和候选窗口坐标，避免输入法回退到桌面左上角。
 */
void DesktopApp::UpdateHostInputImePosition()
{
    // IMM positioning must use the same proxy that receives the composition
    // messages. Floating Dock keyboard sessions focus their own input window.
    HWND imeInputHwnd = snowdesktop::private_pointer::FocusWindow();
    if (!imeInputHwnd || (imeInputHwnd != inputHwnd_ &&
        imeInputHwnd != floatingDockInputHwnd_))
    {
        imeInputHwnd = floatingDockKeyboardSessionActive_ &&
                floatingDockVisible_ && floatingDockInputHwnd_ &&
                IsWindow(floatingDockInputHwnd_)
            ? floatingDockInputHwnd_
            : inputHwnd_;
    }
    if (!imeInputHwnd || !IsWindow(imeInputHwnd))
        return;

    RECT caret{};
    bool hasCaret = widgetEngine_ &&
        widgetEngine_->GetFocusedHostInputCaretRect(caret);
    if (!hasCaret)
        if (auto* view = GetCategorizedPopupView(); view && view->IsSearchFocused())
        {
            const RECT popup = GetCollectionPopupRect(*GetOpenPopupWidget());
            CategorizedPopupScope scope(view, GetCategorizedPopupFrame(popup));
            hasCaret = view->GetSearchCaretRect(caret);
        }
    if (!hasCaret)
    {
        for (const auto& container : containers_)
        {
            const auto* searchable =
                dynamic_cast<const ScrollingItemWidget*>(
                    container.get());
            if (searchable &&
                searchable->GetSearchCaretRect(caret))
            {
                hasCaret = true;
                break;
            }
        }
    }
    if (!hasCaret || !hwnd_ || !IsWindow(hwnd_))
    {
        SetWindowPos(imeInputHwnd, nullptr, -32000, -32000, 1, 1,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
        return;
    }

    POINT origin{ caret.left, caret.top };
    ClientToScreen(hwnd_, &origin);
    HWND parent = GetParent(imeInputHwnd);
    if (parent && IsWindow(parent))
        ScreenToClient(parent, &origin);

    SetWindowPos(imeInputHwnd, HWND_TOP, origin.x, origin.y, 1, 1,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);

    const LONG caretHeight = std::max<LONG>(
        1, caret.bottom - caret.top);
    HIMC context = ImmGetContext(imeInputHwnd);
    if (!context)
        return;

    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = { 0, 0 };
    ImmSetCompositionWindow(context, &composition);

    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_EXCLUDE;
    candidate.ptCurrentPos = { 0, caretHeight };
    candidate.rcArea = { 0, 0, 1, caretHeight };
    ImmSetCandidateWindow(context, &candidate);
    ImmReleaseContext(imeInputHwnd, context);
}

HWND DesktopApp::ShellDialogOwnerHwnd() const
{
    if (controlHwnd_ && IsWindow(controlHwnd_))
        return controlHwnd_;
    return hwnd_;
}

bool DesktopApp::CreateDesktopOverlayWindow()
{
    auto fail = [this]() {
        if (hwnd_ && IsWindow(hwnd_))
            DestroyWindow(hwnd_);
        ResetDesktopWindowResources();
        return false;
    };

    HWND parent = desktopWindows_.host && IsWindow(desktopWindows_.host)
        ? desktopWindows_.host
        : GetDesktopWindow();

    hwnd_ = snowdesktop::CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED,
        L"SnowDesktopWindow", L"SnowDesktop",
        WS_POPUP, virtualLeft_, virtualTop_, virtualWidth_, virtualHeight_,
        nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return false;

    if (widgetAccessibilityProvider_)
        widgetAccessibilityProvider_->AttachWindow(hwnd_);

    AttachWindowToDesktopHost(parent);
    if (!CreateDesktopInputWindow(parent))
        return fail();

    if (FAILED(dcompDevice_->CreateTargetForHwnd(hwnd_, FALSE, &dcompTarget_)))
        return fail();
    if (FAILED(dcompDevice_->CreateVisual(&dcompVisual_)))
        return fail();
    dcompTarget_->SetRoot(dcompVisual_.Get());
    if (FAILED(EnsureDesktopOutputComposition()))
        return fail();
    if (desktopBackdropCompositor_.Initialize(hwnd_, !ExplorerRecoveryActive()))
    {
        nativeGlassPanelReadyLogged_ = false;
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Native desktop CompositionBackdropBrush initialized");
    }
    else
    {
        std::wstring message = L"Native desktop CompositionBackdropBrush unavailable: ";
        message += desktopBackdropCompositor_.LastError();
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message.c_str(), DiagnosticLogLevel::Warning);
    }

    if (HICON appIcon = LoadAppIcon())
    {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon));
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIcon));
    }

    RegisterOleDropTarget();
    ApplyNavigationHotkey();
    ApplyFloatingDockHotkey();
    ApplyDesktopPassthroughHotkey();
    RegisterShellChangeNotifications();
    StartDemoIconLoader();
    StartSteamWorkshopWatcher();
    SetTimer(hwnd_, kRecycleBinPollTimerId, kRecycleBinPollIntervalMs, nullptr);
    SetTimer(hwnd_, kWidgetRefreshTimerId, kWidgetRefreshIntervalMs, nullptr);
    SetTimer(hwnd_, kTaskbarRevealGuardTimerId,
        kTaskbarRevealGuardIntervalMs, nullptr);
    StartDockForegroundMonitor();

    // Every replacement overlay is preceded by ResetDesktopWindowResources,
    // which retires the scheduler tokens owned by the previous HWND. Rebind
    // here, after the new host is fully initialized, so both display-topology
    // recovery and Explorer recreation after system resume restore Lua widget
    // refresh, named-schedule and animation deadlines.
    if (widgetEngine_)
        widgetEngine_->RebindHostTimers();

    // Recovery prepares its first frame off screen and reveals it at handoff.
    if (ExplorerRecoveryActive()) return true;
    layer::ShowOverlay(hwnd_, SW_SHOWNOACTIVATE);
    ReconcileDesktopHoverState(
        snowdesktop::desktop_hover_rules::
            ReconcileMode::AllowImmediateActivation);
    InvalidateRect(hwnd_, nullptr, TRUE);
    UpdateWindow(hwnd_);
    return true;
}

/**
 * @brief 资源管理器重启后恢复桌面宿主连接
 *
 * 重新查找当前桌面窗口（WorkerW/Progman），将覆盖层窗口重新附加为子窗口，
 * 恢复 OLE 拖放注册与 Shell 变更通知，隐藏桌面图标。
 * 若原有窗口已失效则重建覆盖层窗口，并根据当前状态决定是否重载桌面项。
 */
void DesktopApp::RecoverDesktopHostAfterExplorerRestart(const DesktopWindows* confirmedDesktop)
{
    // Bootstrap owns initial attachment; Shell COM calls can dispatch this
    // callback while the main thread is intentionally detached from Explorer.
    if (exitRequested_ || desktopStartupPresentationPending_ ||
        graphicsDeviceRecovery_.Pending())
        return;

    // TaskbarCreated can be dispatched re-entrantly by a shell COM call made
    // during painting. Destroying the overlay between BeginDraw and EndDraw
    // leaves the DComp surface permanently in SURFACE_BEING_RENDERED state.
    // The independent control timer will retry as soon as this frame unwinds.
    if (compositionPaintInProgress_ || desktopHostRecoveryInProgress_)
        return;
    uiAnimationScheduler_.Cancel(desktopHostSettleCheck_.token);
    desktopHostSettleCheck_ = {};
    desktopHostRecoveryInProgress_ = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; }
    } resetRecovery{desktopHostRecoveryInProgress_};

    const auto refreshShellState = [this] {
        EndDesktopPassthrough();
        SyncSystemTaskbarSettingsFromWindows();
        if (controlHwnd_ && IsWindow(controlHwnd_))
            SetTimer(controlHwnd_, kDesktopHostWatchTimerId, kDesktopHostWatchIntervalMs, nullptr);
    };

    if (!customDesktopVisible_)
    {
        refreshShellState();
        if (!customDesktopVisible_ && explorerIconVisibility_.RestorePending())
            RestoreExplorerIcons();
        return;
    }

    const DesktopWindows current = confirmedDesktop ? *confirmedDesktop : FindDesktopWindows();
    const DesktopWindows previous = desktopWindows_;
    const HWND previousRender = hwnd_;
    const HWND previousParent = previousRender ? GetAncestor(previousRender, GA_PARENT) : nullptr;
    const DWORD candidatePid = layer::WindowProcessId(current.host);
    // Explorer may already have moved the overlay to another usable desktop
    // layer since the last successful snapshot.
    const HWND fallbackHost = layer::IsVisibleHost(previousParent, desktopHostExplorerProcessId_) &&
        layer::IsOverlayVisibleOnHost(previousRender, previousParent) ? previousParent : previous.host;
    const bool explorerChanged = candidatePid && desktopHostExplorerProcessId_ &&
        candidatePid != desktopHostExplorerProcessId_;
    const auto canKeepPreviousHost = [&] {
        return !explorerDesktopRecreatePending_ && candidatePid == desktopHostExplorerProcessId_ &&
            layer::IsVisibleHost(fallbackHost, candidatePid);
    };
    const auto candidateReady = [&] {
        return layer::IsHostReady(current.host, current.defView, candidatePid) &&
            (current.defView || current.host == fallbackHost || !canKeepPreviousHost());
    };
    const auto isAttached = [this](HWND host) {
        const HWND parent = layer::PresentationParent(hwnd_, host);
        return ExplorerRecoveryActive() ? layer::IsOverlayAttachedToHost(hwnd_, parent)
                                        : layer::IsOverlayVisibleOnHost(hwnd_, parent);
    };
    const auto report = [&](const wchar_t* outcome, bool attached) {
        if (!snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Rendering))
            return;
        static ULONGLONG nextPendingLog = 0;
        const ULONGLONG now = GetTickCount64();
        if (!attached && now < nextPendingLog)
            return;
        nextPendingLog = attached ? 0 : now + 30000;
        const HWND parent = hwnd_ ? GetAncestor(hwnd_, GA_PARENT) : nullptr;
        wchar_t message[416]{};
        swprintf_s(message, L"DesktopHostRecovery tick=%llu result=%ls previousRender=%p "
            L"previousParent=%p render=%p parent=%p host=%p defView=%p explorerPid=%lu "
            L"hostVisible=%d renderVisible=%d",
            now, outcome, previousRender, previousParent, hwnd_, parent, current.host,
            current.defView, candidatePid, current.host && IsWindowVisible(current.host),
            hwnd_ && IsWindowVisible(hwnd_));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message, DiagnosticLogLevel::Debug);
    };

    if (confirmedDesktop && candidateReady())
    {
        // The watcher confirmed the same live desktop view and renderer.
        // Explorer may already have moved the child. Keep its presentation,
        // input proxy, and Shell subscriptions while synchronizing the pair.
        const RECT bounds{ virtualLeft_, virtualTop_,
            virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_ };
        const HWND target = layer::PresentationParent(previousRender, current.host);
        if (layer::SyncOverlayHost(previousRender, target, bounds))
        {
            desktopBackdropCompositor_.Reattach(previousRender);
            if (exitRequested_ || !customDesktopVisible_ || hwnd_ != previousRender ||
                !candidateReady() || !isAttached(current.host))
            {
                report(L"host-sync-pending", false);
                return;
            }
            desktopWindows_ = current;
            report(previousParent == target ? L"retained-host" : L"moved-live-host", true);
            return;
        }
        report(L"host-sync-failed", false);
    }

    const auto restorePreviousHost = [&] {
        if (!exitRequested_ && customDesktopVisible_ && !desktopPassthroughActive_ &&
            canKeepPreviousHost() && hwnd_ && IsWindow(hwnd_) &&
            !isAttached(fallbackHost))
        {
            AttachWindowToDesktopHost(fallbackHost);
            if (isAttached(fallbackHost))
                InvalidateRect(hwnd_, nullptr, FALSE);
        }
    };

    // Explorer can move DefView or hide its parent while it switches desktop
    // layers. Leave a usable overlay in place and let the host timer retry.
    if (!candidateReady())
    {
        restorePreviousHost();
        report(L"waiting-for-host", false);
        return;
    }

    refreshShellState();
    if (exitRequested_ || !customDesktopVisible_ || graphicsDeviceRecovery_.Pending())
        return;
    if (!candidateReady())
    {
        restorePreviousHost();
        report(L"host-changed-before-attach", false);
        return;
    }

    // A surviving child can be reparented automatically across Explorer
    // generations while its old DirectComposition target stops presenting.
    if (explorerChanged || explorerDesktopRecreatePending_)
    {
        explorerDesktopRecreatePending_ = true;
        if (hwnd_ && IsWindow(hwnd_))
            DestroyWindow(hwnd_);
    }
    const bool reuseOverlay = hwnd_ && IsWindow(hwnd_);
    if (reuseOverlay)
    {
        AttachWindowToDesktopHost(current.host);
    }
    else
    {
        ResetDesktopWindowResources();
        if (exitRequested_ || !customDesktopVisible_ || !candidateReady())
        {
            report(L"host-changed-before-create", false);
            return;
        }
        desktopWindows_ = current;
        if (!CreateDesktopOverlayWindow())
        {
            desktopWindows_ = previous;
            report(L"overlay-create-failed", false);
            return;
        }
    }

    if (exitRequested_ || !customDesktopVisible_ ||
        !candidateReady() || !isAttached(current.host))
    {
        desktopWindows_ = previous;
        restorePreviousHost();
        report(L"attach-not-visible", false);
        return;
    }
    desktopWindows_ = current;
    explorerDesktopRecreatePending_ = false;
    desktopHostExplorerProcessId_ = candidatePid;
    if (reuseOverlay)
    {
        RegisterOleDropTarget();
        RegisterShellChangeNotifications();
    }
    StartRecycleBinWatcher();
    StartSteamWorkshopWatcher();
    report(L"attached", true);

    HideExplorerIcons();

    if (!mouseDown_ && !reloading_)
        ReloadItems(false);
    else if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);

    using InputPhase = DesktopInputRecoveryCheck::Phase;
    auto& inputCheck = desktopInputCheck;
    if (inputCheck.control == controlHwnd_ && inputCheck.phase == InputPhase::Recreating)
    {
        constexpr UINT kInputVerificationDelayMs = 200;
        const double checkAfter = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() +
            kInputVerificationDelayMs;
        inputCheck.phase = InputPhase::Verify;
        inputCheck.checkAfterMilliseconds = checkAfter;
        uiAnimationScheduler_.ScheduleOnce(kInputVerificationDelayMs,
            [this, control = controlHwnd_, checkAfter](snowdesktop::UiScheduleToken) {
                if (desktopInputCheck.control == control && desktopInputCheck.phase == InputPhase::Verify &&
                    desktopInputCheck.checkAfterMilliseconds == checkAfter)
                    WatchDesktopHost();
            });
    }
}

/**
 * @brief 定时监视桌面宿主窗口状态
 *
 * 检查桌面窗口及其宿主，立即处理宿主失效和 Explorer 重启。
 * 同一个 Explorer 移动桌面视图时，先确认新的宿主持续存在。
 */
void DesktopApp::WatchDesktopHost(HWND settledHost)
{
    if (exitRequested_ || desktopStartupPresentationPending_ || desktopHostRecoveryInProgress_)
        return;
    using InputPhase = DesktopInputRecoveryCheck::Phase;
    auto& inputCheck = desktopInputCheck;
    const auto stopInputProbe = [this] {
        if (desktopInputProbeToken)
            uiAnimationScheduler_.Cancel(std::exchange(desktopInputProbeToken, 0));
    };
    if (inputCheck.control != controlHwnd_)
    {
        stopInputProbe();
        inputCheck = {controlHwnd_};
    }
    ObserveExplorerRecovery();

    const auto cancelHostSettleCheck = [this] {
        uiAnimationScheduler_.Cancel(desktopHostSettleCheck_.token);
        desktopHostSettleCheck_ = {};
    };

    // Low-cost fallback for display-driver paths that do not broadcast the
    // usual display messages. This also catches a desktop child window that
    // Explorer left at the old virtual-screen bounds.
    PollDisplayTopology();

    if (!customDesktopVisible_)
    {
        stopInputProbe();
        inputCheck = {controlHwnd_};
        cancelHostSettleCheck();
        if (explorerIconVisibility_.RestorePending())
            RestoreExplorerIcons();
        TryFinishExplorerRecovery();
        if (!CanArrangeNativeDesktop() || ExplorerRecoveryActive() || nativeDesktopArrangeInFlight_ ||
            displayTopologyWindowSyncPending_ || HasActiveContextMenuSession())
            return;

        const auto native = FindDesktopWindows();
        DWORD explorerProcessId = 0;
        if (!native.listView || !IsWindowVisible(native.listView) ||
            !GetWindowThreadProcessId(native.listView, &explorerProcessId))
            return;
        const DWORD previousExplorer = nativeDesktopLayoutExplorerProcessId_;
        if (previousExplorer == explorerProcessId &&
            !snowdesktop::windows_desktop_layout::ShouldCaptureDesktopInput(
                GetForegroundWindow(), dockPreviousForegroundWindow_.load(), native.defView))
            return;

        // Adopt Explorer's current icons on first observation. Only a process
        // replacement seen while running may restore the previous Shell's layout.
        const bool restore = previousExplorer && previousExplorer != explorerProcessId;
        nativeDesktopArrangeInFlight_ = true;
        if (shellModelWork_.Submit(kNativeDesktopArrangeWorkKey,
                [explorerProcessId, previousExplorer, restore,
                    stop = nativeDesktopLayoutLifetime_.get_token()]() -> std::optional<HRESULT> {
                    if (restore)
                        return snowdesktop::windows_desktop_layout::RestoreSavedIconLayout(
                            explorerProcessId, previousExplorer, stop);
                    return snowdesktop::windows_desktop_layout::SaveManualIconLayout(explorerProcessId, stop) ?
                        S_OK : S_FALSE;
                }, [this, restore](std::optional<HRESULT> status) {
                    nativeDesktopArrangeInFlight_ = false;
                    const HRESULT result = status.value_or(E_FAIL);
                    if (restore && FAILED(result))
                    {
                        wchar_t message[128]{};
                        swprintf_s(message, L"Native desktop icon layout recovery failed: 0x%08lX",
                            static_cast<unsigned long>(result));
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message, DiagnosticLogLevel::Warning);
                    }
                    StartNextNativeDesktopArrangement();
                }, controlHwnd_, kBackgroundShellReadyMessage))
            nativeDesktopLayoutExplorerProcessId_ = explorerProcessId;
        else
            nativeDesktopArrangeInFlight_ = false;
        return;
    }

    if (!desktopInputProbeToken && controlHwnd_)
    {
        // Probe one point against the cached desktop. The normal host watch
        // resolves and validates the live shell only after a reported miss.
        constexpr UINT kDesktopInputProbeIntervalMs = 100;
        desktopInputProbeToken = uiAnimationScheduler_.ScheduleInterval(kDesktopInputProbeIntervalMs,
            [this](snowdesktop::UiScheduleToken) {
                if (desktopInputCheck.phase != InputPhase::Observe || !controlHwnd_ ||
                    exitRequested_ || !customDesktopVisible_ || desktopPassthroughActive_ ||
                    desktopModifierPassthrough_.IsOpen() || snowdesktop::private_pointer::Active() ||
                    desktopHostRecoveryInProgress_ || ExplorerRecoveryActive() || graphicsDeviceRecovery_.Pending() ||
                    reloading_ || HasActiveContextMenuSession())
                    return;

                POINT point{};
                if (GetCursorPos(&point) &&
                    layer::ProbeInputTarget(hwnd_, desktopWindows_.host, desktopWindows_.defView, point) ==
                        layer::InputTarget::Explorer)
                    WatchDesktopHost();
            });
    }

    // A pending Explorer restart must rebuild the DComp target even if Windows
    // automatically reparented the old HWND and it still reports as visible.
    // This also keeps the blurred background alive while desktop icons are
    // hidden by double-click.
    if (inputCheck.phase == InputPhase::Recreating ||
        explorerDesktopRecreatePending_ || !hwnd_ || !IsWindow(hwnd_))
    {
        RecoverDesktopHostAfterExplorerRestart();
        TryFinishExplorerRecovery();
        return;
    }

    DesktopWindows current = FindDesktopWindows();
    HWND currentHost = current.host;
    HWND parent = GetAncestor(hwnd_, GA_PARENT);
    const HWND presentation = layer::PresentationParent(hwnd_, currentHost);
    const bool separatePresentation = presentation && presentation != currentHost && presentation == parent;
    const bool parentMissing = parent == nullptr || !IsWindow(parent);
    const bool knownHostMissing = desktopWindows_.host == nullptr || !IsWindow(desktopWindows_.host);
    const bool knownListViewMissing = desktopWindows_.listView != nullptr &&
        !IsWindow(desktopWindows_.listView);
    const bool hostChanged = currentHost && IsWindow(currentHost) &&
        currentHost != desktopWindows_.host;
    const bool parentDetached = currentHost && IsWindow(currentHost) &&
        parent != presentation;
    const bool inputMissing = !inputHwnd_ || !IsWindow(inputHwnd_);
    const bool overlayHidden = !desktopPassthroughActive_ && !ExplorerRecoveryActive() &&
        !IsWindowVisible(hwnd_);
    const DWORD currentExplorerPid = layer::WindowProcessId(currentHost);
    const bool explorerChanged = currentExplorerPid && desktopHostExplorerProcessId_ &&
        currentExplorerPid != desktopHostExplorerProcessId_;

    const bool needsImmediateRecovery = parentMissing || knownHostMissing || knownListViewMissing ||
        inputMissing || overlayHidden || explorerChanged;
    // At logon Explorer may create its desktop WorkerW after our first
    // frame. A healthy direct attachment would otherwise stay in the live
    // host sync path forever, moving with DefView on every Win+D.
    if (!needsImmediateRecovery && parent == currentHost && !separatePresentation &&
        !desktopPassthroughActive_ && !ExplorerRecoveryActive() && !reloading_ &&
        !compositionPaintInProgress_ && !updatingDisplayTopology_ &&
        !graphicsDeviceRecovery_.Pending() && IsClassicSystemTaskbar() &&
        current.defView && layer::IsHostReady(currentHost, current.defView, currentExplorerPid))
    {
        const RECT bounds{virtualLeft_, virtualTop_,
            virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_};
        if (ClassicDesktopOwner(currentHost, bounds))
        {
            desktopHostRecoveryInProgress_ = true;
            AttachWindowToDesktopHost(currentHost);
            desktopHostRecoveryInProgress_ = false;
            if (layer::ClassicPresentationHost(hwnd_))
            {
                desktopWindows_ = current;
                cancelHostSettleCheck();
                ApplyFloatingDockLayerPolicy();
                return;
            }
        }
    }
    if (separatePresentation && !needsImmediateRecovery)
    {
        // DefView can migrate between two Explorer windows while the owned
        // render host is still valid. Update the shell view only.
        if (hostChanged && current.defView) desktopWindows_ = current;
        if (!desktopPassthroughActive_)
        {
            const RECT bounds{virtualLeft_, virtualTop_,
                virtualLeft_ + virtualWidth_, virtualTop_ + virtualHeight_};
            PositionClassicDesktopHost(presentation, currentHost, bounds, false);
            if (hostChanged && current.defView)
                ApplyFloatingDockLayerPolicy();
        }
    }
    else if (needsImmediateRecovery || hostChanged || parentDetached)
    {
        const bool canSyncLiveHost = !needsImmediateRecovery && !ExplorerRecoveryActive() &&
            !desktopPassthroughActive_ && current.defView && current.defView == desktopWindows_.defView &&
            currentExplorerPid == desktopHostExplorerProcessId_ &&
            layer::IsVisibleHost(parent, currentExplorerPid);
        namespace minimize = snowdesktop::dock_minimize;
        const DWORD showDesktopAction = canSyncLiveHost && parentDetached
            ? minimize::CurrentShowDesktopAction(controlHwnd_) : 0;
        // Give a manual move time to settle and let Explorer finish its most
        // recent Show Desktop action. An already moved child only needs sync.
        if (canSyncLiveHost && parentDetached && (currentHost != settledHost || showDesktopAction))
        {
            if (desktopHostSettleCheck_.host != currentHost)
            {
                cancelHostSettleCheck();
                constexpr UINT kDesktopHostSettleMs = 400;
                const UINT settleDelay = currentHost == settledHost ? USER_TIMER_MINIMUM : kDesktopHostSettleMs;
                const DWORD actionRemaining = showDesktopAction ? showDesktopAction - GetTickCount() : 0;
                const UINT delay = actionRemaining <= minimize::kShowDesktopActionTimeoutMs
                    ? std::max(settleDelay, static_cast<UINT>(actionRemaining)) : settleDelay;
                const auto token = uiAnimationScheduler_.ScheduleOnce(delay,
                    [this, currentHost](snowdesktop::UiScheduleToken) {
                        desktopHostSettleCheck_ = {};
                        WatchDesktopHost(currentHost);
                    });
                if (token)
                    desktopHostSettleCheck_ = {currentHost, token};
            }
            if (desktopHostSettleCheck_.token || showDesktopAction)
                return;
        }
        if (!canSyncLiveHost)
        {
            RecoverDesktopHostAfterExplorerRestart();
            TryFinishExplorerRecovery();
            return;
        }
        RecoverDesktopHostAfterExplorerRestart(&current);
        if (desktopWindows_.host != currentHost ||
            !layer::IsOverlayVisibleOnHost(hwnd_, layer::PresentationParent(hwnd_, currentHost)))
            return;
        // Continue with the normal relative Z-order and input checks.
    }
    cancelHostSettleCheck();

    if (current.listView && IsWindow(current.listView) && IsWindowVisible(current.listView))
    {
        desktopWindows_ = current;
        HideExplorerIcons();
    }

    if (!desktopPassthroughActive_ && !reloading_ && !snowdesktop::private_pointer::Active() &&
        !dragDropController_.IsTransportActive() && !HasActiveContextMenuSession() &&
        layer::CancelHiddenDesktopListCapture(current.defView, current.listView))
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
            L"DesktopCaptureRecovery: cancellation requested for the hidden Explorer desktop list",
            DiagnosticLogLevel::Debug);
    }

    // Explorer can raise its still-valid DefView without changing our parent,
    // HWND or bounds. Hiding its ListView alone leaves that view in front of
    // the renderer and capable of receiving the desktop's mouse input.
    const bool interactionActive = mouseDown_ || marqueeActive_ ||
        middleButtonWidgetMove_ || detailColumnResizeActive_ ||
        luaWidgetPanelMouseDown_ || widgetAction_ != WidgetAction::None ||
        dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        snowdesktop::private_pointer::Capture() != nullptr || HasActiveContextMenuSession();
    const auto recovery = layer::TryRestore(hwnd_, currentHost, current.defView,
        {customDesktopVisible_, !desktopPassthroughActive_ &&
            !compositionPaintInProgress_ && !updatingDisplayTopology_ && !reloading_,
            interactionActive});
    if (recovery.status == layer::Status::Restored)
    {
        desktopBackdropCompositor_.Reattach(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        BeginDesktopInteractionTrace(L"desktop-layer-recovered");
    }
    static ULONGLONG nextFailureDiagnostic = 0;
    const ULONGLONG now = GetTickCount64();
    if (recovery.status == layer::Status::Restored ||
        (recovery.status == layer::Status::Failed && now >= nextFailureDiagnostic))
    {
        const bool restored = recovery.status == layer::Status::Restored;
        nextFailureDiagnostic = restored ? 0 : now + 30000;
        wchar_t message[384]{};
        swprintf_s(message,
            L"DesktopLayerRecovery result=%ls render=%p host=%p defView=%p previous=%p insertAfter=%p error=%lu",
            restored ? L"restored" : L"failed", hwnd_, currentHost,
            current.defView, recovery.previous, recovery.insertAfter, recovery.error);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input, message,
            restored ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
    }
    TryFinishExplorerRecovery();

    // WM_TIMER on the control window still runs when Explorer owns the pointer.
    // Input can be lost even when the renderer is above DefView in Win32 Z order.
    if (inputCheck.view != current.defView) inputCheck = {controlHwnd_};
    if (recovery.status != layer::Status::Unchanged || interactionActive ||
        ExplorerRecoveryActive() || graphicsDeviceRecovery_.Pending() ||
        desktopModifierPassthrough_.IsOpen() || snowdesktop::private_pointer::Active() ||
        compositionPaintInProgress_ || desktopWidgetCompositionDrawInProgress_ ||
        compositionCommitPending_ || updatingDisplayTopology_ || displayTopologyWindowSyncPending_ ||
        renameController_.IsActive() || luaInlineEdit_ || !DesktopInputRecoveryIdle())
        return;

    const double inputCheckNow = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
    if (inputCheckNow + 0.05 < inputCheck.checkAfterMilliseconds)
        return;

    POINT point = inputCheck.point;
    if (inputCheck.phase == InputPhase::Observe && !GetCursorPos(&point)) return;
    const auto target = layer::ProbeInputTarget(hwnd_, currentHost, current.defView, point);
    if (inputCheck.phase == InputPhase::Verify || inputCheck.phase == InputPhase::WaitForHealthy)
    {
        if (target == layer::InputTarget::Unknown) return;
        if (target == layer::InputTarget::Overlay)
        {
            WriteDiagnosticLogEntry(L"DesktopInputRecovery result=restored; replacement owns pointer hit");
            inputCheck = {controlHwnd_};
        }
        // A quick check can confirm success. Give a still-native hit the
        // normal host-watch interval to settle before recording failure.
        else if (inputCheck.phase == InputPhase::Verify &&
            inputCheckNow >= inputCheck.checkAfterMilliseconds + kDesktopHostWatchIntervalMs)
        {
            WriteDiagnosticLogEntry(L"DesktopInputRecovery result=still-native after desktop recreation",
                DiagnosticLogLevel::Warning);
            inputCheck.phase = InputPhase::WaitForHealthy;
        }
        return;
    }

    if (target != layer::InputTarget::Explorer) return;

    wchar_t message[256]{};
    swprintf_s(message, L"DesktopInputRecovery result=recreating render=%p host=%p defView=%p point=%ld,%ld",
        hwnd_, currentHost, current.defView, point.x, point.y);
    WriteDiagnosticLogEntry(message, DiagnosticLogLevel::Warning);
    inputCheck = {controlHwnd_, current.defView, point, 0.0, InputPhase::Recreating};
    desktopHostRecoveryInProgress_ = true;
    const BOOL destroyed = DestroyWindow(hwnd_);
    desktopHostRecoveryInProgress_ = false;
    if (destroyed)
        RecoverDesktopHostAfterExplorerRestart();
    else
    {
        inputCheck.phase = InputPhase::WaitForHealthy;
        WriteDiagnosticLogEntry(L"DesktopInputRecovery result=destroy-failed", DiagnosticLogLevel::Warning);
    }
}

/**
 * @brief 请求退出应用程序
 *
 * 设置退出标志，恢复资源管理器桌面图标，销毁主窗口触发 WM_DESTROY，
 * 或直接执行清理流程（保存布局槽位、移除托盘图标、重置资源）
 * 并发送 PostQuitMessage 退出消息循环。
 */
void DesktopApp::InvalidateAllWidgetSlots()
{
    UpdateWidgetHoverExpansion(lastMousePoint_);
    for (auto& c : containers_)
    {
        c->InvalidateSlots();
        // Changing the global title-bar position can restore a saved fold.
        // Do not retain a search caret inside content that just became hidden.
        auto* searchable = dynamic_cast<ScrollingItemWidget*>(c.get());
        if (searchable && searchable->IsCollapsed())
            searchable->SetSearchFocused(false);
    }
    if (keyboardNavInsideWidget_ && keyboardNavWidgetIndex_ < widgets_.size() &&
        IsWidgetCollapsed(widgets_[keyboardNavWidgetIndex_]))
        SelectWidgetOnly(keyboardNavWidgetIndex_);
}

void DesktopApp::RequestExit()
{
    if (exitRequested_ || layoutExitSaveInProgress_)
        return;
    // Another instance can send WM_CLOSE and then wait for this process to exit.
    // Acknowledge receipt before the layout recovery prompt can enter a modal loop.
    if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_REPLIED)) == ISMEX_SEND)
        ReplyMessage(0);
    if (settingsWindow_ && settingsWindow_->IsVisible() &&
        !settingsWindow_->FlushPendingChanges())
    {
        return;
    }
    if (ConfirmLayoutSaveForExit()) CompleteExitRequest();
}

void DesktopApp::CompleteExitRequest()
{
    if (exitRequested_) return;
    SaveFolderPreviewView();
    exitRequested_ = true;
    nativeDesktopLayoutLifetime_.request_stop();
    explorerRecovery_.reset();
    steamPresenceService_.reset();
    if (steamEntitlementService_) steamEntitlementService_->Stop();
    dataCleanupWorker_.Stop();
    // A confirmation may be pumping messages inside task dispatch. Invalidate
    // tasks now, keeping the engine alive until that modal stack has unwound.
    if (widgetEngine_) widgetEngine_->BeginTaskShutdown();
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, (L"Application exit begin: pid=" +
        std::to_wstring(GetCurrentProcessId()) + L" restart=" +
        std::to_wstring(preparedRestart_ != nullptr)).c_str());
    shellLaunchWorker_.Stop();
    shellElevationWorker_.Stop();
    StopShellFileOperationWorker();
    StopUrlDropDownloadWorker();
    StopWebsiteIconWorker();
    quickNavigation_->everythingSearch.Stop();
    StopQuickNavigationAppIndexing();
    StopDemoIconLoader();
    if (nativeDesktopArrangeInFlight_)
    {
        if (shellModelWork_.CancelQueued(kNativeDesktopArrangeWorkKey))
            nativeDesktopArrangeInFlight_ = false;
        else
            shellModelWork_.Drain(std::chrono::milliseconds(4), kNativeDesktopArrangeWorkKey);
    }
    StopIconLoader();
    RestoreExplorerIconsOnExit();
    if (!customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled &&
        !snowdesktop::debug_profile::Enabled())
    {
        // Capture before destroying any desktop windows or releasing AppBars.
        const auto handoffDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1800);
        std::optional<snowdesktop::windows_desktop_layout::Snapshot> nativeLayout;
        const auto native = FindDesktopWindows();
        DWORD explorerProcessId = 0;
        if (native.listView && IsWindowVisible(native.listView))
            GetWindowThreadProcessId(native.listView, &explorerProcessId);
        if (explorerProcessId && !nativeDesktopArrangeInFlight_)
            nativeLayout = snowdesktop::windows_desktop_layout::CaptureAndSaveCurrentIconLayout(
                explorerProcessId, std::chrono::milliseconds(900));
        if (explorerProcessId && !nativeLayout)
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell,
                L"Native desktop icon layout could not be captured and saved at exit", DiagnosticLogLevel::Warning);

        const bool releaseAppBar = nativeLayout && std::ranges::any_of(gridPages_, [this](const GridPage& page) {
            RECT screen = page.bounds;
            OffsetRect(&screen, virtualLeft_, virtualTop_);
            const HMONITOR monitor = MonitorFromRect(&screen, MONITOR_DEFAULTTONULL);
            return monitor && ((dockAppBars_ && dockAppBars_->ApprovedArea(monitor).has_value()) ||
                (statusBar_ && statusBar_->RegisteredAppBarWindow(monitor)));
        });
        if (releaseAppBar)
        {
            dockAppBars_.reset();
            statusBar_.reset();
            const HRESULT handoff = snowdesktop::windows_desktop_layout::HandOffIconLayoutOnExit(
                std::move(*nativeLayout), handoffDeadline);
            if (FAILED(handoff))
            {
                wchar_t message[128]{};
                swprintf_s(message, L"Native desktop icon layout handoff failed at exit: 0x%08lX",
                    static_cast<unsigned long>(handoff));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message, DiagnosticLogLevel::Warning);
            }
        }
    }
    if (hwnd_ && IsWindow(hwnd_))
    {
        DestroyWindow(hwnd_);
        return;
    }

    RemoveTrayIcon();
    ResetDesktopWindowResources();
    if (controlHwnd_ && IsWindow(controlHwnd_))
        DestroyWindow(controlHwnd_);
    else
        PostQuitMessage(0);
}

bool DesktopApp::RequestRestart()
{
    if (exitRequested_ || preparedRestart_ || layoutExitSaveInProgress_) return false;
    if (settingsWindow_ && settingsWindow_->IsVisible() &&
        !settingsWindow_->FlushPendingChanges())
    {
        return false;
    }

    wchar_t exePath[MAX_PATH * 4]{};
    const DWORD pathLen = GetModuleFileNameW(
        nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (pathLen == 0 || pathLen >= std::size(exePath))
    {
        snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_ ? controlHwnd_ : hwnd_,
            _LW("app.run.no_path"), _LW("app.run.restart_failed"),
            MB_OK | MB_ICONERROR);
        return false;
    }

    auto restart = std::make_unique<
        snowdesktop::single_instance::PreparedRestart>();
    const DWORD error = restart->Prepare(std::wstring_view(exePath, pathLen));
    if (error != ERROR_SUCCESS)
    {
        std::wstring message =
            _LFW("app.run.restart_error", std::to_wstring(error));
        snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_ ? controlHwnd_ : hwnd_, message.c_str(),
            _LW("app.run.restart_failed"), MB_OK | MB_ICONERROR);
        return false;
    }
    if (!ConfirmLayoutSaveForExit()) return false;

    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, (L"Application restart prepared: pid=" +
        std::to_wstring(GetCurrentProcessId()) + L" child=" +
        std::to_wstring(restart->ProcessId())).c_str());
    preparedRestart_ = std::move(restart);
    // Settings were already flushed above. A second flush after child creation
    // could reject exit and leave a restart waiting for a host that stays open.
    CompleteExitRequest();
    return true;
}
