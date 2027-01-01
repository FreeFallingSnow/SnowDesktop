#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_window_preview.h"
#include "ui/input/touch_input.h"
#include "dock/dock_window_transition.h"
#include "dock/dock_window_source_cloak.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "common/types.h"
#include "platform/foreground_fullscreen.h"
#include "platform/window_support/window_support_runtime.h"
#include "dock_platform_helpers.h"
#include "dock_document_proxies.h"
#include "dock_taskbar_diagnostics.h"
#include "dock/dock_window_order.h"
#include "diagnostics/performance_trace.h"
#include "ui/input/private_pointer.h"
#include "ui/render/native_tooltip_visibility.h"

#include <algorithm>
#include <array>
#include <span>
#include <shellscalingapi.h>

namespace
{
constexpr UINT kDockPreviewSwitchDelayMs = 200;

// Keep only recent movers, never ownership of an HWND. Eviction costs one
// extra coalesced check. A hidden window may change monitors before showing.
struct OverlayMoves
{
    struct Movement { HWND window; RECT frame; };
    std::array<Movement, 8> recent{};
    size_t next = 0;

    void Forget(HWND window)
    {
        const auto entry = std::ranges::find(recent, window, &Movement::window);
        if (entry != recent.end()) *entry = {};
    }

    bool EnteredScreen(HWND window, std::span<const GridPage> pages, LONG left, LONG top);
};

bool OverlayMoves::EnteredScreen(HWND window, std::span<const GridPage> pages, LONG left, LONG top)
{
    if (pages.empty() || !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST))
        return false;
    DWORD process = 0;
    RECT frame{};
    if (!GetWindowThreadProcessId(window, &process) || process == GetCurrentProcessId() ||
        GetAncestor(window, GA_ROOT) != window || !IsWindowVisible(window) || IsIconic(window) ||
        !GetWindowRect(window, &frame) || snowdesktop::fullscreen::IsShellWindow(window))
        return false;

    auto entry = std::ranges::find(recent, window, &Movement::window);
    const RECT previous = entry == recent.end() ? RECT{} : entry->frame;
    if (entry == recent.end()) entry = recent.begin() + (next++ % recent.size());
    *entry = {window, frame};

    // Match the layer scan's intersection rule, including a window that
    // straddles two monitors before its largest portion changes sides.
    for (const auto& page : pages)
    {
        RECT screen = page.bounds, overlap{};
        OffsetRect(&screen, left, top);
        if (IntersectRect(&overlap, &screen, &frame) && !IntersectRect(&overlap, &screen, &previous))
            return true;
    }
    return false;
}

DWORD ReadAppSideCloak(HWND window)
{
    DWORD flags = 0;
    constexpr DWORD appSide = DWM_CLOAKED_APP | DWM_CLOAKED_INHERITED;
    if (!window || FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &flags, sizeof(flags))) ||
        (flags & ~appSide)) return 0;
    return flags;
}

