#include "window_edge_reveal.h"

#include "dock/dock_minimize_protocol.h"
#include "dock/dock_minimize_target_policy.h"
#include "dock/dock_task_window_actions.h"
#include "dock/dock_window_transition.h"
#include "platform/runtime_module_policy.h"
#include "platform/window_support/window_support_runtime.h"
#include "settings/animation_settings.h"

#include <algorithm>
#include <utility>

namespace snowdesktop
{
namespace
{
namespace support = window_support;
namespace wire = support::protocol;
constexpr UINT kCleanupIntervalMs = 32;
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
};

WindowEdgeReveal::WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
    OcclusionProvider occlusions, DiagnosticCallback diagnostics)
    : instance_(instance), scheduler_(scheduler), occlusions_(std::move(occlusions)),
      diagnostics_(std::move(diagnostics)) {}

WindowEdgeReveal::~WindowEdgeReveal()
{
    Reset();
}

bool WindowEdgeReveal::Start(HWND window, Phase phase, DWORD deadline, DWORD showDesktopAction,
    ID2D1Device* d2d, IDCompositionDesktopDevice* composition)
{
    const bool restoring = phase == Phase::BeforeRestore;
    const bool observed = phase == Phase::AfterMinimize;
    if (!showDesktopAction || !composition || !IsWindowVisible(window) ||
        (IsIconic(window) != FALSE) != (restoring || observed) ||
        !runtime_modules::Allowed(runtime_modules::Module::WindowMinimize) ||
        !animation::RuntimeAnimationsEnabled() ||
        (!observed && !dock_minimize::RequestIsCurrent(deadline, GetTickCount())) ||
        dock_minimize::UsesNativeTransition(window) ||
        support::WindowSupport().Resolve(support::Capability::MinimizeAnimation, window).provider !=
            support::Provider::InProcess)
        return false;

    if (showDesktopAction_ != showDesktopAction)
    {
        if (!restoring) routes_.clear();
        showDesktopAction_ = showDesktopAction;
        showDesktopRestoring_ = restoring;
    }
    else if (showDesktopRestoring_ != restoring) return false;

    const auto isWindowRoute = [window](const Route& route) { return wire::Window(route.identity) == window; };
    std::erase_if(routes_, [](const Route& route) { return !wire::Current(route.identity); });
    const auto previous = std::ranges::find_if(routes_, isWindowRoute);
    if (previous != routes_.end() && previous->action == showDesktopAction) return true;
    const auto preferredEdge = restoring && previous != routes_.end()
        ? std::optional{previous->edge} : std::nullopt;

    std::erase_if(entries_, [window](const auto& entry) { return wire::Window(entry->identity) == window; });
    auto entry = std::make_unique<Entry>();
    entry->identity = wire::Capture(window);
    auto& transition = entry->transition;
    if (!wire::Current(entry->identity) || !transition.Initialize(instance_, &scheduler_, d2d, composition))
        return false;

    transition.SetOcclusionRectsProvider(occlusions_);
    transition.SetDiagnosticCallback(diagnostics_);
    transition.SetAnimationPreferencesProvider([](const RECT&) {
        return DockWindowTransition::AnimationPreferences{DockWindowTransition::DesktopEdgeSlideEffect, 0};
    });
    Route route{entry->identity, nullptr, window_edge_slide::Edge::Bottom, showDesktopAction};
    const auto chooseDestination = [this, &route, preferredEdge](RECT frame, std::span<const RECT> monitors) {
        route.monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST);
        window_edge_slide::Preferences preferences;
        preferences.preferredEdge = preferredEdge;
        for (const auto& other : routes_)
            if (other.action == route.action && other.monitor == route.monitor)
                ++preferences.edgeUses[static_cast<std::size_t>(other.edge)];
        const auto destination = window_edge_slide::ResolveDestination(frame, monitors, preferences);
        if (destination) route.edge = destination->edge;
        return destination;
    };
    bool started = false;
    switch (phase)
    {
    case Phase::BeforeMinimize:
        started = transition.StartExternalMinimize(window, {}, deadline, nullptr, chooseDestination);
        break;
    case Phase::AfterMinimize:
        started = transition.StartObservedDesktopMinimize(window, chooseDestination);
        break;
    case Phase::BeforeRestore:
        started = transition.StartExternalRestore(window, deadline, chooseDestination);
        break;
    }
    if (!started || showDesktopAction_ != showDesktopAction) return false;

    if (!cleanupToken_)
        cleanupToken_ = scheduler_.ScheduleInterval(kCleanupIntervalMs, [this](UiScheduleToken) { Prune(); });
    if (!cleanupToken_) return false;
    std::erase_if(routes_, isWindowRoute);
    routes_.push_back(route);
    entries_.push_back(std::move(entry));
    return true;
}

