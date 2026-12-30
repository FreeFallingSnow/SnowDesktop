#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "app/dock/persistent_dock_host.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include "dock/dock_appbar.h"
#include "platform/window_observation.h"
#include <algorithm>
#include <dwmapi.h>
#include <utility>

namespace
{
struct ResetWindowObservation
{
    bool& active;
    ~ResetWindowObservation() { active = false; }
};
}

void DesktopApp::RefreshWindowObservations()
{
    if (windowObservationInProgress_) return;
    windowObservationInProgress_ = true;
    const ResetWindowObservation reset{windowObservationInProgress_};
    const DWORD revision = windowObservationRevision_.load(std::memory_order_relaxed);
    const LONG left = virtualLeft_, top = virtualTop_;
    const HWND desktop = hwnd_;
    std::vector<RECT> pages;
    pages.reserve(gridPages_.size());
    for (const auto& page : gridPages_)
    {
        RECT screen = page.bounds;
        OffsetRect(&screen, left, top);
        pages.push_back(screen);
    }
    const HWND desktopSurface = desktopWindows_.defView ? desktopWindows_.defView : desktopWindows_.host;
    const HWND desktopRoot = desktopSurface ? GetAncestor(desktopSurface, GA_ROOT) : nullptr;
    const HWND nativeRoot = !customDesktopVisible_ && nativeWidgets_ ? nativeWidgets_->CoverageRoot() : nullptr;
    auto snapshot = snowdesktop::window_observation::Observe(pages, desktopRoot,
        customDesktopVisible_ && desktop ? GetAncestor(desktop, GA_ROOT) : nativeRoot);
    if (desktop != hwnd_ || left != virtualLeft_ || top != virtualTop_) return;

    const bool sceneChanged = snapshot.monitors.size() != observedMonitorWindows_.size() ||
        std::any_of(snapshot.monitors.begin(), snapshot.monitors.end(), [this](const auto& entry) {
            const auto previous = observedMonitorWindows_.find(entry.first);
            return previous == observedMonitorWindows_.end() ||
                previous->second.visible != entry.second.visible ||
                previous->second.maximized != entry.second.maximized ||
                previous->second.fullscreen != entry.second.fullscreen;
        });
    const bool fullscreenChanged = sceneChanged ||
        std::any_of(snapshot.monitors.begin(), snapshot.monitors.end(), [this](const auto& entry) {
            return observedMonitorWindows_.at(entry.first).fullscreenSource != entry.second.fullscreenSource;
        });
    // Switching between two maximized apps can change the bar's visibility
    // without changing the monitor's appearance or fullscreen state.
    const bool watchBar = statusBar_ && (!generalSettings_.statusBar.summonOnlyWhenMaximizedApps.empty() ||
        (generalSettings_.dockEnabled && !dockSettings_.maximizedAppExceptions.empty()));
    const bool watchDock = dockAppBars_ && !dockSettings_.maximizedAppExceptions.empty();
    const bool maximizedChanged = sceneChanged ||
        ((watchBar || watchDock) &&
            std::any_of(snapshot.monitors.begin(), snapshot.monitors.end(), [this](const auto& entry) {
                return observedMonitorWindows_.at(entry.first).maximizedProcess != entry.second.maximizedProcess;
            }));
    if (sceneChanged) ++monitorSceneRevision_;
    if (sceneChanged && desktop && generalSettings_.dockEnabled &&
        dockSettings_.blurReservedSpace && dockAppBars_)
    {
        const auto maximized = [](const auto& monitors, HMONITOR monitor) {
            const auto found = monitors.find(monitor);
            return found != monitors.end() && found->second.maximized;
        };
        for (const auto& page : pages)
        {
            const auto monitor = MonitorFromRect(&page, MONITOR_DEFAULTTONULL);
            if (!monitor || !dockSettings_.UsesReservedSpaceBackdrop(BarRoleForMonitor(monitor)) ||
                maximized(observedMonitorWindows_, monitor) == maximized(snapshot.monitors, monitor))
                continue;
            if (auto area = dockAppBars_->ApprovedArea(monitor))
            {
                OffsetRect(&*area, -left, -top);
                InvalidateRect(desktop, &*area, FALSE);
            }
        }
    }
    if (fullscreenChanged)
    {
        for (const auto& host : persistentDockHosts_)
        {
            if (!host || !host->active) continue;
            const auto observed = snapshot.monitors.find(host->monitor);
            if (observed == snapshot.monitors.end() || !observed->second.fullscreenSource.has_value()) continue;
            const auto previous = ObservedFullscreenSource(host->monitor);
            const HWND source = *observed->second.fullscreenSource;
            if (previous == observed->second.fullscreenSource) continue;
            host->desktopLayerRestorePending = true;
            if (!source && previous.value_or(nullptr) && host->hwnd &&
                snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Dock))
            {
                MONITORINFO info{sizeof(info)};
                const bool behindDesktop = GetMonitorInfoW(host->monitor, &info) &&
                    snowdesktop::window_observation::IsBehindDesktop(host->hwnd, desktopRoot, info.rcMonitor);
                wchar_t message[320]{};
                swprintf_s(message, L"Dock fullscreen cleared monitor=%p dock=%p foreground=%p guard=%d "
                    L"visible=%d iconic=%d behindDesktop=%d shouldShow=%d",
                    host->monitor, host->hwnd, GetForegroundWindow(), systemShowDesktopLayerGuardActive_,
                    IsWindowVisible(host->hwnd), IsIconic(host->hwnd), behindDesktop, ShouldShowPersistentDockHost(*host));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message);
            }
        }
    }
    if (fullscreenChanged && snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::System))
    {
        for (const auto& [monitor, state] : snapshot.monitors)
        {
            const auto previous = ObservedFullscreenSource(monitor);
            if (previous == state.fullscreenSource) continue;
            const HWND oldSource = previous.value_or(nullptr);
            DWORD cloaked = 0;
            const bool cloakKnown = oldSource &&
                SUCCEEDED(DwmGetWindowAttribute(oldSource, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)));
            MONITORINFO info{sizeof(info)};
            const bool oldBehindDesktop = oldSource && GetMonitorInfoW(monitor, &info) &&
                snowdesktop::window_observation::IsBehindDesktop(oldSource, desktopRoot, info.rcMonitor);
            wchar_t message[416]{};
            swprintf_s(message, L"Fullscreen source change monitor=%p old=%p new=%p known=%d "
                L"oldVisible=%d oldIconic=%d oldCloakKnown=%d oldCloaked=%lu oldBehindDesktop=%d "
                L"desktop=%p foreground=%p showDesktop=%d",
                monitor, oldSource, state.fullscreenSource.value_or(nullptr),
                state.fullscreenSource.has_value(), oldSource && IsWindowVisible(oldSource),
                oldSource && IsIconic(oldSource), cloakKnown, cloaked, oldBehindDesktop, desktopRoot, GetForegroundWindow(),
                systemShowDesktopLayerGuardActive_);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
        }
    }
    observedMonitorWindows_ = std::move(snapshot.monitors);
    {
        std::scoped_lock lock(windowPlacementMutex_);
        observedWindowPlacements_ = std::move(snapshot.placements);
    }
    observedWindowRevision_ = revision;
    windowObservationTick_ = GetTickCount();
    if (!customDesktopVisible_)
    {
        UpdateDesktopWidgetCoverage({});
        if (nativeWidgets_) nativeWidgets_->SetCoverage(snapshot.desktopCoverage);
    }
    else
    {
        for (auto& bounds : snapshot.desktopCoverage)
            OffsetRect(&bounds, -left, -top);
        UpdateDesktopWidgetCoverage(std::move(snapshot.desktopCoverage));
    }
    if (customDesktopVisible_ && snapshot.desktopOccludersKnown)
        RefreshExposedDesktopBackdrop(desktop, std::move(snapshot.desktopOccluders));
    if (watchDock && maximizedChanged && dockAppBars_ && dockAppBars_->RefreshExceptions())
    {
        UpdatePersistentDockHostVisibility();
        InvalidateDockRects();
    }
    if (statusBar_ && (fullscreenChanged || (watchBar && maximizedChanged)))
        statusBar_->NotifyWindowObservations();
    if (statusBar_)
        for (const auto& [monitor, state] : observedMonitorWindows_)
        {
            (void)state;
            statusBar_->RefreshAdjacentDockEdge(monitor);
        }
    if (sceneChanged && generalSettings_.dockEnabled && dockSettings_.HasAppearanceScenes())
    {
        snowdesktop::performance::Scope trace("desktop", "window-observation.dock-appearance");
        InvalidateDragStaticScene();
        ApplyPersistentDockHostAppearance();
        InvalidateDockRects();
    }
}

