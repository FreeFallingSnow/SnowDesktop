#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "dock/dock_fullscreen_policy.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "app/navigation/quick_navigation_state.h"
#include "navigation/navigation_settings.h"
#include "dock/dock_window_preview.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_settings_rules.h"
#include "diagnostics/diagnostic_log.h"
#include "settings/animation_settings.h"
#include "shell/native_start_menu.h"
#include "system/panel/system_panel.h"
#include "dock/dock_external_minimize.h"
#include "app/dock/persistent_dock_host.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "app/popup/reserved_layer_repair.h"
#include "platform/window_observation.h"
#include "platform/window_support/window_support_runtime.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "dock_input_diagnostics.h"
#include <algorithm>
#include <array>

// Floating-Dock hotkey and edge-swipe lifecycle.

void DesktopApp::ScheduleReservedLayerSettleCheck(unsigned sample)
{
    constexpr std::array<UINT, 7> delays{250, 500, 1000, 2000, 4000, 8000, 8000};
    if (sample >= delays.size() || exitRequested_ || desktopStartupPresentationPending_ ||
        (!dockAppBars_ && !statusBar_))
        return;
    if (sample == 0)
    {
        uiAnimationScheduler_.Cancel(reservedLayerSettleToken_);
        reservedLayerStartupChecksStarted_ = true;
    }

    // Explorer and the desktop may still reorder windows after a successful
    // early check. Sample for a bounded period without relying on user input.
    reservedLayerSettleToken_ = uiAnimationScheduler_.ScheduleOnce(delays[sample],
        [this, sample](snowdesktop::UiScheduleToken) {
            reservedLayerSettleToken_ = 0;
            ScheduleReservedLayerCheck();
            ScheduleReservedLayerSettleCheck(sample + 1);
        });
}

void DesktopApp::ScheduleReservedLayerCheck(snowdesktop::UiScheduleToken retryOf)
{
    if (exitRequested_ || desktopStartupPresentationPending_ || reservedLayerCheckActive_ ||
        reservedLayerCheckToken_ || (!dockAppBars_ && !statusBar_) ||
        GetTickCount64() < reservedLayerCheckCooldownUntil_)
        return;
    if (!reservedLayerStartupChecksStarted_) ScheduleReservedLayerSettleCheck();

    // Coalesce Shell and window events. A failed placement gets one delayed
    // retry, so a competing window cannot cause a continuous restack loop.
    reservedLayerCheckToken_ = uiAnimationScheduler_.ScheduleOnce(retryOf ? 240u : 100u,
        [this, retryOf](snowdesktop::UiScheduleToken token) {
            reservedLayerCheckToken_ = 0;
            if (RepairReservedLayers(nullptr, {retryOf ? retryOf : token, retryOf != 0})) return;
            if (!retryOf) ScheduleReservedLayerCheck(token);
            // Native reorder events from the repair can arrive asynchronously.
            else reservedLayerCheckCooldownUntil_ = GetTickCount64() + 1000;
        });
}

bool DesktopApp::RepairReservedLayers(HMONITOR monitor, snowdesktop::window_observation::ReservedLayerPass pass)
{
    if (exitRequested_ || desktopStartupPresentationPending_ || ExplorerRecoveryActive() ||
        desktopPassthroughActive_ || reservedLayerCheckActive_ || HasActiveContextMenuSession())
        return true;

    reservedLayerCheckActive_ = true;
    struct ResetCheck { bool& active; ~ResetCheck() { active = false; } } reset{reservedLayerCheckActive_};
    namespace order = snowdesktop::window_observation;
    bool restored = !statusBar_ || statusBar_->RepairReservedLayers(monitor, pass);
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || (monitor && monitor != host->monitor) || !host->frameReady ||
            !IsWindowVisible(host->hwnd) || !host->container || host->container->IsMergedWithStatusBar())
            continue;

        if (!host->ShouldKeepReservedFloatingLayer())
        {
            // A summoned Dock may yield to a moving overlay, but only its
            // presentation policy can promote it out of the desktop band.
            if (host->active && snowdesktop::popup_window_pair_z_order::IsTopmost(host->hwnd) &&
                !snowdesktop::reserved_layer::PreserveExternalOverlays(host->hwnd, &host->backdrop, nullptr))
                restored = false;
            continue;
        }
        if (!host->reservedLayerRepair.Run(snowdesktop::reserved_layer::Surface::Dock, pass, host->monitor, host->hwnd,
            host->backdrop, nullptr, host->reservedLayerRestackPending,
            [&] { return RecheckFullscreenSource(host->monitor).has_value(); }))
            restored = false;
    }

    const auto* dock = collectionPopupDockHost_;
    if (popupAnchoredToDock_ && dock && dock->active && (!monitor || monitor == dock->monitor) &&
        IsWindowVisible(floatingPopupHwnd_) && ShouldShowFloatingPopupWindow() &&
        (dock->ShouldKeepReservedFloatingLayer() ||
            (dock->presentationMerged && statusBar_ && statusBar_->RegisteredAppBarWindow(dock->monitor))))
    {
        const auto inspect = [&] {
            return order::InspectReservedLayer(dock->monitor, floatingPopupHwnd_,
                collectionPopupBackdropCompositor_.PopupBackdropWindow());
        };
        auto result = inspect();
        if (result.issue != order::LayerIssue::None && !RecheckFullscreenSource(dock->monitor))
        {
            result = snowdesktop::reserved_layer::RepairBackdrop(dock->monitor, floatingPopupHwnd_,
                collectionPopupBackdropCompositor_, nullptr, result);
            if (result.issue == order::LayerIssue::ContentBand || result.issue == order::LayerIssue::OrdinaryAbove)
            {
                ApplyFloatingPopupLayerPolicy();
                result = inspect();
            }
            if (result.issue != order::LayerIssue::None) restored = false;
        }
    }
    return restored;
}

bool DesktopApp::FullscreenBlocksDockReveal(DockRevealSource source, HMONITOR monitor) const
{
    if (ExplorerRecoveryActive()) return true;
    if (!monitor) return false;
    const auto fullscreen = RecheckFullscreenSource(monitor);
    auto policy = dockSettings_.fullscreenPolicy;
    if (fullscreen && !dockSettings_.fullscreenExceptions.empty())
    {
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, fullscreen->process);
        if (process)
        {
            wchar_t path[32768]{};
            DWORD length = static_cast<DWORD>(std::size(path));
            if (QueryFullProcessImageNameW(process, 0, path, &length))
                policy = snowdesktop::dock_fullscreen::SelectPolicy(policy, dockSettings_.fullscreenExceptions, path);
            CloseHandle(process);
        }
        // A failed process query retains the global protection level.
    }
    // Resolving an executable can cross a source change on this monitor.
    // Do not apply the previous application's exception to the new source.
    if (fullscreen && !dockSettings_.fullscreenExceptions.empty())
    {
        const auto current = RecheckFullscreenSource(monitor);
        if (!current) return false;
        if (current->window != fullscreen->window || current->process != fullscreen->process) return true;
    }
    return snowdesktop::dock_fullscreen::BlocksReveal(policy,
        source, fullscreen.has_value());
}

