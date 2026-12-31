#include "window_edge_reveal.h"

#include "dock/dock_minimize_protocol.h"
#include "dock/dock_minimize_target_policy.h"
#include "dock/dock_task_window_actions.h"
#include "dock/dock_window_source_cloak.h"
#include "dock/dock_window_transition.h"
#include "platform/window_support/window_support_protocol.h"
#include "settings/animation_settings.h"

#include <algorithm>
#include <cwchar>
#include <utility>

namespace snowdesktop
{
namespace
{
namespace wire = window_support::protocol;
constexpr UINT kCleanupIntervalMs = 32;
constexpr DWORD kStackAlignmentBudgetMs = 32;
constexpr wchar_t kOutgoingDockActionProperty[] = L"SnowDesktop.Dock.ShowDesktopPresentationAction";
constexpr wchar_t kOutgoingFormProperty[] = L"SnowDesktop.Dock.ShowDesktopOwnedForm";

// The host and the elevated helper can share the outgoing stack. A task
// owner can sit far below its form. Insert just that presentation at the
// form's original depth, keeping the other entries in their native order.
class ImageOrder
{
public:
    void Observe(HWND window) { stack_.push_back(window); }

    template<class T>
    void Append(std::vector<T>& entries, HWND image, const T& entry)
    {
        auto depth = stack_.size() - 1;
        if (image && image != stack_.back() && GetWindow(image, GW_OWNER) == stack_.back())
        {
            const auto form = std::ranges::find(stack_, image);
            if (form != stack_.end()) depth = static_cast<std::size_t>(form - stack_.begin());
        }
        const auto position = std::ranges::upper_bound(depths_, depth);
        entries.insert(entries.begin() + (position - depths_.begin()), entry);
        depths_.insert(position, depth);
    }

private:
    std::vector<HWND> stack_;
    std::vector<std::size_t> depths_;
};

bool AlignPreparedStack(std::span<const dock_source_cloak::Owner> ordered, HWND previous,
    DWORD deadline, DWORD action, const WindowEdgeReveal::DiagnosticCallback& diagnostics);

bool HasVisibleAppWindow()
{
    bool visible = false;
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        if (IsIconic(window) || !IsDockTaskWindow(window)) return TRUE;
        *reinterpret_cast<bool*>(value) = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&visible));
    return visible;
}
}

struct WindowEdgeReveal::Entry
{
    wire::WindowIdentity identity;
    DockWindowTransition transition;
};

struct WindowEdgeReveal::Route
{
    wire::WindowIdentity identity;
    HMONITOR monitor = nullptr;
    window_edge_slide::Edge edge = window_edge_slide::Edge::Bottom;
    DWORD action = 0;
    double tangent = 0.0;
    std::optional<DockAnimationTarget> dock;
};

WindowEdgeReveal::WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
    OcclusionProvider occlusions, DiagnosticCallback diagnostics, DockAnimationProvider dockAnimation,
    WindowEligibility eligible)
    : instance_(instance), scheduler_(scheduler), occlusions_(std::move(occlusions)),
      diagnostics_(std::move(diagnostics)), dockAnimation_(std::move(dockAnimation)), eligible_(std::move(eligible)) {}

WindowEdgeReveal::~WindowEdgeReveal()
{
    Reset();
}

