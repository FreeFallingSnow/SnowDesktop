#include "app/widgets/bar_readout_settings.h"
#include "app/widgets/system_readout_placements.h"
#include "app/app.h"
#include "app/menus/bar_monitor_visibility_menu.h"
#include "app/menus/bar_display_mode_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "platform/runtime_module_policy.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "settings/general_settings.h"
#include "settings/settings_snapshot.h"
#include "shell/native_start_menu.h"
#include "shell/power_user_menu.h"
#include "common/utils.h"
#include "dock/dock_settings.h"
#include "system/panel/system_panel.h"
#include "theme/surface_theme.h"
#include "ui/render/native_tooltip_preferences.h"
#include "settings/settings_controller.h"
#include "app/dock/persistent_dock_host.h"
#include "system/panel/system_panel_model.h"
#include "system/calendar/system_calendar_editor.h"
#include "system/controls/system_controls.h"
#include "system/controls/system_quick_controls.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/keyboard_context_menu.h"
#include "ui/input/private_pointer.h"
#include "system/status_bar/status_bar_view.h"
#include "system/status_bar/status_bar_input_method.h"
#include "system/status_bar/status_bar_shell_shortcut.h"
#include "system/status_bar/status_bar_shell_shortcut_relay.h"
#include "system/status_bar/status_bar_task_view_input.h"
#include "dock/dock_settings_rules.h"
#include "platform/taskbar_monitor.h"
#include "taskbar_hook/taskbar_native.h"
#include <shellscalingapi.h>
#include <optional>
#include <utility>

namespace
{
thread_local HWND applyingStatusBarMenu = nullptr;

struct StatusBarMenuUpdate
{
    HWND previous = std::exchange(applyingStatusBarMenu, snowdesktop::modern_menu::ActiveRootWindow());
    ~StatusBarMenuUpdate() { applyingStatusBarMenu = previous; }
};

void TraceStatusBarShellActivation(snowdesktop::StatusBarAction action,
    std::uint64_t generation, const wchar_t* phase, double started,
    const wchar_t* result = L"-", double callMilliseconds = 0,
    UINT requested = 0, UINT sent = 0, DWORD hostUiThread = 0) noexcept try
{
    if (started < 0 || !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::System)) return;
    wchar_t inputState[448]{};
    if (wcscmp(phase, L"queued") == 0 || wcscmp(phase, L"send-input") == 0 ||
        wcscmp(phase, L"finished") == 0)
    {
        // These are input-state snapshots only; do not synchronously query
        // foreign window text/classes or consume queue-status change bits.
        const DWORD uiThread = hostUiThread ? hostUiThread : GetCurrentThreadId();
        const HWND foreground = GetForegroundWindow();
        const DWORD foregroundThread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
        GUITHREADINFO uiInfo{};
        uiInfo.cbSize = sizeof(uiInfo);
        const bool uiKnown = GetGUIThreadInfo(uiThread, &uiInfo) != FALSE;
        GUITHREADINFO foregroundInfo{};
        foregroundInfo.cbSize = sizeof(foregroundInfo);
        const bool foregroundKnown = foregroundThread == uiThread ?
            (foregroundInfo = uiInfo, uiKnown) :
            (foregroundThread && GetGUIThreadInfo(foregroundThread, &foregroundInfo) != FALSE);
        swprintf_s(inputState,
            L" foreground=%p foregroundThread=%lu uiThread=%lu uiKnown=%u uiFlags=0x%08lX uiActive=%p uiFocus=%p uiCapture=%p foregroundKnown=%u foregroundFlags=0x%08lX foregroundActive=%p foregroundFocus=%p foregroundCapture=%p",
            static_cast<void*>(foreground), foregroundThread, uiThread, static_cast<unsigned>(uiKnown),
            uiInfo.flags, static_cast<void*>(uiInfo.hwndActive), static_cast<void*>(uiInfo.hwndFocus),
            static_cast<void*>(uiInfo.hwndCapture), static_cast<unsigned>(foregroundKnown),
            foregroundInfo.flags, static_cast<void*>(foregroundInfo.hwndActive),
            static_cast<void*>(foregroundInfo.hwndFocus), static_cast<void*>(foregroundInfo.hwndCapture));
    }
    wchar_t message[768]{};
    swprintf_s(message,
        L"StatusBarShellActivation action=%u generation=%llu phase=%ls elapsedMs=%.3f result=%ls callMs=%.3f requested=%u sent=%u callThread=%lu%ls",
        static_cast<unsigned>(action), static_cast<unsigned long long>(generation), phase,
        snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() - started,
        result, callMilliseconds, requested, sent, GetCurrentThreadId(), inputState);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
}
catch (...) { /* Diagnostics must not change activation or release behavior. */ }
}

struct DesktopApp::StatusBarActivationHold
{
    std::optional<DockPosition> dockEdge;
    std::function<void()> release;
    std::function<void()> keyboardFocusReturn;
    bool showMenuKeyTips = false;
    double shortcutStartedMilliseconds = -1;
    snowdesktop::StatusBarAction shortcutAction = snowdesktop::StatusBarAction::None;
    std::uint64_t shortcutGeneration = 0;
    bool shortcutFinished = false;
    HWND trayDragCapture = nullptr;
    HWND inputMethodOwner = nullptr;
    std::optional<RECT> toggleInputMode;
    std::optional<RECT> reopenInputMethod;
    std::function<bool()> modeTargetCurrent;
    std::function<snowdesktop::status_bar_input_method::ModeAction()> modeCheck;
    ~StatusBarActivationHold()
    {
        if (release) release();
        if (!shortcutFinished)
            TraceStatusBarShellActivation(shortcutAction, shortcutGeneration,
                L"released", shortcutStartedMilliseconds, L"without-completion");
    }
};

snowdesktop::TrayDragFeedback DesktopApp::MakeStatusBarTrayDragFeedback()
{
    return {
        [this](HWND owner, const snowdesktop::tray::Icon& icon, POINT screen, UINT size) {
            return BeginTrayDragPreview(owner, icon, screen, size);
        },
        [this](std::string_view key, POINT screen) {
            if (trayDragPreview_) UpdateTrayDragPreview(screen, trayDragPreview_->accepted);
            const bool bar = statusBar_ && statusBar_->PreviewTrayDrop(key, screen);
            const bool panel = systemPanel_ && systemPanel_->PreviewTrayDrop(key, screen);
            UpdateTrayDragPreview(screen, bar || panel);
        },
        [this] {
            EndTrayDragPreview();
            if (statusBar_) statusBar_->PreviewTrayDrop({}, {});
            if (systemPanel_) systemPanel_->PreviewTrayDrop({}, {});
        }};
}

void DesktopApp::CancelPendingStatusBarActivation()
{
    ++*statusBarActivationGeneration_;
    pendingNativeBarPanelOpen_ = {};
    uiAnimationScheduler_.Cancel(statusBarActivationToken_);
    statusBarActivationToken_ = 0;
    statusBarActivationMonitor_ = nullptr;
}

void DesktopApp::CancelStatusBarActivation(HMONITOR monitor, bool immediate)
{
    if (statusBar_) statusBar_->CancelTrayMenuSession(monitor);
    const HWND menu = snowdesktop::modern_menu::ActiveRootWindow();
    const bool applyingMenuChange = menu && menu == applyingStatusBarMenu;
    if (!applyingMenuChange && (!monitor || monitor == statusBarActivationMonitor_))
        CancelPendingStatusBarActivation();
    if (!applyingMenuChange && (!monitor || monitor == statusBarMenuMonitor_) && statusBarMenuOwner_ &&
        menu && GetWindow(menu, GW_OWNER) == statusBarMenuOwner_)
        snowdesktop::modern_menu::DismissActive();
    if ((!monitor || monitor == statusBarQuickNavigationMonitor_) &&
        quickNavigation_->invocationSource == QuickNavigationInvocationSource::StatusBar)
        // Cancellation also runs from WA_INACTIVE. It must not turn into an
        // explicit dismissal and reactivate the desktop before that returns.
        CloseQuickNavigation(false);
    if (systemPanel_)
    {
        if (monitor) systemPanel_->HideForMonitor(monitor, !immediate);
        else systemPanel_->Hide();
    }
}

void DesktopApp::ActivateStatusBar(snowdesktop::StatusBarAction action, HWND owner, RECT anchor)
{
    using Action = snowdesktop::StatusBarAction;
    HWND trayDragCapture = nullptr;
    if (action == Action::TrayDragHover)
    {
        trayDragCapture = snowdesktop::private_pointer::Capture();
        if (!statusBar_ || !statusBar_->IsTrayDragCapture(trayDragCapture)) return;
        action = Action::Tray;
    }
    if (action == Action::Tray && !snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Tray)) return;
    if (action == Action::SystemControlCenter && !snowdesktop::StatusBarSupportsSystemQuickSettings())
        action = Action::ControlCenter;
    const double now = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
    if (!statusBarTaskViewTransition_.AllowsAction(action, now, systemTaskbarTaskViewActive_))
    {
        TraceStatusBarShellActivation(action, *statusBarActivationGeneration_, L"ignored",
            now, L"task-view-visible-or-transition");
        return;
    }
    // The picker and conversion indicator share one input target. Coalesce
    // reopens and cancel pairs of unsubmitted toggles, without replacing the
    // close/restore continuation that still owns the selected profile.
    if (action == Action::InputMethodPanel || action == Action::InputMethod)
    {
        if (auto pending = pendingInputMethodSelection_.lock();
            pending && pending->shortcutGeneration == *statusBarActivationGeneration_ &&
            pending->inputMethodOwner == owner)
        {
            if (action == Action::InputMethodPanel) pending->reopenInputMethod = anchor;
            else if (pending->toggleInputMode) pending->toggleInputMode.reset();
            else pending->toggleInputMode = anchor;
            return;
        }
    }
    uiAnimationScheduler_.Cancel(statusBarActivationToken_);
    statusBarActivationToken_ = 0;
    const auto generation = ++*statusBarActivationGeneration_;
    statusBarActivationMonitor_ = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    const double shortcutStarted = action == Action::Notifications || action == Action::SystemControlCenter ||
        action == Action::TaskView || action == Action::ShowDesktop || action == Action::SystemCalendar ||
        action == Action::InputMethod || action == Action::InputMethodMenu || action == Action::InputMethodPanel || action == Action::SystemInputMethodPanel
        ? snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() : -1;
    TraceStatusBarShellActivation(action, generation, L"queued", shortcutStarted);
    const HWND activeMenu = snowdesktop::modern_menu::ActiveRootWindow();
    const bool dismissDock = action == Action::Dismiss;
    if (snowdesktop::IsStatusBarContextMenuAction(action) &&
        action == statusBarMenuAction_ && statusBarMenuMonitor_ == statusBarActivationMonitor_ &&
        statusBarMenuOwner_ && activeMenu && GetWindow(activeMenu, GW_OWNER) == statusBarMenuOwner_)
        action = Action::Dismiss;
    // The no-activate bar does not cause WM_ACTIVATE on an open surface.
    // A blank-area click must therefore explicitly dismiss it, including any
    // replacement action still waiting for a nested menu loop to unwind.
    if (action == Action::Dismiss)
    {
        if (dockStartMenu_) dockStartMenu_->DismissThen({});
        quickNavigation_->postCloseAction = {};
        DismissActiveContextMenuForPopupTransition();
        if (systemPanel_) systemPanel_->Hide();
        pendingNativeBarPanelOpen_ = {};
        if (pendingLuaWidgetPanelOpen_ && pendingLuaWidgetPanelOpen_->barPopupEdge)
            pendingLuaWidgetPanelOpen_.reset();
        if (luaWidgetPanelRequest_.barPopupEdge)
            CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "bar-dismiss");
        CloseQuickNavigation();
        statusBarActivationMonitor_ = nullptr;
        if (dismissDock && floatingDockVisible_)
        {
            // Blank-bar presses share the outside-click close policy. A menu
            // button toggled closed above must keep its Dock session instead.
            CloseAllFloatingDocks(FloatingDockCloseFocusPolicy::PreserveCurrent);
            floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
        }
        return;
    }
    // Standalone Dock readouts use a desktop or floating Dock HWND. Only the
    // fused strip is owned by StatusBar and can use its activation queue.
    std::optional<DockPosition> dockEdge;
    if (snowdesktop::IsStatusBarMetric(action) &&
        (!statusBar_ || statusBar_->InteractionWindow(statusBarActivationMonitor_) != owner))
    {
        const POINT center{(anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2};
        if (const auto* dock = GetDockContainerAtPoint({center.x - virtualLeft_, center.y - virtualTop_}))
        {
            dockEdge = dock->Position();
            anchor = GetBarWidgetPopupAnchor(owner, statusBarActivationMonitor_, center, anchor).bounds;
            OffsetRect(&anchor, virtualLeft_, virtualTop_);
        }
    }
    if (exitRequested_ || !owner || !IsWindow(owner) || !IsWindowVisible(owner) ||
        (action == Action::ShowDesktop && !generalSettings_.statusBar.showDesktop) ||
        (!dockEdge && (!statusBar_ || !generalSettings_.statusBar.enabled ||
            !statusBar_->IsInteractionAvailable(statusBarActivationMonitor_))))
    {
        TraceStatusBarShellActivation(action, generation, L"rejected", shortcutStarted, L"unavailable");
        statusBarActivationMonitor_ = nullptr;
        return;
    }
    const std::weak_ptr<std::uint64_t> lifetime = statusBarActivationGeneration_;
    auto hold = std::make_shared<StatusBarActivationHold>();
    hold->showMenuKeyTips = snowdesktop::modern_menu::KeyboardContextMenu::Pending();
    hold->shortcutStartedMilliseconds = shortcutStarted;
    hold->shortcutAction = action;
    hold->shortcutGeneration = generation;
    hold->trayDragCapture = trayDragCapture;
    if (action == Action::InputMethod)
    {
        hold->inputMethodOwner = owner;
        hold->toggleInputMode = anchor;
        // Sample in parallel with dispatch. A panel still holding focus
        // must finish its own return to the typing window first.
        if ((!systemPanel_ || !systemPanel_->IsOpen()) && !HasActiveContextMenuSession())
            hold->modeCheck = statusBar_->PrepareInputModeToggle(owner);
        pendingInputMethodSelection_ = hold;
    }
    hold->dockEdge = dockEdge;
    const auto keyboardTargets = dockEdge ? std::vector<snowdesktop::StatusBarKeyboardTarget>{} :
        statusBar_->KeyboardTargets(false);
    const auto keyboardSource = std::find_if(keyboardTargets.begin(), keyboardTargets.end(),
        [owner](const auto& target) { return target.window == owner && target.focused; });
    if (!trayDragCapture && keyboardSource != keyboardTargets.end())
    {
        hold->keyboardFocusReturn = [this, lifetime, generation, source = *keyboardSource,
            monitor = statusBarActivationMonitor_] {
            const auto state = lifetime.lock();
            if (!state || *state != generation || exitRequested_ || desktopPassthroughActive_ ||
                !statusBar_ || statusBar_->InteractionWindow(monitor) != source.window)
                return;
            ClearSelection();
            if (statusBar_->FocusFromDesktop(source)) RestoreInteractionInputFocus();
        };
    }
    hold->release = [this, lifetime, generation] {
        const auto state = lifetime.lock();
        if (state && *state == generation) statusBarActivationMonitor_ = nullptr;
    };
    const auto dispatch = [this, lifetime, generation, action, owner, anchor, hold] {
        const auto current = lifetime.lock();
        if (!current || *current != generation) return;
        ContinueStatusBarActivation(action, owner, anchor, generation, hold);
    };
    if (dockEdge) uiAnimationScheduler_.ScheduleOnce(0, [dispatch](auto) { dispatch(); });
    else if (!statusBar_->PostActivation(owner, dispatch)) statusBarActivationMonitor_ = nullptr;
}

