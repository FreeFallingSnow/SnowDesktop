#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_appbar.h"
#include "dock/maximized_app_rules.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "settings/animation_settings.h"
#include "app/dock/persistent_dock_host.h"
#include "app/dock/dock_platform_helpers.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "app/popup/reserved_layer_repair.h"
#include "diagnostics/performance_trace.h"
#include "platform/window_peek_policy.h"
#include "ui/render/composition_motion_curve.h"

// Floating-Dock window, composition surface and bounds management.

bool DesktopApp::CreateFloatingDockWindow(
    PersistentDockHost& host)
{
    snowdesktop::startup_diagnostics::Scope startup(L"Dock.CreateWindow");
    if (host.hwnd && IsWindow(host.hwnd))
        return true;

    host.owner = this;
    host.hwnd = CreateWindowExW(
        snowdesktop::floating_dock_rules::kWindowExStyle,
        kFloatingDockWindowClassName,
        _LW("app.settings.dock_bar"),
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, instance_, &host);
    if (!host.hwnd)
        return false;
    snowdesktop::ExcludeDesktopWindowFromPeek(host.hwnd);

    OleDragDropAdapter* oleAdapter = EnsureOleDragDropAdapter();
    host.dropTargetRegistered = oleAdapter &&
        SUCCEEDED(RegisterDragDrop(
            host.hwnd,
            static_cast<IDropTarget*>(oleAdapter)));
    const BOOL disableTransitions = TRUE;
    DwmSetWindowAttribute(host.hwnd,
        DWMWA_TRANSITIONS_FORCEDISABLED,
        &disableTransitions, sizeof(disableTransitions));
    return true;
}

DesktopApp::PersistentDockHost*
DesktopApp::FindPersistentDockHost(HWND hwnd)
{
    for (const auto& host : persistentDockHosts_)
        if (host && host->hwnd == hwnd)
            return host.get();
    return nullptr;
}

const DesktopApp::PersistentDockHost*
DesktopApp::FindPersistentDockHost(HWND hwnd) const
{
    for (const auto& host : persistentDockHosts_)
        if (host && host->hwnd == hwnd)
            return host.get();
    return nullptr;
}

DesktopApp::PersistentDockHost*
DesktopApp::FindPersistentDockHost(
    DockContainer* container)
{
    for (const auto& host : persistentDockHosts_)
        if (host && host->container == container)
            return host.get();
    return nullptr;
}

const DesktopApp::PersistentDockHost*
DesktopApp::FindPersistentDockHost(
    const DockContainer* container) const
{
    for (const auto& host : persistentDockHosts_)
        if (host && host->container == container)
            return host.get();
    return nullptr;
}

bool DesktopApp::IsPersistentDockHostWindow(HWND hwnd) const
{
    return hwnd != nullptr && FindPersistentDockHost(hwnd) != nullptr;
}

bool DesktopApp::IsPersistentDockBackdropWindow(HWND hwnd) const
{
    for (const auto& host : persistentDockHosts_)
        if (host && host->backdrop.IsBackdropWindow(hwnd))
            return true;
    return false;
}

bool DesktopApp::IsDockHostedByPersistentHost(
    const DockContainer* container) const
{
    const PersistentDockHost* host =
        FindPersistentDockHost(container);
    return host && host->active;
}

bool DesktopApp::IsPersistentDockHostPromoted(
    const PersistentDockHost& host) const
{
    return host.active && host.promoted;
}

bool DesktopApp::IsPersistentDockHostEffectivelyFloating(
    const PersistentDockHost& host) const
{
    return host.active &&
        snowdesktop::floating_dock_rules::
            IsDockEffectivelyPromoted(
                host.promoted,
                host.passivelyRevealed,
                DockLayoutForMonitor(host.monitor).showOnlyWhenSummoned);
}

bool DesktopApp::PersistentDockHost::ShouldRaiseMergedBar() const
{
    // The status bar owns the sole AppBar, including temporary releases for
    // maximized apps. The Dock owns promotion of the complete native strip.
    return owner->IsPersistentDockHostEffectivelyFloating(*this) ||
        owner->DockLayoutForMonitor(monitor).showOnlyWhenSummoned ||
        (owner->statusBar_ && (owner->statusBar_->MergedDockReservesSpace(monitor) ||
            owner->statusBar_->HasInteractionSession(monitor))) ||
        (mergedPresentationActive && mergedAnimation.IsClosing() && mergedPresentation.topmost) ||
        (owner->popupAnchoredToDock_ && owner->collectionPopupDockHost_ == this) ||
        owner->systemShowDesktopLayerGuardActive_ || preparingShowDesktopAction != 0;
}

bool DesktopApp::PersistentDockHost::ShouldKeepReservedFloatingLayer() const
{
    const auto settings = owner->DockLayoutForMonitor(monitor);
    return owner->dockAppBars_ && owner->dockAppBars_->ReservesSpace(monitor) &&
        owner->generalSettings_.dockEnabled &&
        !owner->desktopStartupPresentationPending_ && !owner->ExplorerRecoveryActive() &&
        container && !container->IsMergedWithStatusBar() &&
        snowdesktop::floating_dock_rules::ShouldShowPersistentDockHost(
            active, false, settings.showOnlyWhenSummoned, owner->customDesktopVisible_,
            owner->desktopIconsHidden_, settings.keepWhenDesktopHidden, owner->desktopPassthroughActive_);
}

bool DesktopApp::ShouldShowPersistentDockHost(
    const PersistentDockHost& host) const
{
    if (ExplorerRecoveryActive())
        return false;
    if (host.container && host.container->IsMergedWithStatusBar())
        return statusBar_ && host.monitor && statusBar_->MergedDockArea(host.monitor) &&
            snowdesktop::floating_dock_rules::ShouldShowMergedStatusBarDockHost(
                host.active && generalSettings_.dockEnabled,
                IsPersistentDockHostEffectivelyFloating(host), DockLayoutForMonitor(host.monitor).showOnlyWhenSummoned,
                customDesktopVisible_, desktopIconsHidden_, DockLayoutForMonitor(host.monitor).keepWhenDesktopHidden,
                desktopPassthroughActive_, statusBar_->IsFullscreen(host.monitor),
                statusBar_->HasInteractionSession(host.monitor));
    return snowdesktop::floating_dock_rules::
        ShouldShowPersistentDockHost(
            host.active,
            IsPersistentDockHostEffectivelyFloating(host),
            DockLayoutForMonitor(host.monitor).showOnlyWhenSummoned,
            customDesktopVisible_,
            desktopIconsHidden_,
            DockLayoutForMonitor(host.monitor).keepWhenDesktopHidden,
            desktopPassthroughActive_);
}

bool DesktopApp::IsPersistentDockDesktopBandOccluded(
    const PersistentDockHost& host) const
{
    if (!host.active || !host.hwnd || !IsWindow(host.hwnd) ||
        !host.monitor || !host.container)
        return false;
    // Reserved Docks never slide for occlusion, even while the Shell is
    // negotiating the strip. Fullscreen layer placement is independent.
    if (dockAppBars_ && dockAppBars_->ReservesSpace(host.monitor))
        return false;
    if (RecheckFullscreenSource(host.monitor))
        return true;
    // The magnification hit area can extend past both ends of an edge-attached
    // panel. Occlusion is based on the resting panel that the window can cover.
    RECT dockScreen = host.container->GetBounds();
    if (IsRectEmpty(&dockScreen))
        return false;
    if (hwnd_ && IsWindow(hwnd_))
        MapWindowPoints(
            hwnd_, nullptr,
            reinterpret_cast<POINT*>(&dockScreen), 2);
    else
        OffsetRect(&dockScreen, virtualLeft_, virtualTop_);
    return snowdesktop::MaximizedApplicationCovers(host.monitor, dockScreen);
}

