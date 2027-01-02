#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_transition.h"
#include "layout/collection_popup_layout.h"
#include "layout/list_detail_rules.h"
#include "platform/runtime_module_policy.h"
#include "widget/runtime/widget_engine.h"
#include "settings/general_settings.h"
#include "settings/animation_settings.h"
#include "app/dock/persistent_dock_host.h"
#include "dock/dock_settings.h"

namespace
{
std::uint64_t AnimationTick(double nowMilliseconds)
{
    return static_cast<std::uint64_t>(
        std::max(0.0, std::floor(nowMilliseconds)));
}
}

void DesktopApp::ApplyAnimationPreferences(bool systemChanged)
{
    namespace motion = snowdesktop::animation;
    NormalizeGeneralAnimationSettings(generalSettings_);
    NormalizeDockSettings(dockSettings_);
    if (systemChanged) (void)motion::SystemAnimationsEnabled(true);
    const bool modeChanged = motion::detail::mode.load() != generalSettings_.animationMode;
    const bool popupChanged = motion::detail::popupEffect.load() != generalSettings_.popupAnimationEffect;
    const bool barPopupChanged = motion::detail::barPopupEffect.load() != generalSettings_.barPopupAnimationEffect;
    const bool speedChanged = motion::detail::speed.load() != generalSettings_.animationSpeed;
    const bool frameLimitChanged = motion::detail::frameLimit.load() != generalSettings_.animationFrameLimit;
    const int windowEffect = snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::WindowMinimize)
        ? dockSettings_.windowEffect : 0;
    const bool windowBehaviorChanged = systemChanged || modeChanged || motion::RuntimeWindowEffect() != windowEffect;
    const bool pageNotifyPolicyChanged = modeChanged || popupChanged || speedChanged;
    const bool transitionChanged = systemChanged || pageNotifyPolicyChanged;
    const double oldPopupDuration = motion::RuntimeDurationScale(motion::SpeedScene::Popup);
    const double oldWindowDuration = motion::RuntimeDurationScale(motion::SpeedScene::WindowTransition);
    motion::SetRuntimePreferences(generalSettings_.animationMode,
        generalSettings_.popupAnimationEffect, generalSettings_.animationSpeed,
        generalSettings_.animationFrameLimit, generalSettings_.animationEnergySaver,
        generalSettings_.animationOnBattery, windowEffect,
        static_cast<int>(dockSettings_.position), generalSettings_.animationSpeedOverrides,
        generalSettings_.barPopupAnimationEffect);

    const bool fade = generalSettings_.popupAnimationEffect == motion::Fade;
    const double popupDuration = motion::RuntimeDurationScale(motion::SpeedScene::Popup);
    const bool popupSpeedChanged = oldPopupDuration != popupDuration;
    const bool windowSpeedChanged =
        oldWindowDuration != motion::RuntimeDurationScale(motion::SpeedScene::WindowTransition);
    const DesktopWidget* popupWidget = GetOpenPopupWidget();
    popupAnimation_.Configure(fade, popupDuration *
        (popupWidget && UsesCollectionPopupFan(*popupWidget) ? 2.4 : 1.0),
        !(popupWidget && UsesCollectionPopupFan(*popupWidget)));
    const bool fromBar = luaWidgetPanelRequest_.barPopupEdge.has_value();
    luaWidgetPanelAnimation_.Configure(motion::WidgetPanelEffect(fromBar) == motion::Fade, popupDuration, true);

    // Finish the old timeline when its duration/effect changes.
    // Closing finalizers also preserve queued actions and pending popup opens.
    if ((transitionChanged || popupSpeedChanged) && popupAnimation_.IsAnimating())
    {
        if (popupAnimation_.IsClosing()) FinalizeCloseCollectionPopup();
        else
        {
            popupAnimation_.ShowImmediately();
            ResetCollectionPopupAnimationCache();
            ApplyCollectionPopupBackdropAnimationFrame();
        }
    }
    const bool widgetEffectChanged = fromBar ? barPopupChanged : popupChanged;
    if ((systemChanged || modeChanged || widgetEffectChanged || speedChanged || popupSpeedChanged) &&
        luaWidgetPanelAnimation_.IsAnimating())
    {
        if (luaWidgetPanelAnimation_.IsClosing()) FinalizeCloseLuaWidgetPanel();
        else
        {
            luaWidgetPanelAnimation_.ShowImmediately();
            ResetLuaWidgetPanelAnimationCache();
        }
    }
    if (transitionChanged || windowBehaviorChanged || popupSpeedChanged || windowSpeedChanged)
    {
        quickNavigation_->ClearDeparture(uiAnimationScheduler_);
        if (quickNavigation_->animation.IsAnimating())
        {
            StopQuickNavigationAnimationTimeline();
            if (quickNavigation_->animation.IsClosing()) FinalizeCloseQuickNavigation();
            else
            {
                quickNavigation_->animation.ShowImmediately();
                ApplyQuickNavigationAnimationFrame();
                ApplyFloatingDockLayerPolicy();
            }
        }
    }
    ConfigureQuickNavigationAnimation();
    if (widgetEngine_)
        widgetEngine_->ApplyHostAnimationPreferences();
    if ((windowBehaviorChanged || windowSpeedChanged) && dockWindowTransition_)
        dockWindowTransition_->CompleteImmediately();
    if (windowEdgeReveal_)
    {
        if (windowBehaviorChanged) ResetWindowEdgeReveal();
        if (windowBehaviorChanged || windowSpeedChanged || frameLimitChanged) UpdateDockExternalMinimizeTargets();
    }
    if (!motion::RuntimeAnimationsEnabled() || !HasDockLaunchAnimation())
    {
        dockLaunchBounces_.clear();
        if (dockBounceAnimationFrameToken_)
            uiAnimationScheduler_.Cancel(dockBounceAnimationFrameToken_);
        dockBounceAnimationFrameToken_ = 0;
    }
    if (pageNotifyActive_ && (pageNotifyPolicyChanged || !motion::RuntimeAnimationsEnabled()))
        ResetPageNotify();
    InvalidateDockContainers();
    if (hwnd_ && IsWindow(hwnd_))
    {
        InvalidateDragStaticScene();
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateFloatingPopupWindowBounds(true);
        UpdateFloatingDockWindowBounds(false);
    }
}