void DesktopApp::ContinueStatusBarActivation(snowdesktop::StatusBarAction action, HWND owner,
    RECT anchor, std::uint64_t generation, std::shared_ptr<StatusBarActivationHold> hold)
{
    using Action = snowdesktop::StatusBarAction;
    const auto monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    const std::weak_ptr<std::uint64_t> lifetime = statusBarActivationGeneration_;
    // Queued callbacks share the hold, including callbacks discarded by an
    // outside click. Open surfaces subsequently own their interaction lifetime.
    const auto current = [this, lifetime, generation, action, owner, monitor, anchor,
        dockEdge = hold->dockEdge, trayDragCapture = hold->trayDragCapture] {
        const auto state = lifetime.lock();
        if (!state || *state != generation || exitRequested_) return false;
        if (dockEdge)
        {
            const auto* dock = GetDockContainerAtPoint({(anchor.left + anchor.right) / 2 - virtualLeft_,
                (anchor.top + anchor.bottom) / 2 - virtualTop_});
            return dock && dock->GetMonitor() == monitor && dock->Position() == *dockEdge &&
                IsWindowVisible(owner) && IsDockContainerInteractionVisible(dock);
        }
        return generalSettings_.statusBar.enabled &&
            ((action != Action::ShowDesktop && action != Action::MenuShowDesktop) || generalSettings_.statusBar.showDesktop) &&
            (action != Action::MenuForegroundAppName || generalSettings_.statusBar.foregroundAppName) &&
            statusBar_ && IsWindow(owner) &&
            (!trayDragCapture || statusBar_->IsTrayDragCapture(trayDragCapture)) &&
            IsWindowVisible(owner) && MonitorFromWindow(owner, MONITOR_DEFAULTTONULL) == monitor &&
            statusBar_->IsInteractionAvailable(monitor);
    };
    if (!current() || action == Action::None || !statusBarTaskViewTransition_.AllowsAction(action,
        snowdesktop::UiAnimationScheduler::MonotonicMilliseconds(), systemTaskbarTaskViewActive_)) return;
    const auto ensureSystemPanel = [this] {
        if (!systemPanel_)
            systemPanel_ = std::make_unique<snowdesktop::SystemPanel>([this](const auto& changed) {
                if (!settingsController_) return;
                auto settings = settingsController_->Snapshot()->values.general;
                // The popup owns tray and quick-control preferences. Do not overwrite
                // a concurrent settings-page edit with its old snapshot.
                settings.statusBar.pinnedTrayItems = changed.pinnedTrayItems;
                settings.statusBar.trayOrder = changed.trayOrder;
                settings.statusBar.trayHorizontalScroll = changed.trayHorizontalScroll;
                settings.statusBar.trayPanels = changed.trayPanels;
                settings.statusBar.quickControlOrder = changed.quickControlOrder;
                settings.statusBar.hiddenQuickControls = changed.hiddenQuickControls;
                settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
                    if (settingsController_) (void)settingsController_->FlushPending();
                });
            }, snowdesktop::SystemCalendarActions{
                [this](const std::string& date) {
                    return widgetEngine_ ? widgetEngine_->RuntimeCalendarEvents(date, date, true) :
                        std::vector<snowdesktop::calendar::CalendarEvent>{};
                },
                [this] {
                    if (systemPanel_) systemPanel_->Hide();
                    ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(snowdesktop::SettingsPage::Calendar, "calendar.events"));
                }, {}, [this](const std::string& date) {
                    if (!widgetEngine_) return std::string{};
                    const auto& days = widgetEngine_->RuntimeCalendarAnnotations(date, date);
                    return !days.empty() && days.front().calendarAvailable ? days.front().fullDate : std::string{};
                }, [this](const std::string& from, const std::string& to) {
                    std::map<std::string, std::string> result;
                    if (widgetEngine_)
                        for (const auto& day : widgetEngine_->RuntimeCalendarAnnotations(from, to))
                            if (day.calendarAvailable && !day.fullDate.empty())
                                result.emplace(day.date, day.fullDate);
                    return result;
                }, [this] {
                    const auto& display = generalSettings_.calendarDisplay;
                    return std::string(display.enabled ? "1:" : "0:") + display.calendar;
                }, {
                    [this](const snowdesktop::calendar::CalendarEvent& draft) {
                        if(exitRequested_||!widgetEngine_)return snowdesktop::calendar::MutationResult{false,{},0,"canceled"};
                        return draft.id.empty()?widgetEngine_->RuntimeCalendarCreate(draft):
                            widgetEngine_->RuntimeCalendarUpdate(draft.id,draft.revision,draft);
                    },
                    [this](const snowdesktop::calendar::CalendarEvent& original) -> std::optional<snowdesktop::calendar::CalendarEvent> {
                        if(exitRequested_||!widgetEngine_)return {};
                        for(const auto& current:widgetEngine_->RuntimeCalendarEvents(original.date,original.date,
                            !original.remoteCalendarId.empty()))
                            if(current.id==original.id)return current;
                        return {};
                    },
                    [this](const std::string& id){if(exitRequested_||!widgetEngine_)return snowdesktop::calendar::MutationResult{false,{},0,"canceled"};return widgetEngine_->RuntimeCalendarRemove(id);},
                    [this](const std::string& id)->std::optional<snowdesktop::calendar::CalendarSeries>{
                        return exitRequested_||!widgetEngine_?std::nullopt:widgetEngine_->RuntimeCalendarSeriesById(id);
                    },
                    [this](snowdesktop::calendar::CalendarSeries series){
                        if(exitRequested_||!widgetEngine_)return snowdesktop::calendar::MutationResult{false,{},0,"canceled"};
                        const auto id=series.id;const auto revision=series.revision;
                        return series.id.empty()?widgetEngine_->RuntimeCalendarSeriesCreate(std::move(series)):
                            widgetEngine_->RuntimeCalendarSeriesUpdate(id,revision,std::move(series));
                    },
                    [this](const std::string& id,int revision){
                        if(exitRequested_||!widgetEngine_)return snowdesktop::calendar::MutationResult{false,id,0,"canceled"};
                        return widgetEngine_->RuntimeCalendarSeriesRemove(id,revision);
                    }
                }, [this](const std::string& from,const std::string& to) {
                    return widgetEngine_?widgetEngine_->RuntimeCalendarEvents(from,to,true):
                        std::vector<snowdesktop::calendar::CalendarEvent>{};
                }, [this](const std::string& from,const std::string& to) {
                    return widgetEngine_?widgetEngine_->RuntimeCalendarAnnotations(from,to):
                        std::vector<snowdesktop::calendar::DayAnnotation>{};
                }, [this] {
                    return generalSettings_.calendarDisplay.calendar;
                }, [this](const std::string& id) {
                    using snowdesktop::calendar::SubscriptionAction;
                    using snowdesktop::calendar::SubscriptionResult;
                    return !exitRequested_ && widgetEngine_ &&
                        widgetEngine_->RuntimeCalendarSubscription({SubscriptionAction::Refresh,id,{},{}})
                            == SubscriptionResult::Applied;
                }, [this](const std::string& id) {
                    if (exitRequested_ || !widgetEngine_) return std::wstring{};
                    auto details = widgetEngine_->RuntimeCalendarSubscriptionDetails(id);
                    return details ? std::move(details->managementUrl) : std::wstring{};
                }, [this](std::uint64_t previous) -> std::optional<snowdesktop::calendar::FeishuSnapshot> {
                    return !exitRequested_ && widgetEngine_ ? widgetEngine_->RuntimeFeishuCalendar(previous) : std::nullopt;
                }, [this](snowdesktop::calendar::FeishuCommand command) {
                    return !exitRequested_ && widgetEngine_ ? widgetEngine_->RuntimeApplyFeishuCalendar(std::move(command)) :
                        snowdesktop::calendar::FeishuResult::Unavailable;
                }, [this] {
                    if (!exitRequested_ && widgetEngine_)
                        if (auto sources = widgetEngine_->RuntimeCalendarSubscriptions()) return std::move(*sources);
                    return std::vector<snowdesktop::calendar::SubscriptionInfo>{};
                }}, [this](std::string_view key, POINT screen) {
                    return statusBar_ && statusBar_->DropTrayIcon(key, screen);
                }, &uiAnimationScheduler_, dcompDevice_.Get(), dwriteFactory_.Get(),
                [this](ID2D1DeviceContext* context, RECT frame, const PersonalizationSettings& appearance, float scale) {
                    DrawWidgetPanelBackground(context, frame, appearance.cornerRadius * scale,
                        D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha),
                        D2D1::ColorF(appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB, appearance.widgetBorderAlpha),
                        false, appearance.widgetBorderWidth * scale, &appearance, false, 0, scale);
                    drawing_.Reset();
                });
        systemPanel_->SetCalendarMenuHandler([this](POINT screen, HWND owner, snowdesktop::CalendarMenuKind kind) -> UINT {
            if (exitRequested_) return 0;
            HMENU menu = CreatePopupMenu();
            if (!menu) return 0;
            UINT command = 0;
            try
            {
                PrepareMenuIconsForPoint(screen);
                const auto append = [&](UINT id, const wchar_t* label, const wchar_t* glyph) {
                    if (AppendMenuW(menu, MF_STRING, id, label))
                        SetMenuItemIcon(menu, id, glyph, MenuIconFont::FluentRegular);
                };
                if (kind == snowdesktop::CalendarMenuKind::Subscription ||
                    kind == snowdesktop::CalendarMenuKind::ManagedSubscription)
                {
                    append(1, _LW("settings.calendar.refresh"), L"\uF13D");
                    if (kind == snowdesktop::CalendarMenuKind::ManagedSubscription)
                        append(2, _LW("settings.calendar.subscriptionOpenManagement"), L"\uF582");
                }
                else
                {
                    const bool series = kind == snowdesktop::CalendarMenuKind::Series ||
                        kind == snowdesktop::CalendarMenuKind::ConvertibleSeries;
                    append(1, _LW(series ? "settings.calendar.editOccurrence" : "settings.calendar.edit"), L"\uF3DD");
                    if (series) append(3, _LW("settings.calendar.editSeries"), L"\uF3DD");
                    if (kind == snowdesktop::CalendarMenuKind::Convertible ||
                        kind == snowdesktop::CalendarMenuKind::ConvertibleSeries)
                    {
                        std::wstring label = _LW("settings.calendar.feishuConvert");
                        if (series) label.append(L" · ").append(_LW("settings.calendar.scope.series"));
                        append(5, label.c_str(), snowdesktop::menu_fluent_glyphs::kLinkAdd);
                    }
                    if (kind == snowdesktop::CalendarMenuKind::BindableCloud)
                        append(6, _LW("settings.calendar.feishuLinkLocal"), snowdesktop::menu_fluent_glyphs::kLinkAdd);
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    append(2, _LW(series ? "settings.calendar.deleteOccurrence" : "app.settings.delete"), L"\uF34C");
                    if (series) append(4, _LW("settings.calendar.deleteSeries"), L"\uF34C");
                }
                command = ShowModernMenu(menu, screen, owner, false, false, nullptr,
                    {}, {}, {}, nullptr, {}, true);
            }
            catch (...) { DestroyMenu(menu); ClearMenuIcons(); throw; }
            DestroyMenu(menu);
            ClearMenuIcons();
            return command;
        });
        systemPanel_->SetCalendarChoiceMenuHandler([this](POINT screen, HWND owner,
            const std::vector<std::wstring>& labels, std::size_t selected) -> UINT {
            if (exitRequested_ || labels.empty()) return 0;
            HMENU menu = CreatePopupMenu();
            if (!menu) return 0;
            for (std::size_t index = 0; index < labels.size(); ++index)
                AppendMenuW(menu, MF_STRING | (index == selected ? MF_CHECKED : 0),
                    static_cast<UINT_PTR>(index + 1), labels[index].c_str());
            PrepareMenuIconsForPoint(screen);
            UINT command = 0;
            try { command = ShowModernMenu(menu, screen, owner, false, false, nullptr,
                {}, {}, {}, nullptr, {}, true); }
            catch (...) { DestroyMenu(menu); ClearMenuIcons(); throw; }
            DestroyMenu(menu);
            ClearMenuIcons();
            return command;
        });
        systemPanel_->SetTrayDragFeedback(MakeStatusBarTrayDragFeedback());
        systemPanel_->SetGpuSelectionChanged([this](std::string adapterId) {
            if (!settingsController_) return;
            auto settings = settingsController_->Snapshot()->values.general;
            if (settings.statusBar.gpuAdapterId == adapterId) return;
            settings.statusBar.gpuAdapterId = std::move(adapterId);
            settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
            uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
                if (settingsController_) (void)settingsController_->FlushPending();
            });
        });
        systemPanel_->SetTrayPanelMenuHandler([this](POINT screen, HWND owner, bool horizontal, bool canRemove) -> UINT {
            if (exitRequested_) return 0;
            HMENU menu = CreatePopupMenu();
            if (!menu) return 0;
            UINT command = 0;
            try
            {
                PrepareMenuIconsForPoint(screen);
                const auto append = [&](UINT id, const char* key, const wchar_t* glyph, bool selected) {
                    std::wstring label = _LW(key);
                    if (selected)
                    {
                        label += L'\t';
                        label += _LW("statusBar.menu.current");
                    }
                    if (AppendMenuW(menu, MF_STRING, id, label.c_str()))
                        SetMenuItemIcon(menu, id, glyph, MenuIconFont::FluentRegular);
                };
                append(1, "statusBar.trayPanelTiled", L"\uF462", !horizontal);
                append(2, "statusBar.trayPanelHorizontal", L"\U000F02A1", horizontal);
                if (canRemove)
                {
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    append(3, "statusBar.trayPanelDelete", L"\uF34C", false);
                }
                command = ShowModernMenu(menu, screen, owner, false, false, nullptr,
                    {}, {}, {}, nullptr, {}, true);
            }
            catch (...) { DestroyMenu(menu); ClearMenuIcons(); throw; }
            DestroyMenu(menu);
            ClearMenuIcons();
            return command;
        });
        systemPanel_->SetShortcutHandler([this](snowdesktop::SystemPanelShortcut shortcut, HWND source) {
            if(exitRequested_||!systemPanel_)return;
            const HWND launchOwner=ShellLaunchOwnerHwnd(source);
            const std::weak_ptr<std::uint64_t> life=statusBarActivationGeneration_;
            systemPanel_->CloseThen([this,life,shortcut,launchOwner] {
                if(life.expired()||exitRequested_)return;
                RestoreInteractionInputFocus();
                using Shortcut=snowdesktop::SystemPanelShortcut;
                if(shortcut==Shortcut::Terminal||shortcut==Shortcut::TerminalAdmin)
                    (void)snowdesktop::power_user_menu::OpenTerminal(launchOwner,shortcut==Shortcut::TerminalAdmin);
                else ShellExecuteW(launchOwner,L"open",shortcut==Shortcut::TaskManager?L"taskmgr.exe":L"ms-settings:",
                    nullptr,nullptr,SW_SHOWNORMAL);
            },launchOwner);
        });
        systemPanel_->SetTrayStateChanged([this](HMONITOR monitor,bool expanded) {
            if(statusBar_)statusBar_->SetTrayExpanded(monitor,expanded);
            if (expanded && statusBar_ && trayDragPreview_ && IsWindowVisible(dragPreviewHwnd_) &&
                statusBar_->IsTrayDragCapture(trayDragPreview_->captureOwner))
                SetWindowPos(dragPreviewHwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        });
        if (snowdesktop::StatusBarSupportsSystemQuickSettings())
            systemPanel_->SetNativeControlsHandler([this](HWND source, RECT location) {
                ActivateStatusBar(Action::SystemControlCenter, source, location);
            });
        else systemPanel_->SetNativeControlsHandler({});
    };
    TraceStatusBarShellActivation(action, generation, L"continue", hold->shortcutStartedMilliseconds);
    const auto resume = [this, current, generation, action, owner, anchor, hold] {
        if (!current()) return;
        const auto dispatch = [this, current, generation, action, owner, anchor, hold] {
            if (current()) ContinueStatusBarActivation(action, owner, anchor, generation, hold);
        };
        if (hold->dockEdge) uiAnimationScheduler_.ScheduleOnce(0, [dispatch](auto) { dispatch(); });
        else statusBar_->PostActivation(owner, dispatch);
    };
    // Native Start must finish dismissal before this surface takes focus.
    // In particular, a delayed Win toggle cannot be sent into the new menu.
    if (dockStartMenu_ && dockStartMenu_->DismissThen(resume)) return;
    // A bar click can arrive inside the menu's nested message loop. Wait until
    // menu focus restoration has finished before opening another surface.
    if (HasActiveContextMenuSession())
    {
        TraceStatusBarShellActivation(action, generation, L"wait-menu", hold->shortcutStartedMilliseconds);
        DismissActiveContextMenuForPopupTransition();
        statusBarActivationToken_ = uiAnimationScheduler_.ScheduleInterval(16, [this, lifetime, current, resume](auto token) {
            if (lifetime.expired()) return;
            if (!current())
            {
                uiAnimationScheduler_.Cancel(token);
                if (token == statusBarActivationToken_) statusBarActivationToken_ = 0;
                return;
            }
            if (token != statusBarActivationToken_ || HasActiveContextMenuSession()) return;
            uiAnimationScheduler_.Cancel(token);
            statusBarActivationToken_ = 0;
            resume();
        });
        return;
    }
    if (action != Action::QuickSearch && (quickNavigation_->open || !quickNavigation_->animation.IsHidden()))
    {
        TraceStatusBarShellActivation(action, generation, L"wait-quick-navigation", hold->shortcutStartedMilliseconds);
        quickNavigation_->postCloseAction = resume;
        if (quickNavigation_->open) CloseQuickNavigation();
        return;
    }
    const bool opensNativePanel = snowdesktop::IsStatusBarMetric(action) ||
        action == Action::SystemMenu || action == Action::Calendar || action == Action::Tray ||
        action == Action::Network || action == Action::Audio || action == Action::Power ||
        action == Action::ControlCenter || action == Action::InputMethodPanel;
    // The speaker glyph opens Control Center or delegates to Windows Quick Settings.
    const bool dismissesOutsidePanel =
        (action == Action::Calendar || action == Action::SystemCalendar || action == Action::Audio ||
            action == Action::ControlCenter || action == Action::SystemControlCenter) &&
        IsLuaPanelHostedByFloatingWindow() && !luaWidgetPanelRequest_.modal &&
        luaWidgetPanelRequest_.dismissOnOutside;
    if ((opensNativePanel && luaWidgetPanelRequest_.barPopupEdge) || dismissesOutsidePanel)
    {
        pendingLuaWidgetPanelOpen_.reset();
        pendingNativeBarPanelOpen_ = resume;
        CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "bar-handoff");
        return;
    }
    if (action == Action::InputMethodPanel && systemPanel_ && systemPanel_->IsInputMethodOpen())
    {
        hold->shortcutFinished = true;
        systemPanel_->Hide();
        return;
    }
    const bool externalSurface = snowdesktop::IsStatusBarContextMenuAction(action) ||
        action == Action::QuickSearch || action == Action::Settings ||
        action == Action::Notifications || action == Action::SystemControlCenter ||
        action == Action::TaskView || action == Action::ShowDesktop || action == Action::SystemCalendar ||
        action == Action::InputMethod || action == Action::InputMethodMenu || action == Action::InputMethodPanel || action == Action::SystemInputMethodPanel;
    if (externalSurface && systemPanel_ && systemPanel_->IsOpen())
    {
        TraceStatusBarShellActivation(action, generation, L"wait-system-panel", hold->shortcutStartedMilliseconds);
        systemPanel_->CloseThen(resume, owner);
        return;
    }
    auto chord = snowdesktop::ResolveStatusBarShellChord(action,
        snowdesktop::StatusBarSupportsSystemQuickSettings(), IsClassicSystemTaskbar());
    const auto finishInput = [this, current, owner, generation, hold] {
        if (!current()) return;
        if (hold->toggleInputMode)
        {
            // Keep the generation until the last Windows action is submitted.
            // Never enter a native picker inside a scheduler callback.
            statusBar_->PostActivation(owner, [this, current, owner, generation, hold, mode = *hold->toggleInputMode] {
                if (current()) ContinueStatusBarActivation(Action::InputMethod, owner, mode, generation, hold);
            });
            return;
        }
        pendingInputMethodSelection_.reset();
        if (hold->reopenInputMethod)
            ActivateStatusBar(Action::InputMethodPanel, owner, *hold->reopenInputMethod);
    };
    if (action == Action::InputMethodPanel)
    {
        ensureSystemPanel();
        namespace input = snowdesktop::status_bar_input_method;
        // Sample while the scheduler captures the typing target so the
        // first layout need not wait for a periodic picker refresh.
        statusBar_->RequestInputMethodSample();
        auto capture = input::WindowsTargetCallbacks();
        // The UI thread may still see the old TIP until this panel takes
        // focus. Leave room for the worker's 80 ms confirmation before
        // committing the slide, but keep a fallback for a busy provider.
        capture.valid = [this, valid = capture.valid, started = GetTickCount64()](const auto& target) {
            return valid(target) && (statusBar_->InputMethodSampleReady() || GetTickCount64() - started >= 128);
        };
        capture.current = [this, current](auto token) {
            return current() && token == statusBarActivationToken_;
        };
        capture.finished = [this, current, owner, anchor, monitor, generation, hold, finishInput](auto token, HRESULT result, input::Snapshot target) {
            if (!current() || token != statusBarActivationToken_) return;
            statusBarActivationToken_ = 0;
            // Panel opening/native menus can pump messages. Dispatch completion
            // through the bar HWND, outside the scheduler's active snapshot.
            statusBar_->PostActivation(owner, [this, current, owner, anchor, monitor, generation, hold, result, target, finishInput] {
                if (!current()) return;
                hold->shortcutFinished = true;
                if (result != S_OK)
                {
                    snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
                    return;
                }
                auto selection = input::CaptureSelection(target);
                if (!current()) return;
                bool menuAvailable = input::MenuAvailable(selection.choices, target.layout);
                statusBar_->RefreshInputMethodSelection(selection.choices, menuAvailable);
                const auto restore = [this, current, owner, monitor, hold](const input::Snapshot& original,
                    std::function<void(input::Snapshot)> next) {
                    if (!current()) return;
                    statusBarActivationMonitor_ = monitor;
                    auto callbacks = input::WindowsTargetCallbacks();
                    callbacks.current = [this, current](auto restoreToken) {
                        return current() && restoreToken == statusBarActivationToken_;
                    };
                    callbacks.finished = [this, current, owner, hold, next = std::move(next)](auto restoreToken,
                        HRESULT restored, input::Snapshot resolved) {
                        if (!current() || restoreToken != statusBarActivationToken_) return;
                        statusBarActivationToken_ = 0;
                        statusBar_->PostActivation(owner, [this, current, hold, next, restored, resolved] {
                            if (!current()) return;
                            if (restored == S_OK) next(resolved);
                            else if (restored != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                                snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
                        });
                    };
                    statusBarActivationToken_ = input::ScheduleTarget(uiAnimationScheduler_, original, std::move(callbacks));
                    if (!statusBarActivationToken_)
                    {
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar input method stage=restore-scheduler-unavailable", DiagnosticLogLevel::Error);
                        snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
                    }
                };
                snowdesktop::SystemPanelInputMethodActions actions;
                actions.choices = selection.choices;
                actions.refreshSelection = [this, current](auto& choices, bool& available) {
                    if (current()) statusBar_->RefreshInputMethodSelection(choices, available);
                };
                actions.menuAvailable = menuAvailable;
                actions.select = [this, current, selection, restore, monitor, owner, hold, finishInput](const input::Choice& choice) {
                    if (!current() || !systemPanel_) return;
                    statusBarActivationMonitor_ = monitor;
                    // Only the normal close/restore chain keeps this request alive.
                    // A dismissal or a different activation still cancels it.
                    hold->inputMethodOwner = owner;
                    pendingInputMethodSelection_ = hold;
                    systemPanel_->CloseThen([this, current, selection, choice, restore, hold, finishInput] {
                        if (!current()) return;
                        restore(selection.target, [this, current, selection, choice, hold, finishInput](input::Snapshot resolved) {
                            auto ready = selection;
                            ready.target = resolved;
                            const HRESULT selected = input::Select(ready, choice);
                            wchar_t message[128]{};
                            swprintf_s(message, L"StatusBar input method profile selection hr=0x%08lX", static_cast<unsigned long>(selected));
                            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, selected != S_OK ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
                            if (!current()) return;
                            if (selected != S_OK)
                            {
                                pendingInputMethodSelection_.reset();
                                snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
                                return;
                            }
                            if (choice.profile.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR)
                            {
                                hold->toggleInputMode.reset();
                                finishInput();
                                return;
                            }
                            // A click can also arrive just after Select returns.
                            // Keep the handoff alive for a newly activated TIP.
                            if (!hold->toggleInputMode && (choice.selected || hold->reopenInputMethod))
                            {
                                finishInput();
                                return;
                            }
                            auto wait = input::SelectedModeTargetCallbacks(resolved, choice.profile);
                            // Check again after the posted continuation. Focus can
                            // move between the scheduler tick and the bar message.
                            hold->modeTargetCurrent = [sample = wait.sample, valid = wait.valid] {
                                return valid(sample());
                            };
                            wait.current = [this, current](auto id) {
                                return current() && statusBarActivationToken_ == id;
                            };
                            wait.finished = [this, current, finishInput](auto id, HRESULT hr, input::Snapshot) {
                                if (!current() || statusBarActivationToken_ != id) return;
                                statusBarActivationToken_ = 0;
                                if (hr == S_OK) finishInput();
                            };
                            statusBarActivationToken_ = input::ScheduleTarget(uiAnimationScheduler_, std::nullopt, std::move(wait));
                            if (!statusBarActivationToken_)
                                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar input method stage=mode-scheduler-unavailable", DiagnosticLogLevel::Error);
                        });
                    }, selection.target.foreground);
                };
                actions.menu = [this, current, selection, anchor, restore, monitor] {
                    if (!current() || !systemPanel_) return;
                    statusBarActivationMonitor_ = monitor;
                    systemPanel_->CloseThen([this, current, selection, anchor, restore] {
                        if (!current()) return;
                        restore(selection.target, [this, anchor](input::Snapshot) {
                            const HRESULT menuResult = statusBar_->ShowInputMethod(anchor, true);
                            wchar_t message[128]{};
                            swprintf_s(message, L"StatusBar input method panel menu hr=0x%08lX", static_cast<unsigned long>(menuResult));
                            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, FAILED(menuResult) ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
                        });
                    }, selection.target.foreground);
                };
                actions.settings = [this, current, owner](const wchar_t* uri) {
                    if (!current() || !systemPanel_) return;
                    const std::wstring settingsUri(uri);
                    systemPanel_->CloseThen([this, current, owner, settingsUri] {
                        if (current()) ShellExecuteW(owner, L"open", settingsUri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }, owner);
                };
                systemPanel_->ShowInputMethod(std::move(actions), owner, anchor,
                    snowdesktop::ResolvePopupRuleTheme(generalSettings_.barPanelAppearanceOverride, collectionPopupAppearance_),
                    generalSettings_.statusBar, generalSettings_.statusBar.MonitorLayout(BarRoleForMonitor(monitor)),
                    systemDataProvider_, hold->keyboardFocusReturn);
                TraceStatusBarShellActivation(snowdesktop::StatusBarAction::InputMethodPanel, generation,
                    L"finished", hold->shortcutStartedMilliseconds, L"panel-requested");
                statusBarActivationMonitor_ = nullptr;
            });
        };
        statusBarActivationToken_ = input::ScheduleTarget(uiAnimationScheduler_, std::nullopt, std::move(capture));
        if (!statusBarActivationToken_)
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar input method stage=capture-scheduler-unavailable", DiagnosticLogLevel::Error);
            snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
        }
    }
    else if (action == Action::InputMethod || action == Action::InputMethodMenu || action == Action::SystemInputMethodPanel)
    {
        if (action == Action::InputMethod)
        {
            if (hold->modeTargetCurrent && (!hold->modeTargetCurrent() || !current())) return;
            if (hold->toggleInputMode && hold->modeCheck)
            {
                using snowdesktop::status_bar_input_method::ModeAction;
                const auto decision = hold->modeCheck();
                if (decision == ModeAction::Wait)
                {
                    statusBarActivationToken_ = uiAnimationScheduler_.ScheduleInterval(16,
                        [this, lifetime, current, hold, finishInput](auto token) {
                            if (lifetime.expired()) return;
                            const bool active = current() && token == statusBarActivationToken_;
                            if (active && hold->toggleInputMode && hold->modeCheck() == ModeAction::Wait) return;
                            uiAnimationScheduler_.Cancel(token);
                            if (token == statusBarActivationToken_) statusBarActivationToken_ = 0;
                            if (active) finishInput();
                        });
                    if (!statusBarActivationToken_)
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar input method stage=mode-scheduler-unavailable", DiagnosticLogLevel::Error);
                    return;
                }
                hold->modeCheck = {};
                if (decision != ModeAction::Toggle)
                {
                    TraceStatusBarShellActivation(action, generation, L"finished", hold->shortcutStartedMilliseconds,
                        decision == ModeAction::Satisfied ? L"mode-already-changed" : L"mode-target-cancelled");
                    hold->toggleInputMode.reset();
                }
            }
            if (!hold->toggleInputMode)
            {
                hold->shortcutFinished = true;
                finishInput();
                return;
            }
            anchor = *hold->toggleInputMode;
            hold->toggleInputMode.reset();
        }
        const HRESULT result = statusBar_->ShowInputMethod(anchor, action == Action::InputMethodMenu,
            action == Action::SystemInputMethodPanel);
        wchar_t message[192]{};
        swprintf_s(message, L"StatusBar input method %ls hr=0x%08lX anchor=%ld,%ld,%ld,%ld",
            action == Action::SystemInputMethodPanel ? L"layout-panel" : action == Action::InputMethodMenu ? L"context" : L"toggle", static_cast<unsigned long>(result),
            anchor.left, anchor.top, anchor.right, anchor.bottom);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, FAILED(result) ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
        hold->shortcutFinished = true;
        TraceStatusBarShellActivation(action, generation, L"finished", hold->shortcutStartedMilliseconds,
            SUCCEEDED(result) ? L"requested" : L"failed");
        if (!current()) return;
        if (FAILED(result))
        {
            snowdesktop::operation_feedback::ShowMessageBox(owner, _LW("statusBar.inputMethodFailed"), _LW("statusBar.inputMethod"), MB_OK | MB_ICONINFORMATION);
        }
        else if (action == Action::InputMethod)
        {
            finishInput();
            return;
        }
        statusBarActivationMonitor_ = nullptr;
    }
    else if (chord.key)
    {
        if (systemPanel_) systemPanel_->Hide();
        CloseQuickNavigation();
        const HWND foreground = GetForegroundWindow();
        const auto mouseHandoff = action == Action::TaskView ?
            snowdesktop::StatusBarTaskViewInputHandoff::Create(uiAnimationScheduler_, statusBar_->InputBounds(),
                [this, lifetime] {
                    return lifetime.expired() ? 0.0 : statusBarTaskViewTransition_.Remaining(
                        snowdesktop::UiAnimationScheduler::MonotonicMilliseconds());
                }) : nullptr;
        if (action == Action::TaskView && !mouseHandoff)
        {
            // A delay cannot protect against a click after injection. Refuse
            // this opening if its raw-input handoff cannot be established.
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar Task View input handoff unavailable; opening cancelled", DiagnosticLogLevel::Warning);
            hold->shortcutFinished = true;
            MessageBeep(MB_ICONWARNING);
            return;
        }
        using Relay = snowdesktop::StatusBarShellShortcutRelay;
        struct ShortcutRequest
        {
            std::shared_ptr<Relay> relay;
            double taskViewSendDeadline = 0;
            bool taskViewStarted = false;
        };
        const auto request = std::make_shared<ShortcutRequest>();
        const double preparationDeadline = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() + 5000;
        // The relay owns a separate foreground/focus window. Calling SendInput
        // on a worker while the desktop proxy kept focus would not isolate the
        // input destination. Shell still chooses where its own surface opens.
        statusBarActivationToken_ = uiAnimationScheduler_.ScheduleInterval(16,
            [this, lifetime, current, foreground, action, generation, chord, hold,
                mouseHandoff, request, preparationDeadline](auto token) {
                const auto state = lifetime.lock();
                if (!state) return;
                if (*state != generation || token != statusBarActivationToken_)
                {
                    if (request->relay) request->relay->Cancel();
                    uiAnimationScheduler_.Cancel(token);
                    return;
                }
                const auto finish = [&](Relay::Result result) {
                    const UINT accepted = request->relay ? request->relay->AcceptedCount() : 0;
                    // Pending cancellation can race a committed SendInput.
                    // Only a terminal result with no accepted input permits
                    // removing Task View's independent transition protection.
                    if (request->taskViewStarted && accepted == 0)
                    {
                        statusBarTaskViewTransition_.Reset();
                        if (mouseHandoff) mouseHandoff->Cancel();
                    }
                    if (mouseHandoff) mouseHandoff->ReleaseIfUnused();
                    hold->shortcutFinished = true;
                    const wchar_t* outcome = result == Relay::Result::Sent ? L"input-accepted" :
                        result == Relay::Result::Cancelled ? L"canceled" :
                        result == Relay::Result::TimedOut ? L"timed-out" : L"failed";
                    TraceStatusBarShellActivation(action, generation, L"finished",
                        hold->shortcutStartedMilliseconds, outcome, 0, chord.alt ? 6u : 4u, accepted);
                    uiAnimationScheduler_.Cancel(token);
                    if (*state != generation || token != statusBarActivationToken_) return;
                    statusBarActivationToken_ = 0;
                    statusBarActivationMonitor_ = nullptr;
                    if (result == Relay::Result::Failed || result == Relay::Result::TimedOut)
                    {
                        // Read the worker's published terminal snapshot. Its
                        // window may already be gone, so querying it here
                        // would lose the failed activation/focus evidence.
                        const auto diagnostic = request->relay ?
                            request->relay->Diagnostics() : Relay::DiagnosticSnapshot{};
                        const wchar_t* reason = request->relay ? Relay::ReasonName(diagnostic.reason) :
                            result == Relay::Result::TimedOut ? L"ui-input-release-timeout" : L"start-unavailable";
                        wchar_t message[768]{};
                        swprintf_s(message,
                            L"StatusBar system shortcut relay failure: action=%u generation=%llu reason=%s "
                            L"initialForeground=%p observedForeground=%p relayWindow=%p relayThread=%lu "
                            L"activationAttempted=%u activationReturned=%u focusChecked=%u focused=%u accepted=%u",
                            static_cast<unsigned>(action), static_cast<unsigned long long>(generation), reason,
                            static_cast<void*>(foreground), static_cast<void*>(diagnostic.observedForeground),
                            static_cast<void*>(diagnostic.relayWindow),
                            request->relay ? request->relay->ThreadId() : 0ul,
                            diagnostic.activationAttempted ? 1u : 0u, diagnostic.activationReturned ? 1u : 0u,
                            diagnostic.focusChecked ? 1u : 0u, diagnostic.focused ? 1u : 0u, accepted);
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, DiagnosticLogLevel::Warning);
                        MessageBeep(MB_ICONWARNING);
                    }
                };
                const double now = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
                if (request->relay)
                {
                    const auto result = request->relay->Poll();
                    if (result != Relay::Result::Pending) { finish(result); return; }
                    if (!current() || (request->taskViewStarted && now >= request->taskViewSendDeadline))
                        request->relay->Cancel();
                    // No join or synchronous worker request on the UI thread.
                    // Cancellation before injection publishes a terminal result;
                    // a committed injection retains its own handoff lifetime.
                    return;
                }
                if (!current() || GetForegroundWindow() != foreground ||
                    (action == Action::TaskView &&
                        !statusBarTaskViewTransition_.CanBegin(now, systemTaskbarTaskViewActive_)))
                { finish(Relay::Result::Cancelled); return; }
                if (now >= preparationDeadline) { finish(Relay::Result::TimedOut); return; }
                // Every system chord changes the foreground queue. Finish the
                // physical click before handing it to the temporary window.
                for (const int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2,
                    VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN, static_cast<int>(chord.key)})
                    if (GetAsyncKeyState(key) & 0x8000) return;
                if (action == Action::TaskView)
                {
                    if (!statusBarTaskViewTransition_.Begin(now, systemTaskbarTaskViewActive_))
                    { finish(Relay::Result::Cancelled); return; }
                    request->taskViewStarted = true;
                    const double remaining = statusBarTaskViewTransition_.Remaining(now);
                    request->taskViewSendDeadline = now + remaining;
                    mouseHandoff->Begin(remaining);
                }
                Relay::Api api;
                // This callback runs only on the relay thread and retains no
                // DesktopApp, HWND owner, scheduler or Task View guard object.
                api.send = [action, generation, hostUiThread = GetCurrentThreadId(),
                    started = hold->shortcutStartedMilliseconds,
                    sendDeadline = request->taskViewSendDeadline](UINT count, INPUT* input, int size) {
                    TraceStatusBarShellActivation(action, generation, L"send-input-begin", started);
                    const double before = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
                    const bool initialChord = count && !(input[0].ki.dwFlags & KEYEVENTF_KEYUP);
                    if (initialChord && sendDeadline > 0 && before >= sendDeadline)
                    {
                        TraceStatusBarShellActivation(action, generation, L"send-input", started,
                            L"handoff-expired", 0, count, 0, hostUiThread);
                        return 0u;
                    }
                    const UINT accepted = SendInput(count, input, size);
                    TraceStatusBarShellActivation(action, generation, L"send-input", started,
                        accepted == count ? L"accepted" : L"incomplete",
                        snowdesktop::UiAnimationScheduler::MonotonicMilliseconds() - before, count, accepted,
                        hostUiThread);
                    return accepted;
                };
                request->relay = Relay::Start(foreground, chord, std::move(api));
                if (!request->relay) { finish(Relay::Result::Failed); return; }
                TraceStatusBarShellActivation(action, generation, L"relay-start",
                    hold->shortcutStartedMilliseconds);
            });
        if (!statusBarActivationToken_)
        {
            if (mouseHandoff) mouseHandoff->Cancel();
            hold->shortcutFinished = true;
            statusBarActivationMonitor_ = nullptr;
            TraceStatusBarShellActivation(action, generation, L"finished", hold->shortcutStartedMilliseconds,
                L"scheduler-unavailable");
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"StatusBar system shortcut relay scheduler unavailable", DiagnosticLogLevel::Error);
            MessageBeep(MB_ICONWARNING);
        }
    }
    else if (snowdesktop::IsStatusBarContextMenuAction(action))
    {
        const snowdesktop::modern_menu::KeyboardContextMenu keyTips(hold->showMenuKeyTips);
        ShowStatusBarContextMenu(action, owner, anchor, monitor, current, hold->keyboardFocusReturn);
    }
    else if (action == Action::QuickSearch)
    {
        if (systemPanel_) systemPanel_->Hide();
        if (quickNavigation_->open) CloseQuickNavigation();
        else
        {
            statusBarQuickNavigationMonitor_ = monitor;
            const POINT point{(anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2};
            OpenQuickNavigation(QuickNavigationInvocationSource::StatusBar, point);
            if (quickNavigation_->open) quickNavigation_->keyboardFocusReturn = hold->keyboardFocusReturn;
        }
    }
    else if (action == Action::Settings)
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(snowdesktop::SettingsPage::StatusBar));
    else if (hold->dockEdge || (statusBar_ && statusBar_->IsInteractionAvailable(monitor)))
    {
        ensureSystemPanel();
        const auto& settings = generalSettings_.statusBar;
        auto layout = settings.MonitorLayout(BarRoleForMonitor(monitor));
        if (hold->dockEdge) layout.position = *hold->dockEdge;
        const bool clockAtRight = action == Action::Calendar &&
            (settings.timeNotificationRightAligned || IsStatusBarAppNameCentered(monitor, settings) ||
                statusBar_->MergedStripBounds(monitor).has_value());
        systemPanel_->Show(action, owner, anchor,
            snowdesktop::ResolvePopupRuleTheme(generalSettings_.barPanelAppearanceOverride, collectionPopupAppearance_), settings,
            layout, action == Action::Tray ? EnsureDockTrayService() : (statusBar_ ? statusBar_->Tray() : nullptr),
            systemDataProvider_, clockAtRight, hold->keyboardFocusReturn, hold->trayDragCapture);
    }
}