bool DesktopApp::EnterOccludedFloatingPresentation(
    PersistentDockHost& host,
    snowdesktop::floating_dock_rules::OccludedFloatingTransition transition)
{
    // Merged bars keep their own presentation; summon-only Docks already use
    // this reveal timeline for every transition.
    if (!host.active || !host.hwnd || !IsWindow(host.hwnd)) return false;
    if (host.container && host.container->IsMergedWithStatusBar()) return false;
    if (DockLayoutForMonitor(host.monitor).showOnlyWhenSummoned) return false;
    // A dismissal only re-decides for something that is actually floating.
    if (transition ==
            snowdesktop::floating_dock_rules::OccludedFloatingTransition::Dismissal &&
        !IsPersistentDockHostEffectivelyFloating(host))
        return false;
    if (!IsPersistentDockDesktopBandOccluded(host))
    {
        // Return to the ordinary layer policy when the Dock is no longer occluded.
        if (host.occludedFloatingPresentation)
        {
            host.occludedFloatingPresentation = false;
            ResetMergedDockPresentation(host);
        }
        return false;
    }
    const bool startedSession = !std::exchange(
        host.occludedFloatingPresentation, true);
    if (startedSession)
    {
        snowdesktop::dock_taskbar_diagnostics::Record(
            transition ==
                    snowdesktop::floating_dock_rules::OccludedFloatingTransition::Reveal
                ? L"dock-occluded-reveal"
                : L"dock-occluded-dismissal",
            host.hwnd);
    }
    // The reveal entry only marks the session: UpdatePersistentDockHostVisibility
    // retires the still-occluded desktop pair inside its own reentrancy guard,
    // before the promoted reveal frame is committed and shown.
    return true;
}

bool DesktopApp::IsDockContainerInteractionVisible(
    const DockContainer* container) const
{
    if (desktopPassthroughActive_ || ExplorerRecoveryActive())
        return false;
    const PersistentDockHost* host =
        FindPersistentDockHost(container);
    if (host && host->active && host->mergedPresentationActive)
        return host->mergedPresentation.inputEnabled;
    // Before graphics initialization, or after a Host creation failure, the
    // Dock falls back to the desktop foreground surface. Only an active
    // persistent Host can make that same logical container non-interactive.
    return !host || !host->active ||
        ShouldShowPersistentDockHost(*host);
}

bool DesktopApp::IsDockContainerPromoted(
    const DockContainer* container) const
{
    const PersistentDockHost* host =
        FindPersistentDockHost(container);
    return host && IsPersistentDockHostPromoted(*host);
}

bool DesktopApp::IsDockContainerEffectivelyFloating(
    const DockContainer* container) const
{
    const PersistentDockHost* host =
        FindPersistentDockHost(container);
    return host &&
        IsPersistentDockHostEffectivelyFloating(*host);
}

bool DesktopApp::
IsSelectedPersistentDockHostPromoted() const
{
    return floatingDockHost_ &&
        IsPersistentDockHostPromoted(*floatingDockHost_);
}

bool DesktopApp::HasPromotedDockHosts() const
{
    return std::any_of(
        persistentDockHosts_.begin(),
        persistentDockHosts_.end(),
        [this](const auto& host) {
            return host &&
                IsPersistentDockHostPromoted(*host);
        });
}

bool DesktopApp::IsPointOnPromotedDock(
    POINT point) const
{
    for (const auto& host : persistentDockHosts_)
    {
        if (host &&
            (IsPersistentDockHostPromoted(*host) || (host->active && host->passivelyRevealed)) &&
            (PtInRect(&host->dockRect, point) || IsPointOnLuaDockStackIndicator(point, host->monitor) ||
                snowdesktop::floating_dock_rules::
                IsPointOnExplicitDismiss(host->explicitDismissRect, point)))
        {
            return true;
        }
    }
    return false;
}

bool DesktopApp::IsPointInPromotedDockLayer(
    POINT point) const
{
    for (const auto& host : persistentDockHosts_)
    {
        if (host &&
            (IsPersistentDockHostPromoted(*host) || (host->active && host->passivelyRevealed)) &&
            (snowdesktop::floating_dock_rules::IsPointOnExplicitDismiss(host->explicitDismissRect, point) ||
                IsPointOnLuaDockStackIndicator(point, host->monitor) || snowdesktop::floating_dock_rules::
                IsPointInVisibleLayer(
                    point,
                    host->dockRect,
                    host->popupRect,
                    RECT{})))
        {
            return true;
        }
    }
    return false;
}

void DesktopApp::RefreshFloatingDockVisibilityState()
{
    floatingDockVisible_ = HasPromotedDockHosts();
}

void DesktopApp::SelectPersistentDockHost(
    PersistentDockHost* host)
{
    floatingDockHost_ = host;
    floatingDockHwnd_ = host ? host->hwnd : nullptr;
    floatingDockContainer_ = host ? host->container : nullptr;
    floatingDockMonitor_ = host ? host->monitor : nullptr;
}

void DesktopApp::DestroyPersistentDockHost(
    PersistentDockHost& host)
{
    if (rightButtonDownDockHost_ == &host)
        rightButtonDownDockHost_ = nullptr;
    if (collectionPopupDockHost_ == &host)
        collectionPopupDockHost_ = nullptr;
    if (quickNavigationDockHost_ == &host)
    {
        quickNavigationDockHost_ = nullptr;
        StopQuickNavigationAnimationTimeline();
        if (quickNavigation_->animation.IsClosing())
            FinalizeCloseQuickNavigation();
        else if (quickNavigation_->open)
        {
            quickNavigation_->animation.ShowImmediately();
            ApplyQuickNavigationAnimationFrame();
        }
        quickNavigation_->animationDockRect = {};
        ConfigureQuickNavigationAnimation();
    }
    host.active = false;
    host.promoted = false;
    host.passivelyRevealed = false;
    host.passiveRevealTick = 0;
    host.passiveLeaveStartTick = 0;
    host.revealPending = false;
    host.backdrop.Reset();
    if (host.dropTargetRegistered &&
        host.hwnd && IsWindow(host.hwnd))
        RevokeDragDrop(host.hwnd);
    host.dropTargetRegistered = false;
    ResetFloatingDockCompositionResources(host);
    host.dcompVisual.Reset();
    host.dcompTarget.Reset();
    if (host.hwnd && IsWindow(host.hwnd))
        DestroyWindow(host.hwnd);
    host.hwnd = nullptr;
    host.container = nullptr;
    host.monitor = nullptr;
}