RECT DockPreviewDwellBounds(POINT point, const DockWindowPreviewTarget& target)
{
    if (!target.windowTitleCapsule) return {};
    UINT dpiX = USER_DEFAULT_SCREEN_DPI, dpiY = USER_DEFAULT_SCREEN_DPI;
    if (FAILED(GetDpiForMonitor(MonitorFromRect(&target.anchorScreen, MONITOR_DEFAULTTONEAREST),
        MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
        dpiX = dpiY = USER_DEFAULT_SCREEN_DPI;
    UINT width = 0, height = 0;
    SystemParametersInfoW(SPI_GETMOUSEHOVERWIDTH, 0, &width, 0);
    SystemParametersInfoW(SPI_GETMOUSEHOVERHEIGHT, 0, &height, 0);
    // Allow small pointing jitter on a scaled Dock even when system hover
    // settings use a very tight rectangle.
    constexpr int kMinimumDwellTravelDip = 8;
    const LONG x = std::max<LONG>(static_cast<LONG>(width / 2),
        MulDiv(kMinimumDwellTravelDip, static_cast<int>(dpiX), USER_DEFAULT_SCREEN_DPI));
    const LONG y = std::max<LONG>(static_cast<LONG>(height / 2),
        MulDiv(kMinimumDwellTravelDip, static_cast<int>(dpiY), USER_DEFAULT_SCREEN_DPI));
    return {point.x - x, point.y - y, point.x + x + 1, point.y + y + 1};
}

const char* TaskbarDirtyEventMetric(DWORD event) noexcept
{
    switch (event)
    {
    case EVENT_SYSTEM_FOREGROUND: return "dirty.foreground";
    case EVENT_SYSTEM_MINIMIZESTART: return "dirty.minimize_start";
    case EVENT_SYSTEM_MINIMIZEEND: return "dirty.minimize_end";
    case EVENT_OBJECT_CREATE: return "dirty.create";
    case EVENT_OBJECT_DESTROY: return "dirty.destroy";
    case EVENT_OBJECT_SHOW: return "dirty.show";
    case EVENT_OBJECT_HIDE: return "dirty.hide";
    case EVENT_OBJECT_LOCATIONCHANGE: return "dirty.location";
#ifdef EVENT_OBJECT_CLOAKED
    case EVENT_OBJECT_CLOAKED: return "dirty.cloaked";
    case EVENT_OBJECT_UNCLOAKED: return "dirty.uncloaked";
#endif
    default: return "dirty.other";
    }
}

template <typename ReadWindowAppId>
bool MatchesTrackedDockApp(HWND window, const DockAppIdentity& identity,
    std::optional<DockProcessParentMap>* processParents, ReadWindowAppId readWindowAppId)
{
    if (DockWindowMatchesAppIdentity(window, identity, processParents))
        return true;

    // Running discovery also accepts an exact app ID for executable shortcuts.
    // Reuse its async lookup when paths differ to keep Shell queries off hover.
    return identity.kind == DockAppIdentityKind::Executable &&
        !identity.appUserModelId.empty() &&
        identity.appUserModelId == readWindowAppId(window);
}
}

// Dock window closing and hover-preview control.

void DesktopApp::SendDockWindowCloseRequest(HWND window)
{
    if (!window || !IsWindow(window))
        return;
    HWND root = GetAncestor(window, GA_ROOT);
    if (!root)
        root = window;

    CancelDockWindowActivationObservation(root);
    const auto target = snowdesktop::window_support::protocol::Capture(root);
    // The receiving window owns confirmation and cancellation. Shell events
    // reconcile Dock membership after the request actually changes visibility.
    if (RequestDockWindowClose(root)) return;

    const DWORD error = GetLastError();
    using namespace snowdesktop::window_support;
    NotifyWindowActionFailure(WindowAction::Close, error ? error : ERROR_GEN_FAILURE, target);
}

std::vector<DockWindowPreviewItem>
DesktopApp::CollectDockWindowPreviewItems(
    const DockAppIdentity& identity,
    bool includeCloaked,
    bool preferTaskbarDocumentProxies,
    HMONITOR runningAreaMonitor)
{
    snowdesktop::performance::Scope trace("dock.preview", "windows.collect");
    struct PreviewEnumerationContext
    {
        DesktopApp* owner = nullptr;
        const DockAppIdentity* identity = nullptr;
        std::vector<DockWindowPreviewItem>* regularItems = nullptr;
        snowdesktop::dock_document_proxies::Cohorts* proxyCohorts = nullptr;
        bool includeCloaked = false;
        bool preferTaskbarDocumentProxies = false;
        std::optional<DockProcessParentMap> processParents = std::nullopt;
    };

    std::vector<DockWindowPreviewItem> regularItems;
    snowdesktop::dock_document_proxies::Cohorts proxyCohorts;
    PreviewEnumerationContext context{
        this, &identity, &regularItems, &proxyCohorts,
        includeCloaked, preferTaskbarDocumentProxies
    };
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto* context = reinterpret_cast<
            PreviewEnumerationContext*>(parameter);
        if (!context || !context->identity ||
            !context->regularItems || !context->proxyCohorts)
            return TRUE;

        const bool taskWindow = context->includeCloaked ? IsDockTaskWindow(window, true) :
            context->owner->IsDockTaskWindowForPresentation(window);
        const bool taskbarDocumentProxyCandidate =
            !taskWindow && context->preferTaskbarDocumentProxies &&
            (context->includeCloaked ? IsDockTaskbarDocumentProxyCandidate(window) :
                snowdesktop::dock_document_proxies::IsUncloakedProxy(window));
        if (!taskWindow && !taskbarDocumentProxyCandidate)
            return TRUE;

        DWORD processId = 0;
        GetWindowThreadProcessId(window, &processId);
        const bool ownedByCurrentProcess =
            processId == GetCurrentProcessId();
        const bool applicationLevelWindow =
            ownedByCurrentProcess &&
            context->owner->IsSettingsApplicationWindow(window);
        if (!processId ||
            !snowdesktop::dock_window_rules::
                IsTaskWindowProcessEligible(
                    ownedByCurrentProcess,
                    applicationLevelWindow))
            return TRUE;

        if (!MatchesTrackedDockApp(window, *context->identity, &context->processParents,
                [owner = context->owner](HWND candidate) {
                    return owner->GetDockWindowAppUserModelIdAsync(candidate);
                }))
            return TRUE;

        std::wstring title = snowdesktop::dock_document_proxies::ReadCaption(window);
        if (taskbarDocumentProxyCandidate && title.empty())
            return TRUE;
        if (title.empty())
        {
            const std::wstring executablePath =
                QueryDockWindowExecutablePath(window);
            title = PathFindFileNameW(executablePath.c_str());
        }
        if (taskbarDocumentProxyCandidate)
            context->proxyCohorts->Add(window, processId, std::move(title));
        else
            context->regularItems->push_back({window, std::move(title),
                !context->includeCloaked && context->owner->DockPreviewCloakSource(window) != nullptr});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));

    const auto preferred = proxyCohorts.Preferred();
    if (runningAreaMonitor)
    {
        const auto belongsHere = [&](HWND window) {
            return window && DockRunningAreaMonitor(
                MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) == runningAreaMonitor;
        };
        std::vector<HWND> frames;
        if (!preferred.empty())
            for (const auto& item : regularItems) frames.push_back(item.window);
        std::erase_if(regularItems, [&](const auto& item) { return !belongsHere(item.window); });
        std::vector<DockWindowPreviewItem> documents;
        for (const auto& item : preferred)
            if (belongsHere(snowdesktop::dock_document_proxies::ResolveFrame(item.window, frames)))
                documents.push_back(item);
        if (!documents.empty()) regularItems = std::move(documents);
    }
    else if (!preferred.empty())
        regularItems.assign(preferred.begin(), preferred.end());
    snowdesktop::dock_window_order::Current().Sort(regularItems);
    return regularItems;
}