bool WindowEdgeReveal::Start(HWND window, Phase phase, DWORD deadline, DWORD showDesktopAction,
    ID2D1Device* d2d, IDCompositionDesktopDevice* composition, bool slideToEdge, LARGE_INTEGER groupBegin)
{
    const bool restoring = phase == Phase::BeforeRestore;
    if (restoring && slideToEdge)
    {
        deadline = dock_minimize::EdgeRestoreWorkDeadline(deadline, GetTickCount());
        if (!deadline) return false;
    }
    if (resetting_ || !showDesktopAction || !composition || !IsWindowVisible(window) ||
        (IsIconic(window) != FALSE) != restoring ||
        !eligible_(window) ||
        !animation::RuntimeAnimationsEnabled() ||
        !dock_minimize::RequestIsCurrent(deadline, GetTickCount()) ||
        dock_minimize::UsesNativeTransition(window))
        return false;

    if (showDesktopAction_ != showDesktopAction)
    {
        if (outgoingStartToken_) scheduler_.Cancel(std::exchange(outgoingStartToken_, 0));
        outgoingBeginTime_ = {};
        if (!restoring)
            std::erase_if(routes_, [this](const Route& route) {
                return std::ranges::none_of(entries_, [&route](const auto& entry) {
                    return wire::Window(entry->identity) == wire::Window(route.identity) &&
                        entry->transition.IsActive();
                });
            });
        showDesktopAction_ = showDesktopAction;
        showDesktopRestoring_ = restoring;
    }
    else if (showDesktopRestoring_ != restoring) return false;

    const auto isWindowRoute = [window](const Route& route) { return wire::Window(route.identity) == window; };
    std::erase_if(routes_, [](const Route& route) { return !wire::Current(route.identity); });
    const auto previous = std::ranges::find_if(routes_, isWindowRoute);
    if (restoring && previous != routes_.end()) slideToEdge = !previous->dock.has_value();
    const auto isSameWindow = [window](const auto& entry) { return wire::Window(entry->identity) == window; };
    if (auto existing = std::ranges::find_if(entries_, isSameWindow); existing != entries_.end())
    {
        auto& transition = (*existing)->transition;
        if (transition.IsFinishing()) return false;
        if (previous != routes_.end())
        {
            auto route = *previous;
            const auto direction = restoring ? DockWindowTransitionDirection::Restore : DockWindowTransitionDirection::Minimize;
            // The keyboard hint and Explorer can publish different action
            // numbers for one native operation. Keep a matching active image.
            const bool sameAction = route.action == showDesktopAction;
            const bool sameMode = slideToEdge != route.dock.has_value();
            if ((sameAction || (sameMode && transition.GetDirection() == direction)) && transition.IsActive() &&
                wire::Current((*existing)->identity))
            {
                if (!sameAction && (transition.IsWaitingForShowDesktopDockStack() || transition.IsWaitingForDesktopSlideOut()) &&
                    !PrepareOutgoingTransition(transition, showDesktopAction, groupBegin))
                    return false;
                previous->action = showDesktopAction;
                return true;
            }
            if (transition.ReverseShowDesktop(direction, deadline, slideToEdge))
            {
                if (!restoring && !PrepareOutgoingTransition(transition, showDesktopAction, groupBegin))
                {
                    transition.Cancel();
                    return false;
                }
                if (showDesktopAction_ != showDesktopAction) return false;
                route.action = showDesktopAction;
                std::erase_if(routes_, isWindowRoute);
                routes_.push_back(route);
                if (diagnostics_)
                {
                    wchar_t message[192]{};
                    swprintf_s(message, L"Show Desktop: reversed action=%lu hwnd=%p presentation=%p mode=%ls direction=%ls",
                        showDesktopAction, static_cast<void*>(window), static_cast<void*>(transition.GetPresentationWindow()),
                        slideToEdge ? L"edge" : L"minimize",
                        restoring ? L"restore" : L"minimize");
                    diagnostics_(message);
                }
                return true;
            }
        }
        existing = std::ranges::find_if(entries_, isSameWindow);
        if (existing != entries_.end()) RetireEntry(existing);
        if (showDesktopAction_ != showDesktopAction || std::ranges::any_of(entries_, isSameWindow))
            return false;
    }
    // A native pre-minimize callback can still add a window that missed the
    // Explorer preparation batch, as long as its original request is current.
    std::optional<DockAnimationTarget> dock;
    const auto remembered = std::ranges::find_if(routes_, isWindowRoute);
    if (!slideToEdge)
    {
        if (restoring && remembered != routes_.end()) dock = remembered->dock;
        else if (!restoring && dockAnimation_) dock = dockAnimation_(window);
        if (!dock || !dock->effect) return false;
    }
    window_edge_slide::Preferences preferred;
    if (restoring && remembered != routes_.end())
    {
        preferred.preferredEdge = remembered->edge;
        preferred.preferredTangent = remembered->tangent;
    }
    auto entry = std::make_unique<Entry>();
    entry->identity = wire::Capture(window);
    auto& transition = entry->transition;
    if (!wire::Current(entry->identity) || !transition.Initialize(instance_, &scheduler_, d2d, composition))
        return false;

    transition.SetOcclusionRectsProvider(occlusions_);
    transition.SetDiagnosticCallback(diagnostics_);
    transition.SetAnimationPreferencesProvider([dock](const RECT&) {
        return dock ? DockWindowTransition::AnimationPreferences{dock->effect, dock->position} :
            DockWindowTransition::AnimationPreferences{DockWindowTransition::DesktopEdgeSlideEffect, 0};
    });
    Route route{entry->identity, nullptr, window_edge_slide::Edge::Bottom, showDesktopAction, 0.0, dock};
    const auto chooseDestination = [this, &route, preferred](RECT frame, std::span<const RECT> monitors) {
        route.monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST);
        auto preferences = preferred;
        for (const auto& other : routes_)
            if (other.action == route.action && other.monitor == route.monitor)
                ++preferences.edgeUses[static_cast<std::size_t>(other.edge)];
        const auto destination = window_edge_slide::ResolveDestination(frame, monitors, preferences);
        if (destination)
        {
            route.edge = destination->edge;
            route.tangent = destination->tangent;
        }
        return destination;
    };
    const RECT dockRect = dock ? dock->anchor : RECT{};
    const HWND keepBelow = dockBoundaryAction_ == showDesktopAction ? dockBoundary_ : nullptr;
    using DestinationProvider = DockWindowTransition::DesktopSlideDestinationProvider;
    const auto destination = slideToEdge ? DestinationProvider{chooseDestination} : DestinationProvider{};
    const bool started = restoring ? transition.StartExternalRestore(window, deadline, destination, dockRect) :
        transition.StartExternalMinimize(window, dockRect, deadline, keepBelow, destination, !slideToEdge);
    if (!started || showDesktopAction_ != showDesktopAction) return false;

    if (!restoring && !PrepareOutgoingTransition(transition, showDesktopAction, groupBegin))
        return false;
    if (!cleanupToken_)
        cleanupToken_ = scheduler_.ScheduleInterval(kCleanupIntervalMs, [this](UiScheduleToken) { Prune(); });
    if (!cleanupToken_) return false;
    std::erase_if(routes_, isWindowRoute);
    routes_.push_back(route);
    entries_.push_back(std::move(entry));
    return true;
}