bool DesktopApp::SyncPersistentDockHosts()
{
    snowdesktop::startup_diagnostics::Scope startup(L"Dock.SyncHosts");
    // Window creation can trigger an early layout pass before InitGraphics.
    // Defer the first top-level DockHost allocation until both rendering
    // devices exist, so startup never creates, hides, and then recovers a
    // glass/content pair around an expected E_UNEXPECTED render failure.
    if (!d2dDevice_ || !dcompDevice_)
        return false;

    const HMONITOR previouslySelectedMonitor =
        floatingDockMonitor_;
    SelectPersistentDockHost(nullptr);

    for (auto& host : persistentDockHosts_)
        if (host)
            host->container = nullptr;

    if (generalSettings_.dockEnabled)
    {
        for (const auto& container : containers_)
        {
            auto* dock =
                dynamic_cast<DockContainer*>(container.get());
            if (!dock)
                continue;
            const HMONITOR monitor = dock->GetMonitor();
            PersistentDockHost* host = nullptr;
            for (const auto& existing : persistentDockHosts_)
            {
                if (existing && existing->monitor == monitor)
                {
                    host = existing.get();
                    break;
                }
            }
            if (!host)
            {
                auto created =
                    std::make_unique<PersistentDockHost>();
                created->owner = this;
                created->monitor = monitor;
                host = created.get();
                persistentDockHosts_.push_back(
                    std::move(created));
            }
            host->container = dock;
            // The HWND and its last committed pixels survive a container rebind.
            // Keep their origin available when sizing the replacement scene.
            RECT screenRect = host->sourceRect;
            OffsetRect(&screenRect, virtualLeft_, virtualTop_);
            RECT actualRect{};
            if (!host->hwnd || !GetWindowRect(host->hwnd, &actualRect) ||
                !EqualRect(&actualRect, &screenRect))
                host->sourceRect = {};
            host->dockRect = {};
            host->animationVisualRect = {};
            host->popupRect = {};
            host->presentedFootprint = {};
        }
    }

    for (auto it = persistentDockHosts_.begin();
         it != persistentDockHosts_.end();)
    {
        if (!*it || !(*it)->container)
        {
            if (*it)
                DestroyPersistentDockHost(*(*it));
            it = persistentDockHosts_.erase(it);
        }
        else
        {
            ++it;
        }
    }

    floatingDockHostActive_ = !persistentDockHosts_.empty();
    persistentDockHostOwnsVisual_ =
        floatingDockHostActive_;
    if (!floatingDockHostActive_)
    {
        RefreshFloatingDockVisibilityState();
        return false;
    }

    PersistentDockHost* selected = nullptr;
    for (const auto& host : persistentDockHosts_)
    {
        if (host &&
            host->monitor == previouslySelectedMonitor)
        {
            selected = host.get();
            break;
        }
    }
    if (!selected)
        selected = persistentDockHosts_.front().get();
    SelectPersistentDockHost(selected);

    for (const auto& ownedHost : persistentDockHosts_)
    {
        PersistentDockHost& host = *ownedHost;
        if (!CreateFloatingDockWindow(host))
        {
            host.active = false;
            continue;
        }
        host.active = true;
        host.revealPending =
            !IsWindowVisible(host.hwnd);
        UpdateFloatingDockWindowBounds(host, false);
        if (!RenderFloatingDockCompositionFrame(host) ||
            !host.frameReady)
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                L"Persistent DockHost initial frame unavailable; host disabled", DiagnosticLogLevel::Warning);
            host.active = false;
            host.revealPending = false;
            host.backdrop.HidePopupWindowPair(host.hwnd);
            continue;
        }
        ValidateRect(host.hwnd, nullptr);
        host.revealPending = false;
    }
    floatingDockHostActive_ = std::any_of(
        persistentDockHosts_.begin(),
        persistentDockHosts_.end(),
        [](const auto& host) {
            return host && host->active;
        });
    persistentDockHostOwnsVisual_ =
        floatingDockHostActive_;
    CommitCompositionAnimationFrame();
    FlushPendingCompositionCommit();

    if (!selected->active)
    {
        selected = nullptr;
        for (const auto& host : persistentDockHosts_)
        {
            if (host && host->active)
            {
                selected = host.get();
                break;
            }
        }
        SelectPersistentDockHost(selected);
    }
    RefreshFloatingDockVisibilityState();
    UpdatePersistentDockHostVisibility();
    InvalidateDragStaticScene();
    return selected != nullptr;
}

bool DesktopApp::SyncPersistentDockHost(
    HMONITOR preferredMonitor)
{
    bool requiresRebuild = persistentDockHosts_.empty();
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || !host->active ||
            !host->container || !host->hwnd ||
            !IsWindow(host->hwnd))
        {
            requiresRebuild = true;
            break;
        }
    }
    if (requiresRebuild &&
        !SyncPersistentDockHosts())
        return false;
    PersistentDockHost* selected = nullptr;
    if (preferredMonitor)
    {
        for (const auto& host : persistentDockHosts_)
        {
            if (host && host->active &&
                host->monitor == preferredMonitor)
            {
                selected = host.get();
                break;
            }
        }
    }
    if (!selected)
        selected = floatingDockHost_;
    if (!selected && !persistentDockHosts_.empty())
        selected = persistentDockHosts_.front().get();
    SelectPersistentDockHost(selected);
    return selected != nullptr;
}

void DesktopApp::ApplyPersistentDockHostAppearance()
{
    for (const auto& ownedHost : persistentDockHosts_)
    {
        if (!ownedHost || !ownedHost->active)
            continue;
        UpdateFloatingDockWindowBounds(
            *ownedHost, false, true);
    }
}

