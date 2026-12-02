#include "window_edge_reveal.h"

#include "common/constants.h"
#include "dock/dock_task_window_actions.h"
#include "dock/dock_window_transition.h"
#include "settings/animation_settings.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <utility>

namespace snowdesktop
{
namespace
{
namespace support = window_support;
namespace wire = support::protocol;
using Edge = dock_genie::Edge;
constexpr wchar_t kMarkerClass[] = L"SnowDesktop.WindowEdgeReveal";
constexpr UINT kRefreshIntervalMs = 32;
constexpr ULONGLONG kOperationTimeoutMs = 1600;

struct Destination
{
    RECT bounds{};
    Edge edge = Edge::Bottom;
};

bool IsEligible(HWND window)
{
    DWORD process = 0;
    return GetWindowThreadProcessId(window, &process) &&
        process != GetCurrentProcessId() && !IsIconic(window) && IsDockTaskWindow(window);
}

std::optional<Destination> ResolveDestination(HWND window)
{
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
        !GetWindowRect(window, &frame))
        return std::nullopt;
    MONITORINFO info{sizeof(info)};
    const HMONITOR monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONULL);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return std::nullopt;
    const RECT work = info.rcWork;
    RECT visible{};
    if (!IntersectRect(&visible, &frame, &work) || work.right - work.left < 64 ||
        work.bottom - work.top < 64)
        return std::nullopt;
    // A single-monitor presentation must not cut away a second output.
    RECT onMonitor{};
    RECT outside = frame;
    InflateRect(&outside, -2, -2);
    if (!IntersectRect(&onMonitor, &outside, &info.rcMonitor) ||
        !EqualRect(&onMonitor, &outside))
        return std::nullopt;
    const std::array<std::pair<LONG, Edge>, 4> distances{{
        {visible.left - work.left, Edge::Left},
        {work.right - visible.right, Edge::Right},
        {work.bottom - visible.bottom, Edge::Bottom},
        {visible.top - work.top, Edge::Top}}};
    const auto closest = std::min_element(distances.begin(), distances.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    const bool vertical = closest->second == Edge::Left || closest->second == Edge::Right;
    const UINT dpi = GetDpiForWindow(window);
    const LONG thickness = MulDiv(12, dpi ? dpi : 96, 96);
    const LONG inset = thickness;
    const LONG low = (vertical ? work.top : work.left) + inset;
    const LONG high = (vertical ? work.bottom : work.right) - inset;
    const LONG length = std::min<LONG>(MulDiv(104, dpi ? dpi : 96, 96), high - low);
    if (length <= 0 || thickness * 2 >= std::min(work.right - work.left, work.bottom - work.top))
        return std::nullopt;
    const LONG center = vertical ? (visible.top + visible.bottom) / 2 : (visible.left + visible.right) / 2;
    const LONG start = std::clamp(center - length / 2, low, high - length);
    const LONG end = start + length;
    switch (closest->second)
    {
    case Edge::Left: return Destination{{work.left, start, work.left + thickness, end}, Edge::Left};
    case Edge::Right: return Destination{{work.right - thickness, start, work.right, end}, Edge::Right};
    case Edge::Bottom: return Destination{{start, work.bottom - thickness, end, work.bottom}, Edge::Bottom};
    case Edge::Top: return Destination{{start, work.top, end, work.top + thickness}, Edge::Top};
    }
    return std::nullopt;
}

void RestoreNative(HWND window)
{
    if (!IsIconic(window)) return;
    const int show = DockRestoreShowCommand(window);
    if (ShowWindowAsync(window, show == SW_RESTORE ? SW_SHOWNOACTIVATE : show)) return;
    auto& runtime = support::WindowSupport();
    if (runtime.Resolve(support::Capability::WindowControl, window).provider == support::Provider::Helper)
    {
        wire::Request request;
        request.command = wire::Command::RestoreWindow;
        request.target = wire::Capture(window);
        if (runtime.Submit(request)) return;
    }
    PostMessageW(window, WM_SYSCOMMAND, SC_RESTORE, 0);
}
}