void DesktopApp::CloseDockWindowFromPreview(HWND window)
{
    SendDockWindowCloseRequest(window);
}

HWND DesktopApp::DockPreviewCloakSource(HWND window) const
{
    const DWORD cloak = ReadAppSideCloak(window);
    if (!cloak || (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(window))) return nullptr;
    const HWND source = (cloak & DWM_CLOAKED_APP) ? window : GetWindow(window, GW_OWNER);
    if (!source || !IsWindowVisible(source) ||
        snowdesktop::dock_source_cloak::ReadOwner(source).token ||
        (dockWindowTransition_ && dockWindowTransition_->IsActiveFor(source))) return nullptr;
    if (source == window) return source;

    // A directly owned window can retain its owner's cloak. Limit the manual
    // action to an owner that is itself a visible task-window candidate.
    DWORD process = 0, ownerProcess = 0;
    GetWindowThreadProcessId(window, &process);
    GetWindowThreadProcessId(source, &ownerProcess);
    return process && process == ownerProcess && IsDockTaskWindow(source, true) &&
        ReadAppSideCloak(source) == DWM_CLOAKED_APP ? source : nullptr;
}

void DesktopApp::RecoverDockWindowFromPreview(HWND window)
{
    namespace support = snowdesktop::window_support;
    namespace wire = support::protocol;
    const auto preview = wire::Capture(window);
    if (!wire::Current(preview)) return;
    POINT cursor{};
    GetCursorPos(&cursor);
    const auto complete = [this, preview, cursor](bool recovered) {
        if (exitRequested_ || !wire::Current(preview)) return;
        const HWND target = wire::Window(preview);
        RefreshDockWindowPreviewItems();
        if (recovered) ActivateDockWindowFromPreview(target);
        else if (ReadAppSideCloak(target))
            ShowOperationHint(OperationHint::ActionResult, _LW("dock.preview.cloak_recovery_failed"), cursor);
    };
    const HWND source = DockPreviewCloakSource(window);
    const auto owner = wire::Capture(source);
    if (!wire::Current(owner) || !IsDockTaskWindowForPresentation(window))
    {
        complete(false);
        return;
    }
    auto& service = support::WindowSupport();
    if (service.Resolve(support::Capability::WindowControl, source).provider == support::Provider::Helper)
    {
        wire::Request request;
        request.command = wire::Command::RecoverCloakedWindow;
        request.target = owner;
        request.animation.identity = preview;
        if (!service.Submit(request, [complete](const wire::Response& response) { complete(response.succeeded != FALSE); }))
            complete(false);
        return;
    }
    static std::uint64_t sequence = 0;
    if (!shellVisualWork_.Submit(L"dock-manual-uncloak:" + std::to_wstring(++sequence), [preview, owner] {
        return wire::Current(preview) && wire::Current(owner) &&
            (preview.window == owner.window || GetWindow(wire::Window(preview), GW_OWNER) == wire::Window(owner)) &&
            SUCCEEDED(snowdesktop::dock_source_cloak::RequestManualUncloak(wire::Window(owner)));
    }, complete, hwnd_, kBackgroundShellReadyMessage)) complete(false);
}

void DesktopApp::ObserveDockCloakAfterActivation(HWND window)
{
    if (!IsIconic(window) && !ReadAppSideCloak(window) &&
        !(dockWindowTransition_ && dockWindowTransition_->IsActiveFor(window))) return;
    namespace wire = snowdesktop::window_support::protocol;
    const auto target = wire::Capture(window);
    if (!wire::Current(target)) return;
    POINT cursor{};
    GetCursorPos(&cursor);
    const auto deadline = GetTickCount64() + 4000;
    const auto settledSince = std::make_shared<ULONGLONG>(0);
    uiAnimationScheduler_.ScheduleInterval(100,
        [this, target, cursor, deadline, settledSince](snowdesktop::UiScheduleToken token) {
            const ULONGLONG now = GetTickCount64();
            const HWND observed = wire::Window(target);
            const bool transitioning = dockWindowTransition_ && dockWindowTransition_->IsActiveFor(observed);
            if (exitRequested_ || now >= deadline || !wire::Current(target) ||
                (transitioning && dockWindowTransition_->GetDirection() == DockWindowTransitionDirection::Minimize))
            {
                uiAnimationScheduler_.Cancel(token);
                return;
            }
            if (transitioning) { *settledSince = 0; return; }
            if (!*settledSince) { *settledSince = now; return; }
            if (now - *settledSince < 200) return;
            uiAnimationScheduler_.Cancel(token);
            if (!ReadAppSideCloak(observed) || !IsDockTaskWindow(observed, true)) return;

            ShowOperationHint(OperationHint::ActionResult,
                _LW(DockPreviewCloakSource(observed) ? "dock.preview.cloak_recovery_hint" :
                    "dock.preview.cloak_recovery_failed"), cursor);
            RefreshDockWindowPreviewItems();
        });
}