void DesktopApp::UpdatePersistentDockHostVisibility(
    PersistentDockHost& host)
{
    if (!host.hwnd || !IsWindow(host.hwnd))
        return;
    if (host.updatingMergedPresentation) return;
    if (ExplorerRecoveryActive())
    {
        host.deferredDesktopReturn = false;
        host.updatingMergedPresentation = true;
        ResetMergedDockPresentation(host);
        host.backdrop.HidePopupWindowPair(host.hwnd);
        host.updatingMergedPresentation = false;
        return;
    }
    if (host.revealPending) return;
    struct PromotionInputScope
    {
        DesktopApp& app; HWND window;
        ~PromotionInputScope()
        {
            if (auto* current = app.FindPersistentDockHost(window))
            {
                app.RefreshFloatingDockPromotionInput(*current);
                if (app.statusBar_) app.statusBar_->RefreshAdjacentDockEdge(current->monitor);
            }
        }
    } promotionInput{*this, host.hwnd};
    const bool merged = host.container && host.container->IsMergedWithStatusBar();
    const auto layout = DockLayoutForMonitor(host.monitor);
    if (host.deferredDesktopReturn && (merged || layout.showOnlyWhenSummoned ||
        IsPersistentDockHostEffectivelyFloating(host) || host.ShouldKeepReservedFloatingLayer()))
        host.deferredDesktopReturn = false;
    bool returningToDesktop = host.deferredDesktopReturn;
    // A reservation can be enabled during a reveal or collapse.
    if (host.occludedFloatingPresentation && (merged || layout.showOnlyWhenSummoned ||
        (dockAppBars_ && dockAppBars_->ReservesSpace(host.monitor))))
    {
        host.occludedFloatingPresentation = false;
        ResetMergedDockPresentation(host);
    }
    else if (host.mergedPresentationActive && host.presentationMerged != merged)
        ResetMergedDockPresentation(host);
    // An occluded floating session ends here once its collapse finished, so
    // the hidden pair returns to the ordinary desktop presentation in this
    // pass. The still-visible dismissal entry is excluded on purpose: its
    // collapse animation has not started yet.
    if (host.occludedFloatingPresentation && !merged &&
        !layout.showOnlyWhenSummoned &&
        !IsPersistentDockHostEffectivelyFloating(host) &&
        !host.mergedAnimation.IsAnimating() && !IsWindowVisible(host.hwnd))
    {
        returningToDesktop = true;
        host.occludedFloatingPresentation = false;
        ResetMergedDockPresentation(host);
    }
    if (merged || layout.showOnlyWhenSummoned ||
        host.occludedFloatingPresentation)
    {
        host.updatingMergedPresentation = true;
        struct UpdateScope { bool& active; ~UpdateScope() { active = false; } } scope{host.updatingMergedPresentation};
        const bool unavailable = !host.active || !host.frameReady || desktopStartupPresentationPending_ ||
            desktopPassthroughActive_ || !generalSettings_.dockEnabled;
        if (unavailable)
        {
            if (host.mergedPresentation.visible) CancelStatusBarActivation(host.monitor);
            ResetMergedDockPresentation(host);
            host.backdrop.HidePopupWindowPair(host.hwnd);
            return;
        }
        // The occluded session's reveal retires the still-occluded desktop
        // pair inside this reentrancy-guarded scope, before activation
        // samples the visibility pose. A dismissal keeps the live pair so
        // its collapse animates from the visible pose; a session already
        // presenting never re-hides its revealed frame.
        if (host.occludedFloatingPresentation && !merged &&
            !layout.showOnlyWhenSummoned &&
            IsPersistentDockHostEffectivelyFloating(host) &&
            !host.mergedPresentation.visible && IsWindowVisible(host.hwnd))
        {
            host.backdrop.HidePopupWindowPair(host.hwnd);
        }
        if (!host.mergedPresentationActive)
        {
            // An occluded session entered at dismissal starts from the live
            // visible pose so its collapse animates away; every other
            // activation starts hidden for the reveal.
            if (host.occludedFloatingPresentation && !merged &&
                !layout.showOnlyWhenSummoned && IsWindowVisible(host.hwnd))
                host.mergedAnimation.ShowImmediately();
            else
                host.mergedAnimation.ResetHidden();
            host.presentationMerged = merged;
            host.mergedPresentationActive = true;
        }
        namespace motion = snowdesktop::animation;
        namespace animation = snowdesktop::quick_navigation_animation_rules;
        // Reuse the short progress timeline, translating the complete strip at
        // full opacity. Animation never changes AppBar/work-area geometry.
        // The edge reveal/collapse timeline also covers drag-to-edge passive
        // reveals: a drag no longer forces an instant presentation.
        const bool shouldShow = host.occludedFloatingPresentation
            ? IsPersistentDockHostEffectivelyFloating(host)
            : ShouldShowPersistentDockHost(host);
        const bool wasAnimating = host.mergedAnimation.IsAnimating();
        host.mergedAnimation.Configure(motion::RuntimeAnimationsEnabled()
            ? animation::Effect::Fade : animation::Effect::None, std::min(1.0, motion::RuntimeDurationScale()), false, true);
        const bool changed = shouldShow != host.mergedAnimation.IsInteractive();
        if (changed || (wasAnimating && !host.mergedAnimation.IsAnimating()))
        {
            uiAnimationScheduler_.Cancel(host.mergedAnimationToken);
            host.mergedAnimationToken = 0;
            const auto now = static_cast<std::uint64_t>(snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
            if (shouldShow) host.mergedAnimation.Open(now);
            else host.mergedAnimation.Close(now);
            host.mergedPresentation.inputEnabled = false;
            if (snowdesktop::private_pointer::Capture() == host.hwnd) snowdesktop::private_pointer::ReleasePointerCapture();
            if (rightButtonDownDockHost_ == &host) rightButtonDownDockHost_ = nullptr;
            if (floatingDockHost_ == &host)
            {
                floatingDockHoverTargetOwner_ = nullptr;
                floatingDockHoverTargetIndex_ = 0;
                floatingDockHoverTargetKind_ = 0;
            }
            if (MonitorFromRect(&dockWindowPreviewAnchorScreen_, MONITOR_DEFAULTTONULL) == host.monitor)
                HideDockWindowPreview();
            // Clear the old title and magnified region at the transition
            // boundary, never by negotiating geometry on animation frames.
            UpdateFloatingDockWindowBounds(host, false, true);
            InvalidateFloatingDockWindow(host, true);
        }
        ApplyFloatingDockLayerPolicy(host);
        ApplyMergedDockPresentationFrame(host);
        if (host.mergedAnimation.IsAnimating() && !host.mergedAnimationToken)
        {
            const HWND window = host.hwnd;
            const auto advance = [this, window](double tick, bool finish) {
                auto* current = FindPersistentDockHost(window);
                if (!current || !current->mergedPresentationActive || !current->active) return false;
                if (finish)
                {
                    if (current->mergedAnimation.IsInteractive()) current->mergedAnimation.ShowImmediately();
                    else current->mergedAnimation.ResetHidden();
                }
                else current->mergedAnimation.Advance(static_cast<std::uint64_t>(tick));
                const bool running = current->mergedAnimation.IsAnimating();
                if (!running) current->mergedAnimationToken = 0;
                ApplyMergedDockPresentationFrame(*current);
                if (!running)
                {
                    ApplyFloatingDockLayerPolicy(*current);
                    UpdateFloatingDockWindowBounds(*current, false, true);
                    InvalidateFloatingDockWindow(*current, true);
                    if (current->occludedFloatingPresentation &&
                        !IsPersistentDockHostEffectivelyFloating(*current))
                    {
                        // The occluded session's collapse finished; restore
                        // the ordinary desktop presentation in the same
                        // turn instead of waiting for the next refresh.
                        UpdatePersistentDockHostVisibility(*current);
                    }
                }
                return running;
            };
            if (host.mergedPresentation.compositorSlide)
            {
                const auto remaining = host.mergedAnimation.RemainingTimeline();
                host.mergedAnimationToken = uiAnimationScheduler_.ScheduleOnce(
                    static_cast<UINT>(std::ceil(remaining.durationMilliseconds)),
                    [advance](snowdesktop::UiScheduleToken) { advance(0, true); });
            }
            if (!host.mergedAnimationToken)
                host.mergedAnimationToken = uiAnimationScheduler_.StartAnimation(
                    snowdesktop::UiAnimationSurface::FloatingDock, [advance](double tick) { return advance(tick, false); });
            if (!host.mergedAnimationToken)
                advance(0, true);
        }
        else if (!host.mergedAnimation.IsAnimating() && host.mergedAnimationToken)
        {
            uiAnimationScheduler_.Cancel(host.mergedAnimationToken);
            host.mergedAnimationToken = 0;
        }
        if (!host.occludedFloatingPresentation || host.mergedAnimation.IsInteractive() ||
            host.mergedAnimation.IsAnimating())
            return;
        // A synchronous collapse has no timer to return the window pair to
        // its regular desktop presentation. Do so before leaving this pass.
        returningToDesktop = true;
        host.occludedFloatingPresentation = false;
    }
    if (host.mergedPresentationActive) ResetMergedDockPresentation(host);
    const bool shouldShow =
        !desktopStartupPresentationPending_ &&
        ShouldShowPersistentDockHost(host);
    if (!shouldShow)
    {
        host.deferredDesktopReturn = false;
        if (host.container && host.container->IsMergedWithStatusBar() &&
            MonitorFromRect(&dockWindowPreviewAnchorScreen_, MONITOR_DEFAULTTONULL) == host.monitor)
            HideDockWindowPreview();
        // Hide the content/backdrop pair before leaving the floating band.
        // A visible TOPMOST-to-desktop restack can otherwise expose one native
        // backdrop frame between the two states.
        host.backdrop.HidePopupWindowPair(host.hwnd);
        ShowWindow(host.hwnd, SW_HIDE);
        ApplyFloatingDockLayerPolicy(host);
        return;
    }

    // A failed demotion can leave a non-topmost Dock above the covering app.
    // A nested policy call also has no result until the outer placement ends.
    const auto deferCoveredReturn = [&] {
        if (!returningToDesktop || host.hiddenForFullscreenLayer || host.topmostLayerExpected ||
            (!host.desktopLayerRestorePending && !dockWindowTransitionLayerUpdateActive_))
            return false;
        // The user may have summoned the Dock again or removed the cover.
        if (IsPersistentDockHostEffectivelyFloating(host) || !IsPersistentDockDesktopBandOccluded(host))
            return false;
        if (!host.deferredDesktopReturn)
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                L"Dock desktop return deferred: covered, placement unconfirmed", DiagnosticLogLevel::Debug);
        host.deferredDesktopReturn = true;
        if (IsWindowVisible(host.hwnd)) host.backdrop.HidePopupWindowPair(host.hwnd);
        return true;
    };
    ApplyFloatingDockLayerPolicy(host);
    if (deferCoveredReturn()) return;
    host.deferredDesktopReturn = false;
    // Desktop/floating transitions keep the pair visible and only change its
    // Z-order band. Avoid issuing a redundant SHOWWINDOW transaction, which
    // can make DWM re-evaluate the native backdrop source for one frame.
    if (host.hiddenForFullscreenLayer || IsWindowVisible(host.hwnd))
        return;
    if (host.backdrop.IsAvailable())
        host.backdrop.ShowPopupWindowPair(host.hwnd);
    else
        ShowWindow(host.hwnd, SW_SHOWNOACTIVATE);
    // Showing the HWNDs can change their order after the hidden placement.
    if (returningToDesktop || (dockWindowTransition_ && dockWindowTransition_->GetPresentationWindow()))
    {
        ApplyFloatingDockLayerPolicy(host);
        deferCoveredReturn();
    }
}

bool DesktopApp::PersistentDockHost::StartCompositionSlide(
    const snowdesktop::popup_motion_curve::Timeline& progress, snowdesktop::StatusBar* mergedBar)
{
    const float x = mergedPresentation.hiddenOffsetX, y = mergedPresentation.hiddenOffsetY;
    const float distance = x != 0.f ? x : y;
    if (!owner->dcompDevice_ || !dcompVisual || distance == 0.f ||
        (presentationMerged && !mergedBar) || progress.segments.empty())
        return false;
    ComPtr<IDCompositionAnimation> offset;
    if (FAILED(snowdesktop::CreateCompositionMotionAnimation(owner->dcompDevice_.Get(), progress,
        &offset, distance, -distance))) return false;
    const auto direct = x != 0.f ? dcompVisual->SetOffsetX(offset.Get()) : dcompVisual->SetOffsetY(offset.Get());
    if (FAILED(direct)) return false;
    // The Dock and merged strip share the host's DirectComposition device.
    // Bind the same animation object to both direct visuals before its commit.
    if (backdrop.StartRootTranslationAnimation(progress, x, y, -x, -y, backdrop.IsAvailable()) &&
        (!mergedBar || mergedBar->StartMergedDockSlide(monitor, offset.Get(), progress)) &&
        backdrop.CommitSrgbContent() && owner->CommitCompositionAnimationFrame() &&
        owner->FlushPendingCompositionCommit())
    {
        backdrop.CommitVisualChanges();
        mergedPresentation.compositorSlide = true;
        return true;
    }
    // Commit failure can synchronously release this host's graphics tree.
    if (!frameReady || !dcompVisual || !mergedPresentationActive) return false;
    backdrop.StopRootTranslationAnimation(mergedPresentation.offsetX, mergedPresentation.offsetY);
    dcompVisual->SetOffsetX(mergedPresentation.offsetX);
    dcompVisual->SetOffsetY(mergedPresentation.offsetY);
    if (mergedBar) mergedBar->ApplyMergedDockPresentation(monitor, mergedPresentation);
    backdrop.CommitVisualChanges();
    (void)backdrop.CommitSrgbContent();
    owner->CommitCompositionAnimationFrame();
    return false;
}

