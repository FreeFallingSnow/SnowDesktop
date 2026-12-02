#include "window_edge_reveal.h"

#include "dock/dock_minimize_protocol.h"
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

WindowEdgeReveal::WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
    OcclusionProvider occlusions, DiagnosticCallback diagnostics)
    : instance_(instance), scheduler_(scheduler), occlusions_(std::move(occlusions)),
      diagnostics_(std::move(diagnostics)) {}

WindowEdgeReveal::~WindowEdgeReveal()
{
    Reset();
}

bool WindowEdgeReveal::Start(HWND window, bool restoring, DWORD deadline, DWORD showDesktopAction,
    ID2D1Device* d2d, IDCompositionDesktopDevice* composition)
{
    if (!showDesktopAction || !composition || !IsWindowVisible(window) || (IsIconic(window) != FALSE) != restoring ||
        !runtime_modules::Allowed(runtime_modules::Module::WindowMinimize) ||
        !animation::RuntimeAnimationsEnabled() || !dock_minimize::RequestIsCurrent(deadline, GetTickCount()) ||
        support::WindowSupport().Resolve(support::Capability::MinimizeAnimation, window).provider !=
            support::Provider::InProcess)
        return false;

    if (showDesktopAction_ == showDesktopAction && showDesktopRestoring_ != restoring) return false;
    showDesktopAction_ = showDesktopAction;
    showDesktopRestoring_ = restoring;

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
    const bool started = restoring ? transition.StartExternalRestore(window, deadline)
                                   : transition.StartExternalMinimize(window, {}, deadline);
    if (!started) return false;

    if (!cleanupToken_)
        cleanupToken_ = scheduler_.ScheduleInterval(kCleanupIntervalMs, [this](UiScheduleToken) { Prune(); });
    if (!cleanupToken_) return false;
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
    if ((event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_DESTROY) &&
        std::any_of(entries_.begin(), entries_.end(), [window](const auto& entry) {
            return wire::Window(entry->identity) == window;
        }))
        Prune();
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
}

bool WindowEdgeReveal::IsAnimating() const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(),
        [](const auto& entry) { return entry->transition.IsActive(); });
}
}