bool DesktopApp::IsStatusBarAppNameCentered(HMONITOR monitor, const snowdesktop::StatusBarSettings& settings) const
{
    if (!statusBar_ || !settings.foregroundAppName || !settings.foregroundAppNameCentered ||
        statusBar_->MergesDock(monitor)) return false;
    const auto monitors = BarWidgetMonitors(false);
    return !monitors.empty() &&
        snowdesktop::StatusBarItemMonitorVisible(settings.itemMonitorVisibility, "foregroundAppName",
            snowdesktop::MonitorRoleMask(BarRoleForMonitor(monitor), gridPages_.size()),
            BarWidgetAvailableRoles(monitors), monitor == monitors.front());
}

void DesktopApp::ShowStatusBarContextMenu(snowdesktop::StatusBarAction action, HWND owner, RECT anchor,
    HMONITOR monitor, const std::function<bool()>& current, const std::function<void()>& keyboardFocusReturn,
    const StatusBarMenuTracker& track, std::function<void()>* deferredCommand)
{
    using Action = snowdesktop::StatusBarAction;
    using namespace snowdesktop::menu_fluent_glyphs;
    if (!track)
    {
        if (systemPanel_) systemPanel_->Hide();
        PrepareMenuIconsForPoint({anchor.left, anchor.bottom});
    }
    const bool merged = statusBar_ && statusBar_->MergedStripBounds(monitor).has_value();
    POINT dockPoint{anchor.left, anchor.top};
    const DockContainer* contextDock = merged && hwnd_ && ScreenToClient(hwnd_, &dockPoint)
        ? GetDockContainerAtPoint(dockPoint) : nullptr;
    const bool powerUserMenu = !track && contextDock && contextDock->IsWindowsButtonPoint(dockPoint);
    const bool mergedItemMenu = merged && (track || powerUserMenu || action != Action::Menu);
    HMENU mergedPositionMenu = nullptr;
    HMENU menu = merged ? CreateDockContextMenu(true, monitor, &mergedPositionMenu, mergedItemMenu) : CreatePopupMenu();
    if (!menu) { if (!track) ClearMenuIcons(); return; }
    HMENU settingsMenu = nullptr;
    if (merged)
    {
        for (int index = 0; index < GetMenuItemCount(menu); ++index)
        {
            settingsMenu = GetSubMenu(menu, index);
            if (!settingsMenu) continue;
            if (mergedItemMenu && !RemoveMenu(menu, static_cast<UINT>(index), MF_BYPOSITION))
            {
                DestroyMenu(menu);
                if (!track) ClearMenuIcons();
                return;
            }
            break;
        }
    }
    if (!merged)
    {
        if (action != Action::Menu && action != Action::MenuShowDesktop)
        {
            AppendMenuW(menu, MF_STRING, 1, _LW("statusBar.menu.settings"));
            SetMenuItemIcon(menu,1,L"\uF6A9",MenuIconFont::FluentRegular);
        }
        AppendMenuW(menu, MF_STRING, 2, _LW("statusBar.taskManager"));
        SetMenuItemIcon(menu,2,snowdesktop::system_menu_icon::taskManager,MenuIconFont::FluentRegular);
    }
    // Use the clicked item's identity for direct quick settings.
    using Settings = snowdesktop::StatusBarSettings;
    struct Flag { const char* key; bool Settings::* member; Action context; const wchar_t* glyph; };
    // Official Fluent Regular 20 glyphs from the embedded font's pinned upstream commit.
    const Flag flags[]{
        {"statusBar.menu", &Settings::menu, Action::MenuSystem, L"\uF133"}, // apps
        {"statusBar.quickSearch", &Settings::quickSearch, Action::MenuQuickSearch, L"\uF68F"}, // search
        {"statusBar.taskView", &Settings::taskView, Action::MenuTaskView, L"\uE05D"}, // app_recent
        {"statusBar.foregroundAppName", &Settings::foregroundAppName, Action::MenuForegroundAppName, L"\uE05E"}, // app_title
        {"statusBar.cpu", &Settings::cpu, Action::MenuCpu, L"\uE4AC"}, // developer_board
        {"statusBar.memoryAndVram", &Settings::memory, Action::MenuMemory, L"\uE9F3"}, // ram
        {"statusBar.gpu", &Settings::gpu, Action::MenuGpu, L"\uE4A2"}, // desktop_signal
        {"statusBar.traffic", &Settings::traffic, Action::MenuTraffic, L"\uE45F"}, // data_usage
        {"statusBar.processorPower", &Settings::processorPower, Action::MenuProcessorPower, L"\uE4AD"}, // developer_board_lightning
        {"statusBar.diskIo", &Settings::diskIo, Action::MenuDiskIo, L"\uE6E3"},
        {"statusBar.clock", &Settings::clock, Action::MenuTime, L"\uE24E"}, // calendar_ltr
        {"statusBar.clockShowSeconds", &Settings::clockShowSeconds, Action::MenuTime, L"\uF2DD"}, // clock
        {"statusBar.notifications", &Settings::notifications, Action::MenuNotifications, L"\uF114"}, // alert
        {"statusBar.inputMethod", &Settings::inputMethod, Action::MenuInputMethod, L"\uF4B8"}, // keyboard
        {"statusBar.batteryPercentage", &Settings::batteryPercentage, Action::MenuControlCenter, L"\uF1CD"}, // battery_9_20
        {"statusBar.audioControls", &Settings::audioControls, Action::MenuControlCenter, L"\uEB42"}, // speaker_2
        {"statusBar.brightnessControls", &Settings::brightnessControls, Action::MenuControlCenter, L"\uF8A1"}, // weather_sunny
        {"statusBar.wifiControls", &Settings::wifiControls, Action::MenuControlCenter, L"\uF8AC"}, // wifi_1
        {"statusBar.bluetoothControls", &Settings::bluetoothControls, Action::MenuControlCenter, L"\uF1DE"}, // bluetooth
        {"statusBar.mediaControls", &Settings::mediaControls, Action::MenuControlCenter, L"\uF605"}, // play
        {"statusBar.powerControls", &Settings::powerControls, Action::MenuControlCenter, L"\uF60E"}}; // power
    // These commands can share a menu with file actions and widget auto-collection.
    constexpr UINT positionBase = 44000, mergedPositionBase = 44002, monitorVisibilityBase = 44010, scaleBase = 44020;
    constexpr UINT flagBase = 44100, clockBase = 44200, timePositionBase = 44210, controlBase = 44220, inputPanelBase = 44230,
        controlDisplayBase = 44240, displayModeBase = 44250,
        revealGestureBase = 44260, appNamePositionBase = 44270,
        readoutBase = 44280, readoutFollow = 44285, itemMonitorBase = 44290, controlDisplayFollow = 44243;
    constexpr UINT mergedDetailedCommand = 44300;
    static_assert(positionBase > kContextWidgetAutoCollectCategoryLast);
    using ItemMonitorVisibility = snowdesktop::StatusBarItemMonitorVisibility;
    const auto itemMonitorMember = [action]() -> int ItemMonitorVisibility::* {
        switch (action)
        {
        case Action::MenuSystem: return &ItemMonitorVisibility::menu;
        case Action::MenuQuickSearch: return &ItemMonitorVisibility::quickSearch;
        case Action::MenuTaskView: return &ItemMonitorVisibility::taskView;
        case Action::MenuForegroundAppName: return &ItemMonitorVisibility::foregroundAppName;
        case Action::MenuCpu: return &ItemMonitorVisibility::cpu;
        case Action::MenuMemory: return &ItemMonitorVisibility::memory;
        case Action::MenuGpu: return &ItemMonitorVisibility::gpu;
        case Action::MenuProcessorPower: return &ItemMonitorVisibility::processorPower;
        case Action::MenuTraffic: return &ItemMonitorVisibility::traffic;
        case Action::MenuDiskIo: return &ItemMonitorVisibility::diskIo;
        case Action::MenuTray: return &ItemMonitorVisibility::tray;
        case Action::MenuTime: return &ItemMonitorVisibility::clock;
        case Action::MenuNotifications: return &ItemMonitorVisibility::notifications;
        case Action::MenuShowDesktop: return &ItemMonitorVisibility::showDesktop;
        case Action::MenuNetwork: case Action::MenuAudio: case Action::MenuPower:
        case Action::MenuControlCenter: case Action::MenuInputMethod:
            return &ItemMonitorVisibility::controlCenter;
        default: return nullptr;
        }
    }();
    constexpr std::size_t readoutFlagsBegin = 4, systemFlagsBegin = 10, controlFlagsBegin = 15;
    using ReadoutMode = snowdesktop::StatusBarReadoutMode;
    const auto* readoutChoice = [action]() -> const snowdesktop::StatusBarReadoutField* {
        switch (action)
        {
        case Action::MenuCpu: return &snowdesktop::kStatusBarCpuReadout;
        case Action::MenuMemory: return &snowdesktop::kStatusBarMemoryReadout;
        case Action::MenuGpu: return &snowdesktop::kStatusBarGpuReadout;
        case Action::MenuTraffic: return &snowdesktop::kStatusBarTrafficReadout;
        case Action::MenuProcessorPower: return &snowdesktop::kStatusBarPowerReadout;
        case Action::MenuDiskIo: return &snowdesktop::kStatusBarDiskIoReadout;
        default: return nullptr;
        }
    }();
    const auto readoutCount = readoutChoice ? static_cast<UINT>(readoutChoice->ChoiceCount()) : 0u;
    const Settings currentSettings = generalSettings_.statusBar;
    snowdesktop::BarMonitorVisibilityMenu statusVisibility(monitorVisibilityBase,
        currentSettings.enabled, currentSettings.monitorScope, currentSettings.monitorVisibility);
    snowdesktop::BarMonitorVisibilityMenu dockVisibility(snowdesktop::kDockMonitorVisibilityFirst,
        generalSettings_.dockEnabled, dockSettings_.monitorScope, dockSettings_.monitorVisibility);
    const auto monitorRole = BarRoleForMonitor(monitor);
    const auto barLayout = currentSettings.MonitorLayout(monitorRole);
    const bool canShowMonitorLayout = monitorRole == BarMonitorRole::First || BarMonitorOverrideAvailable();
    const bool independentPresentation = monitorRole != BarMonitorRole::First;
    const auto& presentationOverride = monitorRole == BarMonitorRole::Last
        ? currentSettings.lastMonitorOverride : currentSettings.otherMonitorOverride;
    const auto choiceLabel = [](const wchar_t* label, bool selected) {
        std::wstring text = label;
        if (selected) { text += L"\t"; text += _LW("statusBar.menu.current"); }
        return text;
    };
    const auto addChoice = [&](HMENU target, UINT command, const wchar_t* label, bool selected,
        const wchar_t* glyph = nullptr, bool disabled = false) {
        const auto text = choiceLabel(label, selected);
        AppendMenuW(target, MF_STRING | (disabled ? MF_GRAYED : 0), command, text.c_str());
        if (glyph) SetMenuItemIcon(target, command, glyph, MenuIconFont::FluentRegular);
    };
    const auto flagLabel = [&](std::size_t index, bool visible) {
        std::wstring label = _LW(flags[index].key);
        label += L"\t";
        label += _LW(visible ? "app.interact.shown" : "app.interact.hidden");
        return label;
    };
    const auto addFlag = [&](HMENU target, std::size_t index) {
        const auto command = flagBase + static_cast<UINT>(index);
        const auto label = flagLabel(index, currentSettings.*(flags[index].member));
        AppendMenuW(target, MF_STRING, command, label.c_str());
        SetMenuItemIcon(target, command, flags[index].glyph, MenuIconFont::FluentRegular);
    };
    const auto addFlags = [&](HMENU target, std::size_t first, std::size_t end) {
        for (auto index = first; index < end; ++index) addFlag(target, index);
    };
    const auto submenu = [&](HMENU parent, const char* label, const wchar_t* glyph) {
        const auto child = CreatePopupMenu();
        if (!child) return static_cast<HMENU>(nullptr);
        if (!AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(child), _LW(label)))
        { DestroyMenu(child); return static_cast<HMENU>(nullptr); }
        SetMenuItemIcon(parent, reinterpret_cast<UINT_PTR>(child), glyph, MenuIconFont::FluentRegular);
        return child;
    };
    const auto availableItemMonitorRoles = [&](const Settings& settings) {
        return snowdesktop::AvailableBarMonitorRoles(settings.monitorScope, settings.monitorVisibility,
            BuildMonitorRenderOrder().size());
    };
    const auto updateItemMonitorRows = [&](auto& items, const Settings& settings) {
        if (!itemMonitorMember) return;
        const int selection = settings.itemMonitorVisibility.*itemMonitorMember;
        const int available = availableItemMonitorRoles(settings);
        snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command < itemMonitorBase || item.command - itemMonitorBase >= std::size(kBarMonitorRoleLabels))
                return;
            const UINT index = item.command - itemMonitorBase;
            const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(index));
            item.label = snowdesktop::BarMonitorVisibilityMenu::Label(index, (selection & bit) != 0);
            item.enabled = snowdesktop::CanChangeBarItemMonitorVisibility(selection, selection ^ bit, available);
        });
    };
    const auto addTimePositionChoices = [&](HMENU target) {
        if (IsStatusBarAppNameCentered(monitor, currentSettings)) return;
        if (const auto position = submenu(target, "statusBar.timeNotificationPosition", L"\uE039"))
        {
            addChoice(position, timePositionBase, _LW("app.settings.taskbar_center"), !currentSettings.timeNotificationRightAligned, L"\uE025");
            addChoice(position, timePositionBase + 1, _LW("app.dock.right"), currentSettings.timeNotificationRightAligned, L"\uE039");
        }
    };
    const auto addAppNamePositionChoices = [&](HMENU target) {
        if (merged || !currentSettings.foregroundAppName) return;
        if (const auto position = submenu(target, "statusBar.foregroundAppNamePosition", L"\uE05E"))
        {
            addChoice(position, appNamePositionBase, _LW("statusBar.foregroundAppNameHead"), !currentSettings.foregroundAppNameCentered, L"\uF15B");
            addChoice(position, appNamePositionBase + 1, _LW("app.settings.taskbar_center"), currentSettings.foregroundAppNameCentered, L"\uE025");
        }
    };
    const auto addTimeChoices = [&](HMENU target) {
        if (const auto panel = submenu(target, "statusBar.clockPanel", L"\uF235")) // calendar_settings_20
        {
            addChoice(panel, clockBase, _LW("statusBar.panelCustom"), !currentSettings.clockSystemPanel, L"\uE5C2");
            addChoice(panel, clockBase + 1, _LW(snowdesktop::StatusBarSupportsSystemQuickSettings() ?
                "statusBar.panelSystemCalendar" : "statusBar.panelSystemDateTime"), currentSettings.clockSystemPanel, L"\uE24E");
        }
        if (!merged) addTimePositionChoices(target);
    };
    const auto addInputChoices = [&](HMENU target) {
        if (const auto panel = submenu(target, "statusBar.inputMethodPanel", L"\uE495")) // desktop_keyboard_20
        {
            addChoice(panel, inputPanelBase, _LW("statusBar.panelCustom"), !currentSettings.inputMethodSystemPanel, L"\uE5C2");
            addChoice(panel, inputPanelBase + 1, _LW("statusBar.panelSystemInput"), currentSettings.inputMethodSystemPanel, L"\uF4B8");
        }
    };
    constexpr const char* controlDisplayLabels[]{"app.interact.shown", "statusBar.controlCenterSingleIcon", "app.interact.hidden"};
    constexpr const wchar_t* controlDisplayGlyphs[]{L"\uE5F2", L"\uE41B", L"\uE5F5"}; // eye, control_button, eye_off
    const auto addControlChoices = [&](HMENU target) {
        const bool inherited = !presentationOverride.controlCenterSingleIcon.has_value();
        if (canShowMonitorLayout || !inherited)
            if (const auto display = submenu(target, "statusBar.controlCenterDisplay", L"\uE41B"))
            {
                const int selected = !independentPresentation && !currentSettings.controlCenter
                    ? 2 : barLayout.controlCenterSingleIcon ? 1 : 0;
                if (canShowMonitorLayout)
                    for (UINT index = 0; index < (independentPresentation ? 2u : 3u); ++index)
                        addChoice(display, controlDisplayBase + index, _LW(controlDisplayLabels[index]),
                            static_cast<UINT>(selected) == index, controlDisplayGlyphs[index]);
                if (independentPresentation)
                    addChoice(display, controlDisplayFollow, _LW("settings.bar.monitorOverrides.follow"),
                        inherited, L"\uF190", inherited);
            }
        if (snowdesktop::StatusBarSupportsSystemQuickSettings())
            if (const auto panel = submenu(target, "statusBar.controlCenterPanel", L"\uE8AC")) // panel_bottom_20
            {
                addChoice(panel, controlBase, _LW("statusBar.panelCustom"), !currentSettings.controlCenterSystemPanel, L"\uE5C2");
                addChoice(panel, controlBase + 1, _LW("statusBar.panelSystemControls"), currentSettings.controlCenterSystemPanel, L"\uF587");
            }
    };
    const auto addControlContents = [&](HMENU target) {
        if (const auto contents = submenu(target, "statusBar.controlCenterContent", L"\uF587")) // options_20
        {
            constexpr std::size_t networkFlagsBegin = 17, mediaFlagsBegin = 19;
            addFlags(contents, controlFlagsBegin, networkFlagsBegin);
            AppendMenuW(contents, MF_SEPARATOR, 0, nullptr);
            addFlags(contents, networkFlagsBegin, mediaFlagsBegin);
            AppendMenuW(contents, MF_SEPARATOR, 0, nullptr);
            addFlags(contents, mediaFlagsBegin, std::size(flags));
        }
    };
    if (action != Action::Menu)
    {
        if (!merged) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (std::size_t index = 0; index < controlFlagsBegin; ++index)
            if (flags[index].context == action) addFlag(menu, index);
        if (readoutChoice)
        {
            const bool inherited = !(presentationOverride.*(readoutChoice->overrideMember)).has_value();
            if (canShowMonitorLayout || !inherited)
                if (const auto choices = submenu(menu, readoutChoice->label, L"\uF57D")) // number_symbol_20
                {
                    if (canShowMonitorLayout)
                        for (UINT index = 0; index < readoutCount; ++index)
                        {
                            const bool selected = barLayout.*(readoutChoice->layoutMember) == static_cast<ReadoutMode>(index);
                            addChoice(choices, readoutBase + index,
                                _LW(readoutChoice->ChoiceLabel(static_cast<int>(index))), selected);
                        }
                    if (independentPresentation)
                    {
                        if (canShowMonitorLayout) AppendMenuW(choices, MF_SEPARATOR, 0, nullptr);
                        addChoice(choices, readoutFollow, _LW("settings.bar.monitorOverrides.follow"), inherited, nullptr, inherited);
                    }
                }
        }
        if (action == Action::MenuForegroundAppName) addAppNamePositionChoices(menu);
        if (action == Action::MenuTime) addTimeChoices(menu);
        if (action == Action::MenuNotifications && !merged) addTimePositionChoices(menu);
        if (action == Action::MenuInputMethod) addInputChoices(menu);
        if (action == Action::MenuControlCenter)
        {
            addControlChoices(menu);
            addControlContents(menu);
        }
        // This scope belongs to the clicked item. The bar-wide scope is in the settings submenu.
        if (itemMonitorMember)
            if (const auto scope = submenu(menu, "settings.dock.monitor", kBarDisplayScope))
            {
                const int selection = currentSettings.itemMonitorVisibility.*itemMonitorMember;
                const int available = availableItemMonitorRoles(currentSettings);
                for (UINT index = 0; index < std::size(kBarMonitorRoleLabels); ++index)
                {
                    const int bit = BarMonitorRoleBit(static_cast<BarMonitorRole>(index));
                    const bool editable = snowdesktop::CanChangeBarItemMonitorVisibility(selection, selection ^ bit, available);
                    const auto label = snowdesktop::BarMonitorVisibilityMenu::Label(index, (selection & bit) != 0);
                    AppendMenuW(scope, MF_STRING | (editable ? 0 : MF_GRAYED), itemMonitorBase + index, label.c_str());
                }
            }
    }
    HMENU independentDock = nullptr;
    if (merged)
    {
        // Reuse the merged settings popup, keeping active
        // settings on this level and editable standalone preferences below.
        if (settingsMenu)
        {
            const int last = GetMenuItemCount(settingsMenu) - 1;
            independentDock = GetSubMenu(settingsMenu, last);
            if (independentDock && !RemoveMenu(settingsMenu, static_cast<UINT>(last), MF_BYPOSITION))
                independentDock = nullptr;
        }
    }
    else
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        settingsMenu = submenu(menu, "settings.nav.statusBar", kStatusBar);
        if (!track) AppendBarAddWidgetMenu(menu);
    }
    if (settingsMenu)
    {
        const auto addEdgeChoices = [&](HMENU edge, UINT base) {
            if (!edge) return;
            addChoice(edge, base, _LW("app.dock.top"), barLayout.position == DockPosition::Top, L"\uF19B");
            addChoice(edge, base + 1, _LW("app.dock.bottom"), barLayout.position == DockPosition::Bottom, L"\uF148");
        };
        const HMENU independentStatus = merged ? CreatePopupMenu() : settingsMenu;
        if (merged) addEdgeChoices(mergedPositionMenu, mergedPositionBase);
        if (canShowMonitorLayout && independentStatus)
        {
            addEdgeChoices(submenu(independentStatus, "statusBar.position", kBarPosition), positionBase);
            if (const auto scale = submenu(independentStatus, "statusBar.scale", L"\uF8C4")) // zoom_in_20
                for (UINT index = 0; index < 6; ++index)
                {
                    constexpr int percent[]{75, 100, 125, 150, 200, 300};
                    const auto label = std::to_wstring(percent[index]) + L"%";
                    addChoice(scale, scaleBase + index, label.c_str(), std::abs(barLayout.scale * 100 - percent[index]) < .5f);
                }
        }
        if (independentStatus)
            if (const auto scope = submenu(independentStatus, "settings.dock.monitor", kBarDisplayScope))
                statusVisibility.Append(scope);
        if (canShowMonitorLayout && independentStatus)
        {
            if (!merged)
                if (const auto modes = snowdesktop::AppendBarDisplayModeMenu(independentStatus, displayModeBase,
                    snowdesktop::GetBarDisplayMode(barLayout)))
                    SetMenuItemIcon(independentStatus, reinterpret_cast<UINT_PTR>(modes), L"\uE5F2", MenuIconFont::FluentRegular);
            if (const auto gesture = submenu(independentStatus, "settings.dock.edgeRevealGesture", kBarEdgeGesture))
            {
                addChoice(gesture, revealGestureBase, _LW("settings.dock.gestureSwipe"), barLayout.edgeRevealGesture == 0, kBarEdgeGesture);
                addChoice(gesture, revealGestureBase + 1, _LW("settings.dock.gestureHover"), barLayout.edgeRevealGesture == 1, kBarHover);
            }
        }
        if (!merged) AppendMenuW(settingsMenu, MF_SEPARATOR, 0, nullptr);
        if (const auto section = submenu(settingsMenu, "statusBar.barItems", kContentLayout))
        {
            addFlags(section, 0, readoutFlagsBegin);
            addAppNamePositionChoices(section);
            AppendMenuW(section, MF_SEPARATOR, 0, nullptr);
            addFlags(section, readoutFlagsBegin, systemFlagsBegin);
            AppendMenuW(section, MF_SEPARATOR, 0, nullptr);
            constexpr std::size_t notificationsFlag = 12;
            addFlags(section, systemFlagsBegin, notificationsFlag);
            addTimeChoices(section);
            addFlags(section, notificationsFlag, controlFlagsBegin);
            addInputChoices(section);
            addControlChoices(section);
        }
        addControlContents(settingsMenu);
        if (merged)
        {
            AppendMenuW(settingsMenu, MF_SEPARATOR, 0, nullptr);
            if (independentStatus)
            {
                if (!AppendMenuW(settingsMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(independentStatus), _LW("settings.nav.statusBar")))
                    DestroyMenu(independentStatus);
                else SetMenuItemIcon(settingsMenu, reinterpret_cast<UINT_PTR>(independentStatus), kStatusBar, MenuIconFont::FluentRegular);
            }
            if (independentDock)
            {
                if (!AppendMenuW(settingsMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(independentDock), _LW("app.settings.dock_bar")))
                    DestroyMenu(independentDock);
                else SetMenuItemIcon(settingsMenu, reinterpret_cast<UINT_PTR>(independentDock), kDockBar, MenuIconFont::FluentRegular);
            }
        }
        AppendMenuW(settingsMenu, MF_SEPARATOR, 0, nullptr);
        if (mergedItemMenu) AppendBarAddWidgetMenu(settingsMenu);
        const UINT detailedCommand = merged ? mergedDetailedCommand : 1;
        AppendMenuW(settingsMenu, MF_STRING, detailedCommand, _LW("statusBar.menu.detailed"));
        SetMenuItemIcon(settingsMenu, detailedCommand, L"\uF6A9", MenuIconFont::FluentRegular);
    }
    if (powerUserMenu)
    {
        const HMENU root = settingsMenu ? snowdesktop::power_user_menu::Create(settingsMenu,
            [this](HMENU parent, UINT_PTR command, const wchar_t* glyph) {
                SetMenuItemIcon(parent, command, glyph, MenuIconFont::FluentRegular);
            }, true) : nullptr;
        DestroyMenu(menu);
        if (!root)
        {
            if (settingsMenu) DestroyMenu(settingsMenu);
            ClearMenuIcons();
            return;
        }
        menu = root;
    }
    else if (mergedItemMenu && !track)
        AppendBarSettingsSubmenu(menu, settingsMenu, AddWidgetSurface::MergedBar);
    statusBarMenuMonitor_ = monitor;
    statusBarMenuOwner_ = owner;
    statusBarMenuAction_ = track ? Action::None : action;
    const StatusBarMenuCommandHandler keepOpen = [&](UINT choice, auto& items) {
        const StatusBarMenuUpdate updateScope;
        if (statusVisibility.Toggle(choice, items, settingsController_.get()) ||
            dockVisibility.Toggle(choice, items, settingsController_.get()))
        {
            if (settingsController_)
                updateItemMonitorRows(items, settingsController_->Snapshot()->values.general.statusBar);
            return true;
        }
        if (merged && ApplyDockVisibilityMenuCommand(choice, items, monitor))
            return true;
        if (itemMonitorMember && choice >= itemMonitorBase && choice - itemMonitorBase < std::size(kBarMonitorRoleLabels))
        {
            if (!settingsController_) return true;
            auto settings = settingsController_->Snapshot()->values.general;
            const int available = availableItemMonitorRoles(settings.statusBar);
            const int previous = settings.statusBar.itemMonitorVisibility.*itemMonitorMember;
            const int selection = previous ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(choice - itemMonitorBase));
            if (!snowdesktop::CanChangeBarItemMonitorVisibility(previous, selection, available)) return true;
            settings.statusBar.itemMonitorVisibility.*itemMonitorMember = selection;
            settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::Commit);
            if (!settingsController_->FlushPending().Succeeded())
            {
                MessageBeep(MB_ICONWARNING);
                return true;
            }
            updateItemMonitorRows(items, settingsController_->Snapshot()->values.general.statusBar);
            return true;
        }
        if (!independentPresentation && choice >= controlDisplayBase &&
            choice - controlDisplayBase < std::size(controlDisplayLabels))
        {
            if (!settingsController_) return true;
            auto settings = settingsController_->Snapshot()->values.general;
            settings.statusBar.controlCenter = choice != controlDisplayBase + 2;
            settings.statusBar.controlCenterSingleIcon = choice == controlDisplayBase + 1;
            settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::Commit);
            if (!settingsController_->FlushPending().Succeeded())
            {
                MessageBeep(MB_ICONWARNING);
                return true;
            }
            const auto applied = settingsController_->Snapshot();
            const auto& status = applied->values.general.statusBar;
            const UINT selected = !status.controlCenter ? 2u : status.controlCenterSingleIcon ? 1u : 0u;
            snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
                if (item.command >= controlDisplayBase &&
                    item.command - controlDisplayBase < std::size(controlDisplayLabels))
                    item.label = choiceLabel(_LW(controlDisplayLabels[item.command - controlDisplayBase]),
                        item.command == controlDisplayBase + selected);
            });
            return true;
        }
        if (choice < flagBase || choice - flagBase >= std::size(flags)) return false;
        if (!settingsController_) return true;
        const auto index = choice - flagBase;
        const auto member = flags[index].member;
        auto settings = settingsController_->Snapshot()->values.general;
        const bool visible = !(settings.statusBar.*member);
        settings.statusBar.*member = visible;
        settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::Commit);
        if (!settingsController_->FlushPending().Succeeded())
        {
            MessageBeep(MB_ICONWARNING);
            return true;
        }
        snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command == choice) item.label = flagLabel(index, visible);
        });
        return true;
    };
    auto reason = snowdesktop::modern_menu::ExitReason::None;
    std::function<void()> applyWidget;
    UINT command = 0;
    if (track)
    {
        HMENU child = nullptr;
        // Merged item settings were already detached before composing the item menu.
        if (mergedItemMenu) child = settingsMenu;
        else
        {
            for (int index = 0; settingsMenu && index < GetMenuItemCount(menu); ++index)
            {
                if (GetSubMenu(menu, index) != settingsMenu) continue;
                if (RemoveMenu(menu, static_cast<UINT>(index), MF_BYPOSITION)) child = settingsMenu;
                break;
            }
        }
        if (controlHwnd_) statusBarMenuOwner_ = controlHwnd_;
        command = track(child, keepOpen);
    }
    else
    {
        command = ShowBarWidgetContextMenu(menu, {anchor.left, anchor.bottom}, owner,
            merged ? AddWidgetSurface::MergedBar : AddWidgetSurface::StatusBar, monitor, false,
            keepOpen, applyWidget, &reason,
            [this, owner](auto& options) {
                if (controlHwnd_)
                {
                    // A visibility toggle can destroy the source status bar.
                    options.zOrderOwner = controlHwnd_;
                    options.topmost = options.topmost || (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                    statusBarMenuOwner_ = controlHwnd_;
                }
            });
    }
    statusBarMenuMonitor_ = nullptr;
    statusBarMenuOwner_ = nullptr;
    statusBarMenuAction_ = Action::None;
    DestroyMenu(menu);
    if (!track) ClearMenuIcons();
    if (!current()) return;
    if (reason == snowdesktop::modern_menu::ExitReason::Escape && keyboardFocusReturn)
    {
        keyboardFocusReturn();
        return;
    }
    if (applyWidget) { applyWidget(); return; }
    if (!command) return;
    auto execute = [this, command, sourceOwner = owner, monitor, merged, monitorRole,
        readoutChoice, readoutCount, tracked = static_cast<bool>(track)] {
        const HWND commandOwner = tracked && !IsWindow(sourceOwner)
            ? (controlHwnd_ ? controlHwnd_ : hwnd_) : sourceOwner;
        if (command == mergedDetailedCommand)
        {
            ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
                snowdesktop::SettingsPage::StatusBar, "statusBar.mergedBarHeight"));
            return;
        }
        if (snowdesktop::power_user_menu::Execute(command, ShellLaunchOwnerHwnd(commandOwner))) return;
        if (settingsController_)
        {
            const bool mergedEdge = merged && (command == mergedPositionBase || command == mergedPositionBase + 1);
            const bool statusEdge = command == positionBase || command == positionBase + 1;
            const auto requestedEdge = command == positionBase || command == mergedPositionBase ?
                DockPosition::Top : DockPosition::Bottom;
            auto settings = settingsController_->Snapshot()->values.general;
            auto& bar = settings.statusBar;
            const auto currentLayout = bar.MonitorLayout(monitorRole);
            const bool displayChoice = !merged && command >= displayModeBase &&
                command < displayModeBase + snowdesktop::kBarDisplayLabels.size();
            if (displayChoice && command - displayModeBase == static_cast<UINT>(snowdesktop::GetBarDisplayMode(currentLayout)))
                return;
            if (monitorRole != BarMonitorRole::First)
            {
                using Override = snowdesktop::StatusBarMonitorOverride;
                auto& stored = monitorRole == BarMonitorRole::Last ? bar.lastMonitorOverride : bar.otherMonitorOverride;
                const auto followFirst = [&](auto member) {
                    if (BarRoleForMonitor(monitor) != monitorRole || !(stored.*member)) return;
                    (stored.*member).reset();
                    settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                    (void)settingsController_->FlushPending();
                };
                const auto set = [&](const wchar_t* title, auto member, auto sharedMember, auto value) {
                    using Target = BarMonitorEditTarget;
                    const auto target = ConfirmBarMonitorOverride(monitor, monitorRole, !(stored.*member).has_value(), title);
                    if (target == Target::Cancel) return;
                    auto general = settingsController_->Snapshot()->values.general;
                    auto& layout = monitorRole == BarMonitorRole::Last ?
                        general.statusBar.lastMonitorOverride : general.statusBar.otherMonitorOverride;
                    if (target == Target::Shared) general.statusBar.*sharedMember = value;
                    else layout.*member = value;
                    if constexpr (std::is_same_v<decltype(value), DockPosition>)
                        if (mergedEdge)
                        {
                            auto dock = settingsController_->Snapshot()->values.dock;
                            auto& dockOverride = monitorRole == BarMonitorRole::Last ? dock.lastMonitorOverride : dock.otherMonitorOverride;
                            if (target == Target::Shared) dock.position = value;
                            else dockOverride.position = value;
                            settingsController_->UpdateDock(std::move(dock), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                        }
                    settingsController_->UpdateGeneral(std::move(general), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                    (void)settingsController_->FlushPending();
                };
                if (command == controlDisplayFollow)
                {
                    followFirst(&Override::controlCenterSingleIcon);
                    return;
                }
                if (command >= controlDisplayBase && command < controlDisplayBase + 2)
                {
                    const bool singleIcon = command == controlDisplayBase + 1;
                    if (singleIcon != currentLayout.controlCenterSingleIcon)
                        set(_LW("statusBar.controlCenterDisplay"), &Override::controlCenterSingleIcon,
                            &Settings::controlCenterSingleIcon, singleIcon);
                    return;
                }
                if (readoutChoice)
                {
                    if (command == readoutFollow)
                    {
                        followFirst(readoutChoice->overrideMember);
                        return;
                    }
                    if (command >= readoutBase && command - readoutBase < readoutCount)
                    {
                        const auto mode = static_cast<ReadoutMode>(command - readoutBase);
                        if (mode != currentLayout.*(readoutChoice->layoutMember))
                            set(_LW(readoutChoice->label), readoutChoice->overrideMember, readoutChoice->member, mode);
                        return;
                    }
                }
                if (statusEdge || mergedEdge)
                {
                    if (requestedEdge != currentLayout.position)
                        set(_LW("statusBar.position"), &Override::position, &snowdesktop::StatusBarSettings::position, requestedEdge);
                    return;
                }
                if (command >= scaleBase && command < scaleBase + 6)
                {
                    constexpr float scales[]{.75f, 1.f, 1.25f, 1.5f, 2.f, 3.f};
                    if (scales[command - scaleBase] != currentLayout.scale)
                        set(_LW("statusBar.scale"), &Override::scale, &snowdesktop::StatusBarSettings::scale, scales[command - scaleBase]);
                    return;
                }
                if (displayChoice)
                {
                    const auto target = ConfirmBarMonitorOverride(monitor, monitorRole,
                        !stored.reserveScreenSpace && !stored.showOnlyWhenSummoned, _LW("settings.bars.statusMode"));
                    if (target == BarMonitorEditTarget::Cancel) return;
                    auto general = settingsController_->Snapshot()->values.general;
                    const auto mode = static_cast<snowdesktop::BarDisplayMode>(command - displayModeBase);
                    if (target == BarMonitorEditTarget::Shared)
                        snowdesktop::SetBarDisplayMode(general.statusBar, mode);
                    else
                        snowdesktop::SetBarDisplayMode(monitorRole == BarMonitorRole::Last ?
                            general.statusBar.lastMonitorOverride : general.statusBar.otherMonitorOverride, mode);
                    settingsController_->UpdateGeneral(std::move(general), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                    (void)settingsController_->FlushPending();
                    return;
                }
                if (command == revealGestureBase || command == revealGestureBase + 1)
                {
                    const int gesture = static_cast<int>(command - revealGestureBase);
                    if (gesture != currentLayout.edgeRevealGesture)
                        set(_LW("settings.dock.edgeRevealGesture"), &Override::edgeRevealGesture, &snowdesktop::StatusBarSettings::edgeRevealGesture, gesture);
                    return;
                }
            }
            bool changed = true;
            if (statusEdge || mergedEdge)
                bar.position = requestedEdge;
            else if (command >= scaleBase && command < scaleBase + 6)
            {
                constexpr float scales[]{.75f, 1.f, 1.25f, 1.5f, 2.f, 3.f};
                bar.scale = scales[command - scaleBase];
            }
            else if (displayChoice)
                snowdesktop::SetBarDisplayMode(bar, static_cast<snowdesktop::BarDisplayMode>(command - displayModeBase));
            else if (command == revealGestureBase || command == revealGestureBase + 1)
                bar.edgeRevealGesture = static_cast<int>(command - revealGestureBase);
            else if (command == clockBase || command == clockBase + 1) bar.clockSystemPanel = command == clockBase + 1;
            else if (command == inputPanelBase || command == inputPanelBase + 1) bar.inputMethodSystemPanel = command == inputPanelBase + 1;
            else if (readoutChoice && command >= readoutBase && command - readoutBase < readoutCount)
                bar.*(readoutChoice->member) = static_cast<ReadoutMode>(command - readoutBase);
            else if (command == timePositionBase || command == timePositionBase + 1)
                bar.timeNotificationRightAligned = command == timePositionBase + 1;
            else if (!merged && bar.foregroundAppName && (command == appNamePositionBase || command == appNamePositionBase + 1))
                bar.foregroundAppNameCentered = command == appNamePositionBase + 1;
            else if ((command == controlBase || command == controlBase + 1) && snowdesktop::StatusBarSupportsSystemQuickSettings())
                bar.controlCenterSystemPanel = command == controlBase + 1;
            else changed = false;
            if (changed)
            {
                if (mergedEdge)
                {
                    // Queue both domains before the controller applies its
                    // pending snapshot, preserving fusion on every monitor.
                    auto dock = settingsController_->Snapshot()->values.dock;
                    dock.position = bar.position;
                    settingsController_->UpdateDock(std::move(dock), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                }
                settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
                uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
                    if (settingsController_) (void)settingsController_->FlushPending();
                });
                return;
            }
        }
        ExecuteDockContextMenuCommand(command, commandOwner, monitor);
    };
    if (deferredCommand) *deferredCommand = std::move(execute);
    else execute();
}

