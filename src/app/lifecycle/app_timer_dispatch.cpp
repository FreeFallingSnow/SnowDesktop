#include "ui/input/private_pointer.h"
#include "platform/application_version.h"
#include "app/app.h"
#include "app/tray/desktop_icon_visibility_menu.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_settings.h"
#include "common/l10n.h"
#include "icons/icon_library.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "settings/settings_window.h"
#include "app/features/recycle_bin_poll_state.h"
#include "app/features/steam_workshop_subscription_poll_state.h"
#include "theme/theme_workshop.h"
#include "theme/theme_library_settings.h"
#include "steam/steam_workshop_cache.h"
#include "steam/steam_workshop_account_cache.h"
#include "steam/steam_workshop_diagnostics.h"
#include "steam/steam_app_identity.h"
#include "layout/layout_scroll_save_rules.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "drag_drop/drag_input_rules.h"
#include "drag_drop/ole_drag_rules.h"
#include "layout/collection_titleless_rules.h"
#include "desktop/desktop_membership_recovery.h"
#include "platform/user_object_recovery.h"
#include "diagnostics/performance_trace.h"
#include "ui/render/ui_animation_scheduler.h"
#include <utility>

namespace
{
// A finite catalog: callback counts are received messages, not OS wakeups.
const char* HostTimerPhase(WPARAM timerId) noexcept
{
    switch (timerId)
    {
    case kRecycleBinPollTimerId: return "host.recycle_bin";
    case kDesktopHostWatchTimerId: return "host.desktop_watch";
    case kWidgetRefreshTimerId: return "host.maintenance";
    case kTaskbarRevealGuardTimerId: return "host.taskbar_guard";
    case kFloatingDockEdgeSwipeTimerId: return "host.dock_pointer";
    case kDisplayTopologyRefreshTimerId: return "host.display_refresh";
    case kShellChangeTimerId: return "host.shell_change";
    case kOleDragUiPumpTimerId: return "host.ole_pump";
    case kNativeDragHoverRecoveryTimerId: return "host.drag_recovery";
    case kCollectionPopupDwellTimerId: return "host.collection_dwell";
    case kCollectionGroupTabDwellTimerId: return "host.group_tab_dwell";
    case kDockHandoffDwellTimerId: return "host.dock_handoff";
    case kCompactCollectionHandoffDwellTimerId: return "host.compact_handoff";
    case kDockWindowPreviewHoverTimerId: return "host.preview_hover";
    case kPopupHoverTimerId: return "host.popup_hover";
    case kFolderPreviewDragDwellTimerId: return "host.folder_preview_drag_dwell";
    case kLayoutScrollSaveTimerId: return "host.layout_save";
    case kSettingsWindowRetryTimerId: return "host.settings_retry";
    case kLargeIconRetryTimerId: return "host.large_icon_retry";
    case kRenameClickTimerId: return "host.rename_click";
    case kExternalOleDragLeaveGraceTimerId: return "host.ole_leave_grace";
    case kHiddenHintTimerId: return "host.hidden_hint";
    case kWidgetAddedHintTimerId: return "host.widget_added_hint";
    default: return "host.other";
    }
}
}

// Desktop animation, dwell and maintenance timer dispatch.