void DesktopApp::ApplyMergedDockPresentationFrame(PersistentDockHost& host)
{
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    RECT motionBounds = host.dockRect;
    OffsetRect(&motionBounds, virtualLeft_, virtualTop_);
    if (host.presentationMerged && statusBar_)
        if (const auto strip = statusBar_->MergedStripBounds(host.monitor)) motionBounds = *strip;
    const bool positioned = GetMonitorInfoW(host.monitor, &monitorInfo) != FALSE;
    const auto sample = [&] {
        auto frame = snowdesktop::MergedDockPresentationFrame(host.mergedAnimation);
        frame.topmost = host.mergedPresentation.topmost;
        frame.insertAfter = host.hwnd;
        if (positioned)
            snowdesktop::PositionDockRevealFrame(frame, DockLayoutForMonitor(host.monitor).position, motionBounds, monitorInfo.rcMonitor);
        return frame;
    };
    auto frame = sample();
    if (host.mergedPresentation.compositorSlide)
    {
        if (host.mergedAnimationToken && host.mergedAnimation.IsAnimating() &&
            host.mergedPresentation.hiddenOffsetX == frame.hiddenOffsetX &&
            host.mergedPresentation.hiddenOffsetY == frame.hiddenOffsetY)
            return;
        if (host.mergedAnimationToken)
        {
            // Layout or monitor changes redirect the remaining travel at its
            // current phase. Do not let the old completion enable input.
            uiAnimationScheduler_.Cancel(host.mergedAnimationToken);
            host.mergedAnimationToken = 0;
            host.mergedAnimation.Advance(static_cast<std::uint64_t>(snowdesktop::UiAnimationScheduler::MonotonicMilliseconds()));
            frame = sample();
        }
        host.backdrop.StopRootTranslationAnimation(frame.offsetX, frame.offsetY);
    }
    if (host.presentationMerged && frame.visible &&
        (!statusBar_ || !statusBar_->PrepareMergedDockPresentation(host.monitor, frame)))
    {
        // Never reveal just the central Dock while the full-width background
        // and status controls still lack a valid first composition frame.
        frame.visible = frame.inputEnabled = false;
        frame.opacity = 0.f;
    }
    host.mergedPresentation = frame;
    if (host.dcompVisual && dcompDevice_)
    {
        host.dcompVisual->SetOffsetX(frame.offsetX);
        host.dcompVisual->SetOffsetY(frame.offsetY);
        if (!host.mergedOpacity) dcompDevice_->CreateEffectGroup(&host.mergedOpacity);
        if (host.mergedOpacity)
        {
            host.mergedOpacity->SetOpacity(frame.opacity);
            host.dcompVisual->SetEffect(host.mergedOpacity.Get());
        }
    }
    host.backdrop.SetVisualOpacity(frame.opacity);
    host.backdrop.SetVisualTranslation(frame.offsetX, frame.offsetY);
    host.backdrop.SetSrgbRootPose(1.f, frame.offsetX, frame.offsetY);
    host.backdrop.SetSrgbContentOpacity(reinterpret_cast<std::uintptr_t>(&host), frame.opacity);
    // The complete strip is prepared above and revealed before its central
    // icon surface, so a first/no-animation frame cannot show a partial Dock.
    if (host.presentationMerged && statusBar_) statusBar_->ApplyMergedDockPresentation(host.monitor, frame);
    if (frame.visible)
    {
        if (!IsWindowVisible(host.hwnd))
        {
            // Commit the hidden first frame before either native pair is
            // revealed, so a retained opaque Dock frame cannot flash once.
            CommitCompositionAnimationFrame();
            FlushPendingCompositionCommit();
            if (host.backdrop.IsAvailable()) host.backdrop.ShowPopupWindowPair(host.hwnd);
            else ShowWindow(host.hwnd, SW_SHOWNOACTIVATE);
        }
    }
    else host.backdrop.HidePopupWindowPair(host.hwnd);
    if (!host.presentationMerged && statusBar_) statusBar_->RefreshAdjacentDockEdge(host.monitor);
    host.backdrop.CommitVisualChanges();
    (void)host.backdrop.CommitSrgbContent();
    CommitCompositionAnimationFrame();
    if (frame.visible && !host.mergedAnimationToken && host.mergedAnimation.IsAnimating())
    {
        // Layout and first-show paint precede playback. Start the retained
        // clock with the submitted curve for a continuous reversal.
        const bool started = host.StartCompositionSlide(host.mergedAnimation.RemainingTimeline(),
            host.presentationMerged ? statusBar_.get() : nullptr);
        if (snowdesktop::performance::Enabled())
        {
            const auto diagnosticOwner = std::to_wstring(reinterpret_cast<UINT_PTR>(host.hwnd));
            snowdesktop::performance::Value("dock", "reveal.compositor", diagnosticOwner,
                started ? 1 : 0, host.presentationRevision);
        }
        if (started)
            host.mergedAnimation.ResumeAt(static_cast<std::uint64_t>(
                snowdesktop::UiAnimationScheduler::MonotonicMilliseconds()));
    }
}

void DesktopApp::ResetMergedDockPresentation(PersistentDockHost& host)
{
    if (host.mergedAnimationToken) uiAnimationScheduler_.Cancel(host.mergedAnimationToken);
    host.mergedAnimationToken = 0;
    if (host.mergedPresentation.compositorSlide)
        host.backdrop.StopRootTranslationAnimation(0.f, 0.f);
    host.mergedAnimation.ResetHidden();
    host.mergedPresentation = {};
    host.mergedPresentationActive = false;
    host.mergedInteractionHeld = false;
    host.mergedCloseAfterInteraction = false;
    if (host.presentationMerged && statusBar_) statusBar_->ApplyMergedDockPresentation(host.monitor, {});
    host.presentationMerged = false;
    if (host.dcompVisual)
    {
        host.dcompVisual->SetEffect(nullptr);
        host.dcompVisual->SetOffsetX(0.f);
        host.dcompVisual->SetOffsetY(0.f);
    }
    host.mergedOpacity.Reset();
    host.backdrop.SetVisualOpacity(1.f);
    host.backdrop.SetVisualTranslation(0.f, 0.f);
    host.backdrop.SetSrgbRootPose(1.f, 0.f, 0.f);
}

void DesktopApp::UpdatePersistentDockHostVisibility()
{
    for (const auto& host : persistentDockHosts_)
        if (host)
            UpdatePersistentDockHostVisibility(*host);
}

void DesktopApp::ResetFloatingDockCompositionResources(
    PersistentDockHost& host)
{
    ResetMergedDockPresentation(host);
    host.frameReady = false;
    host.pendingWidgetDamage = {};
    drawing_.Reset();
    host.liveThumbnails.Reset(host.dcompVisual.Get());
    if (host.dcompContentVisual)
    {
        (void)host.dcompContentVisual->SetContent(nullptr);
        if (host.dcompVisual)
            (void)host.dcompVisual->RemoveVisual(host.dcompContentVisual.Get());
        host.dcompContentVisual.Reset();
    }
    host.dcompSurface.Reset();
    host.compWidth = 0;
    host.compHeight = 0;
}