// Every independently visible object owns its scheduler token. A terminal
// callback can therefore retire only its own track; it cannot accidentally
// stop hover, another popup, or a transition that started in the same frame.
void DesktopApp::EnsureUiAnimationFrame()
{
    if (!popupAnimationFrameToken_ &&
        popupAnimation_.IsAnimating() &&
        !popupAnimationCompositorDriven_)
    {
        popupAnimationFrameToken_ =
            uiAnimationScheduler_.StartAnimation(
                snowdesktop::UiAnimationSurface::Popup,
                [this](double nowMilliseconds) {
                    popupAnimation_.Advance(
                        AnimationTick(nowMilliseconds));
                    if (!popupAnimation_.IsAnimating() &&
                        popupAnimation_.IsHidden())
                    {
                        FinalizeCloseCollectionPopup();
                    }
                    else if (!popupAnimation_.IsAnimating())
                    {
                        RECT dirty = popupAnimationCacheRect_;
                        PrepareCompositionAnimationOverlayRetirement(
                            popupAnimationOverlay_, dirty);
                        ResetCollectionPopupAnimationCache();
                        if (hwnd_ && IsWindow(hwnd_))
                            InvalidateRect(hwnd_, &dirty, FALSE);
                        UpdateFloatingPopupWindowBounds(true);
                    }
                    else if (UpdateCollectionPopupCompositionAnimation(
                            false))
                    {
                        CommitCompositionAnimationFrame();
                    }
                    else
                    {
                        InvalidateCollectionPopupAnimation();
                    }

                    const bool keep =
                        popupAnimation_.IsAnimating() &&
                        !popupAnimationCompositorDriven_;
                    if (!keep)
                        popupAnimationFrameToken_ = 0;
                    return keep;
                });
    }

    const auto* fanScrollWidget = GetOpenPopupWidget();
    if (fanScrollWidget && UsesCollectionPopupFan(*fanScrollWidget) &&
        !popupFanScrollFrameToken_ && popupFanScroll_.position != popupFanScroll_.target &&
        !popupAnimation_.IsClosing() && !popupAnimation_.IsHidden())
    {
        popupFanScrollFrameToken_ = uiAnimationScheduler_.StartAnimation(
            snowdesktop::UiAnimationSurface::Popup, [this](double now) {
                const auto* widget = GetOpenPopupWidget();
                if (!widget || !UsesCollectionPopupFan(*widget) || popupAnimation_.IsClosing())
                {
                    popupFanScrollFrameToken_ = 0;
                    return false;
                }
                popupFanScroll_.Clamp(snowdesktop::collection_popup_layout::FanMaximumScroll(
                    GetPopupItemCount(*widget), GetCollectionPopupFanVisibleCount(popupRect_)));
                const bool keep = popupFanScroll_.Advance(
                    snowdesktop::animation::RuntimeAnimationsEnabled() ? now :
                        popupFanScroll_.started + popupFanScroll_.duration);
                if (marqueeActive_ && (marqueeDockFolderPopup_ ||
                    marqueeWidgetIndex_ == popupWidgetIndex_))
                    UpdateMarqueeSelection(lastMousePoint_);
                if (dragSession_.IsActive()) ResolveCurrentDragTargetAt(lastMousePoint_);
                InvalidateCollectionPopupAnimation(true);
                if (!keep) popupFanScrollFrameToken_ = 0;
                return keep;
            });
    }

    if (!luaPanelAnimationFrameToken_ &&
        luaWidgetPanelAnimation_.IsAnimating() &&
        !luaWidgetPanelAnimationCompositorDriven_)
    {
        luaPanelAnimationFrameToken_ =
            uiAnimationScheduler_.StartAnimation(
                snowdesktop::UiAnimationSurface::Popup,
                [this](double nowMilliseconds) {
                    luaWidgetPanelAnimation_.Advance(
                        AnimationTick(nowMilliseconds));
                    if (!luaWidgetPanelAnimation_.IsAnimating() &&
                        luaWidgetPanelAnimation_.IsHidden())
                    {
                        FinalizeCloseLuaWidgetPanel();
                    }
                    else if (hwnd_ && IsWindow(hwnd_))
                    {
                        if (!luaWidgetPanelAnimation_.IsAnimating())
                        {
                            RECT dirty =
                                luaWidgetPanelAnimationCacheRect_;
                            PrepareCompositionAnimationOverlayRetirement(
                                luaWidgetPanelAnimationOverlay_, dirty);
                            ResetLuaWidgetPanelAnimationCache();
                            InvalidateRect(hwnd_, &dirty, FALSE);
                            UpdateFloatingPopupWindowBounds(true);
                        }
                        else if (luaWidgetPanelRequest_.barPopupEdge &&
                            snowdesktop::animation::RuntimeBarPopupEffect() == snowdesktop::animation::BarSlide)
                            UpdateFloatingPopupWindowBounds(true);
                        else if (
                            UpdateLuaWidgetPanelCompositionAnimation(false))
                        {
                            CommitCompositionAnimationFrame();
                        }
                        else
                        {
                            InvalidateFloatingPopupWindow(true);
                        }
                    }

                    const bool keep =
                        luaWidgetPanelAnimation_.IsAnimating() &&
                        !luaWidgetPanelAnimationCompositorDriven_;
                    if (!keep)
                        luaPanelAnimationFrameToken_ = 0;
                    return keep;
                });
    }

    if (!quickNavigation_->animationFrameToken &&
        ((quickNavigation_->animation.IsAnimating() &&
            !quickNavigation_->animationCompositorDriven) ||
            quickNavigation_->animation.Resize().IsAnimating()))
    {
        quickNavigation_->animationFrameToken =
            uiAnimationScheduler_.StartAnimation(
                snowdesktop::UiAnimationSurface::QuickNavigation,
                [this](double nowMilliseconds) {
                    quickNavigation_->animation.Advance(
                        AnimationTick(nowMilliseconds));
                    if (quickNavigation_->animation.Resize().IsAnimating())
                    {
                        PositionQuickNavigationWindow();
                        if (!quickNavigation_->animation.Resize().IsAnimating() &&
                            UseQuickNavigationList() && quickNavigation_->listSelection >= 0)
                        {
                            EnsureQuickNavigationKeyboardTargetVisible(GetQuickNavigationListRowRect(
                                static_cast<size_t>(quickNavigation_->listSelection)));
                            InvalidateQuickNavigationWindow();
                        }
                    }
                    else
                        ApplyQuickNavigationAnimationFrame();
                    if (!quickNavigation_->animation.IsAnimating() &&
                        quickNavigation_->animation.IsHidden())
                    {
                        FinalizeCloseQuickNavigation();
                    }
                    const bool keep =
                        quickNavigation_->animation.IsAnimating() ||
                        quickNavigation_->animation.Resize().IsAnimating();
                    if (!keep)
                    {
                        quickNavigation_->animationFrameToken = 0;
                        ApplyFloatingDockLayerPolicy();
                    }
                    return keep;
                });
    }

    if (!dockMagnificationAnimationFrameToken_ &&
        std::any_of(containers_.begin(), containers_.end(),
            [](const auto& container) {
                const auto* dock = dynamic_cast<const DockContainer*>(container.get());
                return dock && dock->IsMagnificationAnimating();
            }))
    {
        dockMagnificationAnimationFrameToken_ = uiAnimationScheduler_.StartAnimation(
            snowdesktop::UiAnimationSurface::FloatingDock,
            [this](double nowMilliseconds) {
                RECT desktopDirty{};
                bool keep = false;
                for (const auto& container : containers_)
                {
                    auto* dock = dynamic_cast<DockContainer*>(container.get());
                    if (!dock || !dock->IsMagnificationAnimating()) continue;
                    const bool hosted = FindPersistentDockHost(dock) != nullptr;
                    const RECT previous = !hosted &&
                        (dock->IsTitleTransitioning() || dock->IsRunningMonitorTransitioning() || dock->UsesSingleIsland())
                        ? dock->GetInteractiveBounds() : RECT{};
                    if (!dock->AdvanceMagnificationAnimation(nowMilliseconds)) continue;
                    if (hosted)
                    {
                        // Refresh the title/input region and backdrop together
                        // with the changing icon and panel geometry.
                        RequestDockAnimationPresentation(*dock);
                    }
                    else
                    {
                        RECT bounds = dock->GetInteractiveBounds();
                        UnionRect(&bounds, &bounds, &previous);
                        RECT dirty = snowdesktop::floating_dock_rules::
                            ExpandHostForTitleLayer(bounds, dock->Position());
                        InflateRect(&dirty, 4, 4);
                        UnionRect(&desktopDirty, &desktopDirty, &dirty);
                    }
                    keep = keep || dock->IsMagnificationAnimating();
                }
                RequestDesktopDockAnimationPresentation(desktopDirty);
                if (!keep)
                    dockMagnificationAnimationFrameToken_ = 0;
                return keep;
            });
    }

    if (!dockBounceAnimationFrameToken_ &&
        !dockLaunchBounces_.empty())
    {
        dockBounceAnimationFrameToken_ =
            uiAnimationScheduler_.StartAnimation(
                snowdesktop::UiAnimationSurface::FloatingDock,
                [this](double) {
                    OnDockLaunchBounceTimer();
                    const bool keep = !dockLaunchBounces_.empty();
                    if (!keep)
                        dockBounceAnimationFrameToken_ = 0;
                    return keep;
                });
    }

    if (!dockRunningAnimationFrameToken_ &&
        ((!dockSettings_.minimizeWindowsIntoApplicationIcon && dockWindowTransition_ &&
             dockWindowTransition_->GetThumbnailMotion(snowdesktop::UiAnimationScheduler::MonotonicMilliseconds())) ||
         std::any_of(dockUnpinnedRunningApps_.begin(), dockUnpinnedRunningApps_.end(),
            [](const auto& app) { return app.presence.IsAnimating(); }) ||
         std::any_of(containers_.begin(), containers_.end(), [](const auto& container) {
            const auto* dock = dynamic_cast<const DockContainer*>(container.get());
            return dock && dock->IsEntryRemovalAnimating();
         })))
    {
        dockRunningAnimationFrameToken_ = uiAnimationScheduler_.StartAnimation(
            snowdesktop::UiAnimationSurface::FloatingDock,
            [this](double nowMilliseconds) {
                const bool keep = AdvanceDockRunningAnimations(nowMilliseconds);
                if (!keep) dockRunningAnimationFrameToken_ = 0;
                return keep;
            });
    }

    if (!pointerRecoveryFrameToken_ &&
        (desktopPointerPresentPending_ ||
         floatingDockPointerPresentPending_))
    {
        pointerRecoveryFrameToken_ =
            uiAnimationScheduler_.StartAnimation(
                snowdesktop::UiAnimationSurface::FloatingDock,
                [this](double) {
                    if (desktopPointerPresentPending_ &&
                        (!hwnd_ || !IsWindow(hwnd_)))
                        desktopPointerPresentPending_ = false;
                    if (desktopPointerPresentPending_ &&
                        hwnd_ && IsWindow(hwnd_) &&
                        !compositionPaintInProgress_)
                    {
                        desktopPointerPresentPending_ = false;
                        RECT update{};
                        if (GetUpdateRect(hwnd_, &update, FALSE))
                        {
                            ValidateRect(hwnd_, &update);
                            OnPaint(&update);
                        }
                    }

                    if (floatingDockPointerPresentPending_ &&
                        (!floatingDockHostActive_ ||
                         !floatingDockHwnd_ ||
                         !IsWindow(floatingDockHwnd_)))
                    {
                        floatingDockPointerPresentPending_ = false;
                    }
                    if (floatingDockPointerPresentPending_ &&
                        floatingDockHostActive_ &&
                        floatingDockHwnd_ &&
                        IsWindow(floatingDockHwnd_) &&
                        floatingDockHost_ &&
                        !floatingDockHost_->compositionPaintInProgress)
                    {
                        floatingDockPointerPresentPending_ = false;
                        RECT update{};
                        if (GetUpdateRect(
                                floatingDockHwnd_, &update, FALSE))
                        {
                            ValidateRect(floatingDockHwnd_, &update);
                            UnionRect(&floatingDockHost_->paintDamage, &update,
                                &floatingDockHost_->pendingWidgetDamage);
                            if (!RenderFloatingDockCompositionFrame(
                                    *floatingDockHost_))
                            {
                                InvalidateRect(
                                    floatingDockHwnd_, nullptr, FALSE);
                                floatingDockPointerPresentPending_ = true;
                            }
                        }
                    }

                    const bool keep =
                        desktopPointerPresentPending_ ||
                        floatingDockPointerPresentPending_;
                    if (!keep)
                        pointerRecoveryFrameToken_ = 0;
                    return keep;
                });
    }
}