void DesktopApp::PollSteamWorkshopSubscriptions(bool bypassThrottle)
{
    snowdesktop::performance::Scope trace("shared.maintenance", "steam.subscriptions");
    if (!widgetEngine_) return;

    std::optional<SteamWorkshopSubscriptionPollState::ReadyQuery> ready;
    {
        std::lock_guard lock(steamWorkshopSubscriptionPollState_->mutex);
        if (steamWorkshopSubscriptionPollState_->ready)
        {
            ready = std::move(steamWorkshopSubscriptionPollState_->ready);
            steamWorkshopSubscriptionPollState_->ready.reset();
        }
    }
    if (ready)
    {
        snowdesktop::widget::WriteSteamWorkshopDiagnostic(ready->queryId,
            "phase=poll.apply_ready");
        const bool hostReloadWouldDefer =
            shellFileOperationInFlight_ > 0 || reloading_ ||
            snowdesktop::drag_input_rules::ShouldDeferModelReload(
                dragSession_.HasContext(),
                dragDropController_.IsTransportActive());
        bool settingsCompletionReady = false;
        if (hostReloadWouldDefer)
        {
            std::lock_guard lock(
                steamWorkshopSubscriptionPollState_->mutex);
            settingsCompletionReady = std::any_of(
                steamWorkshopSubscriptionPollState_->settingsCompletions.
                    begin(),
                steamWorkshopSubscriptionPollState_->settingsCompletions.
                    end(),
                [&ready](const auto& completion) {
                    return completion.queryId <= ready->queryId;
                });
            if (settingsCompletionReady &&
                (!steamWorkshopSubscriptionPollState_->ready ||
                    steamWorkshopSubscriptionPollState_->ready->queryId <
                        ready->queryId))
            {
                steamWorkshopSubscriptionPollState_->ready =
                    std::move(*ready);
            }
        }
        if (settingsCompletionReady)
        {
            snowdesktop::widget::WriteSteamWorkshopDiagnostic(ready->queryId,
                "phase=poll.deferred reason=host_reload_busy");
            // A settings operation is complete only after ReloadItems has
            // actually reconciled the persistent desktop instance table.
            // Retain the authoritative query while drag/Shell/reload state
            // would make ReloadItems defer or return early.
            return;
        }

        bool synchronizationSucceeded = false;
        bool hostReloaded = false;
        std::wstring synchronizationMessage;
        if (ready->snapshot.CanSynchronize())
        {
            const auto result = [&] {
                snowdesktop::performance::Scope applyTrace("shared.maintenance", "steam.apply");
                return widgetEngine_->ApplySteamWorkshopSubscriptions(
                    ready->snapshot, ready->catalog, ready->plan);
            }();
            if (result.Changed())
            {
                ReloadItems(false);
                hostReloaded = true;
            }
            if (result.errors.empty())
            {
                std::string warnings = ready->snapshot.warning;
                for (const auto& warning : result.warnings)
                {
                    if (!warnings.empty()) warnings += " | ";
                    warnings += warning;
                }
                if (warnings != steamWorkshopSubscriptionLastError_)
                {
                    steamWorkshopSubscriptionLastError_ = warnings;
                    if (!warnings.empty())
                    {
                        const std::wstring message = Utf8ToWide(
                            "Steam Workshop subscription sync skipped: " + warnings);
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Steam, message.c_str(), DiagnosticLogLevel::Warning);
                    }
                }
                synchronizationSucceeded = true;
                synchronizationMessage = _LW(
                    "settings.widgets.source.syncCompleted");
            }
            else
            {
                std::string combined;
                for (const auto& error : result.errors)
                {
                    if (!combined.empty()) combined += " | ";
                    combined += error;
                }
                if (combined != steamWorkshopSubscriptionLastError_)
                {
                    steamWorkshopSubscriptionLastError_ = combined;
                    const std::wstring message = Utf8ToWide(
                        "Steam Workshop subscription sync: " + combined);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Steam, message.c_str(), DiagnosticLogLevel::Error);
                }
                synchronizationMessage = Utf8ToWide(combined);
            }
        }
        else if (!ready->snapshot.error.empty())
        {
            synchronizationMessage = Utf8ToWide(ready->snapshot.error);
            if (ready->snapshot.error !=
                steamWorkshopSubscriptionLastError_)
            {
                steamWorkshopSubscriptionLastError_ =
                    ready->snapshot.error;
                const std::wstring message = Utf8ToWide(
                    "Steam Workshop subscription query: " +
                    ready->snapshot.error);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Steam, message.c_str(),
                    snowdesktop::widget::SteamWorkshopQueryFailureLogLevel(ready->snapshot.error));
            }
        }
        if (synchronizationMessage.empty())
            synchronizationMessage = _LW(
                "settings.widgets.source.syncFailed");
        std::vector<SteamWorkshopSubscriptionPollState::
            SettingsCompletion> completions;
        {
            std::lock_guard lock(
                steamWorkshopSubscriptionPollState_->mutex);
            auto& pending = steamWorkshopSubscriptionPollState_->
                settingsCompletions;
            auto item = pending.begin();
            while (item != pending.end())
            {
                if (item->queryId <= ready->queryId)
                {
                    completions.push_back(std::move(*item));
                    item = pending.erase(item);
                }
                else
                {
                    ++item;
                }
            }
        }
        snowdesktop::widget::InstalledPackageCatalog reconciledPackages;
        const auto targetRemoved = [&](const auto& completion) {
            const auto& expectedId = completion.expectedUnsubscribedPublishedFileId;
            if (expectedId.empty() || std::any_of(ready->snapshot.subscribedPublishedFileIds.begin(),
                    ready->snapshot.subscribedPublishedFileIds.end(), [&](const auto& value) {
                        return snowdesktop::widget::SteamPublishedFileId(value) == expectedId;
                    })) return false;
            if (!reconciledPackages)
            {
                snowdesktop::performance::Scope packagesTrace("shared.maintenance", "steam.unsubscribe_packages");
                reconciledPackages = WidgetEngine::SnapshotWidgetPackageCatalog();
            }
            return std::none_of(reconciledPackages->begin(), reconciledPackages->end(),
                [&](const auto& package) {
                    if (package.builtin || package.development) return false;
                    return (package.source.providerId == "steam-workshop" &&
                        snowdesktop::widget::SteamPublishedFileId(package.source.externalItemId) == expectedId) ||
                        std::find(completion.expectedRemovedPackageIds.begin(),
                            completion.expectedRemovedPackageIds.end(), package.manifest.id) !=
                                completion.expectedRemovedPackageIds.end();
                });
        };
        if (ready->snapshot.CanSynchronize() && !hostReloaded &&
            std::any_of(completions.begin(), completions.end(), targetRemoved))
        {
            // Run the same host reconciliation pass even if the managed
            // package was already absent. Completion means both the package
            // registry have been coordinated. Persisted desktop instances are
            // intentionally retained as placeholders, matching local package
            // uninstall semantics so reinstalling can restore their layout.
            ReloadItems(false);
            hostReloaded = true;
        }
        if (settingsWindow_)
        {
            snowdesktop::performance::Scope settingsTrace("shared.maintenance", "steam.settings_refresh");
            settingsWindow_->RefreshWidgetsPage();
        }
        snowdesktop::widget::WriteSteamWorkshopDiagnostic(ready->queryId,
            "phase=poll.reconciled success=" + std::to_string(synchronizationSucceeded) +
            " hostReloaded=" + std::to_string(hostReloaded));

        bool awaitingReconciliation = false;
        for (auto& completion : completions)
        {
            if (!completion.done)
                continue;
            bool completionSucceeded = synchronizationSucceeded;
            std::wstring completionMessage = synchronizationMessage;
            // An accepted unsubscribe concerns this item, not every update in
            // the same reconciliation. A different package may need permission
            // review even though this item's package was removed successfully.
            const auto& itemId = completion.expectedUnsubscribedPublishedFileId;
            const auto subscribers = ready->snapshot.subscriberAccountIds.find(itemId);
            const bool otherSubscribed = subscribers != ready->snapshot.subscriberAccountIds.end() &&
                std::any_of(subscribers->second.begin(), subscribers->second.end(),
                    [&](const auto& id) { return id != completion.expectedSteamAccountId; });
            if (!itemId.empty() && (otherSubscribed ||
                completion.expectedSteamAccountId != ready->snapshot.activeSteamAccountId))
            {
                completionSucceeded = true;
                completionMessage = _LW("settings.widgets.workshop.unsubscribedKeptComponent");
            }
            else if (ready->snapshot.CanSynchronize() &&
                !completion.expectedUnsubscribedPublishedFileId.empty())
            {
                completionSucceeded = targetRemoved(completion);
                // Let the settings page use its operation-specific success
                // message instead of reporting success for the entire sync.
                completionMessage.clear();
                if (!completionSucceeded)
                {
                    completionMessage = _LW(
                        "settings.widgets.workshop.unsubscribeNotReconciled");
                }
            }
            if (!completionSucceeded &&
                !completion.expectedUnsubscribedPublishedFileId.empty())
            {
                const auto now = std::chrono::steady_clock::now();
                if (completion.reconciliationDeadline == std::chrono::steady_clock::time_point{})
                    completion.reconciliationDeadline = now + std::chrono::seconds(10);
                if (now < completion.reconciliationDeadline)
                {
                    // Steam's accepted callback can precede its local cache
                    // writes. Retain this operation for a fresh query; never
                    // issue the remote unsubscribe again or spin here.
                    std::lock_guard lock(steamWorkshopSubscriptionPollState_->mutex);
                    completion.queryId = steamWorkshopSubscriptionPollState_->nextQueryId;
                    steamWorkshopSubscriptionPollState_->settingsCompletions.push_back(std::move(completion));
                    steamWorkshopSubscriptionPollState_->refreshPending.store(true);
                    awaitingReconciliation = true;
                    continue;
                }
            }
            completion.done(completionSucceeded
                    ? snowdesktop::winui::WidgetsPageHostOperationResult::
                          Success(true, completionMessage)
                    : snowdesktop::winui::WidgetsPageHostOperationResult::
                          Failure(completionMessage));
        }
        // The regular host timer (or a real file change) drives the next
        // query. Do not immediately launch a fresh query from this ready event.
        if (awaitingReconciliation) return;
    }

    if (steamWorkshopSubscriptionPollState_->queryInFlight.load())
    {
        if (bypassThrottle)
            steamWorkshopSubscriptionPollState_->refreshPending.store(
                true);
        return;
    }
    bypassThrottle = bypassThrottle || steamWorkshopSubscriptionPollState_->
        refreshPending.exchange(false);
    const DWORD now = GetTickCount();
    if (!bypassThrottle && steamWorkshopSubscriptionLastQueryTick_ != 0 &&
        now - steamWorkshopSubscriptionLastQueryTick_ <
            kSteamWorkshopSubscriptionFallbackPollIntervalMs)
        return;
    steamWorkshopSubscriptionLastQueryTick_ = now;
    snowdesktop::performance::Scope prepareTrace("shared.maintenance", "steam.prepare");
    {
        snowdesktop::performance::Scope iconTrace("shared.maintenance", "steam.prepare.icons");
        snowdesktop::IconLibraryRequest iconRequest;
        iconRequest.action = "autoSyncSubscriptions";
        (void)EditIconLibrary(iconRequest);
    }
    std::string locale = Locale::Instance().GetEffectiveLanguage();
    auto installedPackages = [] {
        snowdesktop::performance::Scope packagesTrace("shared.maintenance", "steam.prepare.packages");
        return WidgetEngine::SnapshotWidgetPackageCatalog();
    }();
    auto [subscriptionHistory, libraryHistory] = [] {
        snowdesktop::performance::Scope historyTrace("shared.maintenance", "steam.prepare.histories");
        return std::pair(WidgetEngine::GetSteamWorkshopSubscriptionHistory(),
            WidgetEngine::GetSteamWorkshopLibrarySubscriptionHistory());
    }();
    auto offlineUninstalls = WidgetEngine::GetSteamWorkshopOfflineUninstalls();
    auto packageStaging =
        WidgetEngine::GetWidgetPackagePaths().staging;
    const auto state = steamWorkshopSubscriptionPollState_;
    const HWND notifyWindow = hwnd_;
    std::uint64_t queryId = 0;
    std::vector<std::pair<std::string, std::string>> confirmedUnsubscriptions;
    {
        std::lock_guard lock(state->mutex);
        queryId = state->nextQueryId++;
        for (const auto& completion : state->settingsCompletions)
            if (completion.queryId <= queryId &&
                !completion.expectedUnsubscribedPublishedFileId.empty())
                confirmedUnsubscriptions.emplace_back(completion.expectedSteamAccountId,
                    completion.expectedUnsubscribedPublishedFileId);
        state->activeQueryId = queryId;
        state->queryInFlight.store(true);
    }
    std::thread([state, notifyWindow, queryId, locale = std::move(locale),
        installedPackages = std::move(installedPackages),
        subscriptionHistory = std::move(subscriptionHistory),
        libraryHistory = std::move(libraryHistory), packageStaging = std::move(packageStaging),
        offlineUninstalls = std::move(offlineUninstalls),
        confirmedUnsubscriptions = std::move(confirmedUnsubscriptions)]() mutable
    {
        snowdesktop::performance::Scope queryTrace("shared.maintenance", "steam.query.worker");
        const auto trace = [queryId](std::string_view message) {
            snowdesktop::widget::WriteSteamWorkshopDiagnostic(queryId, message);
        };
        trace(std::string("phase=poll.begin host=") + snowdesktop::ApplicationVersion() +
            " registered=" +
            std::to_string(installedPackages->size()));
        trace("phase=theme_probe.begin");
        // Theme reconciliation consumes only Steam's local manifests and
        // completed downloads.
        try
        {
            using namespace snowdesktop;
            themes::Library library; std::string error;
            bool relevant = themes::Load(themes::LibraryPath(), library, error) && !library.workshop.empty();
            const auto account = widget::ReadSteamActiveUserSteamId();
            const auto roots = widget::DiscoverSteamLibraryRoots(kSnowDesktopSteamAppId, error);
            const auto cache = widget::ReadCurrentSteamWorkshopLocalCache(roots, kSnowDesktopSteamAppId);
            for (const auto& item : cache.readyItems)
            {
                std::error_code ec;
                relevant = relevant || std::filesystem::is_regular_file(item.contentDirectory / L"package.snowtheme", ec);
            }
            if (relevant && account == widget::ReadSteamActiveUserSteamId())
                (void)themes::workshop::SyncLocal(cache, account,
                    themes::LibraryPath(), library, error);
        }
        catch (...) { /* Failed/partial queries never remove installed themes. */ }
        trace("phase=theme_probe.end");
        auto snapshot =
            WidgetEngine::QuerySteamWorkshopSubscriptions(locale, queryId, offlineUninstalls);
        // Completions are queued only after the bridge accepts the user's
        // unsubscribe, and this query began after that acknowledgement.
        const auto activeAccount = confirmedUnsubscriptions.empty()
            ? std::string{} : snowdesktop::widget::ReadSteamActiveUserAccountId();
        for (const auto& [accountId, itemId] : confirmedUnsubscriptions)
        {
            if (accountId == activeAccount && accountId == snapshot.activeSteamAccountId &&
                !std::binary_search(snapshot.unverifiedPublishedFileIds.begin(),
                    snapshot.unverifiedPublishedFileIds.end(), itemId))
                snapshot.confirmedUnsubscribedPublishedFileIds.push_back(itemId);
        }
        snowdesktop::widget::ResolveSteamWorkshopSubscriptionRemovals(
            snapshot, subscriptionHistory, *installedPackages, libraryHistory);
        auto plan = WidgetEngine::PrepareSteamWorkshopSubscriptionArtifacts(snapshot,
            *installedPackages, packageStaging, offlineUninstalls);
        {
            std::lock_guard lock(state->mutex);
            state->ready = SteamWorkshopSubscriptionPollState::ReadyQuery{
                queryId, std::move(snapshot), std::move(installedPackages), std::move(plan)};
            if (state->activeQueryId == queryId)
                state->activeQueryId = 0;
            state->queryInFlight.store(false);
        }
        trace("phase=poll.ready");
        if (notifyWindow)
            PostMessageW(notifyWindow,
                kSteamWorkshopSubscriptionReadyMessage, 0, 0);
    }).detach();
}

