#include "app/widgets/native_widget_layer.h"
#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "ui/input/touch_input.h"
#include "ui/input/touch_simulator.h"
#include "app/app.h"
#include "widgets/single_cell_widget_rules.h"
#include "app/input/grid_preview_shortcut.h"
#include "widget/view/widget_surface_renderer.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_settings.h"
#include "dock/dock_window_preview.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_external_minimize.h"
#include "desktop/window_edge_reveal.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "shell/native_start_menu.h"
#include "common/utils.h"
#include "widget/view/widget_accessibility_provider.h"
#include "settings/settings_window.h"
#include "widgets/widget_folder_search.h"
#include "platform/window_support/window_support_runtime.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "app/dock/dock_input_diagnostics.h"
#include "app/dock/persistent_dock_host.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "layout/layout_scroll_save_rules.h"
#include "layout/page_navigation_rules.h"
#include "desktop/desktop_hover_rules.h"
#include "dock/floating_dock_rules.h"
#include "app/shell/shell_change_notification.h"
#include "app/shell/display_change_dispatch.h"
#include "desktop/desktop_keyboard_rules.h"
#include "desktop/desktop_source.h"
#include "drag_drop/drag_input_rules.h"
#include "diagnostics/performance_trace.h"
#include "dock/dock_minimize_protocol.h"
#include "taskbar_hook/show_desktop_hook_protocol.h"
#include "ui/render/ui_presentation_scope.h"

#include <imm.h>
#include <shldisp.h>

// Main desktop-window message dispatch.

bool DesktopApp::RequestWindowsShutdownDialog()
{
    ComPtr<IShellDispatch> shell;
    HRESULT result = CoCreateInstance(
        CLSID_Shell, nullptr,
        CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
        IID_PPV_ARGS(&shell));
    if (SUCCEEDED(result))
        result = shell->ShutdownWindows();
    if (FAILED(result))
    {
        wchar_t message[160]{};
        wsprintfW(message,
            L"Desktop Alt+F4 shutdown dialog request failed hr=0x%08X",
            static_cast<unsigned>(result));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message, DiagnosticLogLevel::Warning);
        return false;
    }

    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
        L"Desktop Alt+F4 requested the Windows shutdown dialog");
    return true;
}

bool DesktopApp::HandleShellContextMenuMessage(
    UINT message, WPARAM wParam, LPARAM lParam,
    LRESULT& result)
{
    const bool supportsContextMenu2 =
        message == WM_INITMENUPOPUP ||
        message == WM_DRAWITEM ||
        message == WM_MEASUREITEM;
    const bool supportsContextMenu3 =
        supportsContextMenu2 || message == WM_MENUCHAR;
    if (!supportsContextMenu3)
        return false;

    if (newMenuContextMenu_ && supportsContextMenu2 &&
        newMenuContextMenu_->HandleMenuMsg(
            message, wParam, lParam) == S_OK)
    {
        result = 0;
        return true;
    }
    if (activeContextMenu3_ &&
        activeContextMenu3_->HandleMenuMsg2(
            message, wParam, lParam, &result) == S_OK)
    {
        return true;
    }
    if (activeContextMenu2_ && supportsContextMenu2 &&
        activeContextMenu2_->HandleMenuMsg(
            message, wParam, lParam) == S_OK)
    {
        result = 0;
        return true;
    }
    return false;
}