void DesktopApp::HandleStatusBarPointerPressed(bool widgetHit)
{
    if (!widgetHit && widgetEngine_) widgetEngine_->DismissExpandedSelects();
    // Snapshot before ClearSelection: selected titles and keyboard-retained
    // widget frames can shrink or disappear when their model flags are cleared.
    std::unordered_set<const bool*> clearedFlags;
    const auto remember = [&](const auto& values) {
        for (const auto& value : values)
            if (value.selected) clearedFlags.insert(&value.selected);
    };
    remember(items_);
    remember(dockEntries_);
    remember(dockUnpinnedRunningApps_);
    remember(widgets_);
    for (const auto& widget : widgets_) remember(widget.folderEntries);

    std::vector<RECT> desktopDamage;
    bool completeDesktopDamage = false;
    const auto addDesktop = [&](RECT bounds, int padding) {
        if (IsRectEmptyRect(bounds)) return;
        InflateRect(&bounds, padding, padding);
        desktopDamage.push_back(bounds);
    };
    std::vector<PersistentDockHost*> dockDamage;
    bool popupDamage = false;
    if (!clearedFlags.empty() || keyboardNavVisualFocus_)
    {
        for (const auto& object : items_oo_)
        {
            const auto* icon = dynamic_cast<const DesktopIcon*>(object.get());
            const auto* item = icon ? icon->GetDesktopItem() : nullptr;
            if (!item || !item->selected || IsRectEmptyRect(item->bounds)) continue;
            // DrawItemText expands selected titles to their measured line
            // count, beyond GetItemTextRect's initial height, and can move the
            // origin for explicit newlines. Large cards also project outside
            // their frame. Keep the original complete desktop path until a
            // shared renderer damage contract covers all those old pixels.
            completeDesktopDamage = true;
        }

        std::unordered_set<size_t> widgetOwners;
        for (size_t index = 0; index < widgets_.size(); ++index)
        {
            const bool keyboardFocus = keyboardNavVisualFocus_ && keyboardNavInsideWidget_ &&
                keyboardNavWidgetIndex_ == index;
            if (!widgets_[index].selected && !HasSelectedFilesInWidget(index) && !keyboardFocus) continue;
            const size_t owner = ResolveRenameVisibilityWidgetIndex(index);
            if (owner >= widgets_.size() || !widgetOwners.insert(owner).second) continue;
            const auto& widget = widgets_[owner];
            if (IsRectEmptyRect(widget.bounds)) continue;
            RECT frame = GetStandaloneWidgetFrameRect(widget);
            const RECT move = GetStandaloneWidgetMoveHandleRect(widget);
            const RECT resize = GetStandaloneWidgetResizeHandleRect(widget);
            UnionRect(&frame, &frame, &move);
            UnionRect(&frame, &frame, &resize);
            addDesktop(frame, std::max(8, ScaleWidgetCu(8.f, GetWidgetCellScale(widget))));
        }

        for (const auto& container : containers_)
        {
            auto* dock = dynamic_cast<DockContainer*>(container.get());
            if (!dock) continue;
            const auto& slots = dock->GetSlots();
            if (std::none_of(slots.begin(), slots.end(), [](const auto& slot) {
                return slot->GetItem() && slot->GetItem()->IsSelected();
            })) continue;
            if (IsDockHostedByPersistentHost(dock))
            {
                if (auto* host = FindPersistentDockHost(dock)) dockDamage.push_back(host);
            }
            else
            {
                RECT frame = dock->GetAnimationVisualBounds();
                addDesktop(frame, 8);
            }
        }

        // A Dock folder popup owns temporary folder flags which ClearSelection
        // deliberately does not mutate. Shared desktop flags still affect it.
        const auto popupTargets = GetPopupSelectionTargets();
        popupDamage = std::any_of(popupTargets.begin(), popupTargets.end(), [&](const auto& target) {
            return target.selected && clearedFlags.contains(target.selected);
        });
        if (popupWidgetIndex_ < widgets_.size())
            popupDamage = popupDamage || widgets_[popupWidgetIndex_].selected;
        popupDamage = popupDamage || (GetOpenPopupWidget() && keyboardNavVisualFocus_ &&
            keyboardNavInsideWidget_ && (keyboardNavWidgetIndex_ == popupWidgetIndex_ ||
                (dockFolderPopupOpen_ && keyboardNavWidgetIndex_ >= widgets_.size())));
    }

    // Always reset anchors and keyboard context, including a repeated press
    // with no selected flags. Keep the original input and notification order.
    ClearSelection();
    if (hwnd_ && IsWindow(hwnd_))
    {
        if (completeDesktopDamage) InvalidateRect(hwnd_, nullptr, FALSE);
        else for (const RECT& bounds : desktopDamage) InvalidateRect(hwnd_, &bounds, FALSE);
    }
    for (auto* host : dockDamage) InvalidateFloatingDockWindow(*host);
    if (popupDamage) InvalidateFloatingPopupWindow();
}