void DesktopApp::RequestDockAnimationPresentation(DockContainer& dock)
{
    auto* host = FindPersistentDockHost(&dock);
    if (!host) return;
    const HWND window = host->hwnd;
    // Only use the address as a batch key. Resolve the HWND again at flush:
    // another callback can rebuild containers or retire a monitor's Host.
    uiAnimationScheduler_.RequestFramePresentation(host, [this, window] {
        if (auto* current = FindPersistentDockHost(window))
            UpdateFloatingDockWindowBounds(*current, true);
    });
}

void DesktopApp::RequestDesktopDockAnimationPresentation(const RECT& dirty)
{
    if (IsRectEmpty(&dirty)) return;
    UnionRect(&dockAnimationDesktopDirty_, &dockAnimationDesktopDirty_, &dirty);
    uiAnimationScheduler_.RequestFramePresentation(this, [this] {
        const RECT bounds = dockAnimationDesktopDirty_;
        dockAnimationDesktopDirty_ = {};
        if (!IsRectEmpty(&bounds) && hwnd_ && IsWindow(hwnd_))
            (void)PresentDesktopForegroundComposition(bounds);
    });
}

void DesktopApp::ClearListTitleHover()
{
    if (listTitleHoverFrameToken_) uiAnimationScheduler_.Cancel(listTitleHoverFrameToken_);
    listTitleHoverFrameToken_ = 0;
    listTitleHoverOwner_.clear();
    listTitleHoverKey_.clear();
    listTitleHoverRect_ = {};
    listTitleHoverPopup_ = false;
    listTitleHoverStarted_ = 0;
}