void DesktopApp::CloseDockApplicationWindows(const DockAppIdentity& identity)
{
    const std::vector<DockWindowPreviewItem> windows =
        CollectDockWindowPreviewItems(identity, true, false);
    for (const DockWindowPreviewItem& item : windows)
        SendDockWindowCloseRequest(item.window);
}

bool DesktopApp::ResolveDockWindowPreviewTarget(
    POINT clientPoint, DockWindowPreviewTarget& target)
{
    target = {};

    DockContainer* dock = GetDockContainerAtPoint(clientPoint);
    if (!dock) return false;
    target.floatingLayer =
        IsDockContainerEffectivelyFloating(dock);

    RECT anchor{};
    DockContainer::WindowTitleGroup titleGroup;
    bool found = false;
    const auto resolveDesktopItem = [&](size_t itemIndex, RECT bounds) {
        if (itemIndex >= items_.size() ||
            GetDockWindowVisualState(itemIndex) == DockWindowVisualState::Closed)
            return false;
        target.identity = ResolveDockAppIdentity(itemIndex);
        if (target.identity.kind == DockAppIdentityKind::None)
            return false;
        const auto tracked = dockRunningWindows_.find(DockItemWindowKey(items_[itemIndex]));
        if (tracked != dockRunningWindows_.end())
            target.trackedWindows = tracked->second.trackedWindows;
        anchor = bounds;
        return true;
    };
    if (DockRunningItem* running = dock->RunningItemAtPoint(clientPoint))
    {
        const size_t index = running->GetRunningIndex();
        if (index < dockUnpinnedRunningApps_.size())
        {
            const DockRunningAppInfo& app =
                dockUnpinnedRunningApps_[index];
            if (app.minimizedThumbnail) return false;
            target.identity.executablePath = app.executablePath;
            target.identity.appUserModelId = app.appUserModelId;
            target.identity.kind =
                !target.identity.appUserModelId.empty()
                ? DockAppIdentityKind::Applications
                : DockAppIdentityKind::Executable;
            target.trackedWindows = app.trackedWindows;
            if (dockSettings_.runningAreaCurrentMonitorOnly)
                target.runningAreaMonitor = dock->GetMonitor();
            anchor = running->GetBounds();
            titleGroup = dock->RunningTitleGroup(index);
            found = true;
        }
    }
    else if (DockEntryItem* entry = dock->EntryAtPoint(clientPoint))
    {
        const size_t entryIndex = entry->GetEntryIndex();
        if (entryIndex < dockEntries_.size() &&
            dockEntries_[entryIndex].type ==
                DockEntryType::DesktopItem)
        {
            const size_t itemIndex = FindItemIndexByKey(
                dockEntries_[entryIndex].reference);
            found = resolveDesktopItem(itemIndex, entry->GetBounds());
            titleGroup = dock->EntryTitleGroup(entryIndex);
        }
    }
    else if (DockFrequentItem* frequent =
        dock->FrequentItemAtPoint(clientPoint))
    {
        found = resolveDesktopItem(frequent->GetItemIndex(), frequent->GetBounds());
    }

    if (!found)
        return false;
    if (titleGroup.Visible())
    {
        target.windowTitleCapsule = true;
        const RECT painted = dock->GetElementVisualRect(anchor, lastMousePoint_);
        const RECT icon = dock->WindowTitleIconRect(anchor, anchor, titleGroup);
        anchor = dock->WindowTitlePreviewAnchor(anchor, titleGroup);
        if (!IntersectRect(&target.actionAnchorScreen, &icon, &anchor))
            target.actionAnchorScreen = anchor;
        if (!IsRectEmpty(&anchor))
        {
            // Keep the group's center along the bar while leaving the same
            // clearance from its painted slot as the ordinary preview uses.
            const auto side = dock->Position();
            if (side == DockPosition::Left || side == DockPosition::Right)
            {
                anchor.left = std::min(anchor.left, painted.left);
                anchor.right = std::max(anchor.right, painted.right);
            }
            else
            {
                anchor.top = std::min(anchor.top, painted.top);
                anchor.bottom = std::max(anchor.bottom, painted.bottom);
            }
        }
        if (titleGroup.interactive)
        {
            target.trackedWindows = titleGroup.windows;
            target.hoveredTitleWindow = dock->WindowTitleAtPoint(clientPoint);
        }
    }
    else
    {
        // Keep app previews anchored to the slot in single-icon mode.
        if (dock->MonitorLayout().hoverEffect != 1) anchor = dock->GetElementVisualRect(anchor, clientPoint);
        target.actionAnchorScreen = anchor;
    }
    target.identityKey = DockWindowPreviewIdentityKey(target.identity);
    if (target.identityKey.empty() || IsRectEmpty(&anchor))
        return false;

    target.anchorScreen = anchor;
    MapWindowPoints(hwnd_, nullptr,
        reinterpret_cast<POINT*>(&target.anchorScreen), 2);
    MapWindowPoints(hwnd_, nullptr,
        reinterpret_cast<POINT*>(&target.actionAnchorScreen), 2);
    target.targetToken = DockWindowPreviewTargetToken(target.identityKey);
    if (!target.targetToken.empty() && target.runningAreaMonitor)
        target.targetToken += L":monitor:" + std::to_wstring(reinterpret_cast<UINT_PTR>(target.runningAreaMonitor));
    return !target.targetToken.empty();
}