void DesktopApp::MigrateStatusReadouts()
{
    if (!settingsController_ || !desktopItemsReady_ || layoutReload_.Pending()) return;
    const auto snapshot = settingsController_->Snapshot();
    const auto& old = snapshot->values.general.statusBar;
    if (old.pendingReadoutModes)
    {
        if (!widgetEngine_ || snapshot->externalReplacementPending) return;
        // Upgrade only from the old host file. Never replace preferences
        // restored with a layout or written after the first conversion.
        const auto owner = WidgetEngine::SingleInstanceId(WideToUtf8(snowdesktop::system_readouts::kPackage));
        std::vector<std::pair<std::string, std::string>> values;
        for (const auto* field : snowdesktop::kStatusBarReadoutFields)
        {
            const auto seed = [&](BarMonitorRole role, const std::string& value) {
                const auto screen = snowdesktop::bar_readouts::Role(role);
                values.emplace_back(snowdesktop::widget_runtime::MonitorStorageKey(field->key, screen), value);
                values.emplace_back(snowdesktop::widget_runtime::MonitorStorageKey(
                    snowdesktop::bar_readouts::DockKey(*field), screen), value);
            };
            seed(BarMonitorRole::First, std::to_string(static_cast<int>(old.*(field->member))));
            for (const auto role : {BarMonitorRole::Last, BarMonitorRole::Other})
            {
                const auto& scoped = role == BarMonitorRole::Last ? old.lastMonitorOverride : old.otherMonitorOverride;
                const auto mode = scoped.*(field->overrideMember);
                seed(role, mode ? std::to_string(static_cast<int>(*mode)) : "follow");
            }
        }
        if (!widgetEngine_->StoreWidgetPreferences(owner, values, true)) return;
    }
    const auto upgrade = snowdesktop::system_readouts::PendingUpgrade(
        snapshot->values.general.statusBar.pendingReadoutMigration, readoutLayoutOwned_);
    if (upgrade == snowdesktop::system_readouts::Upgrade::None && !old.pendingReadoutModes) return;
    if (upgrade != snowdesktop::system_readouts::Upgrade::Convert)
    {
        // Layout was already committed, even if the subsequent settings
        // write was interrupted or an old settings file was restored later.
        auto settings = snapshot->values.general;
        if (upgrade == snowdesktop::system_readouts::Upgrade::RetireOldSwitches)
            for (const auto& entry : widgets_)
                if (snowdesktop::system_readouts::IsPlacement(entry) &&
                    snowdesktop::StatusBarMetricForKey(entry.barPlacement.choice))
                    snowdesktop::system_readouts::RebindOrder(
                        settings.statusBar, entry.barPlacement.choice, WideToUtf8(entry.id));
        snowdesktop::system_readouts::ReflectPlacements(settings.statusBar, widgets_);
        settingsController_->CommitReadoutMigration(std::move(settings));
        (void)settingsController_->FlushPending();
        return;
    }
    ApplyStatusReadoutChanges(0, 0, true);
}