LRESULT CALLBACK DesktopApp::FloatingDockEdgeSwipeMouseHookProc(
    int code, WPARAM message, LPARAM data)
{
    if (code == HC_ACTION &&
        (message == WM_LBUTTONDOWN ||
         message == WM_LBUTTONUP ||
         message == WM_RBUTTONDOWN ||
         message == WM_RBUTTONUP ||
         message == WM_MBUTTONDOWN ||
         message == WM_MBUTTONUP ||
         message == WM_XBUTTONDOWN ||
         message == WM_XBUTTONUP))
    {
        snowdesktop::dock_input_diagnostics::ObserveMouse(message, data);
        floatingDockEdgeSwipeMouseActivity_.store(
            true, std::memory_order_relaxed);
    }
    return CallNextHookEx(nullptr, code, message, data);
}

bool DesktopApp::StartFloatingDockEdgeSwipeMouseMonitor()
{
    if (floatingDockEdgeSwipeMouseHook_)
        return true;

    floatingDockEdgeSwipeMouseActivity_.store(
        false, std::memory_order_relaxed);
    if (floatingDockEdgeSwipeMouseHook_.Start(
            instance_, &DesktopApp::FloatingDockEdgeSwipeMouseHookProc))
        return true;

    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
        L"Floating Dock edge-swipe mouse hook FAILED", DiagnosticLogLevel::Warning);
    return false;
}

void DesktopApp::StopFloatingDockEdgeSwipeMouseMonitor()
{
    floatingDockEdgeSwipeMouseHook_.Stop();
    floatingDockEdgeSwipeMouseActivity_.store(
        false, std::memory_order_relaxed);
}

void DesktopApp::UnregisterFloatingDockHotkey()
{
    StopFloatingDockEdgeSwipeMouseMonitor();
    if (floatingDockHotkeyRegistered_ && floatingDockHotkeyHwnd_)
        UnregisterHotKey(
            floatingDockHotkeyHwnd_, kFloatingDockHotkeyId);
    if (floatingDockEdgeSwipeHwnd_ &&
        IsWindow(floatingDockEdgeSwipeHwnd_))
    {
        KillTimer(
            floatingDockEdgeSwipeHwnd_,
            kFloatingDockEdgeSwipeTimerId);
    }
    floatingDockHotkeyRegistered_ = false;
    floatingDockHotkeyHwnd_ = nullptr;
    floatingDockEdgeSwipeHwnd_ = nullptr;
    floatingDockEdgeSwipeDetector_.Reset();
    floatingDockPointerButtonsDown_ = 0;
    floatingDockExternalPointerDrag_.Reset();
    SetNativeExternalDragReveal(false);
}

void DesktopApp::SetNativeExternalDragReveal(bool active)
{
    if (std::exchange(nativeExternalDragReveal_, active) != active && nativeWidgets_)
        nativeWidgets_->RefreshInteraction();
}

void DesktopApp::ApplyFloatingDockHotkey()
{
    UnregisterFloatingDockHotkey();
    if (!dockSettings_.showWindowPreviews) HideDockWindowPreview();
    for (const auto& host : persistentDockHosts_)
        if (host) host->edgeHoverRequested = false;

    const bool edgeSwipeEnabled =
        snowdesktop::dock_settings_rules::
            IsFloatingEdgeSwipeEnabled(
                dockSettings_.showOnlyWhenSummoned ||
                    dockSettings_.lastMonitorOverride.showOnlyWhenSummoned.value_or(false) ||
                    dockSettings_.otherMonitorOverride.showOnlyWhenSummoned.value_or(false),
                dockSettings_.floatingEdgeSwipeEnabled);
    const auto inputPolicy =
        snowdesktop::floating_dock_rules::ResolveFloatingDockInputPolicy(
            generalSettings_.dockEnabled,
            dockSettings_.floatingShortcutMode,
            edgeSwipeEnabled);

    // A settings apply starts a fresh passive session in either display mode.
    {
        bool passiveStateChanged = false;
        for (const auto& host : persistentDockHosts_)
        {
            if (!host)
                continue;
            passiveStateChanged = passiveStateChanged ||
                host->passivelyRevealed;
            host->passivelyRevealed = false;
            host->passiveRevealTick = 0;
            host->passiveLeaveStartTick = 0;
        }
        if (passiveStateChanged)
        {
            RefreshFloatingDockVisibilityState();
            UpdatePersistentDockHostVisibility();
        }
    }

    if (inputPolicy.closeFloatingDocks)
        CloseAllFloatingDocks();
    if (!inputPolicy.monitorPointer && !generalSettings_.nativeStorageWidgetsEnabled)
        return;

    // Register on the independent top-level control window. The desktop input
    // HWND is a 1x1 child of Explorer's current desktop host and can be
    // reparented or recreated while Explorer settles, which makes it a poor
    // long-lived WM_HOTKEY endpoint.
    HWND target =
        controlHwnd_ && IsWindow(controlHwnd_)
            ? controlHwnd_
            : (inputHwnd_ && IsWindow(inputHwnd_)
                ? inputHwnd_ : hwnd_);
    if (!target)
        return;

    if (inputPolicy.registerHotkey)
    {
        const UINT hotkeyModifiers =
            dockSettings_.floatingHotkeyModifiers |
            MOD_NOREPEAT;
        floatingDockHotkeyRegistered_ =
            RegisterHotKey(target, kFloatingDockHotkeyId,
                hotkeyModifiers,
                dockSettings_.floatingHotkeyVirtualKey) != FALSE;
        NavigationSettings hotkeyTextSettings;
        hotkeyTextSettings.modifiers =
            dockSettings_.floatingHotkeyModifiers;
        hotkeyTextSettings.virtualKey =
            dockSettings_.floatingHotkeyVirtualKey;
        const std::wstring hotkeyText =
            FormatNavigationHotkey(hotkeyTextSettings);
        if (floatingDockHotkeyRegistered_)
        {
            floatingDockHotkeyHwnd_ = target;
            const std::wstring message =
                L"Floating Dock hotkey " + hotkeyText +
                L" registered";
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message.c_str());
        }
        else
        {
            const std::wstring message =
                L"Floating Dock hotkey " + hotkeyText +
                L" registration failed";
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message.c_str(), DiagnosticLogLevel::Warning);
        }
    }

    // This lightweight control timer serves passive drag-edge reveal,
    // optional edge-swipe recognition and mandatory outside-click dismissal.
    // Keeping them in one sampler prevents competing GetAsyncKeyState calls
    // from consuming the same click transition. It also remains available
    // while a hidden Dock HWND cannot receive mouse or OLE drag messages,
    // and when associated surfaces promote a Dock with no summon triggers.
    if (SetTimer(
            target, kFloatingDockEdgeSwipeTimerId,
            kFloatingDockEdgeSwipeIntervalMs,
            nullptr) != 0)
    {
        floatingDockEdgeSwipeHwnd_ = target;
        if (inputPolicy.monitorEdgeSwipe)
            StartFloatingDockEdgeSwipeMouseMonitor();
    }
}