bool DesktopApp::CanRefreshDesktopBackdrop(HWND desktop) const
{
    return desktop && desktop == hwnd_ && customDesktopVisible_ && !desktopStartupPresentationPending_ &&
        IsWindowVisible(desktop) && !compositionPaintInProgress_ && !compositionCommitPending_ &&
        !floatingPopupCompositionPaintInProgress_ && !IsAnyPersistentDockHostPainting() &&
        !graphicsDeviceRecovery_.Pending();
}

void DesktopApp::QueueDesktopBackdropMovement(HWND window, DWORD eventTime)
{
    if (!controlHwnd_ || !customDesktopVisible_ || desktopOcclusionWindow_ != hwnd_ ||
        !desktopOccluders_.contains(window))
        return;

    pendingDesktopBackdropMoves_.insert_or_assign(window, eventTime);
    if (!desktopBackdropMovementPosted_)
        desktopBackdropMovementPosted_ = PostMessageW(controlHwnd_, kDesktopBackdropMovementMessage, 0, 0) != FALSE;
}

void DesktopApp::DispatchDesktopBackdropMovement()
{
    desktopBackdropMovementPosted_ = false;
    const HWND desktop = hwnd_;
    if (windowObservationInProgress_ || desktopOcclusionWindow_ != desktop ||
        !CanRefreshDesktopBackdrop(desktop))
        return; // The periodic observation still owns recovery when presentation is busy.

    windowObservationInProgress_ = true;
    const ResetWindowObservation reset{windowObservationInProgress_};
    const auto moves = std::exchange(pendingDesktopBackdropMoves_, {});
    const DWORD now = GetTickCount();
    DWORD maxEventAgeMs = 0;
    std::vector<DesktopBackdropCompositor::BackdropExposure> exposure;
    exposure.reserve(moves.size());
    for (const auto& [window, eventTime] : moves)
    {
        const auto previous = desktopOccluders_.find(window);
        RECT current{};
        if (previous == desktopOccluders_.end() || !IsWindowVisible(window) || IsIconic(window) ||
            !GetWindowRect(window, &current) || IsRectEmpty(&current) || EqualRect(&previous->second, &current))
            continue;

        exposure.emplace_back(window, previous->second, current);
        previous->second = current;
        maxEventAgeMs = std::max(maxEventAgeMs, now - eventTime);
    }
    PresentDesktopBackdropExposure(desktop, exposure, maxEventAgeMs);
}

