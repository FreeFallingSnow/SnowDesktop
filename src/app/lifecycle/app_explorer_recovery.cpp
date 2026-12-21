#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "app/widgets/lua_floating_windows.h"
#include "explorer_recovery_overlay.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "desktop/desktop_layer_recovery.h"
#include "desktop/windows_desktop_layout.h"
#include "diagnostics/diagnostic_log.h"
#include "platform/explorer_shell_launch.h"
#include "platform/operation_feedback.h"
#include "system/status_bar/status_bar.h"

#include <cwchar>
#include <utility>

namespace
{
namespace layer = snowdesktop::desktop_layer_recovery;
}

bool DesktopApp::ExplorerRecoveryActive() const noexcept
{
    return explorerRecovery_ != nullptr;
}

bool DesktopApp::RestartExplorerWithRecovery(bool clearDesktopLayout)
{
    const DWORD processId = snowdesktop::ShellDesktopProcessId();
    if (nativeDesktopArrangeInFlight_ && !customDesktopVisible_) return false;
    if (clearDesktopLayout && (!processId || ExplorerRecoveryActive())) return false;
    if (!clearDesktopLayout && processId && !ExplorerRecoveryActive() &&
        CanArrangeNativeDesktop())
        (void)snowdesktop::windows_desktop_layout::SaveCurrentIconLayout(processId, std::chrono::milliseconds(1000));
    return BeginExplorerRecovery(processId, clearDesktopLayout);
}

bool DesktopApp::BeginExplorerRecovery(DWORD restartProcessId, bool clearDesktopLayout)
{
    if (exitRequested_ || desktopStartupPresentationPending_ || !IsWindow(controlHwnd_)) return false;
    if (ExplorerRecoveryActive()) return true;

    auto overlay = std::make_unique<snowdesktop::ExplorerRecoveryOverlay>();
    snowdesktop::ExplorerRecoveryText text{
        _LW("app.explorer_recovery.title"),
        _LW("app.explorer_recovery.waiting"),
        _LW("app.explorer_recovery.restarting"),
        _LW("app.explorer_recovery.starting"),
        _LW("app.explorer_recovery.start_failed"),
        _LW(clearDesktopLayout ? "app.interact.clear_native_layout_failed" : "app.interact.restart_explorer_fail"),
        _LW("app.explorer_recovery.start"),
        _LW("app.explorer_recovery.exit"),
        _LW("app.explorer_recovery.missing"),
        _LW("app.explorer_recovery.partial"),
        _LW("app.explorer_recovery.reattach"),
        _LW("statusBar.taskManager"),
        _LW("app.operation.retry")
    };
    if (!overlay->Start(instance_, controlHwnd_, std::move(text), restartProcessId, clearDesktopLayout)) return false;
    explorerRecovery_ = std::move(overlay);
    const auto shell = snowdesktop::InspectExplorerShell();
    wchar_t message[320]{};
    swprintf_s(message, L"ExplorerRecovery begin pid=%lu restartPid=%lu observedPid=%lu attachedPid=%lu "
        L"explorerPid=%lu taskbarPid=%lu custom=%d monitors=%d",
        GetCurrentProcessId(), restartProcessId, observedExplorerProcessId_, desktopHostExplorerProcessId_,
        shell.desktopPid, shell.taskbarPid, customDesktopVisible_, GetSystemMetrics(SM_CMONITORS));
    WriteDiagnosticLogEntry(message);

    // Suspend the desktop without changing the user's desktop or widget settings.
    EndDesktopPassthrough(false);
    desktopBackdropCompositor_.SetVisible(false);
    if (IsWindow(hwnd_)) ShowWindow(hwnd_, SW_HIDE);
    if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
    RefreshNativeWidgets();
    pendingLuaWidgetPanelOpen_.reset();
    if (!luaWidgetPanelRequest_.widgetId.empty()) FinalizeCloseLuaWidgetPanel(false);
    CancelStatusBarActivation(nullptr, true);
    if (statusBar_) statusBar_->SetPresentationEnabled(false);
    floatingDockPostCloseAction_ = {};
    quickNavigation_->postCloseAction = {};
    CloseQuickNavigation(false, false);
    FinalizeCloseQuickNavigation();
    pendingCollectionPopupOpen_.reset();
    CloseCollectionPopup(false);
    FinalizeCloseCollectionPopup();
    HideDragHintWindow();
    HideDockWindowPreview();
    CloseAllFloatingDocks(FloatingDockCloseFocusPolicy::PreserveCurrent);
    return true;
}