void DesktopApp::UpdateDockWindowPreview(POINT clientPoint)
{
    if (!dockWindowPreview_)
        return;
    const bool previewVisible = dockWindowPreview_->IsVisible();
    if (!generalSettings_.dockEnabled || dragSession_.IsActive() ||
        (!dockSettings_.showWindowPreviews && !previewVisible) ||
        IsPointOccludedByOpenPopup(clientPoint) || IsPointOccludedByLuaWidgetPanel(clientPoint))
    {
        HideDockWindowPreview();
        return;
    }

    DockWindowPreviewTarget target;
    const bool hasTarget =
        ResolveDockWindowPreviewTarget(clientPoint, target);
    const bool previewMatchesTarget =
        hasTarget && dockWindowPreviewKey_ == target.targetToken;
    // Transient anchor geometry does not change the current preview target.
    const DockPreviewHoverTransition transition =
        dockWindowPreviewHover_.UpdateTarget(
            hasTarget ? target.targetToken : std::wstring{},
            previewVisible, previewMatchesTarget, clientPoint);

    if (transition.cancelTimer && hwnd_)
        KillTimer(hwnd_, kDockWindowPreviewHoverTimerId);
    if (previewVisible)
        dockWindowPreview_->SetDockTitleHover(transition.keepPreviewVisible ? target.hoveredTitleWindow : nullptr);
    if (transition.keepPreviewVisible)
    {
        dockWindowPreview_->KeepVisible();
        dockWindowPreviewActionAnchorScreen_ = target.actionAnchorScreen;
        const bool anchorChanged =
            EqualRect(&dockWindowPreviewAnchorScreen_,
                &target.anchorScreen) == FALSE;
        if (snowdesktop::dock_window_rules::
                ShouldFollowDockPreviewAnchor(
                    previewVisible, previewMatchesTarget,
                    anchorChanged))
        {
            const HMONITOR monitor = MonitorFromRect(&target.anchorScreen, MONITOR_DEFAULTTONEAREST);
            const auto layout = DockLayoutForMonitor(monitor);
            const bool keepPlacement = layout.hoverEffect != 0 && monitor ==
                MonitorFromRect(&dockWindowPreviewAnchorScreen_, MONITOR_DEFAULTTONEAREST);
            dockWindowPreview_->UpdateAnchor(target.anchorScreen, layout.position, keepPlacement);
            dockWindowPreviewAnchorScreen_ =
                target.anchorScreen;
        }
        return;
    }
    if (dockSettings_.showWindowPreviews && transition.armTimer && hwnd_)
    {
        if (!previewVisible && !transition.restartForTravel)
        {
            // Warm up the first preview's toolbars during the hover delay.
            // An open preview still needs its own toolbar targets.
            std::vector<DockWindowPreviewItem> toolbarTargets;
            toolbarTargets.reserve(target.trackedWindows.size());
            for (const HWND window : target.trackedWindows)
                toolbarTargets.push_back({window, {}});
            dockWindowPreview_->PrepareToolbars(toolbarTargets);
        }
        const UINT delay = previewVisible
            ? kDockPreviewSwitchDelayMs : QueryDockWindowPreviewHoverTime();
        const ULONGLONG dueTick = GetTickCount64() + delay;
        if (SetTimer(hwnd_, kDockWindowPreviewHoverTimerId, delay, nullptr))
        {
            dockWindowPreviewHover_.TrackTimer(dueTick, DockPreviewDwellBounds(clientPoint, target));
            if (previewVisible && !dockWindowPreview_->IsClosing())
                dockWindowPreview_->KeepVisible();
        }
    }
    if (previewVisible)
    {
        if (hasTarget || GetDockContainerAtPoint(clientPoint))
            dockWindowPreview_->ScheduleDockHide();
        else
            dockWindowPreview_->ScheduleHide();
        return;
    }
    if (!hasTarget)
        dockWindowPreview_->PrepareToolbars({});
}