bool DesktopApp::PersistentDockHost::HasActiveAssociatedSurface() const
{
    if (owner->IsDockStartMenuActive(monitor) ||
        owner->collectionPopupDockHost_ == this ||
        owner->quickNavigationDockHost_ == this)
        return true;

    const RECT& anchor = owner->dockWindowPreviewAnchorScreen_;
    if (owner->dockWindowPreview_ && owner->dockWindowPreview_->IsVisible() && !IsRectEmpty(&anchor))
    {
        const POINT center{(anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2};
        if (MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST) == monitor)
            return true;
    }

    using snowdesktop::floating_dock_rules::IsMenuOwnedByDock;
    return IsMenuOwnedByDock(snowdesktop::modern_menu::ActiveRootWindow(), hwnd) ||
        IsMenuOwnedByDock(
            owner->shellPopupTrackerOwnerHwnd_.load(std::memory_order_acquire), hwnd);
}

bool DesktopApp::UpdatePassiveDragRevealHosts(
    POINT cursorScreen)
{
    if (desktopPassthroughActive_ || ExplorerRecoveryActive() || !generalSettings_.dockEnabled)
    {
        return false;
    }

    const ULONGLONG now = GetTickCount64();
    const bool internalDragActive =
        dragSession_.IsActive() ||
        (widgetAction_ == WidgetAction::Move &&
            mouseDownWidgetIndex_ < widgets_.size());
    const bool oleDragActive =
        dragDropController_.IsTransportActive() || floatingDockExternalPointerDrag_.Active();
    const bool dragRevealActive =
        internalDragActive || oleDragActive;
    bool passiveDragRevealedThisSample = false;

    for (const auto& ownedHost : persistentDockHosts_)
    {
        if (!ownedHost || !ownedHost->active ||
            !ownedHost->container)
        {
            continue;
        }
        PersistentDockHost& host = *ownedHost;
        // Only a current reveal request or an existing passive reveal can
        // enter or leave this presentation. Keep idle hosts out of geometry
        // and fullscreen queries.
        if (!dragRevealActive && !host.edgeHoverRequested && !host.passivelyRevealed &&
            host.passiveLeaveStartTick == 0)
            continue;
        if (!IsDockStartMenuActive(host.monitor) &&
            FullscreenBlocksDockReveal(DockRevealSource::Gesture, host.monitor))
        {
            host.edgeHoverRequested = false;
            if (host.passivelyRevealed)
            {
                host.passivelyRevealed = false;
                host.passiveRevealTick = host.passiveLeaveStartTick = 0;
                RefreshFloatingDockVisibilityState();
                UpdatePersistentDockHostVisibility(host);
            }
            continue;
        }
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        if (!host.monitor ||
            !GetMonitorInfoW(host.monitor, &monitorInfo))
        {
            host.passiveLeaveStartTick = 0;
            continue;
        }

        RECT dockScreenRect = host.dockRect;
        if (hwnd_ && IsWindow(hwnd_))
        {
            MapWindowPoints(
                hwnd_, nullptr,
                reinterpret_cast<POINT*>(&dockScreenRect), 2);
        }
        else
        {
            OffsetRect(
                &dockScreenRect,
                virtualLeft_, virtualTop_);
        }
        const bool merged = host.container->IsMergedWithStatusBar();
        RECT edgeScreenRect = dockScreenRect;
        if (merged && statusBar_)
            if (const auto strip = statusBar_->MergedStripBounds(host.monitor)) edgeScreenRect = *strip;

        UINT dpiX = 96;
        UINT dpiY = 96;
        if (FAILED(GetDpiForMonitor(
                host.monitor, MDT_EFFECTIVE_DPI,
                &dpiX, &dpiY)))
        {
            dpiX = 96;
        }
        const int edgeBand =
            snowdesktop::floating_dock_rules::
                ScaleEdgeSwipeDip(
                    snowdesktop::floating_dock_rules::
                        kPassiveDragRevealEdgeBandDip,
                    dpiX);
        const bool pointerInEdgeProjection =
            snowdesktop::floating_dock_rules::
                IsPointInDockEdgeProjection(
                    cursorScreen,
                    monitorInfo.rcMonitor,
                    edgeScreenRect,
                    host.container->Position(),
                    edgeBand);
        const bool passiveDragRevealRequested =
            snowdesktop::floating_dock_rules::
                ShouldPassivelyRevealDockForDragAtEdge(
                    pointerInEdgeProjection,
                    internalDragActive,
                    oleDragActive) || host.edgeHoverRequested;
        host.edgeHoverRequested = false;
        const bool pointerInEdgeCorridor =
            snowdesktop::floating_dock_rules::
                IsPointInDockEdgeCorridor(
                    cursorScreen,
                    monitorInfo.rcMonitor,
                    edgeScreenRect,
                    host.container->Position());

        const bool keepPassiveDragReveal =
            host.HasActiveAssociatedSurface() || pointerInEdgeCorridor ||
            PtInRect(&dockScreenRect, cursorScreen) ||
            (merged && ((statusBar_ && statusBar_->HasInteractionSession(host.monitor)) ||
                pointerInEdgeCorridor ||
                snowdesktop::floating_dock_rules::IsPointInMergedDockInteraction(
                    cursorScreen, dockScreenRect, edgeScreenRect))) ||
            (dragRevealActive &&
                pointerInEdgeCorridor);
        const bool leaveDelayElapsed =
            snowdesktop::floating_dock_rules::
                HasPassiveDragLeaveDelayElapsed(
                    host.passiveLeaveStartTick,
                    now);
        const auto action =
            snowdesktop::floating_dock_rules::
                ResolvePassiveDragRevealUpdate(
                    true,
                    host.promoted,
                    host.passivelyRevealed,
                    passiveDragRevealRequested,
                    keepPassiveDragReveal,
                    host.passiveLeaveStartTick != 0,
                    leaveDelayElapsed);

        bool visibilityChanged = false;
        switch (action)
        {
        case snowdesktop::floating_dock_rules::
                PassiveDragRevealAction::Reveal:
            // The drag-to-edge recognition uses the same occluded-session
            // arbitration as an explicit summon, so the edge reveal animation
            // also covers this entry.
            EnterOccludedFloatingPresentation(
                host,
                snowdesktop::floating_dock_rules::OccludedFloatingTransition::Reveal);
            host.passivelyRevealed = true;
            host.passiveRevealTick = now;
            host.passiveLeaveStartTick = 0;
            visibilityChanged = true;
            passiveDragRevealedThisSample = true;
            break;
        case snowdesktop::floating_dock_rules::
                PassiveDragRevealAction::BeginLeave:
            host.passiveLeaveStartTick = now;
            break;
        case snowdesktop::floating_dock_rules::
                PassiveDragRevealAction::CancelLeave:
            host.passiveLeaveStartTick = 0;
            break;
        case snowdesktop::floating_dock_rules::
                PassiveDragRevealAction::Hide:
            // Re-check the desktop band at the dismissal recognition: keep
            // the animated collapse while the covering window persists.
            EnterOccludedFloatingPresentation(
                host,
                snowdesktop::floating_dock_rules::OccludedFloatingTransition::Dismissal);
            host.passivelyRevealed = false;
            host.passiveRevealTick = 0;
            host.passiveLeaveStartTick = 0;
            visibilityChanged = true;
            break;
        case snowdesktop::floating_dock_rules::
                PassiveDragRevealAction::None:
        default:
            break;
        }

        if (visibilityChanged)
        {
            RefreshFloatingDockVisibilityState();
            bool revealFramePrepared = false;
            if (host.passivelyRevealed)
            {
                POINT cursorDesktop = cursorScreen;
                if (hwnd_ && IsWindow(hwnd_))
                    ScreenToClient(hwnd_, &cursorDesktop);
                else
                {
                    cursorDesktop.x -= virtualLeft_;
                    cursorDesktop.y -= virtualTop_;
                }
                lastMousePoint_ = cursorDesktop;
                // Prepare the Dock and native-backdrop panel list while both
                // HWNDs are still hidden. Showing first can expose the frame
                // retained from the previous reveal for one composition tick.
                revealFramePrepared =
                    RenderFloatingDockCompositionFrame(host);
                if (revealFramePrepared)
                    revealFramePrepared =
                        FlushPendingCompositionCommit();
            }
            UpdatePersistentDockHostVisibility(host);
            if (host.passivelyRevealed &&
                !revealFramePrepared)
                InvalidateFloatingDockWindow(host, true);
        }
    }

    return passiveDragRevealedThisSample;
}