void DesktopApp::UpdateListTitleHover()
{
    if (listTitleHoverOwner_.empty()) return;
    const auto* open = GetOpenPopupWidget();
    if (!PtInRect(&listTitleHoverRect_, lastMousePoint_) || dragSession_.IsActive() ||
        HasActiveContextMenuSession() || renameController_.IsActive() ||
        IsPointOccludedByLuaWidgetPanel(lastMousePoint_) ||
        !snowdesktop::animation::RuntimeAnimationsEnabled() ||
        (listTitleHoverPopup_ ? (!IsCollectionPopupInteractive() || !open || open->id != listTitleHoverOwner_) :
            (FindWidgetIndexById(listTitleHoverOwner_) >= widgets_.size() ||
                IsPointOccludedByOpenPopup(lastMousePoint_))))
        ClearListTitleHover();
}

std::optional<float> DesktopApp::ResolveListTitleHover(const std::wstring& owner,
    const std::wstring& key, RECT viewport, bool popup, float textWidth, float width, float scale)
{
    UpdateListTitleHover();
    if (owner.empty() || !PtInRect(&viewport, lastMousePoint_)) return std::nullopt;
    if (textWidth <= width + 0.5f || dragSession_.IsActive() || HasActiveContextMenuSession() ||
        renameController_.IsActive() || !snowdesktop::animation::RuntimeAnimationsEnabled() ||
        IsPointOccludedByLuaWidgetPanel(lastMousePoint_) ||
        (popup ? !IsCollectionPopupInteractive() : IsPointOccludedByOpenPopup(lastMousePoint_)))
    {
        if (listTitleHoverOwner_ == owner && listTitleHoverPopup_ == popup) ClearListTitleHover();
        return std::nullopt;
    }
    const double now = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
    if (listTitleHoverOwner_ != owner || listTitleHoverKey_ != key || listTitleHoverPopup_ != popup)
    {
        ClearListTitleHover();
        listTitleHoverOwner_ = owner;
        listTitleHoverKey_ = key;
        listTitleHoverPopup_ = popup;
        listTitleHoverStarted_ = now;
    }
    // Selection and harmless geometry changes must not replay the title.
    listTitleHoverRect_ = viewport;
    if (!listTitleHoverFrameToken_)
    {
        listTitleHoverFrameToken_ = uiAnimationScheduler_.StartAnimation(
            popup ? snowdesktop::UiAnimationSurface::Popup : snowdesktop::UiAnimationSurface::Desktop,
            [this](double) {
                const auto ownerId = listTitleHoverOwner_;
                const bool isPopup = listTitleHoverPopup_;
                UpdateListTitleHover();
                if (isPopup)
                {
                    // A moving label only changes the popup's pixels. Its
                    // desktop backing scene and input geometry stay valid.
                    if (IsCollectionPopupHostedByFloatingWindow())
                        InvalidateFloatingPopupWindow(true);
                    else
                        InvalidateCollectionPopupAnimation(false);
                }
                else if (QueueDesktopWidgetComposition(ownerId))
                    (void)PresentQueuedDesktopWidgetComposition();
                return listTitleHoverFrameToken_ != 0;
            });
    }
    return snowdesktop::list_detail_rules::HoverTitleOffset(now - listTitleHoverStarted_, textWidth, width, scale);
}

void DesktopApp::CancelUiAnimationFrame()
{
    ClearListTitleHover();
    snowdesktop::UiScheduleToken* const tracks[] = {
        &popupAnimationFrameToken_,
        &popupFanScrollFrameToken_,
        &luaPanelAnimationFrameToken_,
        &quickNavigation_->animationFrameToken,
        &dockBounceAnimationFrameToken_,
        &dockRunningAnimationFrameToken_,
        &dockMagnificationAnimationFrameToken_,
        &pageNotifyAnimationFrameToken_,
        &pointerRecoveryFrameToken_,
        &listTitleHoverFrameToken_,
        &floatingDockHoverTailToken_,
        &desktopWidgetHoverTailToken_,
        &desktopWidgetPopupResizeTailToken_,
    };
    for (snowdesktop::UiScheduleToken* track : tracks)
    {
        if (*track)
            uiAnimationScheduler_.Cancel(*track);
        *track = 0;
    }
}