void DesktopApp::RefreshDwellDragTarget(POINT clientPoint)
{
    using snowdesktop::ole_drag_rules::DwellTargetRefreshRoute;
    const DwellTargetRefreshRoute route =
        snowdesktop::ole_drag_rules::SelectDwellTargetRefreshRoute(
            dragDropController_.IsSelfDragActive(),
            dragDropController_.IsExternalDragActive());
    if (route == DwellTargetRefreshRoute::NativePointer)
    {
        OnMouseMoveAt(0, clientPoint);
        return;
    }

    DWORD keyState = MK_LBUTTON;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000)
        keyState |= MK_CONTROL;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000)
        keyState |= MK_ALT;
    if (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) & 0x8000)
        keyState |= MK_SHIFT;
    if (route == DwellTargetRefreshRoute::ExternalLocalFeedback)
    {
        // External OLE sources may not issue another DragOver callback while
        // the pointer is stationary. Re-resolve only SnowDesktop's local
        // target and hint so the completed dwell becomes visible and is also
        // retained for Drop, without re-entering the source's OLE loop.
        RefreshDragTargetAt(clientPoint, static_cast<int>(
            keyState & (MK_CONTROL | MK_ALT | MK_SHIFT)));
        return;
    }
    if (route != DwellTargetRefreshRoute::SelfOleDragOver)
        return;

    POINT screenPoint = clientPoint;
    ClientToScreen(hwnd_, &screenPoint);
    DWORD effect = DROPEFFECT_COPY |
        DROPEFFECT_MOVE | DROPEFFECT_LINK;
    HandleOleDragOver(
        keyState,
        POINTL{ screenPoint.x, screenPoint.y },
        &effect);
}