void DesktopApp::OnDockWindowPreviewHoverTimer()
{
    if (!hwnd_ || !dockWindowPreview_ || !dockWindowPreviewHover_.TimerArmed())
        return;

    // Use the new icon's deadline even if its predecessor left a queued WM_TIMER.
    if (const UINT remaining = dockWindowPreviewHover_.TimerDelayRemaining(GetTickCount64()))
    {
        SetTimer(hwnd_, kDockWindowPreviewHoverTimerId, remaining, nullptr);
        return;
    }
    KillTimer(hwnd_, kDockWindowPreviewHoverTimerId);

    if (!generalSettings_.dockEnabled || !dockSettings_.showWindowPreviews || dragSession_.IsActive())
    {
        HideDockWindowPreview();
        return;
    }

    const bool previewVisible = dockWindowPreview_->IsVisible();
    const RECT previewBounds = previewVisible ? dockWindowPreview_->GetBounds() : RECT{};
    POINT cursorClient{};
    if (!snowdesktop::private_pointer::CursorPosition(&cursorClient) ||
        PtInRect(&previewBounds, cursorClient) ||
        !ScreenToClient(hwnd_, &cursorClient))
    {
        dockWindowPreviewHover_.UpdateTarget({}, previewVisible, false, {});
        return;
    }
    // The popup can cover the original target without a new mouse-move sample.
    if (IsPointOccludedByOpenPopup(cursorClient) || IsPointOccludedByLuaWidgetPanel(cursorClient))
    {
        HideDockWindowPreview();
        return;
    }
    if (dockWindowPreviewHover_.PointerLeftTimerBounds(cursorClient))
    {
        // A move may still be queued when WM_TIMER becomes due.
        UpdateDockWindowPreview(cursorClient);
        return;
    }

    DockWindowPreviewTarget target;
    const bool hasTarget = ResolveDockWindowPreviewTarget(cursorClient, target);
    const std::wstring observedToken =
        hasTarget ? target.targetToken : std::wstring{};
    if (!dockWindowPreviewHover_.ConsumeTimer(observedToken))
    {
        UpdateDockWindowPreview(cursorClient);
        return;
    }

    const auto previewItems = CollectDockWindowPreviewItems(target.identity, false, true, target.runningAreaMonitor);
    if (!previewItems.empty())
        ShowDockWindowPreview(std::move(target), cursorClient, previewItems);
}

bool DesktopApp::TryOpenDockWindowPicker(POINT clientPoint, bool byTouch)
{
    DockWindowPreviewTarget target;
    if (!dockWindowPreview_ || !ResolveDockWindowPreviewTarget(clientPoint, target))
        return false;
    const auto previewItems = CollectDockWindowPreviewItems(target.identity, false, true, target.runningAreaMonitor);
    if (previewItems.size() < (byTouch ? 1u : 2u))
        return false;

    // A click can reopen the same group after choosing a window suppressed its hover.
    KillTimer(hwnd_, kDockWindowPreviewHoverTimerId);
    dockWindowPreviewHover_.Reset();
    ShowDockWindowPreview(std::move(target), clientPoint, previewItems,
        byTouch || snowdesktop::touch_input::RecentlyPressed());
    if (dockWindowPreview_->IsVisible()) dockWindowPreview_->KeepVisible();
    return true;
}

void DesktopApp::ShowDockWindowPreview(
    DockWindowPreviewTarget target, POINT clientPoint,
    const std::vector<DockWindowPreviewItem>& previewItems, bool byTouch)
{
    if (!target.floatingLayer)
    {
        const POINT anchorCenter{
            (target.anchorScreen.left +
                target.anchorScreen.right) / 2,
            (target.anchorScreen.top +
                target.anchorScreen.bottom) / 2
        };
        if (EnsureFloatingDockVisibleForAssociatedSurface(
                anchorCenter))
        {
            DockWindowPreviewTarget floatingTarget;
            if (ResolveDockWindowPreviewTarget(
                    clientPoint, floatingTarget) &&
                floatingTarget.targetToken == target.targetToken)
            {
                target = std::move(floatingTarget);
            }
        }
    }
    dockWindowPreviewKey_ = target.targetToken;
    dockWindowPreviewIdentity_ = target.identity;
    dockWindowPreviewRunningAreaMonitor_ = target.runningAreaMonitor;
    dockWindowPreviewAnchorScreen_ = target.anchorScreen;
    dockWindowPreviewActionAnchorScreen_ = target.actionAnchorScreen;
    const HMONITOR monitor = MonitorFromRect(&target.anchorScreen, MONITOR_DEFAULTTONEAREST);
    if (target.floatingLayer && !RepairReservedLayers(monitor)) ScheduleReservedLayerCheck();
    dockWindowPreview_->Show(
        previewItems, target.anchorScreen, DockLayoutForMonitor(monitor).position,
        IsLightContentTheme(),
        target.floatingLayer
            ? floatingDockHwnd_ : nullptr, byTouch,
        byTouch ? nullptr : target.hoveredTitleWindow);
    if (!dockWindowPreview_->IsVisible()) return;
    dockTitleTooltip_.Hide();
    dockWindowPreviewHover_.MarkPreviewShown(target.targetToken);
}

void DesktopApp::RefreshDockWindowPreviewItems()
{
    if (!dockWindowPreview_ || !dockWindowPreview_->IsVisible() ||
        dockWindowPreviewIdentity_.kind == DockAppIdentityKind::None) return;
    dockWindowPreview_->UpdateItems(CollectDockWindowPreviewItems(dockWindowPreviewIdentity_, false, true,
        dockWindowPreviewRunningAreaMonitor_));
}

