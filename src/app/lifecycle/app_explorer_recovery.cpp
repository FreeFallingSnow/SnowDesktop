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
thread_local ULONGLONG nextRecoveryDiagnostic = 0;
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
        _LW("app.explorer_recovery.exit")
    };
    if (!overlay->Start(instance_, controlHwnd_, std::move(text), restartProcessId, clearDesktopLayout)) return false;
    explorerRecovery_ = std::move(overlay);
    nextRecoveryDiagnostic = GetTickCount64() + 10000;

    // The classic presentation window can outlive Explorer. Hide the whole
    // desktop pair without changing the user's desktop or widget settings.
    EndDesktopPassthrough(false);
    desktopBackdropCompositor_.SetVisible(false);
    if (IsWindow(hwnd_)) layer::ShowOverlay(hwnd_, SW_HIDE);
    if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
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
    if (previous && current != previous)
    {
        if (current) explorerDesktopRecreatePending_ = true;
        if (!ExplorerRecoveryActive()) (void)BeginExplorerRecovery(0);
    }
    if (current) observedExplorerProcessId_ = current;
}

void DesktopApp::TryFinishExplorerRecovery()
{
    if (!explorerRecovery_ || exitRequested_ || desktopHostRecoveryInProgress_ ||
        compositionPaintInProgress_) return;
    const DWORD explorer = snowdesktop::ShellDesktopProcessId();
    const auto waiting = [&](const wchar_t* reason, HWND host = nullptr) {
        const auto now = GetTickCount64();
        if (now < nextRecoveryDiagnostic) return;
        nextRecoveryDiagnostic = now + 30000;
        wchar_t message[320]{};
        swprintf_s(message, L"ExplorerRecovery waiting=%ls explorerPid=%lu attachedPid=%lu "
            L"render=%p parent=%p host=%p presentation=%p",
            reason, explorer, desktopHostExplorerProcessId_, hwnd_,
            hwnd_ ? GetAncestor(hwnd_, GA_PARENT) : nullptr, host,
            host ? layer::PresentationParent(hwnd_, host) : nullptr);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message, DiagnosticLogLevel::Warning);
    };
    if (explorerRecovery_->ShellOperationPending()) return waiting(L"shell-operation");
    if (!explorer) return waiting(L"shell");

    const auto desktop = FindDesktopWindows();
    if (!desktop.defView || !layer::IsHostReady(desktop.host, desktop.defView, explorer))
        return waiting(L"desktop-view", desktop.host);
    if (customDesktopVisible_)
    {
        if (explorerDesktopRecreatePending_ || explorer != desktopHostExplorerProcessId_)
            return waiting(L"reattach", desktop.host);
        // On the classic desktop Explorer owns the presentation window, which
        // is the render child's direct parent. Match the attachment check.
        if (!layer::IsOverlayAttachedToHost(hwnd_, layer::PresentationParent(hwnd_, desktop.host)))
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
        const HWND parent = layer::PresentationParent(hwnd_, desktop.host);
        if (!layer::IsHostReady(desktop.host, desktop.defView, explorer) ||
            !layer::IsOverlayAttachedToHost(hwnd_, parent) || graphicsDeviceRecovery_.Pending())
            return waiting(L"presentation-changed", desktop.host);
        layer::ShowOverlay(hwnd_, SW_SHOWNOACTIVATE);
        if (exitRequested_ || !explorerRecovery_) return;
        if (!customDesktopVisible_ || hwnd_ != preparedRender ||
            !layer::IsOverlayVisibleOnHost(hwnd_, parent) || explorerDesktopRecreatePending_ ||
            snowdesktop::ShellDesktopProcessId() != explorer)
        {
            if (hwnd_ == preparedRender) layer::ShowOverlay(hwnd_, SW_HIDE);
            return waiting(L"show", desktop.host);
        }
        desktopBackdropCompositor_.SetVisible(true);
        if (IsWindow(inputHwnd_)) ShowWindow(inputHwnd_, SW_SHOWNA);
    }
    if (exitRequested_ || !explorerRecovery_) return;
    auto overlay = std::move(explorerRecovery_);
    const bool layoutResetFailed = overlay->LayoutResetFailed();
    overlay->Finish();
    if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
    SyncStatusBar();
    UpdatePersistentDockHostVisibility();
    if (customDesktopVisible_ && !ExplorerRecoveryActive() && IsWindow(hwnd_))
    {
        ReconcileDesktopHoverState(snowdesktop::desktop_hover_rules::ReconcileMode::AllowImmediateActivation);
        if (hwnd_ == preparedRender && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"ExplorerRecovery handoff complete");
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