void DesktopApp::DestroyFloatingDockWindow()
{
    if (floatingDockHoverTailToken_)
    {
        uiAnimationScheduler_.Cancel(
            floatingDockHoverTailToken_);
        floatingDockHoverTailToken_ = 0;
    }
    floatingDockHoverTargetOwner_ = nullptr;
    floatingDockHoverTargetIndex_ = 0;
    floatingDockHoverTargetKind_ = 0;
    EndFloatingDockKeyboardSession(
        FloatingDockCloseFocusPolicy::PreserveCurrent);
    floatingDockPostCloseAction_ = {};
    floatingDockPointerPresentPending_ = false;
    shellPopupMenuLayerDepth_ = 0;
    floatingDockHoverHandoffPending_ = false;
    floatingDockHoverHandoffRect_ = {};
    floatingDockVisible_ = false;
    handlingPersistentDockHost_ = nullptr;
    renderingPersistentDockHost_ = nullptr;
    SelectPersistentDockHost(nullptr);
    for (const auto& host : persistentDockHosts_)
        if (host)
            DestroyPersistentDockHost(*host);
    persistentDockHosts_.clear();
    floatingDockHostActive_ = false;
    persistentDockHostOwnsVisual_ = false;
    if (floatingDockInputHwnd_ &&
        IsWindow(floatingDockInputHwnd_))
        DestroyWindow(floatingDockInputHwnd_);
    floatingDockInputHwnd_ = nullptr;
}

DockContainer*
DesktopApp::SelectFloatingDockContainerAtCursor() const
{
    POINT cursorScreen{};
    snowdesktop::private_pointer::CursorPosition(&cursorScreen);
    const HMONITOR cursorMonitor =
        MonitorFromPoint(cursorScreen, MONITOR_DEFAULTTONEAREST);
    return SelectFloatingDockContainerForMonitor(
        cursorMonitor);
}

DockContainer*
DesktopApp::SelectFloatingDockContainerForMonitor(
    HMONITOR monitor) const
{
    DockContainer* fallback = nullptr;
    for (const auto& container : containers_)
    {
        auto* dock =
            dynamic_cast<DockContainer*>(container.get());
        if (!dock)
            continue;
        if (!fallback)
            fallback = dock;
        const RECT bounds = dock->GetBounds();
        POINT centerScreen{
            (bounds.left + bounds.right) / 2 + virtualLeft_,
            (bounds.top + bounds.bottom) / 2 + virtualTop_
        };
        if (MonitorFromPoint(centerScreen,
                MONITOR_DEFAULTTONEAREST) == monitor)
            return dock;
    }
    return fallback;
}

RECT DesktopApp::
CalculateFloatingDockStableSourceRect(
    const PersistentDockHost& host) const
{
    if (!host.container)
        return RECT{};

    // Reserve before the first launch and after layout rebuilds. The active
    // animation region still uses the unreserved bounds below, so idle
    // reserve pixels never become visible or interactive.
    const RECT dockRect =
        host.container->GetAnimationVisualBounds(true);
    const auto appearance = CurrentDockAppearance(host.monitor);
    const float visualEdgeWidth = appearance.widgetEdgeHighlightEnabled
        ? std::max(appearance.widgetBorderWidth,
            appearance.widgetEdgeHighlightWidth)
        : appearance.widgetBorderWidth;
    const auto* tooltipPage = GridPageFromPoint({(dockRect.left + dockRect.right) / 2,
        (dockRect.top + dockRect.bottom) / 2});
    const float tooltipScale = tooltipPage ? static_cast<float>(tooltipPage->dpiX) / 96.f : 1.f;
    RECT sourceRect =
        snowdesktop::floating_dock_rules::
            ExpandForBorderOverdraw(
                snowdesktop::
                    floating_dock_rules::
                        ExpandHostForTitleLayer(
                            dockRect,
                            DockLayoutForMonitor(host.monitor).position,
                            static_cast<int>(std::ceil(300.f * tooltipScale)),
                            static_cast<int>(std::ceil(96.f * tooltipScale))),
                visualEdgeWidth);

    // Widget lanes follow the magnified panel. Consume the existing reserve
    // before moving the HWND: otherwise the old scene moves with the window
    // until the compositor presents pixels relative to the new origin.
    // On rebind, release excess space after a large layout or edge change.
    const RECT required = snowdesktop::floating_dock_rules::ExpandForBorderOverdraw(
        dockRect, visualEdgeWidth);
    const RECT previous = host.sourceRect;
    if (!IsRectEmpty(&previous) && !IsRectEmpty(&required))
    {
        const LONG slackX = std::max(required.left - sourceRect.left, sourceRect.right - required.right);
        const LONG slackY = std::max(required.top - sourceRect.top, sourceRect.bottom - required.bottom);
        if (previous.left <= required.left && previous.left >= sourceRect.left - slackX)
            sourceRect.left = previous.left;
        if (previous.right >= required.right && previous.right <= sourceRect.right + slackX)
            sourceRect.right = previous.right;
        if (previous.top <= required.top && previous.top >= sourceRect.top - slackY)
            sourceRect.top = previous.top;
        if (previous.bottom >= required.bottom && previous.bottom <= sourceRect.bottom + slackY)
            sourceRect.bottom = previous.bottom;
    }

    if (DockLayoutForMonitor(host.monitor).showOnlyWhenSummoned || host.occludedFloatingPresentation ||
        host.container->IsMergedWithStatusBar())
    {
        MONITORINFO monitor{sizeof(monitor)};
        if (GetMonitorInfoW(host.monitor, &monitor))
        {
            // Include the island's gap to its edge in the stable allocation,
            // so a sliding card is not clipped at its resting rectangle.
            switch (DockLayoutForMonitor(host.monitor).position)
            {
            case DockPosition::Left: sourceRect.left = std::min(sourceRect.left, monitor.rcMonitor.left - virtualLeft_); break;
            case DockPosition::Right: sourceRect.right = std::max(sourceRect.right, monitor.rcMonitor.right - virtualLeft_); break;
            case DockPosition::Top: sourceRect.top = std::min(sourceRect.top, monitor.rcMonitor.top - virtualTop_); break;
            case DockPosition::Bottom: sourceRect.bottom = std::max(sourceRect.bottom, monitor.rcMonitor.bottom - virtualTop_); break;
            }
        }
    }
    return snowdesktop::floating_dock_rules::UnionNonEmptyRects(sourceRect,
        snowdesktop::floating_dock_rules::ExpandForBorderOverdraw(host.explicitDismissRect));
}

std::vector<RECT> DesktopApp::GetDockWindowTransitionOcclusionRects(const RECT& dockAnchor, bool showDesktop) const
{
    std::vector<RECT> result;
    if (!generalSettings_.dockEnabled || !hwnd_ || !IsWindowVisible(hwnd_))
        return result;
    if (IsUsageGuideVisible() && !IsRectEmpty(&usageGuideFrame_))
    {
        RECT guide = usageGuideFrame_;
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&guide), 2);
        result.push_back(guide);
    }
    // Show Desktop follows the Dock's real layer. A rectangle cut out of
    // the moving image would also erase the pixels under transparent glass.
    if (showDesktop) return result;

    const HMONITOR targetMonitor = MonitorFromRect(&dockAnchor, MONITOR_DEFAULTTONEAREST);
    namespace zOrder = snowdesktop::popup_window_pair_z_order;
    // Only the Dock at the icon or thumbnail endpoint needs a cutout.
    // Other Docks keep their window order as the animation passes by.
    for (const auto& container : containers_)
    {
        const auto* dock = dynamic_cast<const DockContainer*>(container.get());
        if (!dock || dock->GetMonitor() != targetMonitor || !IsDockContainerInteractionVisible(dock))
            continue;
        if (IsDockHostedByPersistentHost(dock))
        {
            const auto* host = FindPersistentDockHost(dock);
            const HWND transition = dockWindowTransition_
                ? dockWindowTransition_->GetPresentationWindow() : nullptr;
            if (!host || !IsWindowVisible(host->hwnd) || !transition)
                continue;
            const HWND next = GetWindow(host->hwnd, GW_HWNDNEXT);
            const HWND pairEnd = host->backdrop.IsBackdropWindow(next) ? next : host->hwnd;
            // A real Dock above the animation already supplies occlusion,
            // including its transparent areas. A second cutout erases them.
            if (zOrder::IsTopmost(pairEnd) && zOrder::IsAbove(pairEnd, transition))
                continue;
            // If Windows refused to restack an independent Host, mask just its
            // visible content instead of sinking the whole effect to desktop.
        }
        else if ((!customDesktopVisible_ || desktopIconsHidden_) && !dock->MonitorLayout().keepWhenDesktopHidden)
            continue;
        const auto appearance = CurrentDockAppearance(targetMonitor);
        const float borderWidth = appearance.widgetEdgeHighlightEnabled
            ? std::max(appearance.widgetBorderWidth, appearance.widgetEdgeHighlightWidth)
            : appearance.widgetBorderWidth;
        const auto footprint = dock->GetVisualFootprint(lastMousePoint_);
        const auto appendOcclusion = [&](RECT bounds, float width) {
            if (IsRectEmpty(&bounds)) return;
            RECT screenRect = snowdesktop::floating_dock_rules::
                ExpandForBorderOverdraw(bounds, width);
            OffsetRect(&screenRect, virtualLeft_, virtualTop_);
            result.push_back(screenRect);
        };
        for (const RECT& panel : footprint.panels)
            appendOcclusion(panel, borderWidth);
        for (const RECT& icon : footprint.overflowIcons)
            appendOcclusion(icon, 1.0f);
    }
    return result;
}