bool WindowEdgeReveal::PrepareOutgoingTransition(DockWindowTransition& transition, DWORD action, LARGE_INTEGER groupBegin)
{
    const HWND presentation = transition.GetPresentationWindow();
    if (!SetPropW(presentation, kOutgoingDockActionProperty, ULongToHandle(action))) return false;
    if (const HWND form = transition.OwnedImageWindow())
        SetPropW(presentation, kOutgoingFormProperty, form);
    if (outgoingStartToken_) return true;

    // Resolve any remaining stack work after returning to the message loop.
    // An earlier alignment may already have released the Dock presentations.
    outgoingStartToken_ = scheduler_.ScheduleOnce(1, [this, action, groupBegin](UiScheduleToken token) {
        if (outgoingStartToken_ != token) return;
        outgoingStartToken_ = 0;
        if (showDesktopAction_ == action && !showDesktopRestoring_)
            BeginOutgoingSlides(action, groupBegin);
    });
    return outgoingStartToken_ != 0;
}

void WindowEdgeReveal::BeginOutgoingSlides(DWORD action, LARGE_INTEGER groupBegin)
{
    std::vector<dock_source_cloak::Owner> pendingEdgeSlides;
    bool needsAlignment = false;
    bool pendingDock = false;
    const HANDLE actionMarker = ULongToHandle(action);
    for (const auto& entry : entries_)
    {
        const bool pendingEdgeSlide = entry->transition.IsWaitingForDesktopSlideOut();
        if (!pendingEdgeSlide && !entry->transition.IsWaitingForShowDesktopDockStack()) continue;
        const HWND presentation = entry->transition.GetPresentationWindow();
        if (GetPropW(presentation, kOutgoingDockActionProperty) != actionMarker) continue;
        if (pendingEdgeSlide) pendingEdgeSlides.push_back(dock_source_cloak::CaptureOwner(presentation));
        else pendingDock = true;
        needsAlignment |= GetPropW(presentation, DockWindowTransition::DesktopDockStackReadyProperty) != actionMarker;
    }
    if (needsAlignment)
    {
        // The native minimize may already have proceeded. This pass only
        // moves prepared presentation windows, with its own short deadline.
        DWORD deadline = GetTickCount() + kStackAlignmentBudgetMs;
        if (!deadline) --deadline;
        if (pendingDock)
            AlignOutgoingDockStack(deadline, action);
        else
        {
            // Explorer can already have minimized the sources and released
            // their cloak properties. The local batch prepared its images
            // front to back. Use those live hosts directly on the scheduler
            // retry instead of rediscovering them through the source HWNDs.
            AlignPreparedStack(pendingEdgeSlides, dockBoundaryAction_ == action ? dockBoundary_ : nullptr,
                deadline, action, diagnostics_);
        }
    }

    if (pendingEdgeSlides.empty()) return;
    LARGE_INTEGER now{}, frequency{};
    if (QueryPerformanceCounter(&now) && QueryPerformanceFrequency(&frequency) && groupBegin.QuadPart <= now.QuadPart)
        groupBegin.QuadPart = now.QuadPart + frequency.QuadPart / 60;
    for (const auto& owner : pendingEdgeSlides)
    {
        if (showDesktopAction_ != action || showDesktopRestoring_) break;
        const HWND presentation = owner.window;
        const auto entry = std::ranges::find_if(entries_, [presentation](const auto& item) {
            return item->transition.GetPresentationWindow() == presentation;
        });
        if (entry == entries_.end() || GetPropW(presentation, kOutgoingDockActionProperty) != actionMarker) continue;
        const HWND source = wire::Window((*entry)->identity);
        const auto begin = (*entry)->transition.BeginDesktopSlideOut(
            outgoingBeginTime_.QuadPart ? outgoingBeginTime_ : groupBegin);
        if (!begin || showDesktopAction_ != action) continue;
        if (!outgoingBeginTime_.QuadPart) outgoingBeginTime_ = *begin;
        if (diagnostics_)
        {
            wchar_t message[176]{};
            swprintf_s(message, L"Desktop slide out: action=%lu hwnd=%p beginQpc=%lld presentation=%p",
                action, static_cast<void*>(source), begin->QuadPart, static_cast<void*>(presentation));
            diagnostics_(message);
        }
    }
}