struct WindowEdgeReveal::Entry
{
    wire::WindowIdentity identity;
    std::optional<Destination> destination;
    std::unique_ptr<DockWindowTransition> transition;
    HWND marker = nullptr;
    ULONGLONG deadline = 0;
    bool minimizeIssued = false;
    bool minimized = false;
    bool restoreIssued = false;
    bool done = false;
};

WindowEdgeReveal::WindowEdgeReveal(HINSTANCE instance, UiAnimationScheduler& scheduler,
    OcclusionProvider occlusions)
    : instance_(instance), scheduler_(scheduler), occlusions_(std::move(occlusions)) {}

WindowEdgeReveal::~WindowEdgeReveal()
{
    RestoreImmediately();
    ConfigureHotkey(nullptr, 0, 0);
}

void WindowEdgeReveal::ConfigureHotkey(HWND owner, UINT modifiers, UINT virtualKey)
{
    modifiers &= MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
    if (owner && hotkeyOwner_ == owner && MatchesHotkey(modifiers, virtualKey)) return;
    if (hotkeyOwner_) UnregisterHotKey(hotkeyOwner_, kWindowEdgeRevealHotkeyId);
    hotkeyOwner_ = nullptr;
    hotkeyModifiers_ = hotkeyVirtualKey_ = 0;
    if (owner && modifiers && virtualKey && virtualKey <= 0xff &&
        RegisterHotKey(owner, kWindowEdgeRevealHotkeyId, modifiers | MOD_NOREPEAT, virtualKey))
    {
        hotkeyOwner_ = owner;
        hotkeyModifiers_ = modifiers;
        hotkeyVirtualKey_ = virtualKey;
    }
}

bool WindowEdgeReveal::MatchesHotkey(UINT modifiers, UINT virtualKey) const noexcept
{
    return hotkeyOwner_ && hotkeyModifiers_ == modifiers && hotkeyVirtualKey_ == virtualKey;
}

void WindowEdgeReveal::Toggle(ID2D1Device* d2d, IDCompositionDesktopDevice* composition)
{
    if (!entries_.empty())
    {
        BeginRestore();
        return;
    }
    EnumWindows([](HWND window, LPARAM context) -> BOOL {
        if (IsEligible(window))
        {
            auto& entries = *reinterpret_cast<std::vector<std::unique_ptr<Entry>>*>(context);
            auto entry = std::make_unique<Entry>();
            entry->identity = wire::Capture(window);
            entries.push_back(std::move(entry));
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&entries_));

    for (auto i = entries_.rbegin(); i != entries_.rend(); ++i)
    {
        auto& entry = **i;
        const HWND window = wire::Window(entry.identity);
        if (!wire::Current(entry.identity) || !IsEligible(window))
        {
            entry.done = true;
            continue;
        }
        entry.deadline = GetTickCount64() + kOperationTimeoutMs;
        const bool mayAnimate = composition && animation::RuntimeAnimationsEnabled() &&
            support::WindowSupport().Resolve(support::Capability::MinimizeAnimation, window).provider ==
                support::Provider::InProcess;
        if (mayAnimate) entry.destination = ResolveDestination(window);
        if (entry.destination)
        {
            entry.transition = std::make_unique<DockWindowTransition>();
            if (entry.transition->Initialize(instance_, &scheduler_, d2d, composition))
            {
                entry.transition->SetOcclusionRectsProvider(occlusions_);
                entry.transition->SetAnimationPreferencesProvider([edge = entry.destination->edge](const RECT&) {
                    return DockWindowTransition::AnimationPreferences{
                        DockWindowTransition::DesktopEdgeSlideEffect, static_cast<int>(edge)};
                });
                if (entry.transition->StartMinimize(window, entry.destination->bounds, nullptr,
                    [this, target = &entry](HWND) { IssueMinimize(*target); }))
                    continue;
            }
            entry.transition.reset();
            entry.destination.reset();
        }
        IssueMinimize(entry);
    }
    Refresh();
}

void WindowEdgeReveal::IssueMinimize(Entry& entry)
{
    if (entry.minimizeIssued || !wire::Current(entry.identity)) return;
    const HWND window = wire::Window(entry.identity);
    if (!IsEligible(window)) return;
    entry.minimizeIssued = true;
    entry.deadline = GetTickCount64() + kOperationTimeoutMs;
    RequestDockWindowMinimize(window);
}

bool WindowEdgeReveal::OwnsMinimize(HWND window) const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(), [window](const auto& entry) {
        return !entry->done && wire::Window(entry->identity) == window && wire::Current(entry->identity);
    });
}