void DesktopApp::UpdateFloatingDockWindowBounds(
    bool immediatePresent)
{
    for (const auto& host : persistentDockHosts_)
        if (host)
            UpdateFloatingDockWindowBounds(
                *host, immediatePresent);
    if (dockWindowTransition_)
        dockWindowTransition_->RefreshOcclusion();
}

void DesktopApp::UpdateFloatingDockWindowBounds(
    PersistentDockHost& host,
    bool immediatePresent,
    bool forceRegionRefresh,
    bool refreshUnchangedContent)
{
    snowdesktop::startup_diagnostics::Scope startup(L"Dock.UpdateBounds");
    snowdesktop::performance::Scope performanceScope("dock", "floating.layout");
    if (!host.active || !host.hwnd ||
        !IsWindow(host.hwnd) ||
        !host.container)
        return;
    const bool promoted =
        IsPersistentDockHostEffectivelyFloating(host);
    const HWND dockHostHwnd = host.hwnd;
    RECT& floatingDockSourceRect_ = host.sourceRect;
    RECT& floatingDockRect_ = host.dockRect;
    RECT& floatingDockPopupRect_ = host.popupRect;
    bool& floatingDockRevealPending_ =
        host.revealPending;
    DesktopBackdropCompositor&
        floatingDockBackdropCompositor_ =
            host.backdrop;
    const bool merged = host.container->IsMergedWithStatusBar();
    const bool floatingLayerTopmost =
        merged ? host.ShouldRaiseMergedBar() :
        snowdesktop::floating_dock_rules::
            ShouldFloatingDockBeTopmost(
                promoted,
                shellPopupMenuLayerDepth_);

    const RECT nextDockRect =
        host.container->GetInteractiveBounds();
    if (merged && statusBar_)
    {
        auto dockScreenBounds = nextDockRect;
        OffsetRect(&dockScreenBounds, virtualLeft_, virtualTop_);
        statusBar_->SetMergedDockContentBounds(host.monitor, dockScreenBounds);
    }
    const RECT nextAnimationVisualRect =
        host.container->GetAnimationVisualBounds();
    const RECT nextPopupRect{};
    RECT nextDismissRect{};
    MONITORINFO dismissMonitor{sizeof(dismissMonitor)};
    if (host.explicitDismissAvailable && GetMonitorInfoW(host.monitor, &dismissMonitor))
    {
        OffsetRect(&dismissMonitor.rcMonitor, -virtualLeft_, -virtualTop_);
        const float scale = static_cast<float>(GetDpiForWindow(host.hwnd)) / 96.f;
        nextDismissRect = snowdesktop::floating_dock_rules::ExplicitDismissBounds(
            host.container->GetVisualIslandBounds(lastMousePoint_), dismissMonitor.rcMonitor,
            static_cast<int>(std::ceil(24.f * scale)));
    }
    const bool dismissRegionChanged = !EqualRect(&nextDismissRect, &host.explicitDismissRect);
    host.explicitDismissRect = nextDismissRect;
    // Collection and folder popups live in the shared floating popup host.
    // Dock hover titles also have their own native window.
    const RECT requiredSourceRect =
        CalculateFloatingDockStableSourceRect(host);
    const RECT previousSourceRect =
        floatingDockSourceRect_;
    // SyncPersistentDockHosts clears dockRect on rebind. Only then may
    // the allocation shrink, just as it does on the first layout.
    if (IsRectEmpty(&floatingDockSourceRect_) || IsRectEmpty(&floatingDockRect_))
        floatingDockSourceRect_ = requiredSourceRect;
    else
    {
        const RECT expandedSourceRect =
            snowdesktop::floating_dock_rules::
                UnionNonEmptyRects(
                    floatingDockSourceRect_,
                    requiredSourceRect);
        if (!EqualRect(&expandedSourceRect,
                &floatingDockSourceRect_))
            floatingDockSourceRect_ =
                expandedSourceRect;
    }
    if (IsRectEmpty(&floatingDockSourceRect_))
    {
        host.active = false;
        UpdatePersistentDockHostVisibility(host);
        return;
    }
    const RECT guideOcclusion = IsUsageGuideVisible() ? usageGuideFrame_ : RECT{};
    const bool guideRegionChanged = !EqualRect(&host.guideOcclusionRect, &guideOcclusion);
    const bool dockGeometryChanged =
        !EqualRect(&nextDockRect,
            &floatingDockRect_);
    const bool popupRegionChanged =
        !EqualRect(&nextPopupRect,
            &floatingDockPopupRect_);
    const bool animationRegionChanged =
        !EqualRect(&nextAnimationVisualRect, &host.animationVisualRect);
    const bool sourceRectChanged =
        !EqualRect(&previousSourceRect,
            &floatingDockSourceRect_);
    if (snowdesktop::performance::Enabled())
    {
        const unsigned changes = (dockGeometryChanged ? 1u : 0u) |
            (sourceRectChanged ? 2u : 0u) | (animationRegionChanged ? 4u : 0u) |
            (guideRegionChanged ? 16u : 0u) |
            (forceRegionRefresh ? 32u : 0u);
        snowdesktop::performance::Value("dock", "floating.layout_flags",
            std::to_wstring(reinterpret_cast<UINT_PTR>(host.hwnd)), changes,
            host.presentationRevision + 1);
    }
    if (!dockGeometryChanged &&
        !dismissRegionChanged &&
        !guideRegionChanged &&
        !animationRegionChanged &&
        !popupRegionChanged &&
        !sourceRectChanged &&
        !forceRegionRefresh)
    {
        // Content can change at identical bounds (opacity, running marker,
        // icon pixels). The caller's synchronous presentation still matters.
        if (refreshUnchangedContent || host.windowRegionPending)
            InvalidateFloatingDockWindow(host, immediatePresent);
        else if (immediatePresent && !host.immediatePaintDeferred && !host.compositionPaintInProgress &&
            GetUpdateRect(dockHostHwnd, nullptr, FALSE))
            UpdateWindow(dockHostHwnd);
        return;
    }
    host.guideOcclusionRect = guideOcclusion;
    floatingDockRect_ = nextDockRect;
    host.animationVisualRect = nextAnimationVisualRect;
    floatingDockPopupRect_ = nextPopupRect;

    const int width = std::max<LONG>(
        1, floatingDockSourceRect_.right -
            floatingDockSourceRect_.left);
    const int height = std::max<LONG>(
        1, floatingDockSourceRect_.bottom -
            floatingDockSourceRect_.top);

    // Keep the currently displayed frame's clipping until the candidate
    // pixels have finished. The frame renderer applies both regions below.
    host.windowRegionPending = true;

    // Clipping changes only alter the visible/input region inside the
    // stable host allocation. Do not resize the HWND or recreate its DComp
    // surface after the floating Dock has been revealed.
    if (!dockGeometryChanged &&
        !sourceRectChanged &&
        IsWindowVisible(dockHostHwnd))
    {
        InvalidateFloatingDockWindow(
            host, immediatePresent);
        return;
    }

    const bool firstReveal = !IsWindowVisible(dockHostHwnd);
    if (firstReveal)
    {
        // Create the hidden host in its eventual Z-order band. Desktop mode
        // must never transiently enter the topmost band during first layout;
        // promoted mode remains topmost so a no-activate popup is not buried.
        const snowdesktop::diagnostics::window_order::LayerChange layerTrace(
            floatingLayerTopmost ? L"dock-init-topmost" : L"dock-init-ordinary", dockHostHwnd, nullptr);
        SetWindowPos(
            dockHostHwnd,
            floatingLayerTopmost
                ? HWND_TOPMOST : HWND_NOTOPMOST,
            floatingDockSourceRect_.left +
                virtualLeft_,
            floatingDockSourceRect_.top +
                virtualTop_,
            width, height,
            SWP_NOACTIVATE);
    }
    else
    {
        // Resize within the current Z band. Popup-only changes normally keep
        // the stable allocation, while a larger data set can expand it.
        RECT expectedWindowRect = floatingDockSourceRect_;
        OffsetRect(&expectedWindowRect, virtualLeft_, virtualTop_);
        RECT currentWindowRect{};
        // A visible island can reflow within the already allocated HWND.
        const bool keepIslandWindow = !sourceRectChanged &&
            !host.container->MonitorLayout().edgeAttached &&
            GetWindowRect(dockHostHwnd, &currentWindowRect) &&
            EqualRect(&currentWindowRect, &expectedWindowRect);
        if (!keepIslandWindow)
        {
            SetWindowPos(dockHostHwnd, nullptr,
                expectedWindowRect.left, expectedWindowRect.top,
                width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    bool renderedResizeFrame = false;
    if (!firstReveal && sourceRectChanged && !floatingDockRevealPending_)
    {
        // The host is now resized to the expanded source rect. Submit the
        // replacement frame synchronously so the new region never presents
        // the stale pre-resize surface (blank/empty panel) before the next
        // paint. The frame renderer is reentrancy-guarded; on failure the
        // ordinary invalidation below remains the fallback.
        renderedResizeFrame =
            RenderFloatingDockCompositionFrame(host) &&
            FlushPendingCompositionCommit();
    }

    if (sourceRectChanged &&
        floatingDockBackdropCompositor_.IsAvailable())
    {
        // The native backdrop helper is a sibling sized to the content HWND.
        // Geometry does not own the current Z band: Show Desktop and window
        // transitions can raise an unsummoned Dock. Preserve that band here;
        // UpdatePersistentDockHostVisibility applies the complete policy.
        floatingDockBackdropCompositor_.
            Reattach(dockHostHwnd);
    }

    if (!floatingDockBackdropCompositor_.IsAvailable())
    {
        if (!floatingDockBackdropCompositor_.
                InitializePopup(
                    dockHostHwnd,
                    floatingLayerTopmost,
                    false))
        {
            std::wstring message =
                L"Floating Dock native backdrop unavailable: ";
            message += floatingDockBackdropCompositor_.
                LastError();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message.c_str(), DiagnosticLogLevel::Warning);
        }
    }
    if (firstReveal)
    {
        {
            const snowdesktop::diagnostics::window_order::LayerChange layerTrace(
                floatingLayerTopmost ? L"dock-show-topmost" : L"dock-show-ordinary",
                dockHostHwnd, nullptr, floatingDockBackdropCompositor_.PopupBackdropWindow());
            if (floatingLayerTopmost)
                snowdesktop::reserved_layer::PlaceTopmost(
                    dockHostHwnd, merged ? nullptr : &floatingDockBackdropCompositor_, true);
            else
                SetWindowPos(dockHostHwnd, HWND_NOTOPMOST,
                    0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        RECT loggedRect{};
        GetWindowRect(dockHostHwnd, &loggedRect);
        wchar_t message[224]{};
        wsprintfW(message,
            L"Floating Dock geometry prepared rect=(%ld,%ld)-(%ld,%ld) exStyle=0x%08X topmost=%d",
            loggedRect.left, loggedRect.top,
            loggedRect.right, loggedRect.bottom,
            static_cast<unsigned>(GetWindowLongPtrW(
                dockHostHwnd, GWL_EXSTYLE)),
            (GetWindowLongPtrW(
                dockHostHwnd, GWL_EXSTYLE) &
                WS_EX_TOPMOST) != 0);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message);
    }
    if (!renderedResizeFrame)
        InvalidateFloatingDockWindow(
            host, immediatePresent);
    // Bounds and backdrop refreshes only prepare hidden geometry. One gated
    // visibility path owns showing the pair, so an idle auto-hidden Host can
    // never be revived by a later layout update.
    if (!floatingDockRevealPending_)
        UpdatePersistentDockHostVisibility(host);
    if (dockWindowTransition_)
        dockWindowTransition_->RefreshOcclusion();
}

bool DesktopApp::ApplyFloatingDockWindowRegion(PersistentDockHost& host,
    const DockContainer::VisualFootprint& footprint)
{
    if (!host.windowRegionPending) return true;
    const auto appearance = CurrentDockAppearance(host.monitor);
    const float borderWidth = std::clamp(appearance.widgetEdgeHighlightEnabled
        ? std::max(appearance.widgetBorderWidth, appearance.widgetEdgeHighlightWidth)
        : appearance.widgetBorderWidth, kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth);
    const int radius = static_cast<int>(std::round(footprint.panelRadius));
    HRGN region = snowdesktop::floating_dock_rules::CreateHostWindowRegion(
        footprint.panels, footprint.overflowIcons, footprint.hoverBridges, footprint.visualOverdraw, host.popupRect,
        host.sourceRect, radius, borderWidth);
    if (host.mergedPresentationActive && host.mergedAnimation.IsAnimating())
    {
        if (region) DeleteObject(region);
        region = CreateRectRgn(0, 0, host.sourceRect.right - host.sourceRect.left,
            host.sourceRect.bottom - host.sourceRect.top);
    }
    if (!region) return false;
    if (host.explicitDismissAvailable && !IsRectEmpty(&host.explicitDismissRect))
    {
        // D2D alpha supplies the visible circular edge. Reserve its complete
        // bounds instead of rasterizing another binary ellipse over the AA rim.
        // Hit testing still uses the original logical circle.
        RECT button = snowdesktop::floating_dock_rules::ExpandForBorderOverdraw(host.explicitDismissRect);
        OffsetRect(&button, -host.sourceRect.left, -host.sourceRect.top);
        HRGN buttonRegion = CreateRectRgnIndirect(&button);
        const bool combined = buttonRegion && CombineRgn(region, region, buttonRegion, RGN_OR) != ERROR;
        if (buttonRegion) DeleteObject(buttonRegion);
        if (!combined) { DeleteObject(region); return false; }
    }
    RECT guide = host.guideOcclusionRect;
    if (!IsRectEmpty(&guide))
    {
        OffsetRect(&guide, -host.sourceRect.left, -host.sourceRect.top);
        HRGN excluded = CreateRectRgnIndirect(&guide);
        const bool clipped = excluded && CombineRgn(region, region, excluded, RGN_DIFF) != ERROR;
        if (excluded) DeleteObject(excluded);
        if (!clipped) { DeleteObject(region); return false; }
    }
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(host.monitor, &monitor))
    {
        // The animation moves inside the stable HWND. Its viewport stays at
        // the physical screen edge even when another monitor touches it.
        OffsetRect(&monitor.rcMonitor, -virtualLeft_ - host.sourceRect.left,
            -virtualTop_ - host.sourceRect.top);
        HRGN viewport = CreateRectRgnIndirect(&monitor.rcMonitor);
        const bool clipped = viewport && CombineRgn(region, region, viewport, RGN_AND) != ERROR;
        if (viewport) DeleteObject(viewport);
        if (!clipped) { DeleteObject(region); return false; }
    }
    if (!SetWindowRgn(host.hwnd, region, FALSE))
    {
        DeleteObject(region);
        return false;
    }
    host.windowRegionPending = false;
    return true;
}
