#include "dock_window_helper_animation.h"
#include "dock_activation_intent.h"
#include "dock_external_minimize.h"
#include "dock_minimize_protocol.h"
#include "dock_minimize_target_policy.h"
#include "dock_window_transition.h"
#include "desktop/window_edge_reveal.h"
#include "platform/window_support/window_support_authorization.h"
#include "platform/window_support/window_support_security.h"
#include "platform/window_support/window_support_pointer_metadata.h"
#include "settings/animation_settings.h"
#include "taskbar_hook/show_desktop_hook_protocol.h"

#include <algorithm>

namespace support = snowdesktop::window_support;
namespace wire = support::protocol;
namespace minimize = snowdesktop::dock_minimize;
namespace explorer = snowdesktop::taskbar_hook::show_desktop;
using Reveal = snowdesktop::WindowEdgeReveal;
struct DockWindowHelperAnimation::Impl
{
    snowdesktop::UiAnimationScheduler scheduler;
    DockWindowTransition transition;
    DockExternalMinimize hooks;
    Microsoft::WRL::ComPtr<IDCompositionDesktopDevice> composition;
    std::unique_ptr<Reveal> showDesktop;
    std::vector<wire::Target> targets;
    HWND receiver = nullptr;
    wire::WindowIdentity current, minimized;
    wire::WindowIdentity hostReceiver, nativeMinimizing;
    RECT nativeMinimizeFrame{};
    DWORD nativeMinimizeAt = 0;
    bool ready = false;
    ~Impl()
    {
        showDesktop.reset();
        transition.CompleteImmediately();
        hooks.Stop();
        if (receiver) DestroyWindow(receiver);
    }
    static void Preferences(const wire::Target& target, bool showDesktop = false)
    {
        snowdesktop::animation::SetRuntimePreferences(target.animate || showDesktop ? 1 : 2, 2,
            static_cast<int>(target.speed), static_cast<int>(target.frameLimit), true, false,
            static_cast<int>(target.effect), static_cast<int>(target.dockPosition));
    }
    const wire::Target* FindTarget(HWND window) const
    {
        const auto target = std::ranges::find_if(targets, [window](const auto& value) {
            return wire::Window(value.identity) == window && wire::Current(value.identity);
        });
        return target != targets.end() ? &*target : nullptr;
    }
    minimize::ShowDesktopMode ShowDesktopMode(bool minimizeAll) const
    {
        using Mode = minimize::ShowDesktopMode;
        const auto host = wire::Window(hostReceiver);
        if (!wire::Current(hostReceiver) || minimize::ShowDesktopStateWindow(receiver) != host)
            return Mode::Disabled;
        if (minimizeAll)
            return explorer::HasMinimizeAllObserver(host) && GetPropW(host, minimize::kMinimizeAllEnabledProperty) ?
                Mode::FollowMinimize : Mode::Disabled;
        if (!explorer::HasObserver(host)) return Mode::Disabled;
        const Mode mode = minimize::CurrentShowDesktopMode(host);
        return mode == Mode::FollowMinimize || mode == Mode::ScreenEdge ? mode : Mode::Disabled;
    }
    bool StartShowDesktopWindow(HWND window, Reveal::Phase phase, DWORD deadline)
    {
        const HWND host = wire::Window(hostReceiver);
        const DWORD minimizeAll = phase == Reveal::Phase::BeforeMinimize ? minimize::CurrentMinimizeAllAction(host) : 0;
        const auto mode = ShowDesktopMode(minimizeAll != 0);
        const DWORD action = minimizeAll ? minimizeAll : minimize::CurrentShowDesktopAction(host);
        const auto* target = FindTarget(window);
        if (!showDesktop || !target || !action || mode == minimize::ShowDesktopMode::Disabled) return false;
        Preferences(*target, true);
        return showDesktop->Start(window, phase, deadline, action, nullptr, composition.Get(),
            mode == minimize::ShowDesktopMode::ScreenEdge);
    }
    void UpdateHooks()
    {
        std::vector<HWND> windows;
        for (const auto& target : targets)
        {
            const HWND window = wire::Window(target.identity);
            if (wire::Current(target.identity) && !snowdesktop::dock_minimize::UsesNativeTransition(window))
                windows.push_back(window);
        }
        std::sort(windows.begin(), windows.end(), std::less<HWND>{});
        windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
        hooks.UpdateTargets(windows);
    }
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self && message == snowdesktop::dock_minimize::RequestMessage())
        {
            const DWORD deadline = static_cast<DWORD>(lp);
            if (!snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount())) return FALSE;
            const HWND source = reinterpret_cast<HWND>(wp);
            const auto* found = self->FindTarget(source);
            if (!found || !self->hooks.OwnsTarget(source) ||
                snowdesktop::dock_minimize::UsesNativeTransition(source)) return FALSE;
            const HWND host = wire::Window(self->hostReceiver);
            const DWORD minimizeAll = minimize::CurrentMinimizeAllAction(host);
            const bool showDesktopRequested = wire::Current(self->hostReceiver) &&
                (minimizeAll ? GetPropW(host, minimize::kMinimizeAllEnabledProperty) != nullptr :
                    minimize::CurrentShowDesktopMode(host) != minimize::ShowDesktopMode::Disabled &&
                        minimize::CurrentShowDesktopAction(host));
            if (showDesktopRequested && self->ShowDesktopMode(minimizeAll != 0) == minimize::ShowDesktopMode::Disabled)
                return FALSE;
            self->nativeMinimizing = found->identity;
            self->nativeMinimizeAt = GetTickCount();
            self->nativeMinimizeFrame = {};
            GetWindowRect(source, &self->nativeMinimizeFrame);
            // Establish the host's native-minimize protection before the CBT
            // caller can change foreground. No polling round trip is required.
            const DWORD remaining = snowdesktop::dock_minimize::RemainingRequestTime(deadline, GetTickCount());
            if (remaining && wire::Current(self->hostReceiver))
            {
                DWORD_PTR acknowledged = 0;
                SendMessageTimeoutW(wire::Window(self->hostReceiver), support::BeforeNativeMinimizeMessage(),
                    reinterpret_cast<WPARAM>(source), lp, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                    (std::min)(remaining, 12ul), &acknowledged);
            }
            self->transition.ObserveNativeMinimize(source);
            if (showDesktopRequested)
                return self->StartShowDesktopWindow(source, Reveal::Phase::BeforeMinimize, deadline);
            Preferences(*found);
            if (!found->animate || IsRectEmpty(&found->anchor)) return FALSE;
            const bool started = self->transition.StartExternalMinimize(source, found->anchor, deadline,
                reinterpret_cast<HWND>(static_cast<UINT_PTR>(found->keepBelow)));
            if (started) self->current = found->identity;
            return started;
        }
        if (self && message == minimize::RestoreRequestMessage())
            return self->StartShowDesktopWindow(reinterpret_cast<HWND>(wp), Reveal::Phase::BeforeRestore,
                static_cast<DWORD>(lp));
        if (self && message == snowdesktop::dock_minimize::CancelMessage())
        {
            self->transition.CancelExternalMinimize(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
            if (self->showDesktop)
                self->showDesktop->CancelMinimize(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};
DockWindowHelperAnimation::DockWindowHelperAnimation() : impl_(std::make_unique<Impl>()) {}
DockWindowHelperAnimation::~DockWindowHelperAnimation() = default;
bool DockWindowHelperAnimation::Initialize()
{
    if (!impl_->scheduler.Initialize()) return false;
    if (FAILED(DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&impl_->composition)))) return false;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!impl_->transition.Initialize(instance, &impl_->scheduler, nullptr, impl_->composition.Get()) ||
        !impl_->transition.ReadyForAnimation()) return false;
    WNDCLASSW type{};
    type.hInstance = instance;
    type.lpszClassName = L"SnowDesktopWindowSupportReceiver";
    type.lpfnWndProc = &Impl::WindowProc;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    impl_->receiver = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, impl_.get());
    const auto directory = support::HelperDirectory();
    const auto images = support::ReadInstalledDockHookImages(directory);
    if (!impl_->receiver || !images || !impl_->hooks.Start(impl_->receiver,
        images->native.wstring(),
        (directory / L"SnowDesktopDockMinimizeHost32.exe").wstring(),
        images->wow64.wstring())) return false;
    impl_->transition.SetMinimizeCompletionCallbacks([state = impl_.get()](HWND window, std::optional<RECT> anchor)
        -> std::optional<DockWindowTransition::MinimizeTarget> {
        for (const auto& target : state->targets)
            if (wire::Window(target.identity) == window && wire::Current(target.identity))
                return DockWindowTransition::MinimizeTarget{reinterpret_cast<HWND>(static_cast<UINT_PTR>(target.keepBelow)),
                    MonitorFromRect(&target.anchor, MONITOR_DEFAULTTONEAREST), anchor.value_or(target.anchor)};
        return {};
    }, [state = impl_.get()](const DockWindowTransition::MinimizeTarget&) { state->minimized = state->current; });
    impl_->showDesktop = std::make_unique<Reveal>(instance, impl_->scheduler, Reveal::OcclusionProvider{},
        Reveal::DiagnosticCallback{}, [state = impl_.get()](HWND window) -> std::optional<Reveal::DockAnimationTarget> {
            const auto* target = state->FindTarget(window);
            if (!target || !target->animate || !target->effect || IsRectEmpty(&target->anchor)) return {};
            return Reveal::DockAnimationTarget{target->anchor, static_cast<int>(target->effect),
                static_cast<int>(target->dockPosition)};
        }, [state = impl_.get()](HWND window) {
            return state->hooks.OwnsTarget(window) && !state->transition.IsActiveFor(window) &&
                state->FindTarget(window);
        });
    impl_->ready = true;
    return true;
}
bool DockWindowHelperAnimation::Available() const noexcept { return impl_->ready; }
snowdesktop::UiAnimationScheduler& DockWindowHelperAnimation::Scheduler() { return impl_->scheduler; }
bool DockWindowHelperAnimation::Configure(const wire::Request& request)
{
    if (!Available()) return false;
    impl_->hostReceiver = wire::Current(request.target) && request.target.process == request.hostProcess
        ? request.target : wire::WindowIdentity{};
    if (const HWND host = wire::Window(impl_->hostReceiver))
        SetPropW(impl_->receiver, minimize::kShowDesktopStateOwnerProperty, host);
    else
        RemovePropW(impl_->receiver, minimize::kShowDesktopStateOwnerProperty);
    std::vector<wire::Target> desired;
    for (std::size_t i = 0; i < request.targetCount; ++i)
        if (wire::Current(request.targets[i].identity) && support::TargetInCurrentSession(wire::Window(request.targets[i].identity)))
            desired.push_back(request.targets[i]);
    impl_->targets = std::move(desired);
    impl_->UpdateHooks();
    return true;
}
bool DockWindowHelperAnimation::Start(const wire::Request& request)
{
    const auto& target = request.animation;
    const bool restore = request.command == wire::Command::StartRestore;
    if (!Available() || !wire::Current(target.identity) || IsRectEmpty(&target.anchor) || !target.animate) return false;
    const HWND window = wire::Window(target.identity);
    if (snowdesktop::dock_minimize::UsesNativeTransition(window)) return false;
    auto found = std::find_if(impl_->targets.begin(), impl_->targets.end(), [&](const auto& value) {
        return value.identity.window == target.identity.window;
    });
    if (found == impl_->targets.end()) impl_->targets.push_back(target);
    else *found = target;
    impl_->UpdateHooks();
    if (!impl_->hooks.OwnsTarget(window)) return false;
    Impl::Preferences(target);
    impl_->current = target.identity;
    const HWND below = reinterpret_cast<HWND>(static_cast<UINT_PTR>(target.keepBelow));
    if (!restore) return impl_->transition.StartMinimize(window, target.anchor, below, [](HWND source) {
        PostMessageW(source, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    });
    using snowdesktop::dock_window_rules::ActivationIntent;
    const bool hostActivates = request.targetCount != 0;
    if (hostActivates && !ActivationIntent::MayStartRestore(request)) return false;
    // With a guarded request only the host's completion may take foreground.
    // Older hosts send no metadata and expect the original helper handoff.
    const auto legacy = hostActivates ? nullptr : std::make_shared<ActivationIntent>(window);
    return impl_->transition.StartRestore(window, target.anchor,
        [identity = target.identity, legacy](HWND source, DockWindowRestoreTransitionPhase phase) {
        if (source != wire::Window(identity) || !wire::Current(identity)) return;
        const bool activate = legacy && !legacy->Superseded(GetForegroundWindow());
        if (phase == DockWindowRestoreTransitionPhase::ActivateRestored)
        {
            if (activate) SetForegroundWindow(source);
        }
        else if (IsIconic(source))
            ShowWindowAsync(source, activate ? SW_RESTORE : SW_SHOWNOACTIVATE);
    }, below);
}
bool DockWindowHelperAnimation::PrepareShowDesktop(const wire::ShowDesktopPreparation& preparation, bool alignOnly)
{
    const HWND host = wire::Window(impl_->hostReceiver);
    const DWORD minimizeAll = minimize::CurrentMinimizeAllAction(host);
    const auto mode = impl_->ShowDesktopMode(minimizeAll != 0);
    if (!Available() || impl_->targets.empty() || mode == minimize::ShowDesktopMode::Disabled ||
        !minimize::RequestIsCurrent(preparation.deadline, GetTickCount()) ||
        !preparation.action || preparation.action != (minimizeAll ? minimizeAll : minimize::CurrentShowDesktopAction(host)))
        return false;
    if (alignOnly)
        return impl_->showDesktop->AlignOutgoingDockStack(preparation.deadline, preparation.action, impl_->hostReceiver.process);

    HWND dockBoundary = reinterpret_cast<HWND>(GetPropW(wire::Window(impl_->hostReceiver), Reveal::DockBoundaryProperty));
    DWORD dockProcess = 0;
    if (dockBoundary && (!GetWindowThreadProcessId(dockBoundary, &dockProcess) ||
        dockProcess != impl_->hostReceiver.process || !IsWindowVisible(dockBoundary)))
        dockBoundary = nullptr;
    LARGE_INTEGER begin{}, now{}, frequency{};
    if (QueryPerformanceCounter(&now) && QueryPerformanceFrequency(&frequency) &&
        preparation.beginQpc > now.QuadPart - frequency.QuadPart &&
        preparation.beginQpc < now.QuadPart + frequency.QuadPart)
        begin.QuadPart = preparation.beginQpc;
    const bool slideToEdge = mode == minimize::ShowDesktopMode::ScreenEdge;
    const bool deferDockStack = GetPropW(wire::Window(impl_->hostReceiver),
        Reveal::DockDeferredStackProperty) == ULongToHandle(preparation.action);
    Impl::Preferences(impl_->targets.front(), true);
    return impl_->showDesktop->StartShellMinimizeBatch(preparation.deadline, preparation.action,
        slideToEdge, nullptr, impl_->composition.Get(), begin, dockBoundary, deferDockStack);
}
void DockWindowHelperAnimation::Cancel(bool complete)
{ if (complete) impl_->transition.CompleteImmediately(); else impl_->transition.Cancel(); }
void DockWindowHelperAnimation::Snapshot(wire::Response& response)
{
    response.animationActive = impl_->transition.IsActive();
    response.animationTarget = impl_->current;
    response.direction = static_cast<std::uint32_t>(impl_->transition.GetDirection());
    response.presentation = reinterpret_cast<UINT_PTR>(impl_->transition.GetPresentationWindow());
    response.externalMinimize = std::exchange(impl_->minimized, {});
}
void DockWindowHelperAnimation::AnnotatePointerEvents(wire::Response& response)
{
    for (std::size_t i = 0; i < response.pointerCount; ++i)
    {
        auto& event = response.pointerEvents[i];
        if (event.message != WM_LBUTTONDOWN) continue;
        const HWND target = GetAncestor(WindowFromPoint(event.point), GA_ROOT);
        const bool caption = impl_->hooks.IsMinimizeButtonPress(target, event.point);
        const bool observed = wire::Current(impl_->nativeMinimizing) &&
            support::PressPrecedesObservedMinimize(event, impl_->nativeMinimizeFrame, impl_->nativeMinimizeAt, GetTickCount());
        if (caption || observed) event.flags |= support::PointerMinimizeIntent;
    }
}