void DesktopApp::HideDockWindowPreview()
{
    const bool previewCleared =
        !dockWindowPreview_ ||
        dockWindowPreview_->IsCleared();
    if (previewCleared &&
        dockWindowPreviewHover_.IsIdle() &&
        dockWindowPreviewKey_.empty() &&
        IsRectEmpty(&dockWindowPreviewAnchorScreen_))
        return;

    if (hwnd_)
        KillTimer(hwnd_, kDockWindowPreviewHoverTimerId);
    if (dockWindowPreview_)
        dockWindowPreview_->Hide();
    dockWindowPreviewHover_.Reset();
    dockWindowPreviewKey_.clear();
    dockWindowPreviewIdentity_ = {};
    dockWindowPreviewRunningAreaMonitor_ = nullptr;
    dockWindowPreviewAnchorScreen_ = {};
    dockWindowPreviewActionAnchorScreen_ = {};
}

void DesktopApp::DismissDockWindowPreviewUntilLeave()
{
    if (hwnd_)
        KillTimer(hwnd_, kDockWindowPreviewHoverTimerId);
    dockWindowPreviewHover_.SuppressForActivation();
    if (dockWindowPreview_)
        dockWindowPreview_->Dismiss();
    dockWindowPreviewKey_.clear();
    dockWindowPreviewIdentity_ = {};
    dockWindowPreviewRunningAreaMonitor_ = nullptr;
    dockWindowPreviewAnchorScreen_ = {};
    dockWindowPreviewActionAnchorScreen_ = {};
}

std::wstring DockItemWindowKey(const DesktopItem& item)
{
    return ToUpperInvariant(item.layoutKey.empty() ? item.parsingName : item.layoutKey);
}