void DesktopApp::ObserveExplorerRecovery()
{
    if (exitRequested_ || desktopStartupPresentationPending_) return;
    const DWORD current = snowdesktop::ShellDesktopProcessId();
    const DWORD previous = observedExplorerProcessId_ ?
        observedExplorerProcessId_ : desktopHostExplorerProcessId_;
    // A relaunch during a Shell outage has no previously attached PID.
    if ((previous && current != previous) || (!previous && !current && startupInitializationComplete_))
    {
        if (current) explorerDesktopRecreatePending_ = true;
        if (!ExplorerRecoveryActive()) (void)BeginExplorerRecovery(0);
    }
    if (!current) return;
    observedExplorerProcessId_ = current;
    if (!explorerRecovery_ || explorerRecovery_->ShellOperationPending()) return;
    // A surviving HWND may still refer to a dead composition target. Only
    // queue a rebuild here; the watch checks the live host before destroying it.
    if (customDesktopVisible_ && current != desktopHostExplorerProcessId_)
        explorerDesktopRecreatePending_ = true;
    if (!compositionPaintInProgress_ && !graphicsDeviceRecovery_.Pending() &&
        !updatingDisplayTopology_ && !reloading_ && explorerRecovery_->TakeRetryRequest())
    {
        if (customDesktopVisible_) explorerDesktopRecreatePending_ = true;
        else if (explorerIconVisibility_.RestorePending()) RestoreExplorerIcons();
        ScheduleDisplayTopologyRefresh();
    }
}