bool DesktopApp::DismissMergedDockBackground(PersistentDockHost& host, POINT desktopPoint, POINT screenPoint)
{
    if (!host.active || !host.container || !host.container->IsMergedWithStatusBar() ||
        !host.mergedPresentation.inputEnabled || !statusBar_ ||
        dragSession_.IsActive() || dragDropController_.IsTransportActive()) return false;
    const auto& dock = *host.container;
    if (dock.IsWindowsButtonPoint(desktopPoint) || dock.IsSearchPoint(desktopPoint) ||
        dock.EntryAtPoint(desktopPoint) || dock.RunningItemAtPoint(desktopPoint) ||
        dock.FrequentItemAtPoint(desktopPoint)) return false;
    // Called from the actual Dock HWND's down message, not from a global
    // pointer sample: overlapping popup controls keep their own input route.
    return statusBar_->DismissMergedBackground(host.monitor, screenPoint);
}

void DesktopApp::UpdateFloatingDockEdgeSwipe()
{
    if (ExplorerRecoveryActive()) return;
    namespace inputTrace = snowdesktop::dock_input_diagnostics;
    // Sample position, presses and held buttons from the same input device.
    const bool privateInput = snowdesktop::private_pointer::Active();
    const auto observedPresses = privateInput ? 0u : snowdesktop::window_support::WindowSupport().PointerPresses();
    const bool externalTouchPress = (observedPresses & snowdesktop::window_support::PointerTouchPress) != 0;
    inputTrace::Scope trace(floatingDockVisible_ || floatingDockKeyboardSessionActive_,
        static_cast<bool>(floatingDockEdgeSwipeMouseHook_));
    // Consume every sample, even without a new press, so a receipt cannot be
    // carried into an unrelated later outside click. It survives preview
    // relayout/hide until this sampler observes the native input it handled.
    const HMONITOR previewReceiptMonitor = dockWindowPreview_
        ? dockWindowPreview_->TakePointerInteractionMonitor() : nullptr;
    const HMONITOR previewInteractionMonitor = externalTouchPress ? nullptr : previewReceiptMonitor;
    // A handled preview press supersedes a pending outside-press decision.
    // Otherwise its settle timer can tear down the recentered group later,
    // after the one-shot input receipt has already been consumed.
    if (previewInteractionMonitor) floatingDockOutsidePress_.Cancel();
    std::vector<HWND> protectedHosts;
    for (const auto& host : persistentDockHosts_)
        if (host && host->active && (host->promoted || host->passivelyRevealed) &&
            FullscreenBlocksDockReveal(DockRevealSource::Hotkey, host->monitor))
            protectedHosts.push_back(host->hwnd);
    if (trace.Observe(inputTrace::Gate::Fullscreen, !protectedHosts.empty()))
    {
        trace.sample.outcome = L"fullscreen-policy";
        // Protection is local to each host. Continue sampling outside clicks
        // for independent bars and invocation gestures on the other monitors.
        for (const HWND window : protectedHosts)
        {
            auto* host = FindPersistentDockHost(window);
            if (!host) continue;
            const HMONITOR monitor = host->monitor;
            if (statusBar_) statusBar_->DismissTemporaryReveal(monitor);
            CancelStatusBarActivation(monitor, false);
            inputTrace::RecordLayer(L"fullscreen-close", window, host->promoted);
            CloseFloatingDock(*host, FloatingDockCloseFocusPolicy::PreserveCurrent);
        }
    }
    const ULONGLONG layerNow = GetTickCount64();
    (void)ObserveDockPromotionActivation(snowdesktop::private_pointer::ForegroundWindow());
    const HWND layerForeground = snowdesktop::private_pointer::ForegroundWindow();
    const bool previewAwaitingEntry = dockWindowPreview_ && dockWindowPreview_->IsAwaitingPointerEntry();
    const bool previewCloseForeground = dockWindowPreview_ &&
        dockWindowPreview_->RetainsCloseForeground(layerForeground);
    bool foregroundChangedWhilePromoted = false;
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || !host->active || !host->promoted || !layerForeground) continue;
        foregroundChangedWhilePromoted = foregroundChangedWhilePromoted ||
            (host->desktopLayerForegroundWindow &&
                host->desktopLayerForegroundWindow != layerForeground);
        // While promoted this field tracks the activation baseline. Desktop
        // restoration continues to own it after promotion has ended.
        host->desktopLayerForegroundWindow = layerForeground;
    }
    DWORD foregroundProcess = 0;
    if (layerForeground) GetWindowThreadProcessId(layerForeground, &foregroundProcess);
    const bool inputHeld = previewInteractionMonitor || previewCloseForeground || previewAwaitingEntry || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
        HasActiveContextMenuSession() || shellPopupMenuLayerDepth_ > 0 || shellFileOperationInFlight_ > 0 ||
        (dockStartMenu_ && dockStartMenu_->Active()) ||
        (dockWindowTransition_ && dockWindowTransition_->IsActive());
    if (floatingDockInputDeactivated_ && (!floatingDockKeyboardSessionActive_ || inputHeld))
        floatingDockInputDeactivated_ = false;
    if (floatingDockInputDeactivated_ && floatingDockVisible_ && foregroundProcess &&
        foregroundProcess != GetCurrentProcessId() && IsWindowVisible(layerForeground))
    {
        // An owned native deactivation survives a fast click that skipped the
        // poll's proxy sample, and does not depend on cursor/button queries.
        floatingDockInputDeactivated_ = false;
        inputTrace::RecordLayer(L"focus-loss-close", nullptr, floatingDockVisible_);
        for (const auto& host : persistentDockHosts_)
            if (host && host->active && host->promoted)
            {
                if (statusBar_) statusBar_->DismissTemporaryReveal(host->monitor);
                CancelStatusBarActivation(host->monitor, false);
            }
        CloseAllFloatingDocks(FloatingDockCloseFocusPolicy::PreserveCurrent);
        floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
        return;
    }
    ULONGLONG minimizeTick = dockSystemMinimizeStartedTick_.load();
    bool externalActivation = !previewInteractionMonitor && !previewCloseForeground && !previewAwaitingEntry && snowdesktop::floating_dock_rules::
        ShouldDismissForForegroundActivation(
            floatingDockVisible_, foregroundChangedWhilePromoted,
            foregroundProcess != 0 && foregroundProcess != GetCurrentProcessId() &&
                IsWindowVisible(layerForeground),
            dockWindowTransition_ && dockWindowTransition_->IsActive(),
            minimizeTick != 0 && layerNow - minimizeTick <=
                snowdesktop::floating_dock_rules::kSystemShowDesktopEvidenceWindowMs);
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || !host->active || !host->container ||
            desktopPassthroughActive_ || HasActiveContextMenuSession() ||
            !host->hwnd || (!IsWindowVisible(host->hwnd) && !host->hiddenForFullscreenLayer &&
                !host->deferredDesktopReturn) ||
            (host->container->IsMergedWithStatusBar() && host->topmostLayerExpected &&
                !host->desktopLayerRestorePending) ||
            layerNow < host->desktopLayerRestoreRetryTick)
            continue;

        // Placement alone cannot bring a deferred, hidden desktop pair back.
        if (host->deferredDesktopReturn)
        {
            UpdatePersistentDockHostVisibility(*host);
            continue;
        }
        const bool topmostRetry = host->topmostLayerExpected && host->desktopLayerRestorePending;
        if (topmostRetry ||
            (!systemShowDesktopLayerGuardActive_ &&
                (host->desktopLayerRestorePending ||
                    (!IsPersistentDockHostEffectivelyFloating(*host) &&
                        host->desktopLayerForegroundWindow != layerForeground))))
            ApplyFloatingDockLayerPolicy(*host);
    }
    // Poll only cheap, already-owned surface state. Hold release does not
    // require another physical button-down or a fullscreen/window scan.
    for (const auto& ownedHost : persistentDockHosts_)
    {
        if (!ownedHost || !ownedHost->active || !ownedHost->container ||
            !ownedHost->container->IsMergedWithStatusBar()) continue;
        auto& host = *ownedHost;
        const bool held = statusBar_ && statusBar_->HasInteractionSession(host.monitor);
        if (held != host.mergedInteractionHeld)
        {
            host.mergedInteractionHeld = held;
            if (!held && host.mergedCloseAfterInteraction)
            {
                host.mergedCloseAfterInteraction = false;
                CloseFloatingDock(host, FloatingDockCloseFocusPolicy::PreserveCurrent);
            }
            UpdatePersistentDockHostVisibility(host);
        }
    }
    if (trace.Observe(inputTrace::Gate::Passthrough, desktopPassthroughActive_))
    {
        trace.sample.outcome = L"desktop-passthrough";
        floatingDockEdgeSwipeDetector_.Reset();
        floatingDockPointerButtonsDown_ = 0;
        floatingDockExternalPointerDrag_.Reset();
        SetNativeExternalDragReveal(false);
        return;
    }
    constexpr UINT leftButtonBit = 1u << 0;
    constexpr UINT rightButtonBit = 1u << 1;
    constexpr UINT middleButtonBit = 1u << 2;
    const auto observedButtons = privateInput ? std::nullopt : snowdesktop::window_support::WindowSupport().PointerButtons();
    const SHORT leftState = observedButtons
        ? static_cast<SHORT>(((*observedButtons & leftButtonBit) ? 0x8000 : 0) | ((observedPresses & leftButtonBit) ? 1 : 0))
        : snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON);
    const SHORT rightState = observedButtons
        ? static_cast<SHORT>(((*observedButtons & rightButtonBit) ? 0x8000 : 0) | ((observedPresses & rightButtonBit) ? 1 : 0))
        : snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON);
    const SHORT middleState = observedButtons
        ? static_cast<SHORT>(((*observedButtons & middleButtonBit) ? 0x8000 : 0) | ((observedPresses & middleButtonBit) ? 1 : 0))
        : snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON);
    const UINT buttonsDown =
        ((leftState & 0x8000) ? leftButtonBit : 0) |
        ((rightState & 0x8000) ? rightButtonBit : 0) |
        ((middleState & 0x8000) ? middleButtonBit : 0);
    const UINT pressedSinceLastSample =
        ((leftState & 1) ? leftButtonBit : 0) |
        ((rightState & 1) ? rightButtonBit : 0) |
        ((middleState & 1) ? middleButtonBit : 0);
    const UINT previousButtonsDown =
        floatingDockPointerButtonsDown_;
    if (externalTouchPress || !floatingDockVisible_ ||
        ((buttonsDown | pressedSinceLastSample) & (rightButtonBit | middleButtonBit)) != 0)
        floatingDockOutsidePress_.Cancel();
    if (const HWND source = floatingDockOutsidePress_.Source(); source &&
        (IsIconic(source) || (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(source) &&
            dockWindowTransition_->GetDirection() == DockWindowTransitionDirection::Minimize)))
    {
        // Native minimization is observable even if the target was created
        // before its animation Hook registration completed.
        floatingDockOutsidePress_.Cancel(source);
        minimizeTick = layerNow;
        dockSystemMinimizeStartedTick_.store(minimizeTick);
        externalActivation = false;
    }
    const bool deferredOutsidePress = floatingDockOutsidePress_.TakeReady(
        (buttonsDown & leftButtonBit) != 0, layerNow);
    trace.sample.activation = externalActivation;
    trace.sample.sampled = true;
    trace.sample.left = leftState;
    trace.sample.right = rightState;
    trace.sample.middle = middleState;
    trace.sample.buttons = buttonsDown;
    trace.sample.previous = previousButtonsDown;
    trace.sample.recent = pressedSinceLastSample;
    const bool physicalPointerPressed = snowdesktop::floating_dock_rules::
        HasNewPointerButtonPress(
            buttonsDown,
            previousButtonsDown,
            pressedSinceLastSample,
            observedButtons.has_value());
    if (physicalPointerPressed && !previewInteractionMonitor && dockWindowPreview_)
        dockWindowPreview_->ReleaseCloseRetention();
    const bool pointerPressed =
        externalActivation || deferredOutsidePress || physicalPointerPressed;
    const bool leftButtonPressed =
        snowdesktop::floating_dock_rules::HasNewPointerButtonPress(
            buttonsDown & leftButtonBit,
            previousButtonsDown & leftButtonBit,
            pressedSinceLastSample & leftButtonBit,
            observedButtons.has_value());
    floatingDockPointerButtonsDown_ = buttonsDown;
    if ((buttonsDown & leftButtonBit) == 0 &&
        !mouseDown_)
    {
        // A menu can consume the original Dock button-down completely. In
        // that case no Dock button-up handler will clear the one-shot release
        // suppression, so retire it after the physical press has ended.
        dockSuppressClickReleaseEntry_ =
            static_cast<size_t>(-1);
        // A thumbnail's middle click owns the same pressed target until its release.
        if (!middleButtonWidgetMove_) ClearDockPressedState();
    }

    POINT cursor{};
    const bool cursorKnown = privateInput
        ? snowdesktop::private_pointer::CursorPosition(&cursor) != FALSE
        : snowdesktop::window_support::WindowSupport().PointerPosition(cursor);
    if (!cursorKnown)
    {
        trace.sample.outcome = L"cursor-unavailable";
        floatingDockExternalPointerDrag_.Reset();
        SetNativeExternalDragReveal(false);
        floatingDockEdgeSwipeDetector_.Reset();
        return;
    }
    trace.sample.cursorKnown = true;
    trace.sample.x = cursor.x;
    trace.sample.y = cursor.y;

    POINT desktopPoint = cursor;
    if (hwnd_ && IsWindow(hwnd_))
        ScreenToClient(hwnd_, &desktopPoint);
    else
    {
        desktopPoint.x -= virtualLeft_;
        desktopPoint.y -= virtualTop_;
    }

    // A retained native leave can end tracking before the next HWND sees a
    // move. Reconcile an active Dock hover using this already sampled point.
    if (floatingDockHoverTargetOwner_ && lastMousePoint_.x != LONG_MIN &&
        (desktopPoint.x != lastMousePoint_.x || desktopPoint.y != lastMousePoint_.y) &&
        buttonsDown == 0 && !pointerPressed && !externalTouchPress &&
        snowdesktop::touch_input::CanHover() && !snowdesktop::private_pointer::Active() &&
        !mouseDown_ && !dragSession_.HasContext() && !dragDropController_.IsTransportActive() &&
        !IsDockStartMenuActive() && !HasActiveContextMenuSession() &&
        !snowdesktop::private_pointer::Capture())
    {
        const auto* dock = GetDockContainerAtPoint(desktopPoint);
        const auto* host = dock ? FindPersistentDockHost(dock) : nullptr;
        const HWND hit = dock ? snowdesktop::private_pointer::WindowAtPoint(cursor) : nullptr;
        if (!dock || (!IsBaseDesktopHoverSurfaceWindow(hit) &&
                !(host && (hit == host->hwnd || host->backdrop.IsBackdropWindow(hit)))))
        {
            OnMouseLeave();
            if (lastMousePoint_.x == LONG_MIN)
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                    L"Cleared stale Dock hover from the live pointer sample", DiagnosticLogLevel::Debug);
        }
    }

    if (dockStartMenu_ && dockStartMenu_->Active())
    {
        // Start can cover the Dock and status bar. Check which window is hit
        // before using their interactive geometry to dismiss the menu.
        const HWND hit = physicalPointerPressed
            ? snowdesktop::private_pointer::WindowAtPoint(cursor) : nullptr;
        const auto* hitDock = hit ? FindPersistentDockHost(hit) : nullptr;
        const bool onDock = hitDock && hitDock->active && hitDock->container &&
            hitDock->container->ContainsInteractivePoint(desktopPoint);
        const HMONITOR hitMonitor = hit && !onDock && statusBar_
            ? MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL) : nullptr;
        const bool onStatusBar = hitMonitor && hit == statusBar_->InteractionWindow(hitMonitor) &&
            statusBar_->ContainsPoint(cursor);
        const auto* pressedDock = onDock ? hitDock->container :
            (leftButtonPressed && IsBaseDesktopHoverSurfaceWindow(hit)
                ? GetDockContainerAtPoint(desktopPoint) : nullptr);
        // The Start button's window message owns its toggle. The global
        // observer can deliver the same physical press before or after it.
        const bool startButtonPress = leftButtonPressed && pressedDock &&
            pressedDock->IsWindowsButtonPoint(desktopPoint) && !IsPointOccludedByOpenPopup(desktopPoint);
        if (!startButtonPress)
            dockStartMenu_->ObservePointer(buttonsDown != 0, physicalPointerPressed, onDock || onStatusBar);
    }

    bool explorerSelecting = false;
    if ((buttonsDown & (leftButtonBit | rightButtonBit)) != 0)
    {
        GUITHREADINFO dragGui{sizeof(dragGui)};
        const bool haveDragGui = GetGUIThreadInfo(0, &dragGui) != FALSE;
        // Explorer keeps capture on the list view for marquee selection.
        explorerSelecting = haveDragGui && dragGui.hwndCapture && dragGui.hwndCapture == desktopWindows_.listView;
        DWORD dragSourceProcess = 0;
        GetWindowThreadProcessId(haveDragGui && dragGui.hwndCapture ? dragGui.hwndCapture : snowdesktop::private_pointer::ForegroundWindow(),
            &dragSourceProcess);
        floatingDockExternalPointerDrag_.Update(cursor, true,
            dragSourceProcess != 0 && dragSourceProcess != GetCurrentProcessId(),
            (snowdesktop::private_pointer::AsyncKeyState(VK_ESCAPE) & 0x8000) != 0 || (haveDragGui && (dragGui.flags & GUI_INMOVESIZE)),
            GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG));
    }
    else
        floatingDockExternalPointerDrag_.Reset();

    // Explorer owns the space between cards. There is no DragEnter there,
    // and DragLeave from a card need not mean the gesture has ended.
    // Latch only once the external pointer reaches a desktop surface.
    if (!NativeStorageActive() || !floatingDockExternalPointerDrag_.Active())
        SetNativeExternalDragReveal(false);
    else if (!nativeExternalDragReveal_ && !explorerSelecting && !snowdesktop::private_pointer::Active())
    {
        const HWND hit = snowdesktop::ResolveNativeTooltipHoverWindow(ResolveWindowBelowDragPreviewAt(cursor));
        if (IsDesktopInteractionSurfaceWindow(hit)) SetNativeExternalDragReveal(true);
    }
    if (!generalSettings_.dockEnabled) return;

    // Passive drag reveal must run before the legacy button/drag early return
    // below. An ordinary pointer still needs the existing edge-swipe gesture,
    // which starts a manual floating session and remains visible until closed.
    const bool passiveDragRevealedThisSample =
        UpdatePassiveDragRevealHosts(cursor);

    const bool minimizeButtonPress = floatingDockVisible_ && leftButtonPressed &&
        (buttonsDown & (rightButtonBit | middleButtonBit)) == 0 &&
        ((observedPresses & snowdesktop::window_support::PointerMinimizeIntent) != 0 ||
        (dockExternalMinimize_ && dockWindowTransition_ &&
        !dockWindowTransition_->IsActive() &&
        snowdesktop::animation::RuntimeAnimationsEnabled() &&
        HasDockWindowAnimation() &&
        dockExternalMinimize_->IsMinimizeButtonPress(
            GetAncestor(snowdesktop::private_pointer::WindowAtPoint(cursor), GA_ROOT), cursor)));
    if (minimizeButtonPress) floatingDockOutsidePress_.Cancel();
    if (floatingDockVisible_ && leftButtonPressed)
        inputTrace::RecordLayer(minimizeButtonPress ? L"pointer-minimize" : L"pointer-other", nullptr,
            floatingDockVisible_, buttonsDown, observedPresses, minimizeTick, externalActivation);
    if (trace.Observe(inputTrace::Gate::VisibleOrBar, floatingDockVisible_ || statusBar_) &&
        trace.Observe(inputTrace::Gate::Press, pointerPressed) &&
        !trace.Observe(inputTrace::Gate::PassiveReveal, passiveDragRevealedThisSample) &&
        !trace.Observe(inputTrace::Gate::Minimize, minimizeButtonPress))
    {
        if (!externalTouchPress && floatingDockVisible_ && leftButtonPressed &&
            trace.Observe(inputTrace::Gate::PopupActivation, TryActivateDockPopupFromMenuPointerPress(
                desktopPoint,
                cursor,
                (buttonsDown & leftButtonBit) != 0)))
        {
            trace.sample.outcome = L"popup-activation";
            floatingDockEdgeSwipeDetector_.
                SuppressUntilEdgeLeave();
            return;
        }
        // The thumbnail preview panel belongs to the Dock's interactive
        // surface. A press there (card click or close button) must not be
        // read as an outside click that tears the host down mid-click; the
        // preview's own button-up handler owns that click.
        RECT previewDesktopRect{};
        if (!externalTouchPress && dockWindowPreview_ &&
            dockWindowPreview_->IsVisible() &&
            hwnd_ && IsWindow(hwnd_))
        {
            RECT previewScreenRect = dockWindowPreview_->GetBounds();
            if (!IsRectEmpty(&previewScreenRect))
            {
                MapWindowPoints(
                    nullptr, hwnd_,
                    reinterpret_cast<POINT*>(
                        &previewScreenRect),
                    2);
                previewDesktopRect = previewScreenRect;
            }
        }
        const RECT quickNavigationInteractionRect =
            !externalTouchPress && quickNavigation_->open
                ? quickNavigation_->rect
                : RECT{};
        const RECT dockPopupInteractionRect =
            snowdesktop::floating_dock_rules::
                DockAssociatedPopupInteractionRect(
                    !externalTouchPress && popupAnchoredToDock_,
                    floatingPopupCollectionRegion_);
        const bool onBar = !externalTouchPress && statusBar_ && statusBar_->ContainsPoint(cursor);
        const bool onPanel = !externalTouchPress && systemPanel_ && systemPanel_->ContainsPoint(cursor);
        bool onOwnedMenu = false;
        const HWND menu = snowdesktop::modern_menu::ActiveRootWindow();
        if (!externalTouchPress && menu && statusBarMenuOwner_ && GetWindow(menu, GW_OWNER) == statusBarMenuOwner_)
        {
            HWND target = GetAncestor(snowdesktop::private_pointer::WindowAtPoint(cursor), GA_ROOT);
            for (unsigned depth = 0; target && depth < 16; ++depth, target = GetWindow(target, GW_OWNER))
                if (target == menu) { onOwnedMenu = true; break; }
        }
        const bool onNavigation = quickNavigation_->invocationSource == QuickNavigationInvocationSource::StatusBar &&
            PtInRect(&quickNavigationInteractionRect, desktopPoint);
        bool barSession = false;
        bool onRevealedDockSurface = false;
        for (const auto& ownedHost : persistentDockHosts_)
        {
            if (!ownedHost || !ownedHost->active || !ownedHost->container || !statusBar_) continue;
            auto& host = *ownedHost;
            const bool merged = host.container->IsMergedWithStatusBar();
            const bool heldMerged = merged && host.promoted && statusBar_->HasInteractionSession(host.monitor);
            const bool separateReveal = !merged && statusBar_->HasTemporaryReveal(host.monitor);
            if (!heldMerged && !separateReveal) continue;
            barSession = barSession || heldMerged;
            const bool ownSurface = !externalTouchPress && ((IsDockStartMenuActive(host.monitor) && dockStartMenu_->ContainsPoint(cursor)) ||
                (previewInteractionMonitor && previewInteractionMonitor == host.monitor) ||
                (dockWindowPreview_ && dockWindowPreview_->IsVisible() &&
                    dockWindowPreview_->ContainsInteractionPoint(cursor) &&
                    MonitorFromRect(&dockWindowPreviewAnchorScreen_, MONITOR_DEFAULTTONEAREST) == host.monitor) ||
                (onBar && MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL) == host.monitor) ||
                (statusBar_ && statusBar_->ContainsTrayMenuPoint(host.monitor, cursor)) ||
                (onPanel && systemPanel_->IsOpenForMonitor(host.monitor)) ||
                (onOwnedMenu && statusBarMenuMonitor_ == host.monitor) ||
                (onNavigation && statusBarQuickNavigationMonitor_ == host.monitor) ||
                IsPointOnLuaDockStackIndicator(desktopPoint, host.monitor) ||
                (IsWindowVisible(host.hwnd) && PtInRect(&host.dockRect, desktopPoint)));
            onRevealedDockSurface = onRevealedDockSurface || (separateReveal && host.promoted && ownSurface);
            if (!ownSurface && !dragSession_.IsActive() && !dragDropController_.IsTransportActive())
            {
                // Preserve the outside down even while the owned popup is
                // fading out. Release this monitor's promotion after its hold
                // ends; a second button-down is neither required nor invented.
                if (heldMerged)
                {
                    host.mergedCloseAfterInteraction = true;
                    host.mergedInteractionHeld = true;
                }
                else statusBar_->DismissTemporaryReveal(host.monitor);
                CancelStatusBarActivation(host.monitor, false);
            }
        }
        // The bar and its owned surface are one interaction session with the
        // merged Dock. Its own dismissal logic releases this hold; the global
        // pointer sampler must not tear the owner down between down and up.
        if (trace.Observe(inputTrace::Gate::Visible, floatingDockVisible_) &&
            !trace.Observe(inputTrace::Gate::StartMenu, !externalTouchPress && dockStartMenu_ && dockStartMenu_->ContainsPoint(cursor)) &&
            !trace.Observe(inputTrace::Gate::BarSession, barSession) &&
            !trace.Observe(inputTrace::Gate::Bar, onBar) &&
            !trace.Observe(inputTrace::Gate::RevealedDock, onRevealedDockSurface) &&
            !trace.Observe(inputTrace::Gate::PromotedDock,
                !externalTouchPress && (IsPointOnPromotedDock(desktopPoint) || previewInteractionMonitor != nullptr)) &&
            trace.Observe(inputTrace::Gate::DismissRule, snowdesktop::floating_dock_rules::
                ShouldDismissForPointerDown(
                    trace.Observe(inputTrace::Gate::Drag, dragSession_.IsActive() ||
                        dragDropController_.IsExternalDragActive()),
                    trace.Observe(inputTrace::Gate::Menu, HasActiveContextMenuSession()),
                    desktopPoint,
                    RECT{},
                    dockPopupInteractionRect,
                    previewDesktopRect,
                    quickNavigationInteractionRect)))
        {
            // A client-drawn caption can emit an ordinary down before its
            // minimize action exists. Reserve that press only for a target
            // with an actual animation route and Dock destination. Native
            // preparation consumes it; an ordinary click completes after up.
            const HWND source = GetAncestor(snowdesktop::private_pointer::WindowAtPoint(cursor), GA_ROOT);
            if (leftButtonPressed && source != floatingDockOutsidePress_.Source())
                floatingDockOutsidePress_.Cancel();
            DWORD sourceProcess = 0;
            if (source) GetWindowThreadProcessId(source, &sourceProcess);
            if (!externalTouchPress && !deferredOutsidePress && buttonsDown == leftButtonBit &&
                !floatingDockOutsidePress_.Source() && sourceProcess && sourceProcess != GetCurrentProcessId() &&
                dockWindowTransition_ && snowdesktop::animation::RuntimeAnimationsEnabled() &&
                HasDockWindowAnimation() &&
                snowdesktop::window_support::WindowSupport().Resolve(
                    snowdesktop::window_support::Capability::MinimizeAnimation, source).Available() &&
                dockWindowTransition_->ResolveMinimizeTarget(source))
                floatingDockOutsidePress_.Begin(source);
            if (!deferredOutsidePress && floatingDockOutsidePress_.Source())
            {
                trace.sample.outcome = L"outside-awaiting-window-action";
                return;
            }
            // A physical outside click owns the foreground transition. Do not
            // restore the window that preceded the floating Dock: doing so can
            // race the clicked window's activation and force two DWM/backdrop
            // source changes through the shared close handoff.
            trace.sample.outcome = L"dismissed";
            inputTrace::RecordLayer(L"outside-close", nullptr, floatingDockVisible_, buttonsDown,
                observedPresses, minimizeTick, externalActivation);
            CloseAllFloatingDocks(
                FloatingDockCloseFocusPolicy::PreserveCurrent);
            floatingDockEdgeSwipeDetector_.
                SuppressUntilEdgeLeave();
            return;
        }
    }

    if (externalTouchPress)
    {
        floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
        return;
    }

    RefreshFloatingDockPromotionInputs();
    if (!generalSettings_.dockEnabled)
    {
        floatingDockEdgeSwipeDetector_.Reset();
        return;
    }

    // A click can finish before a context menu enters its nested input loop.
    // Keep that click from becoming the first half of a buttonless edge swipe,
    // and require a real edge leave before gestures become eligible again.
    const bool pointerButtonActivity =
        snowdesktop::floating_dock_rules::
            HasPointerButtonActivity(
                buttonsDown,
                previousButtonsDown,
                pressedSinceLastSample,
                floatingDockEdgeSwipeMouseActivity_.exchange(
                    false, std::memory_order_relaxed));
    GUITHREADINFO foregroundGuiThreadInfo{
        sizeof(foregroundGuiThreadInfo)
    };
    const bool foregroundGuiMenuActive =
        GetGUIThreadInfo(0, &foregroundGuiThreadInfo) &&
        snowdesktop::floating_dock_rules::
            IsGuiMenuModeActive(
                foregroundGuiThreadInfo.flags);
    const bool suppressEdgeSwipeUntilLeave =
        pointerButtonActivity ||
        HasActiveContextMenuSession() ||
        foregroundGuiMenuActive ||
        dragSession_.IsActive() ||
        dragDropController_.IsTransportActive();
    if (suppressEdgeSwipeUntilLeave)
    {
        floatingDockEdgeSwipeDetector_.
            SuppressUntilEdgeLeave();
        return;
    }

    const HMONITOR monitor = MonitorFromPoint(
        cursor, MONITOR_DEFAULTTONULL);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (!monitor ||
        !GetMonitorInfoW(monitor, &monitorInfo))
    {
        floatingDockEdgeSwipeDetector_.Reset();
        return;
    }

    if (FullscreenBlocksDockReveal(DockRevealSource::Gesture, monitor))
    {
        // A fresh edge entry is required after leaving fullscreen.
        floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
        return;
    }

    // A monitor outside the configured Dock scope must not redirect the
    // gesture to a Dock on another display.
    DockContainer* dock =
        SelectFloatingDockContainerForMonitor(monitor);
    if (!dock || !snowdesktop::dock_settings_rules::IsFloatingEdgeSwipeEnabled(
        dock->MonitorLayout().showOnlyWhenSummoned, dockSettings_.floatingEdgeSwipeEnabled))
    {
        floatingDockEdgeSwipeDetector_.Reset();
        return;
    }
    const RECT dockBounds = dock->GetBounds();
    const POINT dockCenter{
        (dockBounds.left + dockBounds.right) / 2 +
            virtualLeft_,
        (dockBounds.top + dockBounds.bottom) / 2 +
            virtualTop_
    };
    if (MonitorFromPoint(
            dockCenter, MONITOR_DEFAULTTONEAREST) != monitor)
    {
        floatingDockEdgeSwipeDetector_.Reset();
        return;
    }

    UINT dpiX = 96;
    UINT dpiY = 96;
    if (FAILED(GetDpiForMonitor(
            monitor, MDT_EFFECTIVE_DPI,
            &dpiX, &dpiY)))
        dpiX = 96;
    const int edgeBand =
        snowdesktop::floating_dock_rules::
            ScaleEdgeSwipeDip(
                snowdesktop::floating_dock_rules::
                    kEdgeSwipeBandDip,
                dpiX);
    const int requiredTravel =
        snowdesktop::floating_dock_rules::
            ScaleEdgeSwipeDip(
                snowdesktop::floating_dock_rules::
                    kEdgeSwipeTravelDip,
                dpiX);
    const bool triggered =
        floatingDockEdgeSwipeDetector_.Update(
            cursor, monitorInfo.rcMonitor,
            dock->Position(),
            GetTickCount(), edgeBand,
            requiredTravel,
            snowdesktop::floating_dock_rules::kEdgeSwipeMaximumDurationMs,
            dockSettings_.edgeRevealGesture == 1,
            static_cast<DWORD>(dockSettings_.edgeHoverDelayMs));
    PersistentDockHost* targetHost =
        FindPersistentDockHost(dock);
    if (triggered &&
        (!targetHost ||
            !IsPersistentDockHostPromoted(*targetHost)))
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, L"Floating Dock edge gesture received");
        if (dock->MonitorLayout().showOnlyWhenSummoned && dockSettings_.edgeRevealGesture == 1 && targetHost)
        {
            targetHost->edgeHoverRequested = true;
            UpdatePassiveDragRevealHosts(cursor);
        }
        else ShowFloatingDock(monitor, DockRevealSource::Gesture);
    }
}