void DesktopApp::QueueStatusReadoutChanges(const snowdesktop::StatusBarSettings& previous,
    const snowdesktop::StatusBarSettings& requested)
{
    // Only a committed switch/scope edit can change membership. Rendering,
    // reordering and restoring a layout must never create or retire a placement.
    if (!desktopItemsReady_ || layoutReload_.Pending() || !settingsController_) return;
    const auto [toggles, scopes] = snowdesktop::system_readouts::Changes(previous, requested, widgets_);
    if (!toggles && !scopes) return;
    // Avoid nesting a layout write inside SettingsController::FlushPending.
    const auto generation = settingsController_->Snapshot()->generation;
    const auto layout = readoutLayoutGeneration_;
    uiAnimationScheduler_.ScheduleOnce(0, [this, toggles, scopes, generation, layout](auto) {
        if (!settingsController_ || settingsController_->Snapshot()->generation != generation ||
            layout != readoutLayoutGeneration_) return;
        ApplyStatusReadoutChanges(toggles, scopes, false);
    });
}

void DesktopApp::ApplyStatusReadoutChanges(unsigned toggles, unsigned scopes, bool upgrading)
{
    if (!widgetEngine_ || !settingsController_ || !desktopItemsReady_ || gridPages_.empty() ||
        applyingReadoutChanges_ || exitRequested_ || layoutReload_.Pending()) return;
    const auto snapshot = settingsController_->Snapshot();
    if (snapshot->externalReplacementPending || snapshot->values.general.statusBar.pendingReadoutMigration != upgrading)
        return;
    const std::wstring packageId = snowdesktop::system_readouts::kPackage;
    const auto package = WidgetEngine::GetWidgetPackage(packageId);
    if (!package || !package->active || !package->enabled || !package->manifest.singleInstance)
    {
        if (!upgrading) UpdateBarWidgetStatusOrder({}, nullptr);
        return;
    }
    applyingReadoutChanges_ = true;
    struct ResetFlag { bool& flag; ~ResetFlag() { flag = false; } } reset{applyingReadoutChanges_};
    const auto& metrics = snowdesktop::kStatusBarMetricFields;
    if (upgrading)
    {
        const auto source = GetGeneralSettingsPath();
        if (!CopyFileW(source.c_str(), (source + L".before-readouts").c_str(), TRUE) &&
            GetLastError() != ERROR_FILE_EXISTS) return;
    }
    else if (toggles)
    {
        const auto& requested = snapshot->values.general.statusBar;
        std::vector<std::wstring> disabled;
        for (const auto& entry : widgets_)
        {
            if (!snowdesktop::system_readouts::IsPlacement(entry)) continue;
            const auto* metric = snowdesktop::StatusBarMetricForKey(entry.barPlacement.choice);
            if (metric && (toggles & (1u << (metric - metrics))) && !(requested.*(metric->enabled)))
                disabled.push_back(entry.id);
        }
        for (const auto& id : disabled)
            DeleteWidgetFromContextMenu(id, packageId, DesktopWidgetType::LuaScript, {}, snowdesktop::WidgetBarPosition::StatusMixed);
    }
    auto settings = settingsController_->Snapshot()->values.general;
    auto& bar = settings.statusBar;
    std::vector<std::pair<size_t, int>> previousScopes;
    std::vector<DesktopWidget> additions;
    bool failed = false;
    for (const auto& metric : metrics)
    {
        const auto bit = 1u << (&metric - metrics);
        if (!upgrading && !((toggles | scopes) & bit)) continue;
        const auto previous = std::find_if(widgets_.begin(), widgets_.end(), [&](const DesktopWidget& candidate) {
            return candidate.packageId == packageId &&
                candidate.barPlacement.position == snowdesktop::WidgetBarPosition::StatusMixed &&
                candidate.barPlacement.choice == metric.key;
        });
        const bool creating = snowdesktop::system_readouts::NeedsPlacement(
            bar.*metric.enabled, previous != widgets_.end(), upgrading, (toggles & bit) != 0);
        if (!creating && (previous == widgets_.end() || !(bar.*metric.enabled))) continue;
        if (!creating && (scopes & bit))
        {
            int requested = 0;
            for (const auto& field : snowdesktop::kStatusBarItemMonitorVisibilityFields)
                if (std::string_view(field.key) == metric.key)
                    requested = bar.itemMonitorVisibility.*field.member;
            if (const auto planned = snowdesktop::system_readouts::PlanScopes(widgets_, metric.key, requested))
                for (const auto& [index, visibility] : *planned)
                {
                    auto& current = widgets_[index].barPlacement.visibility;
                    previousScopes.emplace_back(index, current);
                    current = visibility;
                }
        }
        auto id = creating ? L"readout-" + Utf8ToWide(metric.key) : previous->id;
        if (creating && FindWidgetIndexById(id) < widgets_.size()) id = MakeNewWidgetId();
        if (!creating && std::ranges::find(bar.metricOrder,
            std::string(snowdesktop::kStatusBarMetricWidgetPrefix) + WideToUtf8(id)) != bar.metricOrder.end()) continue;
        if (!widgetEngine_->EnsureWidgetLoaded(id, packageId))
        {
            failed = true;
            continue;
        }
        const auto choices = widgetEngine_->BarChoices(id);
        const char* permission = metric.key == std::string_view("traffic") ? "system.network.read" :
            metric.key == std::string_view("diskIo") ? "system.storage.read" : "system.performance.read";
        if (std::ranges::find(choices, metric.key) == choices.end() || !widgetEngine_->RuntimeHasPermission(id, permission))
        {
            if (creating) widgetEngine_->UnloadWidget(id);
            failed = true;
            continue;
        }
        if (creating)
        {
            DesktopWidget widget;
            widget.id = id;
            widget.packageId = packageId;
            widget.type = DesktopWidgetType::LuaScript;
            widget.title = WidgetEngine::GetWidgetDisplayName(packageId);
            widget.showTitle = false;
            widget.gridSpan = {4, 3};
            widget.barPlacement.position = snowdesktop::WidgetBarPosition::StatusMixed;
            widget.barPlacement.choice = metric.key;
            widget.barPlacement.order = static_cast<int>(std::find(bar.metricOrder.begin(),
                bar.metricOrder.end(), metric.key) - bar.metricOrder.begin());
            for (const auto& field : snowdesktop::kStatusBarItemMonitorVisibilityFields)
                if (std::string_view(field.key) == metric.key)
                    widget.barPlacement.visibility = bar.itemMonitorVisibility.*field.member;
            additions.push_back(std::move(widget));
        }
        snowdesktop::system_readouts::RebindOrder(bar, metric.key, WideToUtf8(id));
    }
    const auto releaseNew = [&] {
        for (const auto& entry : additions) widgetEngine_->UnloadWidget(entry.id);
    };
    if (failed && upgrading)
    {
        releaseNew();
        return;
    }
    // Save the layout before advancing the version. After an interruption,
    // already converted choices are found by package, position and key.
    if (upgrading || !additions.empty() || !previousScopes.empty())
    {
        const auto oldSize = widgets_.size();
        widgets_.insert(widgets_.end(), additions.begin(), additions.end());
        const bool previousOwner = std::exchange(readoutLayoutOwned_, true);
        if (!SaveLayoutSlots(false, false))
        {
            readoutLayoutOwned_ = previousOwner;
            widgets_.resize(oldSize);
            for (const auto& [index, oldScope] : previousScopes)
                widgets_[index].barPlacement.visibility = oldScope;
            releaseNew();
            LayoutItems();
            if (!upgrading)
            {
                applyingReadoutChanges_ = false;
                UpdateBarWidgetStatusOrder({}, nullptr);
            }
            return;
        }
        ApplyPageMapping();
        LayoutItems();
    }
    snowdesktop::system_readouts::ReflectPlacements(bar, widgets_);
    if (upgrading) settingsController_->CommitReadoutMigration(std::move(settings));
    else if (settingsController_->Snapshot()->values.general.statusBar != bar)
        settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::Commit);
    const auto saved = settingsController_->FlushPending();
    if (upgrading && !additions.empty() && saved.Succeeded())
    {
        POINT cursor{};
        GetCursorPos(&cursor);
        ShowOperationHint(OperationHint::ActionResult, _LW("app.overlay.readouts_migrated"), cursor);
    }
    RefreshBarWidgetPresentation();
}