void WindowEdgeReveal::CancelMinimize(HWND window, DWORD deadline)
{
    const auto entry = std::ranges::find_if(entries_, [window](const auto& item) {
        return wire::Window(item->identity) == window;
    });
    if (entry != entries_.end() && !(*entry)->transition.IsFinishing())
        (*entry)->transition.CancelExternalMinimize(window, deadline);
}

bool WindowEdgeReveal::StartShellMinimizeBatch(DWORD deadline, DWORD action, bool slideToEdge, ID2D1Device* d2d,
    IDCompositionDesktopDevice* composition, LARGE_INTEGER groupBegin, HWND dockBoundary, bool deferDockStack)
{
    const auto started = GetTickCount();
    dockBoundary_ = dockBoundary;
    dockBoundaryAction_ = action;
    std::vector<wire::WindowIdentity> sources;
    ImageOrder order;
    // Read the original stack before creating or promoting presentation windows.
    for (HWND window = GetTopWindow(nullptr); window && dock_minimize::RequestIsCurrent(deadline, GetTickCount());
         window = GetWindow(window, GW_HWNDNEXT))
    {
        order.Observe(window);
        // Explorer can minimize a regular application even when it is pinned above others.
        if (!IsIconic(window) && IsDockTaskWindow(window) && eligible_(window))
            order.Append(sources, DockWindowTransition::ResolveImageWindow(window), wire::Capture(window));
    }
    std::size_t attempted = 0, prepared = 0;
    for (const auto& source : sources)
    {
        if (!dock_minimize::RequestIsCurrent(deadline, GetTickCount())) break;
        if (!wire::Current(source)) continue;
        ++attempted;
        if (Start(wire::Window(source), Phase::BeforeMinimize, deadline, action, d2d, composition, slideToEdge, groupBegin))
            ++prepared;
    }
    if (prepared && !slideToEdge && !deferDockStack) AlignOutgoingDockStack(deadline, action);
    if (diagnostics_)
    {
        wchar_t message[192]{};
        swprintf_s(message, L"Show Desktop: Explorer hide action=%lu mode=%ls prepared=%zu attempted=%zu eligible=%zu elapsedMs=%lu",
            action, slideToEdge ? L"edge" : L"minimize", prepared, attempted, sources.size(), GetTickCount() - started);
        diagnostics_(message);
    }
    return prepared != 0;
}