void DesktopApp::QueueBarWidgetMenuCatalogueUpdate(bool filesChanged, UINT delay)
{
    barWidgetCatalogueFilesChanged_ |= filesChanged;
    if (!widgetEngine_ || barWidgetCatalogueTask_ || exitRequested_) return;
    barWidgetCatalogueTask_ = uiAnimationScheduler_.ScheduleOnce(delay, [this](auto) {
        barWidgetCatalogueTask_ = 0;
        if (!widgetEngine_ || exitRequested_) return;
        if (HasActiveContextMenuSession() || mouseDown_ || barWidgetPointer_.dragging ||
            widgetAction_ != WidgetAction::None || dragSession_.HasContext() ||
            dragDropController_.IsTransportActive())
        {
            QueueBarWidgetMenuCatalogueUpdate(false, 150);
            return;
        }
        if (std::exchange(barWidgetCatalogueFilesChanged_, false))
        {
            std::string error;
            if (!WidgetEngine::RefreshWidgetPackages(error))
                OutputDebugStringW((L"Widget catalog refresh failed: " + Utf8ToWide(error) + L"\n").c_str());
        }
        if (widgetEngine_->MaintainBarMenuCatalogue())
            QueueBarWidgetMenuCatalogueUpdate();
    });
}

void DesktopApp::OnTimer(WPARAM timerId)
{
    snowdesktop::performance::Scope timerTrace("timer.callback", HostTimerPhase(timerId));
    if (timerId == kLayoutScrollSaveTimerId)
    {
        if (controlHwnd_) KillTimer(controlHwnd_, kLayoutScrollSaveTimerId);
        if (!layoutScrollSave_.Pending()) return;
        const auto now = snowdesktop::LayoutScrollSave::Clock::now();
        // Never persist an intermediate drag/transport model. The pending
        // flag still protects explicit backup/settings/exit save boundaries.
        const bool interactionActive = !snowdesktop::CanFlushScrollLayout(
            reloading_, dragSession_.HasContext(),
            dragDropController_.IsTransportActive(),
            widgetAction_ != WidgetAction::None);
        if (!layoutScrollSave_.Due(now) || interactionActive)
        {
            const UINT delay = interactionActive
                ? snowdesktop::LayoutScrollSave::QuietMilliseconds
                : layoutScrollSave_.Delay(now);
            if (!controlHwnd_ || !SetTimer(controlHwnd_, kLayoutScrollSaveTimerId,
                    delay, nullptr))
            {
                CancelDeferredLayoutSave();
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Steam, L"Scroll layout save timer unavailable; layout remains pending",
                    DiagnosticLogLevel::Warning);
            }
            return;
        }
        SaveLayoutSlots(true, true);
        return;
    }
    if (timerId == kRenameClickTimerId)
    {
        OnRenameClickTimer();
        return;
    }
    if (timerId == kLargeIconRetryTimerId)
    {
        KillTimer(controlHwnd_, kLargeIconRetryTimerId);
        for (size_t index = 0; index < items_.size(); ++index)
            if (items_[index].largeIcon) RequestLargeIconAsset(index);
        return;
    }
    if (timerId == kExternalOleDragLeaveGraceTimerId)
    {
        FinalizePendingExternalOleDragLeave();
        return;
    }

    if (timerId == kSettingsWindowRetryTimerId)
    {
        if (controlHwnd_ && IsWindow(controlHwnd_))
            KillTimer(controlHwnd_, kSettingsWindowRetryTimerId);
        TryShowPendingSettingsWindow();
        return;
    }

    if (timerId == kOleDragUiPumpTimerId)
    {
        if (!dragDropController_.IsSelfDragActive())
        {
            if (hwnd_ && IsWindow(hwnd_))
                KillTimer(hwnd_, kOleDragUiPumpTimerId);
            return;
        }

        // DoDragDrop dispatches window messages but does not return control to
        // DesktopApp::Run. Bridge its nested loop to the waitable scheduler so
        // popup/hit animations and their completion callbacks keep advancing.
        HANDLE animationWait = uiAnimationScheduler_.WaitHandle();
        if (animationWait &&
            WaitForSingleObject(animationWait, 0) == WAIT_OBJECT_0)
        {
            uiAnimationScheduler_.DispatchDue();
        }
        FlushPendingCompositionCommit();
        FlushPendingQuickNavigationCompositionCommit();
        return;
    }

    if (timerId == kNativeDragHoverRecoveryTimerId)
    {
        if (widgetAction_ == WidgetAction::Move)
        {
            if (mouseDownWidgetIndex_ < widgets_.size() &&
                widgets_[mouseDownWidgetIndex_].type == DesktopWidgetType::LuaStack)
            {
                if (WantsLuaStackMemberDrag() != luaStackMemberDrag_.Armed())
                {
                    RefreshDragHintFromKeyboard();
                    return;
                }
                if (luaStackMemberDrag_.Armed()) return;
            }
            if (mouseDownWidgetIndex_ < widgets_.size() &&
                widgetPairTargetIndex_ < widgets_.size())
            {
                namespace pair = snowdesktop::widget_pair_drop;
                auto action = pair::ResolveAction(pair::GetOptions(
                    widgets_[mouseDownWidgetIndex_].type, widgets_[widgetPairTargetIndex_].type),
                    (snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) & 0x8000) != 0,
                    (snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) & 0x8000) != 0,
                    (snowdesktop::private_pointer::AsyncKeyState(VK_MENU) & 0x8000) != 0);
                if ((action == pair::Action::CreateCollectionGroup ||
                     action == pair::Action::CreateFileGroup ||
                     action == pair::Action::CreateLuaStack) &&
                    !GetWidgetPairGroupSpan(mouseDownWidgetIndex_, widgetPairTargetIndex_))
                    action = pair::Action::None;
                if (action != widgetPairAction_)
                    RefreshDragHintFromKeyboard();
            }
            return;
        }
        if (!dragSession_.IsActive())
        {
            if (hwnd_ && IsWindow(hwnd_))
                KillTimer(hwnd_, kNativeDragHoverRecoveryTimerId);
            return;
        }
        const bool nativePointerDown = !dragDropController_.IsTransportActive() &&
            (snowdesktop::private_pointer::AsyncKeyState(PointerGestureVirtualKey()) & 0x8000) != 0;
        // Dock hosts do not always own keyboard focus. External drags also
        // report only modifiers in their OLE key state, so sample Space here.
        if ((nativePointerDown || dragDropController_.IsExternalDragActive()) &&
            (snowdesktop::private_pointer::AsyncKeyState(VK_SPACE) & 0x8000) &&
            DockContainer::PreviewFreeOrderForDrag(*this)) return;
        if (!nativePointerDown) return;

        POINT recoveredPoint{};
        if (TryGetNativeDragHoverPointFromCursor(
                recoveredPoint))
        {
            if (GetWidgetPairDragSource().widgetIndex < widgets_.size())
                RefreshDragHintFromKeyboard();
            UpdateCollectionPopupDwell(recoveredPoint);
            UpdateCollectionGroupTabDwell(recoveredPoint);
        }
        return;
    }

    if (timerId == kDisplayTopologyRefreshTimerId)
    {
        if (controlHwnd_ && IsWindow(controlHwnd_))
            KillTimer(controlHwnd_, kDisplayTopologyRefreshTimerId);
        if (hwnd_ && IsWindow(hwnd_))
            KillTimer(hwnd_, kDisplayTopologyRefreshTimerId);
        RefreshDisplayTopologyIfChanged();
    }
    else if (timerId == kShellChangeTimerId)
    {
        KillTimer(hwnd_, kShellChangeTimerId);
        if (shellFileOperationInFlight_ > 0)
            return;
        const bool deferForDrag =
            snowdesktop::drag_input_rules::ShouldDeferModelReload(
                dragSession_.HasContext(),
                dragDropController_.IsTransportActive());
        const bool contextMenuActive = HasActiveContextMenuSession();
        const bool trayIconRefresh = contextMenuActive && !layoutReload_.Pending() &&
            pendingRenames_.empty() && !nativeMenuSession_ && shellPopupMenuLayerDepth_ == 0 &&
            snowdesktop::tray_context_menu::AllowsDesktopIconRefresh(snowdesktop::modern_menu::ActiveRootWindow());
        if (mouseDown_ || reloading_ || deferForDrag ||
            renameController_.IsActive() || (contextMenuActive && !trayIconRefresh) ||
            (dockWindowTransition_ && dockWindowTransition_->IsActive()))
        {
            SetTimer(hwnd_, kShellChangeTimerId,
                kShellChangeDebounceMs, nullptr);
            return;
        }
        if (!contextMenuActive)
        {
            ApplyPendingRenames();
            if (shellDockFolderPopupRefreshPending_)
                RefreshDockFolderPopup();
        }
        if (shellReloadPending_)
            RefreshShellItemsAsync();
    }
    else if (timerId == kRecycleBinPollTimerId)
    {
        // 兜底轮询。当前轻量检测为毫秒级，间隔保持 2s；
        // 自适应退避为防御性兜底：若未来检测变慢（如恢复
        // SHQueryRecycleBinW 全量统计），间隔按耗时自动拉长，
        // 保证每秒 CPU 占用率不随回收站内容膨胀而增长。
        const DWORD duration =
            recycleBinPollState_->lastQueryDurationMs.load();
        UINT nextInterval = kRecycleBinPollIntervalMs;
        if (duration >= 30000)
            nextInterval = kRecycleBinPollHugeIntervalMs;
        else if (duration >= 5000)
            nextInterval = kRecycleBinPollVeryLongIntervalMs;
        else if (duration >= 1000)
            nextInterval = kRecycleBinPollLongIntervalMs;
        else if (duration >= 200)
            nextInterval = kRecycleBinPollMediumIntervalMs;
        if (nextInterval != recycleBinPollIntervalMs_ &&
            hwnd_ && IsWindow(hwnd_))
            SetTimer(hwnd_, kRecycleBinPollTimerId,
                nextInterval, nullptr);
        recycleBinPollIntervalMs_ = nextInterval;
        CheckRecycleBinStatus();
    }
    else if (timerId == kDesktopHostWatchTimerId)
    {
        // Sample before maintenance can request more windows/hooks. The timer
        // already exists, so recovery remains reachable when USER creation fails.
        static snowdesktop::user_object_recovery::Monitor resourceRecovery;
        static const DWORD userQuota = snowdesktop::user_object_recovery::ProcessQuota();
        const auto safeToRestart = [this] { return startupInitializationComplete_ && desktopItemsReady_ &&
            !exitRequested_ && !preparedRestart_ && !reloading_ && !layoutReload_.Pending() &&
            shellFileOperationInFlight_ == 0 && pendingRenames_.empty() &&
            !dragSession_.HasContext() && !dragDropController_.IsTransportActive() &&
            !mouseDown_ && !marqueeActive_ && !middleButtonWidgetMove_ &&
            !detailColumnResizeActive_ && !luaWidgetPanelMouseDown_ &&
            widgetAction_ == WidgetAction::None && !renameController_.IsActive() && !luaInlineEdit_ &&
            shellPopupMenuLayerDepth_ == 0 && !snowdesktop::modern_menu::IsActive() &&
            !settingsWindowOpening_ && !snowdesktop::private_pointer::Capture(); };
        if (resourceRecovery.Poll(GetTickCount64(), userQuota, safeToRestart(),
                [] { return GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS); },
                [this, &safeToRestart] { return SaveLayoutSlots(false) && safeToRestart(); },
                [](ULONGLONG now) { return snowdesktop::user_object_recovery::ReserveRestart(now); },
                [this, &safeToRestart] { return safeToRestart() && RequestRestart(); },
                [](snowdesktop::user_object_recovery::Event event,
                    DWORD count, DWORD quota, LSTATUS error) {
                    using Event = snowdesktop::user_object_recovery::Event;
                    const wchar_t* phase = event == Event::Pressure ? L"pressure" :
                        event == Event::CheckpointFailed ? L"checkpoint-declined" :
                        event == Event::RestartLimited ? L"restart-limited" :
                        event == Event::CallbackFailed ? L"callback-failed" :
                        event == Event::Restarting ? L"restarting" : L"restart-failed";
                    wchar_t message[256]{};
                    swprintf_s(message,
                        L"UserObjectRecovery phase=%ls pid=%lu userObjects=%lu quota=%lu error=%ld",
                        phase, GetCurrentProcessId(), count, quota, error);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Steam, message, DiagnosticLogLevel::Warning);
                }))
            return;
        PollInitialShellRead();
        DrainBackgroundShellWork();
        if (desktopItemsReady_ && !reloading_ && !layoutReload_.Pending() &&
            shellFileOperationInFlight_ == 0 && !dragSession_.HasContext() &&
            !dragDropController_.IsTransportActive() &&
            snowdesktop::desktop_membership_recovery::PruneExpired(
                widgets_, snowdesktop::desktop_membership_recovery::NowSeconds()))
            SaveLayoutSlots();
        RefreshIconBitmapResolution();
        ScheduleIconCustomizationCleanup();
        // A failed mapped-folder icon has a retry deadline. Wake a stationary
        // Dock from the existing maintenance timer too, not only from hover or
        // unrelated repaints. Read advances an expired ticket once; the async
        // queue still coalesces that request while its Shell provider runs.
        for (const auto& entry : dockEntries_)
        {
            if (entry.type != DockEntryType::FolderMapping) continue;
            const auto index = FindWidgetIndexById(entry.reference);
            if (index >= widgets_.size()) continue;
            const auto key = ToUpperInvariant(entry.reference + L"\n" +
                widgets_[index].sourceFolderPath);
            if (!dockFolderBitmapCache_.Read(key, std::to_wstring(GetMaximumShellIconBitmapSize())).fresh)
            {
                InvalidateDockRects();
                break;
            }
        }
        // Retry registration independently of desktop window attachment.
        if (startupInitializationComplete_ && !desktopStartupPresentationPending_ && !exitRequested_)
            AddTrayIcon();
        // Restore the Explorer-owned desktop host first. Hook injection can
        // take time while the new taskbar XAML tree is still starting up.
        WatchDesktopHost();
        const DWORD now = GetTickCount();
        if (IsSystemTaskbarHookRequired(dockSettings_) &&
            (systemTaskbarBackdropRefreshTick_ == 0 ||
                now - systemTaskbarBackdropRefreshTick_ >= 1500))
        {
            RefreshSystemTaskbarAppearance(true);
        }
    }
    else if (timerId == kWidgetRefreshTimerId)
    {
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "screen_time.observe");
            ObserveScreenTime();
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "desktop.idle_hide");
            UpdateDesktopIdleHide();
        }
        // This periodic sample may restore hover after a missed mouse message,
        // but its reconcile mode still enforces the foreground-settle delay in
        // case the free-running timer lands inside the WindowFromPoint race.
        // The immediate foreground callback remains deactivation-only.
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "desktop.hover_reconcile");
            // A modern menu can stay open while the desktop receives normal
            // pointer moves. Preserve that hover while the live hit still
            // agrees with the last sample; the fallback still clears a leave
            // that the menu loop may have consumed.
            POINT cursorPoint{};
            const bool retainMenuHover = snowdesktop::modern_menu::IsActive() &&
                TryGetDesktopHoverPointFromCursor(cursorPoint) &&
                cursorPoint.x == lastMousePoint_.x && cursorPoint.y == lastMousePoint_.y;
            if (!retainMenuHover)
            {
                ReconcileDesktopHoverState(
                    snowdesktop::desktop_hover_rules::
                        ReconcileMode::AllowActivationAfterForegroundSettle);
            }
        }
        // Keep display hot-plug recovery independent from the hidden control
        // window's host-watch timer. Some display-driver paths leave that
        // timer alive but do not deliver its low-priority WM_TIMER promptly.
        PollDisplayTopology();
        if (quickNavigation_->open && quickNavigation_->searchType == QuickNavigationSearchType::Settings &&
            GetTickCount64() - quickNavigation_->settingsRefreshTick >= 1000)
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "navigation.settings_refresh");
            quickNavigation_->settingsRefreshTick = GetTickCount64();
            const auto previous = quickNavigation_->settingsResults;
            const auto selection = quickNavigation_->listSelection;
            RefreshQuickNavigationTypedResults();
            if (previous == quickNavigation_->settingsResults) quickNavigation_->listSelection = selection;
            else { if (quickNavigation_->collapsed) PositionQuickNavigationWindow(); InvalidateQuickNavigationWindow(); }
        }
        if (widgetEngine_)
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "runtime.tick");
            // Provider and task completions can invalidate a widget synchronously
            // here, outside the animation scheduler's timer dispatch.
            struct MaintenanceScope
            {
                bool& active;
                bool previous;
                explicit MaintenanceScope(bool& value) : active(value), previous(std::exchange(value, true)) {}
                ~MaintenanceScope() { active = previous; }
            } maintenance(widgetRuntimeMaintenanceActive_);
            widgetEngine_->TickRuntime();
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "hidden_surfaces.trim");
            TrimHiddenDesktopWidgetSurfaces();
        }
        if (uiAnimationScheduler_.DiagnosticsEnabled())
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "diagnostics.publish");
            PublishHomeAboutStatus();
        }
        PollSteamWorkshopSubscriptions();
        const DWORD now = GetTickCount();
        const DWORD foregroundTick =
            dockForegroundChangedTick_.load();
        // Foreground feedback only changes the state of tracked windows.
        // Membership changes arrive through their own notifications.
        if (generalSettings_.dockEnabled && foregroundTick != dockRunningWindowsForegroundTick_)
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "dock.foreground");
            RefreshDockForegroundState();
        }
        const DWORD windowStateTick =
            dockWindowListChangedTick_.load();
        const bool dockStateChanged =
            windowStateTick != dockRunningWindowsStateTick_;
        constexpr DWORD fallbackDiscoveryIntervalMs = 10000;
        constexpr DWORD maxFallbackDeferralMs = 3000;
        constexpr ULONGLONG dockHoverQuietIntervalMs = 100;
        const DWORD discoveryAge = now - dockRunningWindowsRefreshTick_;
        const bool fallbackRefreshDue = dockRunningWindowsRefreshTick_ == 0 ||
            discoveryAge >= fallbackDiscoveryIntervalMs;
        if (generalSettings_.dockEnabled &&
            (dockStateChanged || fallbackRefreshDue))
        {
            const bool canDeferFallback = !dockStateChanged &&
                dockRunningWindowsRefreshTick_ != 0 &&
                discoveryAge < fallbackDiscoveryIntervalMs + maxFallbackDeferralMs &&
                floatingDockHoverTargetOwner_ && floatingDockLastPointerPresentTick_ != 0;
            const auto pointerNow = canDeferFallback ? static_cast<ULONGLONG>(
                snowdesktop::UiAnimationScheduler::MonotonicMilliseconds()) : 0;
            const bool recentlyPresentedDockHover = canDeferFallback &&
                pointerNow >= floatingDockLastPointerPresentTick_ &&
                pointerNow - floatingDockLastPointerPresentTick_ < dockHoverQuietIntervalMs;
            if (recentlyPresentedDockHover)
                snowdesktop::performance::Value("dock", "running.fallback_deferred", {}, 1);
            else
            {
                snowdesktop::performance::Value("shared.maintenance", dockStateChanged
                    ? "dock.discovery.dirty" : "dock.discovery.fallback", {}, 1);
                RefreshDockRunningWindows();
            }
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "dock.minimize_targets");
            UpdateDockExternalMinimizeTargets();
        }
        RefreshDockTaskThumbnails();
    }
    else if (timerId == kDockWindowPreviewHoverTimerId)
    {
        OnDockWindowPreviewHoverTimer();
    }
    else if (timerId == kFloatingDockEdgeSwipeTimerId)
    {
        UpdateFloatingDockEdgeSwipe();
    }
    else if (timerId == kTaskbarRevealGuardTimerId)
    {
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "dock.start_menu");
            UpdateDockStartMenu();
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "taskbar.diagnostics.poll");
            snowdesktop::dock_taskbar_diagnostics::Poll();
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "show_desktop.guard");
            UpdateSystemShowDesktopLayerGuard();
        }
        {
            snowdesktop::performance::Scope trace("shared.maintenance", "taskbar.diagnostics.drain");
            snowdesktop::dock_taskbar_diagnostics::PollNativeAutoHideTrace();
        }
        const DWORD now = GetTickCount();
        const DWORD foregroundTick = dockForegroundChangedTick_.load();
        const DWORD windowStateTick =
            windowObservationRevision_.load();
        const bool foregroundChanged = foregroundTick != 0 &&
            foregroundTick != systemTaskbarBackdropForegroundTick_;
        const bool windowStateChanged = windowStateTick !=
            observedWindowRevision_;
        const bool observeDesktopWindows = customDesktopVisible_ ||
            generalSettings_.statusBar.enabled ||
            (generalSettings_.dockEnabled &&
                dockSettings_.HasAppearanceScenes());
        const bool taskbarObserverActive = IsSystemTaskbarHookRequired(dockSettings_);
        const bool windowStateRefreshDue =
            windowStateChanged &&
            (windowObservationTick_ == 0 ||
                now - windowObservationTick_ >= (observeDesktopWindows ? 100u : 250u));
        if ((observeDesktopWindows || taskbarObserverActive) &&
            (windowStateRefreshDue || windowObservationTick_ == 0 ||
                now - windowObservationTick_ >= 1000))
            RefreshWindowObservations();
        const bool foregroundSettling = foregroundTick != 0 &&
            now - foregroundTick <= 400 &&
            now - systemTaskbarBackdropRefreshTick_ >= 100;
        // Reconcile guard ownership after Dock/display changes and external
        // auto-hide changes, including when appearance effects are disabled.
        const bool controlRefreshDue = now - systemTaskbarBackdropRefreshTick_ >= 1000;
        if (controlRefreshDue || (taskbarObserverActive &&
            (foregroundChanged || windowStateRefreshDue ||
                taskbarAppliedMonitorSceneRevision_ != monitorSceneRevision_ ||
                foregroundSettling)))
        {
            if (controlRefreshDue)
                snowdesktop::performance::Value("shared.taskbar", "guard.control_due", {}, 1);
            if (foregroundChanged)
                snowdesktop::performance::Value("shared.taskbar", "guard.foreground_changed", {}, 1);
            if (windowStateRefreshDue)
                snowdesktop::performance::Value("shared.taskbar", "guard.window_dirty_due", {}, 1);
            if (foregroundSettling)
                snowdesktop::performance::Value("shared.taskbar", "guard.foreground_settling", {}, 1);
            RefreshSystemTaskbarAppearance(false, !controlRefreshDue);
            systemTaskbarBackdropForegroundTick_ = foregroundTick;
        }
        else snowdesktop::performance::Value("shared.maintenance", "taskbar.refresh.not_due", {}, 1);
    }
    else if (timerId == kPopupHoverTimerId)
    {
        if (!popupHoverTimerArmed_) return;
        POINT point{};
        if (TryGetDesktopHoverPointFromCursor(point)) UpdatePopupHover(point, true);
        else CancelPopupHover();
    }
    else if (timerId == kFolderPreviewDragDwellTimerId)
    {
        POINT point{};
        if (TryGetNativeDragHoverPointFromCursor(point)) UpdateFolderPreviewDragDwell(point);
        else CancelFolderPreviewDragDwell();
    }
    else if (timerId == kCollectionPopupDwellTimerId)
    {
        if (!collectionPopupDwellTimerArmed_)
            return;

#if 0
        if (!collectionPopupDwellTimerObserved_)
        {
            collectionPopupDwellTimerObserved_ = true;
            TraceCollectionPopupDwell(
                L"timer-delivered", L"candidate",
                lastMousePoint_,
                popupDwellController_.Candidate());
        }
#endif

        if (TryOpenDwellCollectionPopup(GetTickCount()))
        {
            RefreshDwellDragTarget(lastMousePoint_);
            PresentPointerInteractionFrame();
            InvalidateFloatingDockWindow(true);
        }
    }
    else if (timerId == kCollectionGroupTabDwellTimerId)
    {
        if (!collectionGroupTabDwellTimerArmed_)
            return;

        if (TryActivateCollectionGroupTab(GetTickCount()))
        {
            RefreshDwellDragTarget(lastMousePoint_);
            PresentPointerInteractionFrame();
            InvalidateFloatingDockWindow(true);
        }
    }
    else if (timerId == kDockHandoffDwellTimerId)
    {
        if ((!dragSession_.IsActive() && widgetAction_ != WidgetAction::Move) ||
            dockHandoffDwellIndex_ == static_cast<size_t>(-1))
        {
            ResetDockHandoffDwell();
            return;
        }
        if (GetTickCount() - dockHandoffDwellStartTick_ >= kDockHandoffDwellDelayMs)
        {
            const POINT dwellPoint =
                widgetAction_ == WidgetAction::Move ? lastMousePoint_ : dragSession_.CurrentPoint();
            DockContainer* dock = widgetAction_ == WidgetAction::Move
                ? GetDockContainerAtPoint(dwellPoint)
                : dynamic_cast<DockContainer*>(dragSession_.TargetContainer());
            if (!dock || !IsDockContainerInteractionVisible(dock))
            {
                ResetDockHandoffDwell();
                return;
            }
            DockEntryItem* dockItem =
                dock->EntryAtPoint(dwellPoint);
            const size_t entryIndex =
                dockItem
                    ? dockItem->
                        GetEntryIndex()
                    : static_cast<size_t>(-1);
            if (entryIndex < dockEntries_.size() && IsGroupDockEntryType(dockEntries_[entryIndex].type))
            {
                const size_t group = FindWidgetIndexById(dockEntries_[entryIndex].reference);
                if (group >= widgets_.size() || popupWidgetIndex_ == group)
                {
                    ResetDockHandoffDwell();
                    return;
                }
                snowdesktop::popup_animation_rules::OpenAfterClose(
                    popupAnimation_, IsCollectionPopupHostedByFloatingWindow(),
                    [this] { pendingCollectionPopupOpen_.reset(); BeginCollectionPopupClose(false); },
                    [this, group, dwellPoint] {
                        ResetDockHandoffDwell();
                        OpenCollectionPopupAt(group, dwellPoint);
                        RefreshDwellDragTarget(dwellPoint);
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    });
                return;
            }
            if (entryIndex <
                    dockEntries_.size() &&
                IsFolderDockEntry(dockEntries_[entryIndex]) &&
                !IsLogicalDockEntryType(dockEntries_[entryIndex].type))
            {
                // Do not reset the old popup's cache/timeline by publishing
                // another folder during its close. Keep polling the live drag
                // target, so leaving, cancellation or a third folder wins.
                snowdesktop::popup_animation_rules::OpenAfterClose(
                    popupAnimation_, IsCollectionPopupHostedByFloatingWindow(),
                    [this] {
                        pendingCollectionPopupOpen_.reset();
                        BeginCollectionPopupClose(false);
                    },
                    [this, entryIndex, dwellPoint] {
                        ResetDockHandoffDwell();
                        OpenDockFolderPopupAt(entryIndex, dwellPoint);
                        RefreshDwellDragTarget(dwellPoint);
                        InvalidateRect(hwnd_, nullptr, FALSE);
                        PresentPointerInteractionFrame();
                        PresentDesktopPointerUpdate();
                        InvalidateFloatingDockWindow(true);
                    });
                return;
            }

            dockHandoffDwellReady_ = true;
            KillTimer(hwnd_, kDockHandoffDwellTimerId);
            RefreshDwellDragTarget(
                dragSession_.CurrentPoint());
            InvalidateRect(hwnd_, nullptr, FALSE);
            PresentPointerInteractionFrame();
            PresentDesktopPointerUpdate();
            InvalidateFloatingDockWindow(true);
        }
    }
    else if (timerId == kCompactCollectionHandoffDwellTimerId)
    {
        auto* collection = dynamic_cast<Collection*>(
            dragSession_.TargetContainer());
        DesktopWidget* widget = collection
            ? collection->GetWidgetData() : nullptr;
        Slot* targetSlot = dragSession_.TargetSlot();
        const bool targetMatches =
            dragSession_.IsActive() && widget && targetSlot &&
            widget->id == compactCollectionHandoffWidgetId_ &&
            targetSlot->GetIndex() ==
                compactCollectionHandoffIndex_ &&
            snowdesktop::collection_titleless_rules::IsActive(
                widget->largeFolderTitleless,
                widget->scrollContainerMode,
                widget->gridSpan.columns,
                widget->gridSpan.rows);
        if (!targetMatches)
        {
            ResetCompactCollectionHandoffDwell();
            return;
        }
        if (snowdesktop::collection_titleless_rules::
                IsHandoffDwellReady(
                    true, compactCollectionHandoffReady_,
                    GetTickCount() -
                        compactCollectionHandoffStartTick_,
                    kCompactCollectionHandoffDwellDelayMs))
        {
            compactCollectionHandoffReady_ = true;
            KillTimer(hwnd_,
                kCompactCollectionHandoffDwellTimerId);
            RefreshDwellDragTarget(
                dragSession_.CurrentPoint());
            InvalidateRect(hwnd_, nullptr, FALSE);
            PresentPointerInteractionFrame();
            PresentDesktopPointerUpdate();
        }
    }
    else if (timerId == kHiddenHintTimerId)
    {
        const DWORD elapsed = GetTickCount() - hiddenHintStartTick_;
        if (elapsed >= kHiddenHintVisibleMs)
        {
            ClearHiddenHint();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    else if (timerId == kWidgetAddedHintTimerId)
    {
        const DWORD elapsed = GetTickCount() - widgetAddedHintStartTick_;
        if (elapsed >= kWidgetAddedHintVisibleMs)
        {
            ClearWidgetAddedHint();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

/**
 * @brief 更新集合弹窗的停留检测逻辑
 * @param point 当前鼠标位置
 */