void DesktopApp::SyncStatusBar()
{
    RefreshBarMonitorRoles();
    const bool dockTrayRequired = generalSettings_.dockEnabled &&
        std::any_of(dockSettings_.trayApplications.begin(), dockSettings_.trayApplications.end(),
            [](const auto& rule) { return rule.enabled; });
    const bool barTrayRequired = generalSettings_.statusBar.enabled && generalSettings_.statusBar.tray;
    if (snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Tray) &&
        (dockTrayRequired || barTrayRequired)) EnsureDockTrayService();
    else dockTrayService_.reset();
    if (!systemDataProvider_ || !dcompDevice_ || !dwriteFactory_) return;
    if (systemPanel_) systemPanel_->UpdateSettings(generalSettings_.statusBar);
    if (!generalSettings_.statusBar.enabled)
    {
        CancelStatusBarActivation();
        statusBar_.reset();
        return;
    }
    if (!statusBar_)
    {
        statusBar_ = std::make_unique<snowdesktop::StatusBar>(systemDataProvider_,
            [this](snowdesktop::StatusBarAction action, HWND owner, RECT anchor) {
                if (action == snowdesktop::StatusBarAction::ExitGameMode)
                {
                    ExitGameMode();
                    return;
                }
                // Sample once at the input boundary. Deferred activation must
                // not reinterpret either an ordinary click or a Ctrl click.
                const bool privateClick = snowdesktop::private_pointer::IsDispatchingVirtualInput();
                if (privateClick && (action == snowdesktop::StatusBarAction::MenuInputMethod ||
                    action == snowdesktop::StatusBarAction::InputMethodMenu)) return;
                const auto control = privateClick ? snowdesktop::private_pointer::KeyState(VK_CONTROL) : GetKeyState(VK_CONTROL);
                action = snowdesktop::ResolveStatusBarClick(action, (control & 0x8000) != 0,
                    generalSettings_.statusBar, snowdesktop::StatusBarSupportsSystemQuickSettings());
                if (privateClick && (action == snowdesktop::StatusBarAction::SystemInputMethodPanel ||
                    action == snowdesktop::StatusBarAction::SystemControlCenter)) return;
                ActivateStatusBar(action, owner, anchor);
            },
            [this](HMONITOR monitor) { CancelStatusBarActivation(monitor); },
            [this](const std::wstring& error) {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, error.c_str(), DiagnosticLogLevel::Error);
                snowdesktop::operation_feedback::ShowMessageBox(hwnd_, error.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR);
            },
            [this](ID2D1DeviceContext* context, RECT frame, const PersonalizationSettings& appearance, float scale) {
                auto fillAppearance = snowdesktop::StatusBarFillAppearance(appearance);
                DrawWidgetPanelBackground(context, frame, 0,
                    D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha),
                    D2D1::ColorF(0, 0.f), false, 0, &fillAppearance, false, 0, scale);
                drawing_.Reset();
             }, dockTrayService_);
        statusBar_->SetGameModeMasks(gameMode_.dockMasked, gameMode_.informationMasked);
        statusBar_->SetWidgetCallbacks(
            [this](HMONITOR monitor, bool merged, UINT dpi, int height) {
                return GetStatusBarWidgetItems(monitor, merged, dpi, height);
            },
            [this] { return barWidgetRevealHidden_; },
            [this](HWND window, UINT message, WPARAM keys, POINT point,
                std::wstring_view hit, RECT bounds, RECT visibleBounds) {
                return RouteBarWidgetPointer(window, message, keys, point, hit, bounds, visibleBounds);
            });
        statusBar_->SetPointerPressed([this](bool widgetHit) {
            HandleStatusBarPointerPressed(widgetHit);
        });
        statusBar_->SetTrayDragHandlers([this](const auto& changed) {
            if (!settingsController_) return;
            auto settings = settingsController_->Snapshot()->values.general;
            settings.statusBar.pinnedTrayItems = changed.pinnedTrayItems;
            settings.statusBar.trayOrder = changed.trayOrder;
            settings.statusBar.trayPanels = changed.trayPanels;
            settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
            uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
                if (settingsController_) (void)settingsController_->FlushPending();
            });
        }, [this](std::string_view key, POINT screen) {
            return systemPanel_ && systemPanel_->DropTrayIcon(key, screen);
        });
        const auto commitStatusBarOrder = [this](auto update) {
            if (!settingsController_) return;
            auto settings = settingsController_->Snapshot()->values.general;
            update(settings.statusBar);
            settingsController_->UpdateGeneral(std::move(settings), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
            uiAnimationScheduler_.ScheduleOnce(0, [this](auto) {
                if (settingsController_) (void)settingsController_->FlushPending();
            });
        };
        const auto applyAppName = [](auto& bar, auto& appName) {
            if (!appName) return;
            bar.foregroundAppNameBefore = std::move(appName->before);
            bar.foregroundAppNameAfter = std::move(appName->after);
        };
        statusBar_->SetMetricOrderChanged([commitStatusBarOrder, applyAppName](auto order, auto appName) {
            commitStatusBarOrder([&](auto& bar) {
                bar.metricOrder = std::move(order);
                applyAppName(bar, appName);
            });
        });
        statusBar_->SetLeftOrderChanged([this, commitStatusBarOrder, applyAppName](auto order, auto appName) {
            CompleteStatusBarLeadingWidgetOrder(order);
            commitStatusBarOrder([&](auto& bar) {
                bar.leftOrder = std::move(order);
                applyAppName(bar, appName);
            });
        });
        statusBar_->SetAppNameOrderChanged([commitStatusBarOrder](auto before, auto after) {
            commitStatusBarOrder([&](auto& bar) {
                bar.foregroundAppNameBefore = std::move(before);
                bar.foregroundAppNameAfter = std::move(after);
            });
        });
        statusBar_->SetOrderDragHint([this](std::optional<POINT> screen, bool revealHidden) {
            if (!screen) { HideDragHintWindow(); return; }
            std::wstring hint = _LW("settings.nav.statusBar");
            hint += L" · ";
            hint += _LW("core.drag.bar_show_hidden_hint");
            ShowDragHintWindowScreen(*screen, hint, revealHidden);
        });
        statusBar_->SetDockChanged([this](bool geometry) {
            if (exitRequested_) return;
            if (geometry) ScheduleDisplayTopologyRefresh();
            else
            {
                UpdatePersistentDockHostVisibility();
                InvalidateDockRects();
            }
            ScheduleReservedLayerCheck();
        });
        statusBar_->SetInteractionSessionProvider([this](HMONITOR monitor) {
            const HWND menu = snowdesktop::modern_menu::ActiveRootWindow();
            return IsDockStartMenuActive(monitor) || statusBarActivationMonitor_ == monitor ||
                (statusBarMenuMonitor_ == monitor && statusBarMenuOwner_ && menu &&
                    GetWindow(menu, GW_OWNER) == statusBarMenuOwner_) ||
                (statusBarQuickNavigationMonitor_ == monitor &&
                    quickNavigation_->invocationSource == QuickNavigationInvocationSource::StatusBar &&
                    (quickNavigation_->open || !quickNavigation_->animation.IsHidden())) ||
                (luaWidgetPanelRequest_.barPopupEdge && luaWidgetPanelRequest_.statusBarMonitor == monitor &&
                    !luaWidgetPanelAnimation_.IsHidden()) ||
                (systemPanel_ && systemPanel_->IsOpenForMonitor(monitor)) ||
                (statusBar_ && statusBar_->HasTrayMenuSession(monitor));
        });
        statusBar_->SetDockStateProvider([this](HMONITOR monitor) {
            snowdesktop::StatusBarDockState state;
            state.interacting = statusBar_->HasInteractionSession(monitor);
            state.quickSearch = generalSettings_.dockEnabled && dockSettings_.showQuickSearchButton;
            for (const auto& host : persistentDockHosts_)
            {
                if (!host || !host->active || host->monitor != monitor || !host->container ||
                    !host->hwnd || !IsWindow(host->hwnd)) continue;
                state.promoted = host->promoted;
                if (host->frameReady && IsWindowVisible(host->hwnd) && host->backdrop.IsAvailable())
                {
                    auto dock = host->container->RestingIslandBounds();
                    const auto bar = host->container->AdjoiningStatusBarBounds(dock, CurrentDockAppearance(monitor));
                    if (!IsRectEmpty(&bar))
                    {
                        OffsetRect(&dock, virtualLeft_, virtualTop_);
                        state.adjacentDockBounds = dock;
                        state.adjacentBackdrop = &host->backdrop;
                        state.adjacentBackdropOwner = reinterpret_cast<std::uintptr_t>(host->container);
                        state.adjacentBackdropDevice = d2dDevice_.Get();
                    }
                }
                if (host->container->IsMergedWithStatusBar() && IsWindowVisible(host->hwnd))
                {
                    state.window = host->hwnd;
                    state.inputBounds = host->container->GetInteractiveBounds();
                    OffsetRect(&state.inputBounds, virtualLeft_, virtualTop_);
                    state.mergedDockBounds = host->container->GetBounds();
                    OffsetRect(&state.mergedDockBounds, virtualLeft_, virtualTop_);
                }
                break;
            }
            return state;
        });
        statusBar_->SetMergedAppearanceProvider([this](HMONITOR monitor) { return CurrentDockAppearance(monitor); });
        statusBar_->SetFullscreenSourceProvider([this](HMONITOR monitor) -> std::optional<HWND> {
            return ObservedFullscreenSource(monitor);
        });
        statusBar_->SetTrayDragFeedback(MakeStatusBarTrayDragFeedback());
        statusBar_->SetGraphicsFailureHandler([this](HRESULT error) {
            (void)RequestGraphicsDeviceRecovery(L"StatusBar", error);
        });
        statusBar_->SetSceneProvider([this](HMONITOR monitor) {
            snowdesktop::StatusBarSceneState scene;
            scene.role = BarRoleForMonitor(monitor);
            // Empty entries are published only after successful window and
            // monitor observations. A missing entry remains unknown/default.
            if (const auto found = observedMonitorWindows_.find(monitor);
                found != observedMonitorWindows_.end())
            {
                scene.appWindow = found->second.visible;
                scene.maximizedOrFullscreen = found->second.MaximizedOrFullscreen();
                scene.maximizedProcess = found->second.maximizedProcess;
            }
            return scene;
        });
    }
    const auto order = BuildMonitorRenderOrder();
    const auto& bar = generalSettings_.statusBar;
    std::vector<snowdesktop::StatusBarMonitor> monitors;
    for (size_t index = 0; index < order.size(); ++index)
    {
        const auto role = GetBarMonitorRole(index, order.size());
        if (!BarMonitorVisible(bar.monitorScope, bar.monitorVisibility, role, order.size()))
            continue;
        const auto& page = gridPages_[order[index]];
        RECT screen = page.bounds;
        OffsetRect(&screen, virtualLeft_, virtualTop_);
        if (auto monitor = MonitorFromRect(&screen, MONITOR_DEFAULTTONULL))
        {
            const auto dockLayout = dockSettings_.MonitorLayout(role);
            const auto barLayout = generalSettings_.statusBar.MonitorLayout(role);
            int mergedHeight = 0;
            if (generalSettings_.dockEnabled && dockLayout.edgeAttached &&
                dockLayout.position == barLayout.position &&
                BarMonitorVisible(dockSettings_.monitorScope, dockSettings_.monitorVisibility, role, order.size()))
            {
                UINT dpiX = 96, dpiY = 96;
                if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY))) dpiX = 96;
                mergedHeight = MulDiv(std::clamp(dockLayout.mergedBarHeight, 32, 96), static_cast<int>(dpiX), 96);
            }
            monitors.push_back({page.monitorId, monitor, mergedHeight,
                snowdesktop::ReserveStatusBarSpace(mergedHeight != 0, dockLayout), role,
                mergedHeight ? dockLayout.mergedCenterWidthScalePercent : kMergedCenterDefaultWidthScalePercent,
                desktopWindows_.host ? GetAncestor(desktopWindows_.host, GA_ROOT) : GetShellWindow(),
                mergedHeight && dockLayout.showOnlyWhenSummoned,
                mergedHeight && dockLayout.allowDesktopContentOverlap});
        }
    }
    statusBar_->SetPresentationEnabled(!desktopStartupPresentationPending_);
    auto effectiveStatusBar = generalSettings_.statusBar;
    snowdesktop::system_readouts::SuppressMapped(effectiveStatusBar, widgets_);
    const auto tooltipAppearance = snowdesktop::NativeTooltipAppearance();
    if (!snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Tray)) effectiveStatusBar.tray = false;
    statusBar_->Configure(effectiveStatusBar, personalizationSettings_, monitors,
        dcompDevice_.Get(), dwriteFactory_.Get(), &tooltipAppearance,
        [this](ID2D1DeviceContext* context, RECT frame, const PersonalizationSettings& appearance, float scale) {
            DrawWidgetPanelBackground(context, frame, appearance.cornerRadius * scale,
                D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha),
                D2D1::ColorF(appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB, appearance.widgetBorderAlpha),
                false, appearance.widgetBorderWidth * scale, &appearance, false, 0, scale);
            drawing_.Reset();
        }, order.size(), dockSettings_.maximizedAppExceptions);
    // Re-apply the host-owned Show Desktop guard to bars created or replaced
    // by this configuration pass.
    statusBar_->SetSystemShowDesktopActive(systemShowDesktopLayerGuardActive_);
}