bool WindowEdgeReveal::IsOutgoingPresentation(HWND window, DWORD action) noexcept
{
    return action && GetPropW(window, kOutgoingDockActionProperty) == ULongToHandle(action);
}

bool WindowEdgeReveal::AlignOutgoingDockStack(DWORD deadline, DWORD action, DWORD peerProcess) const
{
    if (!action || showDesktopAction_ != action || showDesktopRestoring_) return false;
    const HANDLE ownProcess = ULongToHandle(GetCurrentProcessId());
    const HANDLE allowedPeer = ULongToHandle(peerProcess);
    std::vector<dock_source_cloak::Owner> ordered;
    ImageOrder order;
    for (HWND source = GetTopWindow(nullptr); source && dock_minimize::RequestIsCurrent(deadline, GetTickCount());
         source = GetWindow(source, GW_HWNDNEXT))
    {
        order.Observe(source);
        const auto owner = dock_source_cloak::ReadOwner(source);
        // The helper may also move overlays belonging to its authenticated host.
        // The source lease and action tag identify the prepared overlays.
        if ((owner.process == ownProcess || (allowedPeer && owner.process == allowedPeer)) &&
            dock_source_cloak::IsLiveOwner(owner) &&
            IsOutgoingPresentation(owner.window, action))
            order.Append(ordered, reinterpret_cast<HWND>(GetPropW(owner.window, kOutgoingFormProperty)), owner);
    }

    return AlignPreparedStack(ordered, dockBoundaryAction_ == action ? dockBoundary_ : nullptr,
        deadline, action, diagnostics_);
}

namespace
{
bool AlignPreparedStack(std::span<const dock_source_cloak::Owner> ordered, HWND previous,
    DWORD deadline, DWORD action, const WindowEdgeReveal::DiagnosticCallback& diagnostics)
{
    const HANDLE ownProcess = ULongToHandle(GetCurrentProcessId());
    std::vector<HWND> ready;
    unsigned peerFrames = 0;
    for (const auto& owner : ordered)
    {
        if (!dock_minimize::RequestIsCurrent(deadline, GetTickCount())) break;
        if (!dock_source_cloak::IsLiveOwner(owner) ||
            !WindowEdgeReveal::IsOutgoingPresentation(owner.window, action)) continue;
        // Promote front to back. A lower image can never overtake one still
        // waiting at its native position, even if a compositor frame intervenes.
        const HWND anchor = ResolveDockWindowTransitionInsertAfter(previous, false);
        if (SetWindowPos(owner.window, anchor, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER))
        {
            previous = owner.window;
            ready.push_back(owner.window);
            if (owner.process != ownProcess) ++peerFrames;
        }
    }
    unsigned started = 0;
    for (const HWND window : ready)
        if (WindowEdgeReveal::IsOutgoingPresentation(window, action) &&
            SetPropW(window, DockWindowTransition::DesktopDockStackReadyProperty, ULongToHandle(action)))
            ++started;
    if (diagnostics)
    {
        wchar_t message[140]{};
        swprintf_s(message, L"Show Desktop: outgoing stack action=%lu aligned=%zu attempted=%zu peerFrames=%u",
            action, static_cast<std::size_t>(started), ordered.size(), peerFrames);
        diagnostics(message);
    }
    return !ordered.empty() && started == ordered.size();
}
}

bool WindowEdgeReveal::ObserveWindow(HWND window, DWORD event)
{
    bool changed = false;
    if (event == EVENT_SYSTEM_MINIMIZEEND || event == EVENT_OBJECT_DESTROY ||
        (event == EVENT_OBJECT_HIDE && !IsIconic(window)))
    {
        changed = std::erase_if(systemMinimizedWindows_, [window](const wire::WindowIdentity& identity) {
            return wire::Window(identity) == window;
        }) != 0;
    }
    if (event == EVENT_OBJECT_DESTROY)
        std::erase_if(routes_, [window](const Route& route) { return wire::Window(route.identity) == window; });
    if ((event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY) &&
        std::any_of(entries_.begin(), entries_.end(), [window](const auto& entry) {
            return wire::Window(entry->identity) == window;
        }))
        Prune();
    return changed;
}