LRESULT DesktopApp::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!snowdesktop::private_pointer::MessageAllowed(hwnd, msg, wp, lp)) return 0;
    ObserveDesktopTouch(hwnd, msg, wp, lp);
    // The runtime maintenance timer delivers background widget changes. A
    // nested pointer or keyboard message still takes its own immediate scope.
    const snowdesktop::UiImmediatePresentationScope immediatePresentation(
        msg != WM_TIMER || wp != kWidgetRefreshTimerId);
    if (HandleDockTouch(hwnd, msg, wp, lp) || HandleDesktopTouchEdge(hwnd, msg, wp, lp) ||
        HandleTouchScroll(hwnd, msg, wp, lp)) return 0;
    if (fileDropDrag_.ticket && hwnd == fileDropDrag_.capture)
    {
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP)
        {
            RouteFileDropPointer(msg, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        }
        if (msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED || msg == WM_DESTROY ||
            (msg == WM_KEYDOWN && wp == VK_ESCAPE))
        {
            RouteFileDropPointer(WM_CANCELMODE, {});
            if (msg == WM_KEYDOWN) return 0;
        }
    }
    std::optional<snowdesktop::touch_input::RoutedTouch> promotedContact;
    if ((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) &&
        !snowdesktop::touch_input::routingTouch && !snowdesktop::private_pointer::Active() &&
        snowdesktop::touch_input::IsPromotedTouch())
    {
        POINT screen{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (ClientToScreen(hwnd, &screen)) promotedContact.emplace(screen, wp);
    }
    if (msg >= 0xC000 &&
        msg == snowdesktop::widget_runtime::WidgetSurfaceRenderer::ReadyMessage())
    {
        DrainDesktopWidgetSurfaceResults();
        return 0;
    }
    if (dockShellHookMessage_ && msg == dockShellHookMessage_ &&
        hwnd == dockShellHookWindow_)
    {
        HandleDockShellHook(wp, reinterpret_cast<HWND>(lp));
        return 0;
    }
    if (msg >= 0xC000 && msg == snowdesktop::window_support::BeforeNativeMinimizeMessage())
    {
        const HWND source = reinterpret_cast<HWND>(wp);
        const DWORD deadline = static_cast<DWORD>(lp);
        snowdesktop::dock_input_diagnostics::RecordLayer(L"native-minimize-notice", nullptr, floatingDockVisible_);
        if (!snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()) ||
            !IsWindowVisible(source) || IsIconic(source) ||
            snowdesktop::window_support::WindowSupport().Resolve(
                snowdesktop::window_support::Capability::MinimizeAnimation, source).provider !=
                snowdesktop::window_support::Provider::Helper) return 0;
        floatingDockOutsidePress_.Cancel(source);
        dockSystemMinimizeStartedTick_.store(GetTickCount64());
        snowdesktop::dock_input_diagnostics::RecordLayer(L"native-minimize-accepted", nullptr, floatingDockVisible_,
            0, 0, dockSystemMinimizeStartedTick_.load());
        floatingDockInputDeactivated_ = false;
        CancelDockWindowActivationObservation(source);
        PrepareDockWindowMinimize(source, L"helper-application-minimize", deadline);
        const DWORD showDesktop = snowdesktop::dock_minimize::CurrentShowDesktopAction(hwnd);
        if (!showDesktop && dockWindowTransition_ && snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()))
            if (const auto target = dockWindowTransition_->ResolveMinimizeTarget(source))
                KeepDockTopmostForAction(target->anchor, dockSettings_.summonOnAppMinimize);
        return 1;
    }
    if (msg >= 0xC000 && msg == snowdesktop::WidgetFolderSearchReadyMessage())
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (floatingPopupHwnd_) InvalidateRect(floatingPopupHwnd_, nullptr, FALSE);
        return 0;
    }
    if (msg >= 0xC000 && msg == snowdesktop::taskbar_hook::show_desktop::SyncOrderMessage())
    {
        if (nativeWidgets_)
        {
            nativeWidgets_->ReconcileShowDesktopProtection(
                snowdesktop::dock_minimize::CurrentShowDesktopAction(hwnd));
            nativeWidgets_->SyncDesktopOrder();
        }
        return 0;
    }
    if (msg >= 0xC000 && msg == snowdesktop::taskbar_hook::show_desktop::ProtectOrderMessage())
    {
        if (nativeWidgets_ && !IsClassicSystemTaskbar())
            nativeWidgets_->ProtectShowDesktopOrder(
                snowdesktop::dock_minimize::CurrentShowDesktopAction(hwnd));
        return 0;
    }
    if (msg >= 0xC000 && msg == snowdesktop::taskbar_hook::show_desktop::ReleaseOrderMessage())
    {
        if (nativeWidgets_) nativeWidgets_->EndShowDesktopProtection();
        return 0;
    }
    if (msg >= 0xC000 && (msg == snowdesktop::taskbar_hook::show_desktop::PrepareMessage() ||
        msg == snowdesktop::taskbar_hook::show_desktop::PrepareMinimizeAllMessage()))
    {
        namespace show = snowdesktop::taskbar_hook::show_desktop;
        namespace minimize = snowdesktop::dock_minimize;
        const bool minimizeAll = msg == show::PrepareMinimizeAllMessage();
        if (nativeWidgets_) nativeWidgets_->CheckOrder();
        const auto enabledProperty = minimizeAll ? minimize::kMinimizeAllEnabledProperty : minimize::kShowDesktopSlideEnabledProperty;
        const HWND taskbar = reinterpret_cast<HWND>(wp);
        if (!taskbar || taskbar != FindWindowW(L"Shell_TrayWnd", nullptr) ||
            !(minimizeAll ? GetPropW(taskbar, show::kMinimizeAllReceiverProperty) == hwnd :
                GetPropW(taskbar, show::kHookProperty) && GetPropW(taskbar, show::kReceiverProperty) == hwnd) ||
            !GetPropW(hwnd, enabledProperty) || !windowEdgeReveal_ || !dockExternalMinimize_ ||
            exitRequested_ || reloading_ || graphicsDeviceRecovery_.Pending() || dragSession_.HasContext())
            return 0;
        const DWORD deadline = static_cast<DWORD>(lp);
        if (!minimize::RequestIsCurrent(deadline, GetTickCount())) return 0;
        minimize::ArmGroupAction(hwnd, minimizeAll);
        const DWORD action = minimizeAll ? minimize::CurrentMinimizeAllAction(hwnd) : minimize::CurrentShowDesktopAction(hwnd);
        // A Show Desktop request can arrive without a foreground change.
        // Defer the native order check until after this synchronous Shell call.
        if (!minimizeAll) ScheduleReservedLayerCheck();
        // On an empty classic desktop Explorer still raises WorkerW, but no
        // application will send MINIMIZESTART to protect the Dock or native
        // desktop widgets.
        const bool classicShowDesktop = !minimizeAll && IsClassicSystemTaskbar();
        const bool protectDock = classicShowDesktop && generalSettings_.dockEnabled &&
            floatingDockHostActive_;
        const bool protectNativeWidgets = classicShowDesktop && nativeWidgets_ &&
            nativeWidgets_->HasPresentedWindows();
        if (protectDock || protectNativeWidgets)
        {
            dockSystemMinimizeStartedTick_.store(GetTickCount64());
            UpdateSystemShowDesktopLayerGuard(true);
            // Explorer can cover the Dock before its desktop takes focus.
            // A persistent Dock can be visible on the native desktop too.
            // Check each host below before computing the animation boundary.
            if (protectDock && action && !systemShowDesktopLayerGuardActive_ && !desktopPassthroughActive_)
            {
                constexpr auto timeout = snowdesktop::floating_dock_rules::kSystemShowDesktopEvidenceWindowMs;
                const auto cleanup = uiAnimationScheduler_.ScheduleOnce(static_cast<UINT>(timeout),
                    [this, action](snowdesktop::UiScheduleToken) {
                        if (exitRequested_) return;
                        // WorkerW can already be in front while its WinEvent
                        // still waits behind the scheduler. Hand off first.
                        if (!systemShowDesktopLayerGuardActive_ &&
                            std::ranges::any_of(persistentDockHosts_, [action](const auto& host) {
                                return host && host->preparingShowDesktopAction == action;
                            }))
                            UpdateSystemShowDesktopLayerGuard();
                        for (const auto& host : persistentDockHosts_)
                        {
                            if (!host || host->preparingShowDesktopAction != action) continue;
                            host->preparingShowDesktopAction = 0;
                            ApplyFloatingDockLayerPolicy(*host);
                        }
                    });
                if (cleanup)
                {
                    for (const auto& host : persistentDockHosts_)
                    {
                        if (!host || !host->active || !IsWindowVisible(host->hwnd) ||
                            !ShouldShowPersistentDockHost(*host)) continue;
                        host->preparingShowDesktopAction = action;
                        ApplyFloatingDockLayerPolicy(*host);
                    }
                }
            }
            // The guard may never start if focus does not reach the desktop.
            // Release the native topmost protection at the same evidence window.
            if (protectNativeWidgets && action && !systemShowDesktopLayerGuardActive_)
            {
                constexpr auto timeout = snowdesktop::floating_dock_rules::kSystemShowDesktopEvidenceWindowMs;
                uiAnimationScheduler_.ScheduleOnce(static_cast<UINT>(timeout),
                    [this, action](snowdesktop::UiScheduleToken) {
                        if (exitRequested_ || systemShowDesktopLayerGuardActive_) return;
                        if (nativeWidgets_) nativeWidgets_->EndShowDesktopProtection(action);
                    });
            }
        }
        const bool slideToEdge = !minimizeAll && generalSettings_.nativeWindowSlideAnimationEnabled;
        if (minimizeAll)
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                L"Minimize All: preparing Win+M with Dock window effects", DiagnosticLogLevel::Debug);
        using Reveal = snowdesktop::WindowEdgeReveal;
        namespace zOrder = snowdesktop::popup_window_pair_z_order;
        HWND dockBoundary = nullptr;
        // Keep outgoing images above the desktop and below visible Dock
        // content/backdrop pairs for both Show Desktop animation styles.
        for (const auto& host : persistentDockHosts_)
        {
            if (!host || !host->active || !IsWindowVisible(host->hwnd) || !zOrder::IsTopmost(host->hwnd))
                continue;
            const HWND below = GetWindow(host->hwnd, GW_HWNDNEXT);
            const HWND tail = host->backdrop.IsBackdropWindow(below) && zOrder::IsTopmost(below)
                ? below : host->hwnd;
            if (!dockBoundary || zOrder::IsAbove(dockBoundary, tail))
                dockBoundary = tail;
        }
        if (dockBoundary) SetPropW(hwnd, Reveal::DockBoundaryProperty, dockBoundary);
        else RemovePropW(hwnd, Reveal::DockBoundaryProperty);
        LARGE_INTEGER groupBegin{}, frequency{};
        if (slideToEdge && QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&groupBegin))
            groupBegin.QuadPart += frequency.QuadPart / 60;
        namespace support = snowdesktop::window_support;
        auto& windowSupport = support::WindowSupport();
        const bool stagedHelper = support::Contains(
            windowSupport.Status().capabilities.helper, support::Capability::ShowDesktopStagedDock);
        if (stagedHelper) SetPropW(hwnd, Reveal::DockDeferredStackProperty, ULongToHandle(action));
        else RemovePropW(hwnd, Reveal::DockDeferredStackProperty);
        auto helper = windowSupport.PrepareShowDesktop({action, deadline, groupBegin.QuadPart});
        const bool deferDockStack = stagedHelper && helper;
        const bool localPrepared = windowEdgeReveal_->StartShellMinimizeBatch(deadline, action, slideToEdge,
            d2dDevice_.Get(), dcompDevice_.Get(), helper ? groupBegin : LARGE_INTEGER{}, dockBoundary,
            deferDockStack);
        const auto protectTransition = [&] {
            if (!minimizeAll && action && nativeWidgets_ &&
                nativeWidgets_->HasPresentedWindows())
            {
                // On both taskbars the first edge image starts at its source.
                // Align it before raising widgets and before Explorer can cover
                // the ordinary band. The scheduler still owns the start clock.
                if (slideToEdge && localPrepared && !deferDockStack)
                    windowEdgeReveal_->AlignOutgoingDockStack(deadline, action);
                if (classicShowDesktop)
                    nativeWidgets_->BeginShowDesktopProtection(action);
                else
                    nativeWidgets_->ProtectShowDesktopOrder(action);
            }
        };
        if (!helper)
        {
            protectTransition();
            return localPrepared;
        }

        // Both exchanges share Explorer's original deadline.
        const bool helperPrepared = helper->Wait(minimize::RemainingRequestTime(deadline, GetTickCount()));
        if ((stagedHelper || !slideToEdge) && (deferDockStack || localPrepared) && helperPrepared)
        {
            // Transfer both providers' prepared images in one front-to-back
            // pass so a later image cannot jump over an earlier one.
            auto alignment = windowSupport.PrepareShowDesktop({action, deadline, 0}, true);
            const bool aligned = alignment && alignment->Wait(minimize::RemainingRequestTime(deadline, GetTickCount()),
                deferDockStack);
            if (!aligned && deferDockStack && localPrepared)
                windowEdgeReveal_->AlignOutgoingDockStack(deadline, action);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                aligned ? L"Show Desktop: mixed outgoing stack aligned by administrator provider" :
                    L"Show Desktop: mixed outgoing stack alignment unavailable", DiagnosticLogLevel::Debug);
        }
        else if (deferDockStack && localPrepared)
            windowEdgeReveal_->AlignOutgoingDockStack(deadline, action);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
            helperPrepared ? L"Show Desktop: administrator window batch prepared" :
                L"Show Desktop: administrator window batch fell back", DiagnosticLogLevel::Debug);
        protectTransition();
        return localPrepared || helperPrepared;
    }
    if (msg >= 0xC000 && msg == snowdesktop::dock_minimize::RequestMessage())
        return HandleDockExternalMinimize(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp)) ? 1 : 0;
    if (msg >= 0xC000 && msg == snowdesktop::dock_minimize::RestoreRequestMessage())
    {
        namespace minimize = snowdesktop::dock_minimize;
        const HWND window = reinterpret_cast<HWND>(wp);
        if (minimize::EdgeRestoreHandoff::Active()) return minimize::kRetryEdgeRestore;
        const DWORD showDesktop = minimize::CurrentShowDesktopAction(hwnd);
        if (!showDesktop || !windowEdgeReveal_ || !GetPropW(hwnd, minimize::kShowDesktopSlideEnabledProperty) ||
            !snowdesktop::taskbar_hook::show_desktop::HasObserver(hwnd) ||
            !dockExternalMinimize_ || !dockExternalMinimize_->OwnsTarget(window) ||
            reloading_ || graphicsDeviceRecovery_.Pending() || dragSession_.HasContext() ||
            (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(window)))
            return 0;
        const DWORD deadline = static_cast<DWORD>(lp);
        const bool slide = generalSettings_.nativeWindowSlideAnimationEnabled;
        const minimize::EdgeRestoreHandoff handoff(hwnd, window, deadline,
            slide && IsClassicSystemTaskbar() && IsIconic(window) &&
            minimize::EdgeRestoreWorkDeadline(deadline, GetTickCount()));
        return windowEdgeReveal_->Start(window, snowdesktop::WindowEdgeReveal::Phase::BeforeRestore,
            deadline, showDesktop, d2dDevice_.Get(), dcompDevice_.Get(), slide);
    }
    if (msg >= 0xC000 && msg == snowdesktop::dock_minimize::CancelMessage())
    {
        if (dockWindowTransition_)
            dockWindowTransition_->CancelExternalMinimize(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
        if (windowEdgeReveal_)
            windowEdgeReveal_->CancelMinimize(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
        return 0;
    }
    struct NativeMenuPresentationScope final
    {
        DesktopApp& app;
        ~NativeMenuPresentationScope()
        {
            app.FlushNativeMenuPresentation();
        }
    } nativeMenuPresentationScope{ *this };

    LRESULT shellMenuResult = 0;
    if (HandleShellContextMenuMessage(
            msg, wp, lp, shellMenuResult))
        return shellMenuResult;

    const bool desktopButtonDown = hwnd == hwnd_ &&
        (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN ||
         msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK);
    if (desktopButtonDown) CancelWindowEdgeRevealClick();

    // A delivered desktop press is already authoritative. Do not ask global
    // key polling to rediscover it: cross-integrity input can hide that state.
    if (desktopButtonDown && floatingDockVisible_)
    {
        const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        POINT screen = point;
        ClientToScreen(hwnd_, &screen);
        RECT preview{};
        if (dockWindowPreview_ && dockWindowPreview_->IsVisible())
        {
            preview = dockWindowPreview_->GetBounds();
            MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&preview), 2);
        }
        if (!IsPointInPromotedDockLayer(point) &&
            !(dockStartMenu_ && dockStartMenu_->ContainsPoint(screen)) &&
            !(statusBar_ && statusBar_->ContainsPoint(screen)) &&
            snowdesktop::floating_dock_rules::ShouldDismissForPointerDown(
                dragSession_.IsActive() || dragDropController_.IsTransportActive(),
                HasActiveContextMenuSession(), point, RECT{},
                snowdesktop::floating_dock_rules::DockAssociatedPopupInteractionRect(
                    popupAnchoredToDock_, floatingPopupCollectionRegion_),
                preview, quickNavigation_->open ? quickNavigation_->rect : RECT{}))
        {
            snowdesktop::dock_input_diagnostics::RecordLayer(L"desktop-down-close", hwnd_, floatingDockVisible_,
                static_cast<UINT>(msg));
            CloseAllFloatingDocks(FloatingDockCloseFocusPolicy::PreserveCurrent);
            floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
        }
    }

    switch (msg)
    {
    case snowdesktop::touch_simulation::EdgeSwipeMessage:
        if (snowdesktop::touch_simulation::Enabled() && !snowdesktop::private_pointer::Active())
            return HandleSimulatedTouchEdge(snowdesktop::touch_input::ScreenPoint(static_cast<LPARAM>(wp)),
                snowdesktop::touch_input::ScreenPoint(lp));
        return 1;
    case WM_COMMAND:
        if (renameInputWindow_ && reinterpret_cast<HWND>(lp) == renameInputWindow_ &&
            HIWORD(wp) == EN_UPDATE)
        {
            renameEditLayout_.Update(renameInputWindow_);
            return 0;
        }
        break;
    case WM_GETOBJECT:
    {
        LRESULT accessibilityResult = 0;
        if (widgetAccessibilityProvider_ &&
            widgetAccessibilityProvider_->TryHandleGetObject(
                hwnd, wp, lp, accessibilityResult))
            return accessibilityResult;
        break;
    }
    case WM_NCHITTEST:
        // The desktop overlay intentionally owns input across its complete
        // client area. Be explicit for the resized portion of the layered
        // child window after a monitor is added at runtime.
        return HTCLIENT;
    case WM_MOUSEACTIVATE:
        // DefWindowProc forwards activation to the Explorer parent. Pointer
        // handlers explicitly focus our independent input proxy when needed;
        // keep delivering the click without activating the rendering child.
        return MA_NOACTIVATE;
    case WM_SETCURSOR:
    {
        if (nativeMenuSession_ && nativeMenuSession_->Preparing() && LOWORD(lp) == HTCLIENT)
        {
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_APPSTARTING));
            return TRUE;
        }
        if (largeIconGesture_ && LOWORD(lp) == HTCLIENT)
        {
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, largeIconGesture_->valid ? IDC_SIZENWSE : IDC_NO));
            return TRUE;
        }
        if (LOWORD(lp) != HTCLIENT) break;
        if (hwnd == hwnd_ && gameMode_.active)
        {
            POINT point{};
            if (snowdesktop::private_pointer::CursorPosition(&point) && ScreenToClient(hwnd, &point))
            {
                const auto button = GameModePauseButtonAt(point);
                if (!IsRectEmpty(&button))
                {
                    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
        }
        if (!largeIconSettingsPickKeys_.empty())
        {
            POINT point{};
            const bool canPick = snowdesktop::private_pointer::CursorPosition(&point) &&
                ScreenToClient(hwnd_, &point) && HitTestLargeIconSettingsSource(point);
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, canPick ? IDC_CROSS : IDC_NO));
            return TRUE;
        }
        POINT guidePoint{};
        if (snowdesktop::private_pointer::CursorPosition(&guidePoint) && ScreenToClient(hwnd_, &guidePoint) && IsPointInUsageGuide(guidePoint))
        {
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, (PtInRect(&usageGuidePauseRect_, guidePoint) ||
                PtInRect(&usageGuideSettingsRect_, guidePoint) ||
                PtInRect(&usageGuideOpenSettingsRect_, guidePoint)) ? IDC_ARROW : IDC_SIZEALL));
            return TRUE;
        }
        POINT handlePoint{};
        if (snowdesktop::private_pointer::CursorPosition(&handlePoint) && ScreenToClient(hwnd_, &handlePoint) && UpdateWidgetHandleCursor(handlePoint)) return TRUE;
        if (CanEditLargeIcons() && !HasActiveContextMenuSession())
        {
            POINT pointer{};
            if (snowdesktop::private_pointer::CursorPosition(&pointer) && ScreenToClient(hwnd_, &pointer) &&
                !IsPointOccludedByOpenPopup(pointer) && !IsPointOccludedByLuaWidgetPanel(pointer))
            {
                const auto index = HitTestItem(pointer);
                if (index >= 0 && static_cast<size_t>(index) < items_.size() && items_[index].largeIcon)
                {
                    DesktopWidget geometry;
                    geometry.bounds = items_[index].bounds; geometry.gridCell = items_[index].gridCell; geometry.showTitle = false;
                    if (const auto* page = FindGridPage(gridPages_, geometry.gridCell.pageId)) geometry.cellScale = GetGridPageCuScale(*page);
                    const auto handle = GetStandaloneWidgetResizeHandleRect(geometry);
                    if (PtInRect(&handle, pointer)) { snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZENWSE)); return TRUE; }
                }
            }
        }
        bool resizeCursor = detailColumnResizeActive_;
        bool cursorPointAvailable = false;
        bool luaPanelOccludesPoint = false;
        bool desktopPointerOccluded = false;
        POINT point{};
        if (!resizeCursor && snowdesktop::private_pointer::CursorPosition(&point) &&
            ScreenToClient(hwnd_, &point))
        {
            cursorPointAvailable = true;
            luaPanelOccludesPoint = IsPointOccludedByLuaWidgetPanel(point);
            desktopPointerOccluded = luaPanelOccludesPoint || IsPointOccludedByOpenPopup(point);
            if (!luaPanelOccludesPoint && desktopPointerOccluded && IsCollectionPopupInteractive())
            {
                if (const DesktopWidget* popupWidget =
                        GetOpenPopupWidget())
                {
                    const RECT popup =
                        GetCollectionPopupRect(*popupWidget);
                    resizeCursor =
                        HitTestCollectionPopupDetailsDivider(
                            point, popup) !=
                        snowdesktop::list_detail_rules::
                            Column::None;
                }
            }
            for (auto it = containers_.rbegin();
                 !resizeCursor &&
                    !desktopPointerOccluded &&
                    it != containers_.rend(); ++it)
            {
                if (desktopIconsHidden_ &&
                    !IsRetainedContainer(it->get()))
                    continue;
                auto* widget =
                    dynamic_cast<WidgetContainer*>(it->get());
                if (!widget) continue;
                const WidgetHit hit = widget->HitTestWidget(point);
                resizeCursor =
                    hit == WidgetHit::DetailsModifiedDivider ||
                    hit == WidgetHit::DetailsTypeDivider ||
                    hit == WidgetHit::DetailsSizeDivider;
                if (resizeCursor || hit != WidgetHit::None) break;
            }
        }
        if (resizeCursor)
        {
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEWE));
            return TRUE;
        }
        if (widgetEngine_ && cursorPointAvailable)
        {
            if (luaPanelOccludesPoint && luaWidgetPanelAnimation_.IsInteractive())
            {
                const RECT content = GetLuaWidgetPanelContentRect();
                if (PtInRect(&content, point) && LuaWidgetPanelContains(GetLuaWidgetPanelRect(), point))
                {
                    const std::string cursor =
                        widgetEngine_->InteractionCursorAt(
                            luaWidgetPanelRequest_.widgetId,
                            point.x - content.left,
                            point.y - content.top,
                            luaWidgetPanelRequest_.surface);
                    LPCWSTR cursorId = nullptr;
                    if (cursor == "hand") cursorId = IDC_HAND;
                    else if (cursor == "text") cursorId = IDC_IBEAM;
                    else if (cursor == "crosshair") cursorId = IDC_CROSS;
                    if (cursorId)
                    {
                        snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, cursorId));
                        return TRUE;
                    }
                }
            }
            const size_t widgetIndex = desktopPointerOccluded ? widgets_.size() : HitTestStandaloneWidgetIndex(point);
            const auto* content = widgetIndex < widgets_.size() &&
                IsLuaDesktopSurface(widgets_[widgetIndex]) &&
                HitTestStandaloneWidget(widgetIndex, point) == WidgetHit::Content
                ? ResolveLuaWidgetContent(&widgets_[widgetIndex]) : nullptr;
            if (content)
            {
                const RECT frame = GetStandaloneWidgetFrameRect(
                    widgets_[widgetIndex]);
                const std::string cursor =
                    widgetEngine_->InteractionCursorAt(
                        content->id,
                        point.x - frame.left,
                        point.y - frame.top);
                LPCWSTR cursorId = nullptr;
                if (cursor == "hand") cursorId = IDC_HAND;
                else if (cursor == "text") cursorId = IDC_IBEAM;
                else if (cursor == "crosshair") cursorId = IDC_CROSS;
                if (cursorId)
                {
                    snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, cursorId));
                    return TRUE;
                }
            }
        }
        if (luaPanelOccludesPoint || (hwnd == hwnd_ && reinterpret_cast<HWND>(wp) == hwnd))
        {
            // A Lua panel also owns its background cursor when the floating
            // popup forwards this message. Avoid forwarding to Explorer.
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lp) == luaInlineEdit_)
        {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, luaInlineEditTextColor_);
            SetBkColor(dc, luaInlineEditBackgroundColor_);
            return reinterpret_cast<LRESULT>(luaInlineEditBackgroundBrush_
                ? luaInlineEditBackgroundBrush_ : GetStockObject(WHITE_BRUSH));
        }
        break;
    case WM_PAINT:
    {
        // The desktop's non-redirection HWND can have an update region even
        // when its GDI paint DC reports an empty rcPaint. Read the region
        // before BeginPaint validates it so composition can honor the damage.
        RECT update{};
        const bool hasUpdate = GetUpdateRect(hwnd, &update, FALSE) != FALSE;
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        OnPaint(hasUpdate ? &update : &ps.rcPaint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
    {
        if (updatingDisplayTopology_ || wp == SIZE_MINIMIZED ||
            LOWORD(lp) == 0 || HIWORD(lp) == 0)
            return 0;

        // WM_SIZE describes the HWND client area, not the virtual desktop.
        // Explorer can resize its child before monitor/window geometry agrees.
        // Let the topology path synchronize the window and rebuild page grids.
        ResetDesktopWidgetComposition();
        ResetDesktopOutputComposition();
        ScheduleDisplayTopologyRefresh();
        InvalidateRect(hwnd_, nullptr, TRUE);
        return 0;
    }
    case WM_LBUTTONDOWN:
    {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (gameMode_.active && hwnd == hwnd_ && !handlingFloatingPopupInput_ &&
            !handlingFloatingDockInput_ && !GetDockContainerAtPoint(pt) &&
            !IsPointOccludedByOpenPopup(pt) && !IsPointOccludedByLuaWidgetPanel(pt) &&
            !dragSession_.IsActive() && !dragDropController_.IsTransportActive() &&
            std::ranges::any_of(gridPages_, [&](const auto& page) { return PtInRect(&page.bounds, pt); }))
        {
            DismissExpandedSelectsForPointer(pt);
            HandleDesktopGameModeMaskClick(pt);
            return 0;
        }
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt))
        {
            DismissExpandedSelectsForPointer(pt);
            // Hidden wallpaper bypasses the regular outside-click routing.
            if (nativeMenuSession_)
                DismissActiveContextMenuForPopupTransition();
            if (IsCollectionPopupInteractive() &&
                !dragSession_.IsActive() && !dragDropController_.IsTransportActive())
            {
                pendingCollectionPopupOpen_.reset();
                CloseCollectionPopup();
            }
            if (quickNavigation_->open)
                CloseQuickNavigation();
            if (!luaWidgetPanelRequest_.widgetId.empty() &&
                luaWidgetPanelAnimation_.IsInteractive() && luaWidgetPanelRequest_.dismissOnOutside)
            {
                const RECT panel = GetLuaWidgetPanelRect();
                if (!LuaWidgetPanelContains(panel, pt))
                    CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
            }
            if (!(wp & MK_CONTROL))
            {
                ClearSelection();
                InvalidateRect(hwnd_, nullptr, FALSE);
                InvalidatePersistentDockHosts();
                InvalidateFloatingPopupWindow();
            }
            // The render child does not activate on clicks. Match the normal
            // press path so shell flyouts lose focus even while icons are hidden.
            RestoreInteractionInputFocus(true);
            ShowHiddenHint();
            return 0;
        }
        OnLeftButtonDown(wp, lp);
        return 0;
    }
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
    {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        DismissExpandedSelectsForPointer(pt);
        if (hwnd == hwnd_ && BeginWindowEdgeRevealPress(pt, wp)) return 0;
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt))
            return 0;
        if (IsPointInUsageGuide(pt)) return 0;
        OnMiddleButtonDown(wp, lp);
        return 0;
    }
    case WM_MOUSEMOVE:
    {
        snowdesktop::performance::Scope pointerScope("desktop.input", "mouse.move");
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const bool touchWidgetMove = snowdesktop::touch_input::routingTouch &&
            middleButtonWidgetMove_ && (wp & MK_MBUTTON);
        const bool barPointerActive = barWidgetPointer_.window == hwnd;
        if (!snowdesktop::touch_input::CanHover() && !snowdesktop::private_pointer::Active() &&
            !(wp & (MK_LBUTTON | MK_RBUTTON)) && !touchWidgetMove && !barPointerActive) return 0;
        if (hwnd == hwnd_ && gameMode_.active)
        {
            UpdateGameModePauseHover(pt);
            if (!IsRectEmpty(&gameMode_.hoveredPauseButton))
            {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tracking);
            }
        }
        // The guide owns its captured gesture, including moves outside its
        // bounds. Handle it before passive-hover filtering can discard them.
        if (HandleUsageGuidePointerMove(pt)) return 0;
        // Check for movement over empty wallpaper before filtering hidden
        // content or passive hover on the paired render surfaces.
        if (generalSettings_.desktopIdleHideAutoRestore &&
            desktopIconsHidden_ && desktopIdleHide_.AutoHidden())
            UpdateDesktopIdleHide();
        const bool nativeDragActive =
            snowdesktop::drag_input_rules::IsNativeDragActive(
                dragSession_.IsActive(),
                dragDropController_.IsTransportActive());
        const bool marqueePointerActive =
            IsMarqueePointerGesturePendingOrActive();
        const bool widgetActionActive =
            widgetAction_ != WidgetAction::None;
        const bool latencySensitivePointerActive =
            snowdesktop::drag_input_rules::
                IsLatencySensitivePointerGesture(
                    nativeDragActive,
                    marqueePointerActive,
                    widgetActionActive,
                    mouseDownWidgetIndex_ < widgets_.size());
        const bool primaryButtonDown =
            latencySensitivePointerActive &&
            !middleButtonWidgetMove_ &&
            (snowdesktop::private_pointer::AsyncKeyState(PointerGestureVirtualKey()) & 0x8000) != 0;
        const bool middleButtonDown =
            latencySensitivePointerActive &&
            middleButtonWidgetMove_ &&
            (snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
        const bool gestureButtonDown =
            snowdesktop::drag_input_rules::
                IsPointerGestureButtonDown(
                    middleButtonWidgetMove_,
                    primaryButtonDown,
                    middleButtonDown);
        const bool sampleLivePointer = barPointerActive ||
            snowdesktop::drag_input_rules::ShouldSampleLivePointer(
                latencySensitivePointerActive, gestureButtonDown);
        const bool widgetInteractionActive =
            barPointerActive ||
            middleButtonWidgetMove_ ||
            widgetActionActive ||
            detailColumnResizeActive_ ||
            luaWidgetPanelMouseDown_;
        const bool samplePassiveHover =
            snowdesktop::desktop_hover_rules::
                ShouldResamplePassiveMouseMove(
                    mouseDown_,
                    dragSession_.IsActive(),
                    widgetInteractionActive);
        if (sampleLivePointer || samplePassiveHover)
        {
            // Costly frames and modal Shell loops can leave old WM_MOUSEMOVE
            // messages queued for this HWND. Native item drags, marquee
            // selection, and widget move/resize must follow the physical
            // pointer; passive hover additionally verifies that the sample
            // still belongs to the paired desktop surface.
            POINT cursorScreen{};
            if (!snowdesktop::private_pointer::CursorPosition(&cursorScreen))
            {
                // A captured drag, marquee, or widget gesture must keep making
                // progress even if the live sample fails transiently. Passive
                // hover has no equivalent gesture state, so retain its
                // drop-on-failure rule.
                if (samplePassiveHover)
                    return 0;
            }
            else
            {
                if (samplePassiveHover)
                {
                    const HWND hitWindow =
                        snowdesktop::private_pointer::WindowAtPoint(cursorScreen);
                    const bool pointerOnContentWindow =
                        IsSameWindowTree(hwnd_, hitWindow);
                    const bool pointerOnPairedBackdropWindow =
                        desktopBackdropCompositor_.
                            IsBackdropWindow(hitWindow);
                    if (!snowdesktop::desktop_hover_rules::
                            ShouldRetainHoverAcrossMouseLeave(
                                pointerOnContentWindow,
                                pointerOnPairedBackdropWindow))
                    {
                        snowdesktop::performance::Value("desktop.input", "hover.rejected", {}, 1);
                        POINT dockPoint = cursorScreen;
                        const bool pointerInDockLayer =
                            ScreenToClient(hwnd_, &dockPoint) &&
                            IsPointInPromotedDockLayer(dockPoint);
                        const bool pointerOnDockSurface =
                            IsPersistentDockHostWindow(hitWindow) ||
                            IsPersistentDockBackdropWindow(hitWindow);
                        if (snowdesktop::desktop_hover_rules::
                                ShouldClearRejectedDesktopHover(
                                    lastMousePoint_.x != LONG_MIN ||
                                        lastMousePoint_.y != LONG_MIN,
                                    pointerOnDockSurface,
                                    pointerInDockLayer))
                        {
                            OnMouseLeave();
                        }
                        return 0;
                    }
                }
                POINT sampledClient = cursorScreen;
                if (!ScreenToClient(hwnd_, &sampledClient))
                {
                    if (samplePassiveHover)
                        return 0;
                }
                else
                    pt = sampledClient;
            }
        }
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt) &&
            snowdesktop::private_pointer::Capture() != hwnd_ && !mouseDown_ &&
            !middleButtonWidgetMove_ && !dragSession_.IsActive() &&
            widgetAction_ == WidgetAction::None &&
            !luaWidgetPanelMouseDown_)
        {
            if (IsPointOnRetainedElement(lastMousePoint_))
                OnMouseLeave();
            return 0;
        }
        bool dragPreviewSynced = false;
        if (!OnNativeMouseMoveAt(wp, pt, &dragPreviewSynced))
            return 0;
        // Internal drags capture this HWND. Commit the cheap cached drag frame
        // synchronously so a dense WM_MOUSEMOVE queue cannot starve WM_PAINT.
        // Keep this synchronous; routing pointer feedback through
        // UiAnimationScheduler makes drag/Dock hover trail the pointer
        // (f29a882 regression).
        PresentPointerInteractionFrame(dragPreviewSynced);
        return 0;
    }
    case WM_MOUSELEAVE:
    {
        if (hwnd == hwnd_ && gameMode_.active) UpdateGameModePauseHover(std::nullopt);
        // The native backdrop is a sibling HWND behind the D2D content HWND.
        // Updating its region when a hover-only glass widget appears can make
        // TrackMouseEvent report a leave even though the pointer is still on
        // the same logical desktop surface. Clearing hover here removes that
        // region again and creates a show/leave/hide/move feedback loop.
        // Re-sample only the paired desktop content/backdrop windows before
        // accepting the leave; external dialogs and unrelated SnowDesktop
        // popups remain genuine leave targets.
        POINT cursorScreen{};
        if (snowdesktop::private_pointer::CursorPosition(&cursorScreen))
        {
            const HWND hitWindow =
                snowdesktop::private_pointer::WindowAtPoint(cursorScreen);
            const bool pointerOnContentWindow =
                IsSameWindowTree(hwnd_, hitWindow);
            const bool pointerOnPairedBackdropWindow =
                desktopBackdropCompositor_.
                    IsBackdropWindow(hitWindow);
            if (snowdesktop::desktop_hover_rules::
                    ShouldRetainHoverAcrossMouseLeave(
                        pointerOnContentWindow,
                        pointerOnPairedBackdropWindow))
            {
                POINT cursorClient = cursorScreen;
                if (ScreenToClient(
                        hwnd_, &cursorClient))
                {
                    const bool pointerPositionChanged =
                        cursorClient.x != lastMousePoint_.x ||
                        cursorClient.y != lastMousePoint_.y;
                    const bool widgetInteractionActive =
                        middleButtonWidgetMove_ ||
                        widgetAction_ != WidgetAction::None ||
                        detailColumnResizeActive_ ||
                        luaWidgetPanelMouseDown_;
                    const bool passiveHover =
                        snowdesktop::desktop_hover_rules::
                            ShouldResamplePassiveMouseMove(
                                mouseDown_,
                                dragSession_.IsActive(),
                                widgetInteractionActive);
                    const POINT previousHover = lastMousePoint_;
                    lastMousePoint_ = cursorClient;
                    if (snowdesktop::desktop_hover_rules::
                            ShouldPresentRetainedMouseLeave(
                                passiveHover,
                                pointerPositionChanged) && !PresentCollectionPopupHoverChange(previousHover, false))
                        PresentPassiveHoverVisualChange(previousHover);
                }
                return 0;
            }
        }
        if (floatingDockHoverHandoffPending_)
        {
            POINT cursorPoint{};
            if (TryGetDesktopHoverPointFromCursor(cursorPoint) &&
                PtInRect(
                    &floatingDockHoverHandoffRect_,
                    cursorPoint))
            {
                lastMousePoint_ = cursorPoint;
                return 0;
            }
            floatingDockHoverHandoffPending_ = false;
            floatingDockHoverHandoffRect_ = {};
        }
        if (floatingDockVisible_)
        {
            POINT cursor{};
            if (snowdesktop::private_pointer::CursorPosition(&cursor))
            {
                ScreenToClient(hwnd_, &cursor);
                if (IsPointInPromotedDockLayer(cursor))
                    return 0;
            }
        }
        RouteBarWidgetPointer(hwnd_, WM_MOUSELEAVE, 0, {}, {}, {});
        OnMouseLeave();
        UpdateLargeIconHover();
        return 0;
    }
    case WM_LBUTTONUP:
    {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt) &&
            snowdesktop::private_pointer::Capture() != hwnd_ && !mouseDown_ &&
            !dragSession_.IsActive() &&
            widgetAction_ == WidgetAction::None &&
            !luaWidgetPanelMouseDown_)
            return 0;
        bool desktopOnlyMove = false;
        OnLeftButtonUpAt(wp, pt, false, &desktopOnlyMove);
        const bool canHover = snowdesktop::touch_input::CanHover();
        if (!canHover) OnMouseLeave();
        if (!desktopOnlyMove || !canHover || floatingDockHoverTargetOwner_ ||
            floatingDockHoverHandoffPending_ || floatingDockPointerPresentPending_ ||
            dockPressedContainer_)
            InvalidateFloatingDockWindow(true);
        else
        {
            // Keep synchronous feedback on hosts still reconciling hover or
            // edge reveal. An idle Dock has no part in a desktop grid move.
            for (const auto& host : persistentDockHosts_)
                if (host && (host->passivelyRevealed || host->edgeHoverRequested ||
                    (host->container && host->container->IsMagnificationAnimating())))
                    InvalidateFloatingDockWindow(*host, true);
        }
        return 0;
    }
    case WM_MBUTTONUP:
    {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (hwnd == hwnd_ && FinishWindowEdgeRevealPress(pt, wp)) return 0;
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt) &&
            snowdesktop::private_pointer::Capture() != hwnd_ && !mouseDown_ &&
            !middleButtonWidgetMove_ &&
            widgetAction_ == WidgetAction::None)
            return 0;
        OnMiddleButtonUpAt(wp, pt);
        return 0;
    }
    case WM_MOUSEWHEEL:
    {
        POINT wheelPt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        POINT guidePt = wheelPt; ScreenToClient(hwnd_, &guidePt);
        if (IsPointInUsageGuide(guidePt)) { ScrollUsageGuide(GET_WHEEL_DELTA_WPARAM(wp)); return 0; }
        if (desktopIconsHidden_)
        {
            ScreenToClient(hwnd_, &wheelPt);
            if (!IsPointOnRetainedElement(wheelPt))
                return 0;
        }
        OnMouseWheel(wp, lp);
        return 0;
    }
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        if (IsPointInUsageGuide({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}))
        {
            DismissExpandedSelectsForPointer({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        }
        OnRightButtonDown(nullptr, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_CONTEXTMENU:
        if (lp == -1)
            return HandleInputMessage(hwnd, msg, wp, lp);
        if (!snowdesktop::touch_input::CanHover() && lp != -1 && !HasActiveContextMenuSession())
        {
            POINT point = snowdesktop::touch_input::ScreenPoint(lp);
            if (ScreenToClient(hwnd, &point)) OnRightButtonUp(MAKELPARAM(point.x, point.y));
            return 0;
        }
        break;
    case WM_RBUTTONUP:
    {
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (IsPointInUsageGuide(pt) && !rightButtonItemDrag_ && !suppressRightButtonUp_)
        return 0;
        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt) &&
            !rightButtonItemDrag_ && !suppressRightButtonUp_)
        {
            ShowHiddenHint();
            return 0;
        }
        OnRightButtonUp(lp);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
    {
        CancelRenameClick();
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (!IsPointOccludedByOpenPopup(pt) && !GetDockContainerAtPoint(pt))
        {
            for (size_t index = widgets_.size(); index-- > 0;)
            {
                const auto& widget = widgets_[index];
                if (widget.type != DesktopWidgetType::FolderMapping || widget.HasCollectionRenderer() ||
                    !snowdesktop::single_cell_widget::IsIconMode(widget) || IsGroupedWidget(widget) ||
                    (desktopIconsHidden_ && !widget.keepWhenDesktopHidden) || IsRectEmptyRect(widget.bounds))
                    continue;
                const RECT icon = GetItemIconRect(widget.bounds);
                if (!PtInRect(&icon, pt)) continue;
                const std::wstring path = widget.sourceFolderPath;
                CancelPointerPressWithoutCaptureRelease();
                ReleaseCapturePreservingPointerState();
                CloseCollectionPopup(false);
                if (!path.empty() && shellLaunchWorker_.Enqueue(hwnd_, path)) ClearSelection();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
        }
        if (HandleUsageGuidePointerDown(pt)) return 0;
        const auto clearSelectionAfterAcceptedOpen =
            [this](bool accepted) {
                if (!accepted)
                    return;
                ClearSelection();
                InvalidateRect(hwnd_, nullptr, FALSE);
            };

        if (!luaWidgetPanelRequest_.widgetId.empty() &&
            luaWidgetPanelAnimation_.IsInteractive())
        {
            const RECT content = GetLuaWidgetPanelContentRect();
            if (PtInRect(&content, pt) && widgetEngine_ && LuaWidgetPanelContains(GetLuaWidgetPanelRect(), pt))
            {
                const std::string& surface =
                    luaWidgetPanelRequest_.surface;
                const char* eventName = surface == "dialog"
                    ? "onDialogDoubleClick"
                    : (surface == "popover"
                        ? "onPopoverDoubleClick"
                        : "onPanelDoubleClick");
                widgetEngine_->InvokeMouseEvent(
                    luaWidgetPanelRequest_.widgetId,
                    eventName,
                    pt.x - content.left,
                    pt.y - content.top, 1, 0);
                return 0;
            }
            if (luaWidgetPanelRequest_.modal)
                return 0;
        }

        if (desktopIconsHidden_ && !IsPointOnRetainedElement(pt))
        {
            ToggleDesktopIconsVisibility();
            return 0;
        }

        if (quickNavigation_->open)
        {
            if (BeginQuickNavigationItemPress(pt) || HandleQuickNavigationClick(pt))
                return 0;
        }

        if (TryFolderPreviewDoubleClick(pt, wp)) return 0;

        if (IsCollectionPopupInteractive() && IsPointOccludedByOpenPopup(pt))
        {
            if (auto* popupGroup = GetGroupPopupView())
            {
                const RECT popup = GetCollectionPopupRect(*GetOpenPopupWidget());
                const RECT frame = GetCategorizedPopupFrame(popup);
                popupGroup->SetPopupFrame(&frame);
                const auto finishPopupOpen = [&](bool accepted) {
                    if (!accepted) return;
                    clearSelectionAfterAcceptedOpen(true);
                    CloseCollectionPopup();
                };
                if (auto* fileGroup = dynamic_cast<FileGroup*>(popupGroup);
                    fileGroup && fileGroup->HitTestWidget(pt) == WidgetHit::SourceTab)
                {
                    const size_t sourceIndex = FindWidgetIndexById(fileGroup->SourceIdAtPoint(pt));
                    if (sourceIndex < widgets_.size())
                    {
                        const auto& source = widgets_[sourceIndex];
                        const std::wstring path = source.type == DesktopWidgetType::FolderMapping
                            ? source.sourceFolderPath
                            : (source.type == DesktopWidgetType::FileCategories
                                ? snowdesktop::desktop_source::Directory() : L"");
                        if (!path.empty()) finishPopupOpen(shellLaunchWorker_.Enqueue(hwnd_, path));
                    }
                    return 0;
                }
                const RECT content = popupGroup->GetContentViewportRect();
                if (PtInRect(&content, pt))
                {
                    for (const auto& slot : popupGroup->GetSlots())
                    {
                        if (!slot) continue;
                        const RECT bounds = slot->GetBounds();
                        if (!PtInRect(&bounds, pt)) continue;
                        if (auto* desktopIcon = dynamic_cast<DesktopIcon*>(slot->GetItem()))
                        {
                            if (const auto* item = desktopIcon->GetDesktopItem())
                            {
                                const size_t itemIndex = FindItemIndexByKey(item->layoutKey);
                                if (itemIndex < items_.size() && !TryActivateDockCollectionTray(itemIndex, pt, true))
                                    finishPopupOpen(LaunchDesktopItem(itemIndex));
                            }
                        }
                        else if (auto* folderIcon = dynamic_cast<FolderEntryIcon*>(slot->GetItem()))
                        {
                            if (const auto* entry = folderIcon->GetFolderEntry())
                                finishPopupOpen(LaunchPathWithShortcutPolicy(hwnd_, entry->fullPath));
                        }
                        return 0;
                    }
                }
                // WM_LBUTTONDBLCLK replaces the second press. Keep controls and
                // empty-space selection in the native group input path.
                OnLeftButtonDown(wp, lp);
                return 0;
            }
        }

        if (DockContainer* dock = GetDockContainerAtPoint(pt))
        {
            if (dock->WidgetAtPoint(pt))
            {
                OnLeftButtonDown(wp, lp, msg);
                return 0;
            }
            RECT dockBounds = dock->GetInteractiveBounds();
            if (dock->ContainsInteractivePoint(pt))
            {
                if (dock->IsWindowsButtonPoint(pt) || dock->IsSearchPoint(pt))
                {
                    // Double-click replaces the second down, including for
                    // toggle buttons that have no DockEntryItem.
                    OnLeftButtonDown(wp, lp);
                    return 0;
                }
                if (DockEntryItem* dockItem = dock->EntryAtPoint(pt))
                {
                    const DWORD elapsed = GetTickCount() - dockPendingDoubleClickTick_;
                    const size_t entryIndex =
                        dockItem->GetEntryIndex();
                    bool specialDoubleClickHandled = false;
                    if (entryIndex < dockEntries_.size() &&
                        !IsLogicalDockEntryType(dockEntries_[entryIndex].type) &&
                        IsFolderDockEntry(
                            dockEntries_[entryIndex]) &&
                        dockPendingDoubleClickEntry_ ==
                            entryIndex &&
                        elapsed <= GetDoubleClickTime())
                    {
                        const auto target =
                            ResolveDockFolderTarget(
                                dockEntries_[entryIndex]);
                        dockSuppressClickReleaseEntry_ =
                            entryIndex;
                        dockPressedContainer_ = dock;
                        dockPressedEntry_ = entryIndex;
                        dockPressedClosedCollectionPopup_ = false;
                        mouseDownPoint_ = pt;
                        mouseDown_ = true;
                        dockPendingDoubleClickEntry_ =
                            static_cast<size_t>(-1);
                        dockPendingDoubleClickFrequentItem_ =
                            static_cast<size_t>(-1);
                        dockPendingDoubleClickTick_ = 0;
                        CloseCollectionPopup(false);
                        if (target.available)
                            clearSelectionAfterAcceptedOpen(
                                shellLaunchWorker_.Enqueue(
                                    hwnd_, target.path));
                        InvalidateRect(
                            hwnd_, &dockBounds, FALSE);
                        specialDoubleClickHandled = true;
                    }
                    else if (dockItem->GetEntryType() == DockEntryType::DesktopItem &&
                        dockPendingDoubleClickEntry_ == dockItem->GetEntryIndex() &&
                        elapsed <= GetDoubleClickTime())
                    {
                        dockPendingDoubleClickEntry_ = static_cast<size_t>(-1);
                        dockPendingDoubleClickFrequentItem_ = static_cast<size_t>(-1);
                        dockPendingDoubleClickTick_ = 0;
                        // Single-click mode already launched on the first
                        // release; this message only completes the click pair.
                        if (entryIndex < dockEntries_.size() &&
                            snowdesktop::dock_window_rules::ShouldWaitForDockLaunchDoubleClick(
                                dockSettings_.singleClickLaunchItems,
                                snowdesktop::dock_window_rules::DockClickAction::Launch))
                        {
                            const size_t itemIndex =
                                FindItemIndexByKey(dockEntries_[entryIndex].reference);
                            if (itemIndex < items_.size() && DockTrayTargetCount(itemIndex) <= 1)
                                clearSelectionAfterAcceptedOpen(
                                    LaunchDesktopItem(
                                        itemIndex, true));
                        }
                        InvalidateRect(hwnd_, &dockBounds, FALSE);
                        specialDoubleClickHandled = true;
                    }
                    if (snowdesktop::dock_window_rules::
                            ShouldDispatchDockDoubleClickPress(
                                specialDoubleClickHandled))
                    {
                        OnLeftButtonDown(wp, lp);
                    }
                    return 0;
                }
                if (dock->RunningItemAtPoint(pt))
                {
                    // WM_LBUTTONDBLCLK replaces the second button-down. Replay
                    // it so the following button-up can reverse an animation.
                    OnLeftButtonDown(wp, lp);
                    return 0;
                }
                if (DockFrequentItem* frequentItem = dock->FrequentItemAtPoint(pt))
                {
                    const size_t itemIndex = frequentItem->GetItemIndex();
                    const DWORD elapsed = GetTickCount() - dockPendingDoubleClickTick_;
                    bool specialDoubleClickHandled = false;
                    if (dockPendingDoubleClickFrequentItem_ == itemIndex &&
                        elapsed <= GetDoubleClickTime())
                    {
                        dockPendingDoubleClickEntry_ = static_cast<size_t>(-1);
                        dockPendingDoubleClickFrequentItem_ = static_cast<size_t>(-1);
                        dockPendingDoubleClickTick_ = 0;
                        if (itemIndex < items_.size() && DockTrayTargetCount(itemIndex) <= 1 &&
                            snowdesktop::dock_window_rules::ShouldWaitForDockLaunchDoubleClick(
                                dockSettings_.singleClickLaunchItems,
                                snowdesktop::dock_window_rules::DockClickAction::Launch))
                            clearSelectionAfterAcceptedOpen(
                                LaunchDesktopItem(
                                    itemIndex, true));
                        InvalidateRect(hwnd_, &dockBounds, FALSE);
                        specialDoubleClickHandled = true;
                    }
                    if (snowdesktop::dock_window_rules::
                            ShouldDispatchDockDoubleClickPress(
                                specialDoubleClickHandled))
                    {
                        OnLeftButtonDown(wp, lp);
                    }
                    return 0;
                }
                return 0;
            }
        }

        bool collectionOpenButtonHit = false;
        for (const auto& container : containers_)
        {
            auto* widgetContainer =
                dynamic_cast<WidgetContainer*>(
                    container.get());
            const DesktopWidget* widget =
                widgetContainer
                ? widgetContainer->GetWidgetData()
                : nullptr;
            if (widget &&
                widget->type ==
                    DesktopWidgetType::Collection &&
                widgetContainer->HitTestWidget(pt) ==
                    WidgetHit::CollectionOpenBtn)
            {
                collectionOpenButtonHit = true;
                break;
            }
        }
        bool pointerInsideInteractivePopup = false;
        if (IsCollectionPopupInteractive())
        {
            if (const DesktopWidget* popupWidget =
                    GetOpenPopupWidget())
            {
                const RECT popup =
                    GetCollectionPopupRect(*popupWidget);
                pointerInsideInteractivePopup =
                    PtInRect(&popup, pt) != FALSE;
            }
        }
        if (snowdesktop::popup_animation_rules::
                ShouldDispatchCollectionDoubleClickPress(
                    collectionOpenButtonHit,
                    pointerInsideInteractivePopup))
        {
            // Restore the second button-down so a rapid third click can
            // reverse a close animation before its 90 ms duration ends.
            OnLeftButtonDown(wp, lp);
            return 0;
        }

        if (dockFolderPopupOpen_ &&
            IsPointOccludedByOpenPopup(pt))
        {
            RECT popup = GetCollectionPopupRect(
                dockFolderPopupWidget_);
            if (PtInRect(&popup, pt))
            {
                if (auto* search = dockFolderPopupContainer_.get(); snowdesktop::IsLibraryFolderSearch(search))
                {
                    GetHostedFolderMappingPopupView(popup);
                    if (auto* item = snowdesktop::HitFolderSearchItem(*search, pt))
                    {
                        const auto path = item->GetPath();
                        if (!TryFolderPreviewDoubleClick(pt, wp, path) &&
                            LaunchPathWithShortcutPolicy(hwnd_, path))
                            CloseCollectionPopup();
                    }
                    return 0;
                }
                RECT content =
                    GetCollectionPopupContentRect(popup);
                for (size_t i = 0;
                     i < GetPopupItemCount(dockFolderPopupWidget_); ++i)
                {
                    RECT itemRect =
                        GetCollectionPopupItemRect(
                            popup, i);
                    RECT clipped = itemRect;
                    clipped.top = std::max(
                        clipped.top, content.top);
                    clipped.bottom = std::min(
                        clipped.bottom,
                        content.bottom);
                    if (clipped.bottom <= clipped.top ||
                        !HitTestCollectionPopupItem(popup, i, pt))
                        continue;
                    const std::wstring path =
                        dockFolderPopupWidget_.folderEntries[GetPopupFolderEntryIndex(dockFolderPopupWidget_, i)].fullPath;
                    if (LaunchPathWithShortcutPolicy(
                            hwnd_, path) && !folderPreview_)
                        CloseCollectionPopup();
                    return 0;
                }
                return 0;
            }
        }
        else if (popupWidgetIndex_ < widgets_.size() &&
            IsPointOccludedByOpenPopup(pt))
        {
            RECT popup = GetCollectionPopupRect(widgets_[popupWidgetIndex_]);
            if (PtInRect(&popup, pt))
            {
                std::vector<std::wstring> popupKeys = GetPopupItemKeys(widgets_[popupWidgetIndex_]);
                RECT content = GetCollectionPopupContentRect(popup);
                for (size_t i = 0; i < popupKeys.size(); ++i)
                {
                    RECT itemRect = GetCollectionPopupItemRect(popup, i);
                    RECT clipped = itemRect;
                    clipped.top = std::max(clipped.top, content.top);
                    clipped.bottom = std::min(clipped.bottom, content.bottom);
                    if (clipped.bottom <= clipped.top || !HitTestCollectionPopupItem(popup, i, pt)) continue;
                    size_t itemIndex = FindItemIndexByKey(popupKeys[i]);
                    if (itemIndex != static_cast<size_t>(-1))
                    {
                        if (!TryActivateDockCollectionTray(itemIndex, pt, true) && LaunchDesktopItem(itemIndex))
                            CloseCollectionPopup();
                        return 0;
                    }
                }
                return 0;
            }
        }

        size_t standaloneWidget = HitTestStandaloneWidgetIndex(pt);
        if (standaloneWidget != static_cast<size_t>(-1) &&
            IsLuaDesktopSurface(widgets_[standaloneWidget]))
        {
            if (HitTestStandaloneWidget(standaloneWidget, pt) == WidgetHit::Content && widgetEngine_)
            {
                const auto* content = ResolveLuaWidgetContent(&widgets_[standaloneWidget]);
                if (!content) return 0;
                RECT frame = GetStandaloneWidgetFrameRect(widgets_[standaloneWidget]);
                const std::wstring instanceId = content->id;
                widgetEngine_->EnsureWidgetLoaded(instanceId, content->packageId);
                lastMousePoint_ = pt;
                widgetEngine_->InvokeMouseEvent(instanceId, "onDoubleClick",
                    pt.x - frame.left, pt.y - frame.top, 1, 0);
            }
            return 0;
        }

        for (auto it = containers_.rbegin(); it != containers_.rend(); ++it)
        {
            auto* wc = dynamic_cast<WidgetContainer*>(it->get());
            if (!wc) continue;
            if (wc->GetWidgetData() && snowdesktop::single_cell_widget::IsIconMode(*wc->GetWidgetData()) &&
                wc->IsSingleCellDesktopPoint(pt) && wc->HitTestWidget(pt) != WidgetHit::None)
            {
                OnLeftButtonDown(wp, lp);
                return 0;
            }
            if (wc->HitTestWidget(pt) == WidgetHit::CollapseToggleBtn)
            {
                // The double-click message replaces the second button-down.
                OnLeftButtonDown(wp, lp);
                return 0;
            }
            if (wc->IsCollapsed()) continue;
            if (auto* group = dynamic_cast<FileGroup*>(wc);
                group && wc->HitTestWidget(pt) == WidgetHit::SourceTab)
            {
                // Source tabs are outside the content slots. Resolve the
                // clicked source rather than the group's active source.
                const size_t sourceIndex =
                    FindWidgetIndexById(group->SourceIdAtPoint(pt));
                if (sourceIndex < widgets_.size())
                {
                    const DesktopWidget& source = widgets_[sourceIndex];
                    const std::wstring path =
                        source.type == DesktopWidgetType::FolderMapping
                        ? source.sourceFolderPath
                        : (source.type == DesktopWidgetType::FileCategories
                            ? snowdesktop::desktop_source::Directory()
                            : L"");
                    if (!path.empty())
                        clearSelectionAfterAcceptedOpen(
                            shellLaunchWorker_.Enqueue(hwnd_, path));
                }
                return 0;
            }
            RECT bodyRect = wc->GetBodyRect();
            for (auto& slot : wc->GetSlots())
            {
                if (!slot) continue;
                RECT slotBounds = slot->GetBounds();
                if (!PtInRect(&slotBounds, pt)) continue;
                if (!PtInRect(&bodyRect, pt)) continue;
                if (auto* groupEntry =
                    dynamic_cast<CollectionGroupEntryItem*>(
                        slot->GetItem()))
                {
                    const size_t collectionIndex =
                        FindWidgetIndexById(
                            groupEntry->GetCollectionId());
                    if (collectionIndex < widgets_.size())
                        OpenCollectionPopupAt(collectionIndex, pt);
                    return 0;
                }
                if (auto* icon = dynamic_cast<DesktopIcon*>(slot->GetItem()))
                {
                    DesktopItem* item = icon->GetDesktopItem();
                    if (item)
                    {
                        const size_t itemIndex = FindItemIndexByKey(item->layoutKey);
                        if (itemIndex < items_.size())
                            clearSelectionAfterAcceptedOpen(
                                LaunchDesktopItem(itemIndex));
                        return 0;
                    }
                }
                if (auto* folderIcon = dynamic_cast<FolderEntryIcon*>(slot->GetItem()))
                {
                    FolderEntry* entry = folderIcon->GetFolderEntry();
                    if (entry)
                    {
                        clearSelectionAfterAcceptedOpen(
                            LaunchPathWithShortcutPolicy(
                                hwnd_, entry->fullPath));
                        return 0;
                    }
                }
            }
        }

        int hit = HitTestItem(pt);
        if (hit >= 0)
        {
            clearSelectionAfterAcceptedOpen(
                LaunchDesktopItem(
                    static_cast<size_t>(hit)));
            return 0;
        }

        // Double-click on empty desktop area (exclude widget areas): toggle visibility
        bool overWidgetArea = (HitTestStandaloneWidgetIndex(pt) != static_cast<size_t>(-1));
        if (!overWidgetArea)
        {
            for (auto& c : containers_)
            {
                auto* wc = dynamic_cast<WidgetContainer*>(c.get());
                if (!wc) continue;
                RECT bodyRect = wc->IsCollapsed()
                    ? wc->GetFrameRect() : wc->GetBodyRect();
                if (PtInRect(&bodyRect, pt))
                {
                    overWidgetArea = true;
                    break;
                }
            }
        }
        if (!overWidgetArea)
            overWidgetArea = IsPointOverWidgetChrome(pt);

        if (!overWidgetArea && generalSettings_.doubleClickHideDesktop)
        {
            if (MaxPageOffset() > 0)
            {
                RECT previousEdge{};
                RECT nextEdge{};
                GetNavHotEdgeRects(previousEdge, nextEdge);
                // The first click may have reached the first or last page.
                // Keep both rails excluded even if that direction is now unavailable.
                if (snowdesktop::page_navigation_rules::IsEdgeTarget(
                        snowdesktop::page_navigation_rules::HitTestPointerTarget(
                            pt, previousEdge, nextEdge)))
                    return 0;
            }
            ToggleDesktopIconsVisibility();
        }

        return 0;
    }
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTARROWS;
    case WM_KEYDOWN:
    case WM_CHAR:
    case WM_IME_CHAR:
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION:
        return HandleInputMessage(hwnd, msg, wp, lp);
    case WM_SYSKEYDOWN:
    {
        if (!(lp & (1LL << 29)) && snowdesktop::modern_menu::IsKeyboardContextKey(wp,
            (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0))
            return HandleInputMessage(hwnd, msg, wp, lp);
        if ((wp == VK_MENU || wp == VK_CONTROL || wp == VK_SHIFT) &&
            dragSession_.IsActive() && !dragDropController_.IsTransportActive())
        {
            RefreshDragHintFromKeyboard();
            return 0;
        }
        typeToSelectSuppressChar_ = TryHandleFilePreviewKey(wp,
            (static_cast<ULONG_PTR>(lp) & (ULONG_PTR{1} << 30)) != 0);
        if (typeToSelectSuppressChar_) { typeToSelectSession_.Reset(); return 0; }
        if (wp == VK_RETURN && OnKeyDown(wp,
                (static_cast<ULONG_PTR>(lp) & (ULONG_PTR{1} << 30)) != 0))
            return 0;
        using snowdesktop::desktop_keyboard_rules::AltF4Action;
        const AltF4Action altF4Action =
            snowdesktop::desktop_keyboard_rules::ResolveAltF4Action(
                true,
                wp == VK_F4,
                (static_cast<ULONG_PTR>(lp) &
                    (ULONG_PTR{1} << 29)) != 0,
                (static_cast<ULONG_PTR>(lp) &
                    (ULONG_PTR{1} << 30)) != 0);
        if (altF4Action != AltF4Action::PassThrough)
        {
            if (altF4Action ==
                AltF4Action::RequestWindowsShutdownDialog)
                RequestWindowsShutdownDialog();
            return 0;
        }
        if (TryHandlePageNavigationKey(
                wp,
                (static_cast<ULONG_PTR>(lp) &
                    (ULONG_PTR{1} << 30)) != 0))
            return 0;
        if ((wp >= 'A' && wp <= 'Z') || (wp >= '0' && wp <= '9'))
            DispatchLuaWidgetViewKeyEvent(wp, true,
                (static_cast<ULONG_PTR>(lp) &
                    (ULONG_PTR{1} << 30)) != 0);
        break;
    }
    case WM_SYSCHAR:
    {
        if (typeToSelectSuppressChar_) return 0;
        if (wp > 0x7f) break;
        const char key = static_cast<char>(wp);
        if (!((key >= 'A' && key <= 'Z') ||
                (key >= 'a' && key <= 'z') ||
                (key >= '0' && key <= '9')))
            break;
        const bool repeated =
            (static_cast<ULONG_PTR>(lp) & (ULONG_PTR{1} << 30)) != 0;
        if (!OnKeyDown(static_cast<WPARAM>(key), repeated)) break;
        return 0;
    }
    case kDesktopPassthroughExitMessage:
        if (desktopPassthroughIndicator_.OwnsWindow(reinterpret_cast<HWND>(wp)))
            EndDesktopPassthrough();
        return 0;
    case WM_HOTKEY:
        if (settingsWindow_ &&
            settingsWindow_->IsHotkeyCaptureActive())
        {
            settingsWindow_->CaptureRegisteredHotkey(
                LOWORD(lp), HIWORD(lp));
            return 0;
        }
        if (static_cast<int>(wp) == kQuickNavigationHotkeyId)
        {
            ToggleQuickNavigation();
            return 0;
        }
        if (static_cast<int>(wp) ==
            kFloatingDockHotkeyId)
        {
            ToggleFloatingDock();
            return 0;
        }
        if (static_cast<int>(wp) ==
            kDesktopPassthroughHotkeyId)
        {
            ToggleDesktopPassthrough();
            return 0;
        }
        break;
    case WM_KEYUP:
        DispatchLuaWidgetViewKeyEvent(wp, false, false);
        RefreshDragHintFromKeyboard();
        return 0;
    case WM_SYSKEYUP:
        if ((wp == VK_MENU || wp == VK_CONTROL || wp == VK_SHIFT) &&
            dragSession_.IsActive() && !dragDropController_.IsTransportActive())
        {
            RefreshDragHintFromKeyboard();
            return 0;
        }
        if ((wp >= 'A' && wp <= 'Z') || (wp >= '0' && wp <= '9'))
            DispatchLuaWidgetViewKeyEvent(wp, false, false);
        break;
    case WM_KILLFOCUS:
        if (!largeIconSettingsPickKeys_.empty()) CancelLargeIconGesture();
        ClearSelectionForExternalWindow(
            wp ? reinterpret_cast<HWND>(wp) : snowdesktop::private_pointer::ForegroundWindow());
        typeToSelectSession_.Reset();
        typeToSelectImeComposing_ = false;
        typeToSelectSuppressChar_ = false;
        CancelRenameClick();
        if (widgetEngine_)
        {
            widgetEngine_->ClearHostViewKeyState();
            widgetEngine_->CancelInteractionPointerPress();
        }
        break;
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if (msg == WM_CANCELMODE || reinterpret_cast<HWND>(lp) != hwnd_)
            CancelWindowEdgeRevealClick();
        if (msg == WM_CANCELMODE) CancelRenameClick();
        if (usageGuidePressedButton_ &&
            (msg == WM_CANCELMODE || reinterpret_cast<HWND>(lp) != hwnd_))
        {
            usageGuidePressedButton_ = 0;
            usageGuidePlacement_.EndDrag();
            if (msg == WM_CANCELMODE && snowdesktop::private_pointer::Capture() == hwnd_) snowdesktop::private_pointer::ReleasePointerCapture();
        }
        if (HasLargeIconInteraction() && (msg == WM_CANCELMODE ||
            (reinterpret_cast<HWND>(lp) != hwnd_ && (largeIconGesture_ || !expectedCaptureReleaseDepth_))))
            CancelLargeIconGesture();
        ForgetLuaWidgetPanelCapture(hwnd);
        if (msg == WM_CANCELMODE ||
            !IsOwnedPointerCaptureWindow(
                reinterpret_cast<HWND>(lp)))
        {
            if (CanCancelPointerPressAfterCaptureLoss())
            {
                CancelPointerPressWithoutCaptureRelease();
            }
        }
        break;
    case WM_DISPLAYCHANGE:
        desktopModifierPassthrough_.Restore();
        InvalidateDragHintRaster();
        ScheduleDisplayTopologyRefresh();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_SETTINGCHANGE:
    {
        namespace change = snowdesktop::display_change;
        const wchar_t* settingArea =
            reinterpret_cast<const wchar_t*>(lp);
        // The top-level control window owns environment refresh.
        if (settingArea && _wcsicmp(settingArea, L"Environment") == 0) return 0;
        const LONG settings = change::Settings(settingArea);
        LONG work = change::Animation;
        InvalidateDragHintRaster();
        if (settings & change::ImmersiveColor) work |= change::DockAppearance;
        if (settings == change::Animation)
        {
            ScheduleDisplayTopologyRefresh();
            if (wp != SPI_SETWORKAREA) work |= change::ReloadDesktop;
        }
        // Explorer can forward the same broadcast to its embedded child.
        // Never run Shell queries or a full reload inside that callback.
        change::Queue(controlHwnd_, work);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_FONTCHANGE:
    case WM_THEMECHANGED:
        InvalidateDragHintRaster();
        if (msg == WM_THEMECHANGED)
            snowdesktop::display_change::Queue(controlHwnd_, snowdesktop::display_change::DockAppearance);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case kBackgroundShellReadyMessage:
        PollInitialShellRead();
        DrainBackgroundShellWork();
        if (generalSettings_.dockEnabled && !reloading_ && dockRunningWindowsRefreshTick_ == 0)
            RefreshDockRunningWindows();
        return 0;
    case kFolderSubscriptionReadyMessage:
        SyncFolderChangeNotifications();
        return 0;
    case kFolderChangeMessage:
    {
        const auto change = ReadShellChangeNotification(wp, lp);
        if (change)
        {
            const bool descendants = (change->event & (SHCNE_RENAMEFOLDER | SHCNE_RMDIR)) != 0;
            shellMetadataCache_.Invalidate(ToUpperInvariant(change->source), descendants);
            shellMetadataCache_.Invalidate(ToUpperInvariant(change->target), descendants);
        }
        RequestFolderRefresh(folderNotifications_.Affected(change));
        return 0;
    }
    case kShellChangeMessage:
    {
        // Match our own rename by both paths; unrelated notifications must
        // still reach the normal debounce/reload path.
        const auto change = ReadShellChangeNotification(wp, lp);
        if (change)
        {
            const bool descendants = (change->event & (SHCNE_RENAMEFOLDER | SHCNE_RMDIR)) != 0;
            shellMetadataCache_.Invalidate(ToUpperInvariant(change->source), descendants);
            shellMetadataCache_.Invalidate(ToUpperInvariant(change->target), descendants);
        }
        if (change && !change->source.empty() && !change->target.empty() &&
            renameNotifications_.Observe(change->source, change->target, GetTickCount64()))
            return 0;
        if (change && (change->event & SHCNE_ASSOCCHANGED) != 0)
        {
            shellMetadataCache_ = {};
            // Association changes can keep both file timestamps and Shell
            // image indices unchanged. Retain visible bitmaps while requesting
            // fresh icons, without falling back to a synchronous model reload.
            BeginIconLoadGeneration();
            for (auto& item : items_)
                item.iconState = IconState::Loading;
            for (auto& widget : widgets_)
                for (auto& entry : widget.folderEntries)
                    entry.iconState = IconState::Loading;
            for (auto& entry : dockFolderPopupWidget_.folderEntries)
                entry.iconState = IconState::Loading;
        }
        RequestShellRefresh();
        return 0;
    }
    case kIconLoadedMessage:
        OnIconLoaded(wp, lp);
        return 0;
    case kDemoIconDecodedMessage:
        OnDemoIconDecoded(lp);
        return 0;
    case kWidgetConsentResolvedMessage:
        CompleteLuaWidgetConsent(wp, lp);
        return 0;
    case kWidgetConsentOpenedMessage:
        NotifyLuaWidgetConsentDialogOpened(wp, lp);
        return 0;
    case kWidgetAudioAnalysisWakeMessage:
        if (widgetEngine_)
            widgetEngine_->OnAudioAnalysisWake();
        return 0;
    case kWidgetTaskWakeMessage:
        if (widgetEngine_)
            widgetEngine_->OnTaskWake();
        return 0;
    case kWidgetPackageCatalogChangedMessage:
        QueueBarWidgetMenuCatalogueUpdate(wp != 0);
        return 0;
    case kQuickNavigationAppsIndexedMessage:
        OnQuickNavigationAppsIndexed(wp, lp);
        return 0;
    case kQuickNavigationEverythingSearchMessage:
        OnQuickNavigationEverythingSearchCompleted(wp);
        return 0;
    case kCommitRenameMessage:
        // A pointer-down can commit synchronously before this queued focus
        // notification arrives. Never let it close a later rename session.
        if (!renameController_.MatchesSession(
                static_cast<std::size_t>(lp)))
            return 0;
        renameCommitPending_ = false;
        if (snowdesktop::private_pointer::FocusWindow() != renameInputWindow_)
            CommitRename(wp != 0);
        return 0;
    case kShellFileOperationCompletedMessage:
        OnShellFileOperationCompleted(lp);
        return 0;
    case kWebsiteIconReadyMessage:
        OnWebsiteIconReady();
        return 0;
    case kUrlDropDownloadCompletedMessage:
        OnUrlDropDownloadCompleted(lp);
        return 0;
    case kForegroundInteractionChangedMessage:
        HandleDockForegroundInteractionChanged(
            reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
        return 0;
    case kDockWindowListChangedMessage:
        ObserveWindowEdgeRevealEvent(reinterpret_cast<HWND>(lp), static_cast<DWORD>(wp));
        if (generalSettings_.dockEnabled && !reloading_)
            HandleDockWindowListChanged(reinterpret_cast<HWND>(lp), static_cast<DWORD>(wp));
        return 0;
    case kSteamWorkshopSubscriptionReadyMessage:
        PollSteamWorkshopSubscriptions();
        return 0;
    case kSteamWorkshopSubscriptionChangedMessage:
        PollSteamWorkshopSubscriptions(true);
        return 0;
    case WM_TIMER:
        if (wp == snowdesktop::grid_preview_shortcut::TimerId)
        {
            namespace preview = snowdesktop::grid_preview_shortcut;
            if (!preview::IsActive(hwnd)) return 0;
            const HWND focus = snowdesktop::private_pointer::FocusWindow();
            const HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
            if (!focus || (focus != hwnd_ && focus != inputHwnd_) ||
                !IsKnownDesktopSurfaceWindow(foreground) ||
                !customDesktopVisible_ || desktopIconsHidden_ || desktopPassthroughActive_ ||
                renameController_.IsActive() || IsCollectionPopupInteractive() ||
                !luaWidgetPanelRequest_.widgetId.empty() || HasActiveContextMenuSession() ||
                !preview::MatchesHeldKeys(generalSettings_))
                preview::SetActive(hwnd, false);
            return 0;
        }
        OnTimer(wp);
        return 0;
    case kTrayCallbackMessage:
        OnTrayCallback(lp);
        return 0;
    case WM_QUERYENDSESSION:
    case WM_ENDSESSION:
        // The hidden control window is top-level and receives session events.
        // Best-effort flush never vetoes shutdown or serializes a partial drag
        // or reload. Failure stays pending; a canceled session can still retry.
        FlushScreenTime();
        if (snowdesktop::ShouldFlushScrollLayoutForSession(
                layoutSavePending_, msg == WM_QUERYENDSESSION, wp != 0,
                reloading_, dragSession_.HasContext(),
                dragDropController_.IsTransportActive(),
                widgetAction_ != WidgetAction::None))
            SaveLayoutSlots(false);
        return msg == WM_QUERYENDSESSION ? TRUE : 0;
    case WM_CLOSE:
        RequestExit();
        return 0;
    case WM_DESTROY:
        desktopModifierPassthrough_.Restore();
        snowdesktop::grid_preview_shortcut::SetActive(hwnd, false);
        FlushScreenTime();
        if (widgetAccessibilityProvider_)
            widgetAccessibilityProvider_->DetachWindow(hwnd);
        StopDemoIconLoader();
        if (luaInlineEdit_)
            CommitLuaInlineTextEdit(false);
        UnregisterNavigationHotkey();
        UnregisterFloatingDockHotkey();
        if (!exitRequested_)
        {
            ResetDesktopWindowResources();
            if (controlHwnd_ && IsWindow(controlHwnd_))
                SetTimer(controlHwnd_, kDesktopHostWatchTimerId, kDesktopHostWatchIntervalMs, nullptr);
            return 0;
        }
        SaveLayoutSlots();
        RemoveTrayIcon();
        ResetDesktopWindowResources();
        if (controlHwnd_ && IsWindow(controlHwnd_))
            KillTimer(controlHwnd_, kDesktopHostWatchTimerId);
        RestoreExplorerIcons();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