void DesktopApp::TryFinishExplorerRecovery()
{
    if (!explorerRecovery_ || exitRequested_ || desktopHostRecoveryInProgress_ ||
        updatingDisplayTopology_ || compositionPaintInProgress_ || desktopWidgetCompositionDrawInProgress_) return;
    const DWORD explorer = snowdesktop::ShellDesktopProcessId();
    const auto waiting = [&](const wchar_t* reason, HWND host = nullptr) {
        if (!explorerRecovery_ || exitRequested_) return;
        const auto shell = snowdesktop::InspectExplorerShell();
        if (!explorerRecovery_->ShouldLogWait(reason, explorer, shell.taskbarPid)) return;
        const auto elapsed = explorerRecovery_->Elapsed();
        const DWORD previous = desktopHostExplorerProcessId_ ? desktopHostExplorerProcessId_ : observedExplorerProcessId_;
        wchar_t message[480]{};
        swprintf_s(message, L"ExplorerRecovery waiting=%ls explorerPid=%lu attachedPid=%lu "
            L"previousPid=%lu previousState=%ls shell=%p taskbar=%p taskbarPid=%lu render=%p parent=%p host=%p "
            L"recreate=%d graphicsPending=%d elapsedMs=%llu monitors=%d",
            reason, explorer, desktopHostExplorerProcessId_, previous, snowdesktop::ExplorerProcessStatus(previous),
            shell.desktop, shell.taskbar, shell.taskbarPid,
            hwnd_, hwnd_ ? GetAncestor(hwnd_, GA_PARENT) : nullptr, host,
            explorerDesktopRecreatePending_, graphicsDeviceRecovery_.Pending(), elapsed, GetSystemMetrics(SM_CMONITORS));
        WriteDiagnosticLogEntry(message, elapsed >= 10000 ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
    };
    if (explorerRecovery_->ShellOperationPending()) return waiting(L"shell-operation");
    if (!explorer) return waiting(L"shell");

    const auto desktop = FindDesktopWindows();
    if (!desktop.defView || !layer::IsHostReady(desktop.host, desktop.defView, explorer))
        return waiting(L"desktop-view", desktop.host);
    const HWND parent = layer::OverlayParent(desktop.host, desktop.defView);
    if (customDesktopVisible_)
    {
        if (explorerDesktopRecreatePending_ || explorer != desktopHostExplorerProcessId_)
            return waiting(L"reattach", desktop.host);
        if (!layer::IsOverlayAttachedToHost(hwnd_, parent))
            return waiting(L"presentation", desktop.host);
        if (!dcompTarget_ || !dcompVisual_ || graphicsDeviceRecovery_.Pending())
            return waiting(L"graphics", desktop.host);
    }
    else if (!IsWindowVisible(desktop.defView) || !desktop.listView ||
        GetAncestor(desktop.listView, GA_PARENT) != desktop.defView ||
        explorerIconVisibility_.RestorePending())
    {
        return waiting(L"native-icons", desktop.host);
    }

    desktopHostRecoveryInProgress_ = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; }
    } finishing{desktopHostRecoveryInProgress_};
    const HWND preparedRender = customDesktopVisible_ ? hwnd_ : nullptr;
    if (preparedRender)
    {
        if (!OnPaint()) return waiting(L"paint", desktop.host);
        if (!FlushPendingCompositionCommit()) return waiting(L"commit", desktop.host);
    }
    if (exitRequested_ || !explorerRecovery_) return;
    // Shell calls during paint may have dispatched another restart.
    if (snowdesktop::ShellDesktopProcessId() != explorer ||
        customDesktopVisible_ != (preparedRender != nullptr) ||
        (preparedRender && (explorerDesktopRecreatePending_ || hwnd_ != preparedRender)))
        return waiting(L"shell-changed", desktop.host);

    if (preparedRender)
    {
        if (!layer::IsHostReady(desktop.host, desktop.defView, explorer) ||
            parent != layer::OverlayParent(desktop.host, desktop.defView) ||
            !layer::IsOverlayAttachedToHost(hwnd_, parent) || graphicsDeviceRecovery_.Pending())
            return waiting(L"presentation-changed", desktop.host);
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        if (exitRequested_ || !explorerRecovery_) return;
        if (!customDesktopVisible_ || hwnd_ != preparedRender ||
            !layer::IsOverlayVisibleOnHost(hwnd_, parent) || explorerDesktopRecreatePending_ ||
            snowdesktop::ShellDesktopProcessId() != explorer)
        {
            if (hwnd_ == preparedRender) ShowWindow(hwnd_, SW_HIDE);
            return waiting(L"show", desktop.host);
        }
        desktopBackdropCompositor_.SetVisible(true);
        if (IsWindow(inputHwnd_)) ShowWindow(inputHwnd_, SW_SHOWNA);
    }
    if (exitRequested_ || !explorerRecovery_) return;
    auto overlay = std::move(explorerRecovery_);
    const bool layoutResetFailed = overlay->LayoutResetFailed();
    const auto elapsed = overlay->Elapsed();
    overlay->Finish();
    if (exitRequested_ || ExplorerRecoveryActive()) return;
    if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
    RefreshNativeWidgets();
    if (exitRequested_ || ExplorerRecoveryActive()) return;
    SyncStatusBarWhenDesktopReady();
    if (exitRequested_ || ExplorerRecoveryActive()) return;
    UpdatePersistentDockHostVisibility();
    if (customDesktopVisible_ && !ExplorerRecoveryActive() && IsWindow(hwnd_))
    {
        ReconcileDesktopHoverState(snowdesktop::desktop_hover_rules::ReconcileMode::AllowImmediateActivation);
        if (hwnd_ == preparedRender && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (exitRequested_ || ExplorerRecoveryActive()) return;
    ScheduleDisplayTopologyRefresh();
    wchar_t message[256]{};
    swprintf_s(message, L"ExplorerRecovery handoff complete explorerPid=%lu attachedPid=%lu "
        L"elapsedMs=%llu monitors=%d custom=%d", explorer, desktopHostExplorerProcessId_,
        elapsed, GetSystemMetrics(SM_CMONITORS), customDesktopVisible_);
    WriteDiagnosticLogEntry(message);
    ScheduleReservedLayerSettleCheck();
    ScheduleReservedLayerCheck();
    if (layoutResetFailed)
        snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_,
            _LW("app.interact.clear_native_layout_failed"), L"SnowDesktop", MB_OK | MB_ICONWARNING);
}

void DesktopApp::SyncStatusBarWhenDesktopReady()
{
    // Presentation is suspended while the configuration can still change.
    // The recovery handoff synchronizes the latest configuration in one pass.
    if (!ExplorerRecoveryActive()) SyncStatusBar();
}