void WindowEdgeReveal::CancelMinimize(HWND window, DWORD deadline)
{
    for (const auto& entry : entries_)
        if (wire::Window(entry->identity) == window)
            entry->transition.CancelExternalMinimize(window, deadline);
}

void WindowEdgeReveal::ObserveWindow(HWND window, DWORD event)
{
    if (event == EVENT_SYSTEM_MINIMIZEEND || event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY)
    {
        std::erase_if(systemMinimizedWindows_, [window](const wire::WindowIdentity& identity) {
            return wire::Window(identity) == window;
        });
    }
    if (event == EVENT_OBJECT_DESTROY)
        std::erase_if(routes_, [window](const Route& route) { return wire::Window(route.identity) == window; });
    if ((event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY) &&
        std::any_of(entries_.begin(), entries_.end(), [window](const auto& entry) {
            return wire::Window(entry->identity) == window;
        }))
        Prune();
}

void WindowEdgeReveal::RecordSystemMinimize(HWND window, DWORD showDesktopAction)
{
    if (!IsIconic(window) || !IsWindowVisible(window)) return;
    const auto identity = wire::Capture(window);
    if (!wire::Current(identity)) return;
    if (systemMinimizeAction_ != showDesktopAction)
    {
        systemMinimizeAction_ = showDesktopAction;
        systemMinimizedWindows_.clear();
    }
    if (std::ranges::none_of(systemMinimizedWindows_, [window](const wire::WindowIdentity& item) {
        return wire::Window(item) == window;
    })) systemMinimizedWindows_.push_back(identity);
}

bool WindowEdgeReveal::CanToggleFromWallpaper() const
{
    // The Shell still owns Show Desktop. The observation only allows a click
    // on an empty desktop to reach that operation if it can restore windows.
    if (std::ranges::any_of(systemMinimizedWindows_, [](const wire::WindowIdentity& identity) {
        return wire::Current(identity) && IsWindowVisible(wire::Window(identity)) && IsIconic(wire::Window(identity));
    })) return true;

    bool hasVisibleWindow = false;
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        if (IsIconic(window) || !IsDockTaskWindow(window)) return TRUE;
        *reinterpret_cast<bool*>(value) = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&hasVisibleWindow));
    return hasVisibleWindow;
}

void WindowEdgeReveal::Prune()
{
    std::erase_if(entries_, [](const auto& entry) {
        return !entry->transition.IsActive() || !wire::Current(entry->identity) ||
            !IsWindowVisible(wire::Window(entry->identity));
    });
    if (entries_.empty() && cleanupToken_)
        scheduler_.Cancel(std::exchange(cleanupToken_, 0));
}

void WindowEdgeReveal::Reset()
{
    if (cleanupToken_) scheduler_.Cancel(std::exchange(cleanupToken_, 0));
    entries_.clear();
    routes_.clear();
    showDesktopAction_ = 0;
}

bool WindowEdgeReveal::IsAnimating() const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(),
        [](const auto& entry) { return entry->transition.IsActive(); });
}
}