void WindowEdgeReveal::ObserveWindow(HWND window, DWORD event)
{
    if (entries_.empty() || restoring_ || !window) return;
    if (event == EVENT_OBJECT_DESTROY)
    {
        Refresh();
        return;
    }
    if (event != EVENT_SYSTEM_MINIMIZEEND && event != EVENT_OBJECT_SHOW &&
        event != EVENT_OBJECT_UNCLOAKED && event != EVENT_SYSTEM_FOREGROUND)
        return;
    if (!IsEligible(window)) return;
    const auto member = std::find_if(entries_.begin(), entries_.end(), [window](const auto& entry) {
        return wire::Window(entry->identity) == window && wire::Current(entry->identity);
    });
    if (member == entries_.end() || (*member)->minimized ||
        (event == EVENT_SYSTEM_MINIMIZEEND && (*member)->minimizeIssued))
        BeginRestore(GetForegroundWindow());
}

void WindowEdgeReveal::BeginRestore(HWND preserveForeground)
{
    if (restoring_ || entries_.empty()) return;
    restoring_ = true;
    preserveForeground_ = preserveForeground;
    for (auto& entry : entries_) CloseMarker(*entry);
    Refresh();
}

void WindowEdgeReveal::Restore(Entry& entry)
{
    entry.restoreIssued = true;
    entry.deadline = GetTickCount64() + kOperationTimeoutMs;
    const HWND window = wire::Window(entry.identity);
    if (entry.transition && entry.destination &&
        entry.transition->StartRestore(window, entry.destination->bounds,
            [](HWND target, DockWindowRestoreTransitionPhase phase) {
                if (phase != DockWindowRestoreTransitionPhase::ActivateRestored)
                    RestoreNative(target);
            }))
        return;
    RestoreNative(window);
}

void WindowEdgeReveal::PreserveForeground()
{
    const HWND current = GetForegroundWindow();
    if (preserveForeground_ && current != preserveForeground_ && IsWindowVisible(preserveForeground_) &&
        !IsIconic(preserveForeground_) && OwnsMinimize(current))
        SetForegroundWindow(preserveForeground_);
}

void WindowEdgeReveal::Refresh()
{
    const ULONGLONG now = GetTickCount64();
    bool waiting = false;
    for (auto i = entries_.rbegin(); i != entries_.rend(); ++i)
    {
        auto& entry = **i;
        if (entry.done) continue;
        if (!wire::Current(entry.identity))
        {
            CloseMarker(entry);
            entry.transition.reset();
            entry.done = true;
            continue;
        }
        const HWND window = wire::Window(entry.identity);
        const bool iconic = IsIconic(window) != FALSE;
        bool active = entry.transition && entry.transition->IsActive();
        if (!restoring_ && entry.minimized && !iconic && IsEligible(window))
        {
            BeginRestore(GetForegroundWindow());
            return;
        }
        if (restoring_)
        {
            if (entry.restoreIssued)
            {
                PreserveForeground();
                if (now >= entry.deadline || (!iconic && !active)) entry.done = true;
                else waiting = true;
                continue;
            }
            if (active && !entry.minimizeIssued && entry.transition->WithdrawPendingMinimize()) active = false;
            if (iconic && (entry.minimizeIssued || entry.minimized))
            {
                Restore(entry);
                waiting = true;
            }
            else if (entry.minimized || (!active && !entry.minimizeIssued) || now >= entry.deadline)
                entry.done = true;
            else
                waiting = true;
            continue;
        }
        if (iconic && entry.minimizeIssued)
        {
            entry.minimized = true;
            if (!active) ShowMarker(entry);
        }
        if (!entry.minimized && !active && now >= entry.deadline) entry.done = true;
        if (active || (!entry.minimized && !entry.done)) waiting = true;
    }
    // Keep closed or rejected sources in the baseline until the session ends.
    // Their queued events cannot impersonate a newly opened window.
    if (std::all_of(entries_.begin(), entries_.end(), [](const auto& entry) { return entry->done; }))
    {
        entries_.clear();
        restoring_ = false;
        preserveForeground_ = nullptr;
    }
    if (waiting) ScheduleRefresh();
    else if (refreshToken_) scheduler_.Cancel(std::exchange(refreshToken_, 0));
}