void DesktopApp::RefreshExposedDesktopBackdrop(HWND desktop,
    std::unordered_map<HWND, RECT> occluders)
{
    if (!CanRefreshDesktopBackdrop(desktop))
        return;

    if (desktopOcclusionWindow_ != desktop)
    {
        desktopOcclusionWindow_ = desktop;
        desktopOccluders_ = std::move(occluders);
        pendingDesktopBackdropMoves_.clear();
        return;
    }

    const auto previous = std::exchange(desktopOccluders_, std::move(occluders));
    std::vector<DesktopBackdropCompositor::BackdropExposure> exposure;
    for (const auto& [window, oldBounds] : previous)
    {
        const auto current = desktopOccluders_.find(window);
        if (current == desktopOccluders_.end())
            exposure.emplace_back(window, oldBounds, RECT{});
        else if (!EqualRect(&oldBounds, &current->second))
            exposure.emplace_back(window, oldBounds, current->second);
    }
    PresentDesktopBackdropExposure(desktop, exposure);
}

void DesktopApp::PresentDesktopBackdropExposure(HWND desktop,
    std::span<DesktopBackdropCompositor::BackdropExposure> exposure, std::optional<DWORD> eventAgeMs)
{
    if (exposure.empty())
        return;
    POINT clientOrigin{};
    if (!ScreenToClient(desktop, &clientOrigin))
        return;
    for (auto& changed : exposure)
    {
        OffsetRect(&changed.previous, clientOrigin.x, clientOrigin.y);
        if (!IsRectEmpty(&changed.current))
            OffsetRect(&changed.current, clientOrigin.x, clientOrigin.y);
    }

    const auto result = desktopBackdropCompositor_.RefreshExposedSrgbBackdrop(exposure);
    const bool failed = FAILED(result.brushError) || !result.committed;
    if (failed && desktop == hwnd_)
        InvalidateRect(desktop, &result.failedBounds, FALSE);
    if (!failed && (!result.rebound ||
        !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Rendering)))
        return;
    const ULONGLONG now = GetTickCount64();
    // The diagnostic sink writes synchronously. Bound it independently of
    // the number of window-move events delivered while a title bar is dragged.
    if (lastDesktopBackdropTraceTick_ && now - lastDesktopBackdropTraceTick_ < 100)
        return;
    lastDesktopBackdropTraceTick_ = now;

    const auto& sample = exposure[result.firstExposure];
    const RECT& from = sample.previous;
    const RECT& to = sample.current;
    wchar_t message[768]{};
    swprintf_s(message, L"DesktopBackdropExposure tick=%llu source=%p reason=%ls trigger=%ls eventAgeMaxMs=%ld "
        L"from=%ld,%ld,%ld,%ld to=%ld,%ld,%ld,%ld changed=%zu rebound=%zu glassInputs=%zu "
        L"render=%p parent=%p defView=%p prev=%p next=%p foreground=%p "
        L"brushHr=0x%08X commit=%ls detail=%.128ls",
        now, sample.window, IsRectEmpty(&to) ? L"left-desktop-front" : L"moved-or-resized",
        eventAgeMs ? L"window-location" : L"window-scan",
        eventAgeMs ? static_cast<LONG>(*eventAgeMs) : -1L,
        from.left, from.top, from.right, from.bottom, to.left, to.top, to.right, to.bottom,
        exposure.size(), result.rebound, result.glassInputs, desktop, GetParent(desktop), desktopWindows_.defView,
        GetWindow(desktop, GW_HWNDPREV), GetWindow(desktop, GW_HWNDNEXT), GetForegroundWindow(),
        static_cast<unsigned>(result.brushError),
        result.rebound == 0 ? L"none" : result.committed ? L"accepted" : L"failed",
        result.committed ? L"" : desktopBackdropCompositor_.LastError().c_str());
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message,
        failed ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Debug);
}

std::optional<HWND> DesktopApp::ObservedFullscreenSource(HMONITOR monitor) const
{
    const auto found = observedMonitorWindows_.find(monitor);
    return found == observedMonitorWindows_.end() ? std::nullopt : found->second.fullscreenSource;
}

std::optional<snowdesktop::fullscreen::WindowSnapshot> DesktopApp::RecheckFullscreenSource(
    HMONITOR monitor) const
{
    const HWND desktopSurface = desktopWindows_.defView ? desktopWindows_.defView : desktopWindows_.host;
    return snowdesktop::window_observation::RecheckFullscreenSource(
        monitor, ObservedFullscreenSource(monitor).value_or(nullptr),
        desktopSurface ? GetAncestor(desktopSurface, GA_ROOT) : nullptr);
}