bool WindowEdgeReveal::RecordSystemMinimize(HWND window, DWORD showDesktopAction)
{
    if (!showDesktopAction || showDesktopAction == abandonedSystemMinimizeAction_ ||
        !IsIconic(window) || !IsWindowVisible(window)) return false;
    const auto identity = wire::Capture(window);
    if (!wire::Current(identity)) return false;
    if (systemMinimizeAction_ != showDesktopAction)
    {
        systemMinimizeAction_ = showDesktopAction;
        systemMinimizedWindows_.clear();
    }
    if (std::ranges::any_of(systemMinimizedWindows_, [window](const wire::WindowIdentity& item) {
        return wire::Window(item) == window;
    })) return false;
    systemMinimizedWindows_.push_back(identity);
    return true;
}

bool WindowEdgeReveal::ClearPendingRestore(DWORD showDesktopAction)
{
    abandonedSystemMinimizeAction_ = showDesktopAction ? showDesktopAction : systemMinimizeAction_;
    systemMinimizeAction_ = 0;
    const bool changed = !systemMinimizedWindows_.empty();
    systemMinimizedWindows_.clear();
    return changed;
}

bool WindowEdgeReveal::HasPendingRestore(HWND window, std::span<const HWND> related) const
{
    return std::ranges::any_of(systemMinimizedWindows_, [&](const wire::WindowIdentity& identity) {
        const HWND source = wire::Window(identity);
        return (source == window || std::ranges::find(related, source) != related.end()) &&
            wire::Current(identity) && IsWindowVisible(source) && IsIconic(source);
    });
}

bool WindowEdgeReveal::HasRestorableWindows() const
{
    return std::ranges::any_of(systemMinimizedWindows_, [](const wire::WindowIdentity& identity) {
        return wire::Current(identity) && IsWindowVisible(wire::Window(identity)) && IsIconic(wire::Window(identity));
    });
}

bool WindowEdgeReveal::CanToggleFromWallpaper() const
{
    // The Shell owns the window state. Local observations only let an empty
    // desktop click reach its toggle when there are windows to restore.
    return HasRestorableWindows() || HasVisibleAppWindow();
}

void WindowEdgeReveal::RetireEntry(std::vector<std::unique_ptr<Entry>>::iterator entry)
{
    // Releasing the source cloak and destroying the overlay can dispatch
    // messages back into this controller. Publish the new list first.
    auto retired = std::move(*entry);
    entries_.erase(entry);
}

void WindowEdgeReveal::Prune()
{
    if (resetting_) return;
    for (;;)
    {
        const auto entry = std::ranges::find_if(entries_, [this](const auto& item) {
            const auto& transition = item->transition;
            if (transition.IsFinishing()) return false;
            return !transition.IsActive() || !transition.HasDesktopSlideSource() ||
                ((transition.IsWaitingForDesktopSlideOut() || transition.IsWaitingForShowDesktopDockStack()) &&
                    GetPropW(transition.GetPresentationWindow(), kOutgoingDockActionProperty) !=
                        ULongToHandle(showDesktopAction_));
        });
        if (entry == entries_.end()) break;
        RetireEntry(entry);
    }
    if (entries_.empty() && cleanupToken_)
        scheduler_.Cancel(std::exchange(cleanupToken_, 0));
}

void WindowEdgeReveal::Reset()
{
    if (std::exchange(resetting_, true)) return;
    if (outgoingStartToken_) scheduler_.Cancel(std::exchange(outgoingStartToken_, 0));
    routes_.clear();
    outgoingBeginTime_ = {};
    showDesktopAction_ = 0;
    dockBoundaryAction_ = 0;
    dockBoundary_ = nullptr;
    for (;;)
    {
        const auto entry = std::ranges::find_if(entries_, [](const auto& item) {
            return !item->transition.IsFinishing();
        });
        if (entry == entries_.end()) break;
        RetireEntry(entry);
    }
    if (entries_.empty() && cleanupToken_) scheduler_.Cancel(std::exchange(cleanupToken_, 0));
    resetting_ = false;
}

bool WindowEdgeReveal::IsAnimating() const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(),
        [](const auto& entry) { return entry->transition.IsActive(); });
}
}