void WindowEdgeReveal::ScheduleRefresh()
{
    if (refreshToken_) return;
    refreshToken_ = scheduler_.ScheduleInterval(kRefreshIntervalMs, [this](UiScheduleToken) { Refresh(); });
    if (!refreshToken_) RestoreImmediately();
}

void WindowEdgeReveal::RestoreImmediately()
{
    if (refreshToken_) scheduler_.Cancel(std::exchange(refreshToken_, 0));
    for (auto& entry : entries_)
    {
        CloseMarker(*entry);
        if (entry->transition && !entry->transition->WithdrawPendingMinimize())
            entry->transition->CompleteImmediately();
        if (!wire::Current(entry->identity) || !entry->minimizeIssued) continue;
        const HWND window = wire::Window(entry->identity);
        if (IsIconic(window)) RestoreNative(window);
        else if (!entry->minimized && !entry->restoreIssued)
            PostMessageW(window, WM_SYSCOMMAND, SC_RESTORE, 0); // Queue behind a posted minimize.
    }
    entries_.clear();
    restoring_ = false;
    preserveForeground_ = nullptr;
}

void WindowEdgeReveal::ShowMarker(Entry& entry)
{
    if (!entry.destination || entry.marker) return;
    const WNDCLASSW type{0, MarkerProc, 0, 0, instance_, nullptr,
        LoadCursorW(nullptr, IDC_HAND), nullptr, nullptr, kMarkerClass};
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    const RECT bounds = entry.destination->bounds;
    wchar_t title[256]{};
    GetWindowTextW(wire::Window(entry.identity), title, static_cast<int>(std::size(title)));
    entry.marker = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kMarkerClass, title, WS_POPUP, bounds.left, bounds.top,
        bounds.right - bounds.left, bounds.bottom - bounds.top,
        nullptr, nullptr, instance_, this);
    if (entry.marker) ShowWindow(entry.marker, SW_SHOWNOACTIVATE);
}

void WindowEdgeReveal::CloseMarker(Entry& entry)
{
    if (entry.marker) DestroyWindow(std::exchange(entry.marker, nullptr));
}

LRESULT CALLBACK WindowEdgeReveal::MarkerProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message)
    {
    case WM_NCCREATE:
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams));
        return TRUE;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONUP:
        if (auto* reveal = reinterpret_cast<WindowEdgeReveal*>(GetWindowLongPtrW(window, GWLP_USERDATA)))
            reveal->BeginRestore();
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        RECT bounds{};
        GetClientRect(window, &bounds);
        FillRect(dc, &bounds, GetSysColorBrush(COLOR_WINDOW));
        InflateRect(&bounds, -2, -2);
        FillRect(dc, &bounds, GetSysColorBrush(COLOR_HIGHLIGHT));
        EndPaint(window, &paint);
        return 0;
    }
    }
    return DefWindowProcW(window, message, wp, lp);
}
}
