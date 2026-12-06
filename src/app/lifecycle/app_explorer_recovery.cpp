#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "explorer_recovery_overlay.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "desktop/desktop_layer_recovery.h"
#include "platform/explorer_shell_launch.h"
#include "system/status_bar/status_bar.h"

#include <utility>

namespace
{
namespace layer = snowdesktop::desktop_layer_recovery;

DWORD ExplorerProcessId() noexcept
{
    return layer::WindowProcessId(snowdesktop::ExplorerTaskbarWindow());
}
}

bool DesktopApp::ExplorerRecoveryActive() const noexcept
{
    return explorerRecovery_ != nullptr;
}

bool DesktopApp::RestartExplorerWithRecovery()
{
    return BeginExplorerRecovery(ExplorerProcessId());
}

bool DesktopApp::BeginExplorerRecovery(DWORD restartProcessId)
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
        _LW("app.interact.restart_explorer_fail"),
        _LW("app.explorer_recovery.start"),
        _LW("app.explorer_recovery.exit")
    };
    if (!overlay->Start(instance_, controlHwnd_, std::move(text), restartProcessId)) return false;
    explorerRecovery_ = std::move(overlay);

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
    const DWORD current = ExplorerProcessId();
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
        compositionPaintInProgress_ || explorerRecovery_->ShellOperationPending()) return;
    const DWORD explorer = ExplorerProcessId();
    if (!explorer) return;

    const auto desktop = FindDesktopWindows();
    if (!desktop.defView || !layer::IsHostReady(desktop.host, desktop.defView, explorer))
        return;
    if (customDesktopVisible_)
    {
        if (explorerDesktopRecreatePending_ || explorer != desktopHostExplorerProcessId_ ||
            !layer::IsOverlayVisibleOnHost(hwnd_, desktop.host) ||
            !dcompTarget_ || !dcompVisual_ || graphicsDeviceRecovery_.Pending())
            return;
    }
    else if (!IsWindowVisible(desktop.defView) || !desktop.listView ||
        GetAncestor(desktop.listView, GA_PARENT) != desktop.defView ||
        explorerIconVisibility_.RestorePending())
    {
        return;
    }

    desktopHostRecoveryInProgress_ = true;
    struct ResetFlag
    {
        bool& flag;
        ~ResetFlag() { flag = false; }
    } finishing{desktopHostRecoveryInProgress_};
    if (customDesktopVisible_ && (!OnPaint() || !FlushPendingCompositionCommit()))
        return;
    if (exitRequested_ || !explorerRecovery_) return;

    auto overlay = std::move(explorerRecovery_);
    SyncStatusBar();
    UpdatePersistentDockHostVisibility();
    overlay->Finish();
    ScheduleReservedLayerSettleCheck();
    ScheduleReservedLayerCheck();
}

void DesktopApp::SyncStatusBarWhenDesktopReady()
{
    // Presentation is suspended while the configuration can still change.
    // The recovery handoff synchronizes the latest configuration in one pass.
    if (!ExplorerRecoveryActive()) SyncStatusBar();
}