void CALLBACK DesktopApp::DockForegroundWinEventProc(HWINEVENTHOOK,
    DWORD event, HWND window, LONG objectId, LONG childId, DWORD eventThread, DWORD eventTime)
{
    snowdesktop::performance::Scope trace("shared.taskbar", "window_event");
    // Observe before the business filters discard taskbar location changes.
    snowdesktop::dock_taskbar_diagnostics::ObserveWinEvent(
        event, window, objectId, childId, eventTime);
    if (event == EVENT_SYSTEM_MINIMIZESTART ||
        event == EVENT_SYSTEM_MINIMIZEEND)
    {
        // These events announce minimizing/restoring a window, not the
        // beginning/end of one animation. Keep only recent start evidence;
        // the layer guard's lifetime follows the actual foreground instead.
        dockSystemMinimizeStartedTick_.store(
            event == EVENT_SYSTEM_MINIMIZESTART ? GetTickCount64() : 0);
        if (const HWND target =
                dockForegroundNotificationWindow_.load())
        {
            PostMessageW(
                target,
                kForegroundInteractionChangedMessage,
                0,
                0);
        }
    }

    if (event == EVENT_SYSTEM_FOREGROUND && window)
    {
        const HWND previous = dockForegroundWindow_.exchange(window);
        if (previous != window)
        {
            dockPreviousForegroundWindow_.store(previous);
            dockForegroundChangedTick_.store(GetTickCount());
            if (const HWND target =
                    dockForegroundNotificationWindow_.load())
            {
                PostMessageW(
                    target,
                    kForegroundInteractionChangedMessage,
                    reinterpret_cast<WPARAM>(window),
                    static_cast<LPARAM>(eventTime));
            }
        }
    }

    if (event == EVENT_OBJECT_REORDER && window == GetDesktopWindow())
    {
        snowdesktop::native_tooltip_visibility::QueueFeedbackOrderCheck();
        const HWND target = dockForegroundNotificationWindow_.load();
        auto* app = target ? reinterpret_cast<DesktopApp*>(GetWindowLongPtrW(target, GWLP_USERDATA)) : nullptr;
        if (app)
        {
            if (app->nativeWidgets_ &&
                (app->IsShellDesktopForegroundWindow(GetForegroundWindow()) ||
                    snowdesktop::dock_minimize::CurrentShowDesktopAction(app->controlHwnd_)))
                app->nativeWidgets_->SyncDesktopOrder();
            app->ScheduleReservedLayerCheck();
        }
        return;
    }

    if (event >= EVENT_OBJECT_CREATE &&
        (objectId != OBJID_WINDOW || childId != CHILDID_SELF))
        return;
    static thread_local OverlayMoves overlays;
    if (event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY)
        overlays.Forget(window);
    if (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_DESTROY)
    {
        // Sampling TSF creates transient COM windows on a worker that owns no
        // application UI. An out-of-context destroy can outlive its HWND.
        // Match the event source, leaving settings and external windows alone.
        const HWND target = dockForegroundNotificationWindow_.load();
        const auto* app = target ? reinterpret_cast<DesktopApp*>(GetWindowLongPtrW(target, GWLP_USERDATA)) : nullptr;
        if (app && app->statusBar_ && app->statusBar_->IsInputMethodWorkerThread(eventThread))
        {
            snowdesktop::performance::Scope filtered("shared.taskbar", "input_method.window_ignored");
            return;
        }
    }
    if (event == EVENT_OBJECT_REORDER || event == EVENT_OBJECT_SHOW)
    {
        DWORD process = 0;
        if (window) GetWindowThreadProcessId(window, &process);
        const bool appWindowChanged = process && process != GetCurrentProcessId() &&
            GetAncestor(window, GA_ROOT) == window &&
            (event == EVENT_OBJECT_SHOW || window == dockForegroundWindow_.load());
        if (appWindowChanged)
        {
            const HWND target = dockForegroundNotificationWindow_.load();
            auto* app = target ? reinterpret_cast<DesktopApp*>(GetWindowLongPtrW(target, GWLP_USERDATA)) : nullptr;
            if (app) app->ScheduleReservedLayerCheck();
        }
        if (event == EVENT_OBJECT_REORDER) return;
    }
    if (event == EVENT_OBJECT_NAMECHANGE)
    {
        if (const HWND target = dockForegroundNotificationWindow_.load())
            PostMessageW(target, kDockWindowListChangedMessage, event, reinterpret_cast<LPARAM>(window));
        return;
    }
    if (event == EVENT_OBJECT_LOCATIONCHANGE)
    {
        // The out-of-context hook runs on the UI thread that registered it.
        // Queue the desktop work before filtering for taskbar placement.
        const HWND target = dockForegroundNotificationWindow_.load();
        auto* app = target ? reinterpret_cast<DesktopApp*>(GetWindowLongPtrW(target, GWLP_USERDATA)) : nullptr;
        if (app)
        {
            app->QueueDesktopBackdropMovement(window, eventTime);
            app->QueueGameModeFullscreenRefresh(window);
            // Tool windows may move without activation, reorder or taskbar placement.
            if (overlays.EnteredScreen(window, app->gridPages_, app->virtualLeft_, app->virtualTop_))
                app->ScheduleReservedLayerCheck();
        }

        const auto placement = snowdesktop::window_observation::ObservePlacement(window);
        if (!placement)
        {
            // Owned and tool windows can obscure the desktop even when excluded
            // from taskbar placement tracking.
            DWORD process = 0;
            if (window && IsWindowVisible(window) && !IsIconic(window) &&
                GetAncestor(window, GA_ROOT) == window &&
                GetWindowThreadProcessId(window, &process) &&
                process != GetCurrentProcessId() && !snowdesktop::fullscreen::IsShellWindow(window))
                windowObservationRevision_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        std::scoped_lock lock(windowPlacementMutex_);
        const auto found = observedWindowPlacements_.find(window);
        if (app && app->dockSettings_.runningAreaCurrentMonitorOnly &&
            (found == observedWindowPlacements_.end() || found->second.monitor != placement->monitor))
            app->dockWindowListChangedTick_.fetch_add(1, std::memory_order_relaxed);
        // WindowPlacement also compares frame geometry to detect desktop
        // exposure during an ordinary move within the same monitor.
        if (found != observedWindowPlacements_.end() && found->second == *placement &&
            !placement->maximized && !placement->fullscreenSized)
            return;
        observedWindowPlacements_[window] = *placement;
    }
    windowObservationRevision_.fetch_add(1,
        std::memory_order_relaxed);
    snowdesktop::performance::Value("shared.taskbar", TaskbarDirtyEventMetric(event), {}, 1);
    bool dockWindowListChanged =
        event == EVENT_SYSTEM_FOREGROUND ||
        event == EVENT_SYSTEM_MINIMIZESTART ||
        event == EVENT_SYSTEM_MINIMIZEEND ||
        (event >= EVENT_OBJECT_CREATE &&
            event <= EVENT_OBJECT_HIDE);
#ifdef EVENT_OBJECT_CLOAKED
    dockWindowListChanged = dockWindowListChanged ||
        event == EVENT_OBJECT_CLOAKED ||
        event == EVENT_OBJECT_UNCLOAKED;
#endif
    if (dockWindowListChanged)
    {
        DWORD ownerProcess = 0;
        if (window) GetWindowThreadProcessId(window, &ownerProcess);
        if (ownerProcess == GetCurrentProcessId() &&
            event != EVENT_OBJECT_DESTROY && event != EVENT_OBJECT_HIDE)
        {
            snowdesktop::performance::Value("shared.taskbar", "dirty.dock_filtered_self", {}, 1);
            return;
        }
        if (IsWindow(window) &&
            (GetAncestor(window, GA_ROOT) != window ||
             ((event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_DESTROY) &&
              !snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(
                 GetWindowLongPtrW(window, GWL_EXSTYLE),
                 GetWindow(window, GW_OWNER) != nullptr))))
        {
            snowdesktop::performance::Value("shared.taskbar", "dirty.dock_filtered_window", {}, 1);
            return;
        }
        // Capture top-level lifetimes before task presentation filters. Hidden
        // document proxies may acquire a title/registration after creation.
        // Destruction can arrive after the HWND became invalid. The UI checks
        // its tracked windows before deciding whether discovery is necessary.
        if (const HWND target = dockForegroundNotificationWindow_.load())
            PostMessageW(target, kDockWindowListChangedMessage,
                static_cast<WPARAM>(event), reinterpret_cast<LPARAM>(window));
    }
}
