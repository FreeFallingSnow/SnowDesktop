#include "platform/window_observation.h"
#include "platform/fullscreen_rules.h"
#include "common/constants.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"

#include <cwchar>
#include <dwmapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace snowdesktop::window_observation
{
namespace
{
bool IsAppWindow(HWND window, LONG_PTR extended) noexcept
{
    return GetAncestor(window, GA_ROOT) == window &&
        !(extended & WS_EX_TOOLWINDOW) &&
        (!GetWindow(window, GW_OWNER) || (extended & WS_EX_APPWINDOW));
}

// TOPMOST ordering is desktop-wide. During sign-in there may be no application
// on the Dock's monitor, and Show Desktop can minimize the last one elsewhere.
// Our off-screen keyboard proxy stays in the ordinary band even in that case.
const wchar_t* OrdinaryWindowKind(HWND window) noexcept
{
    if (!IsWindowVisible(window) || IsIconic(window)) return nullptr;
    const LONG_PTR extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (extended & WS_EX_TOPMOST) return nullptr;
    DWORD process = 0;
    if (!GetWindowThreadProcessId(window, &process)) return nullptr;
    if (process == GetCurrentProcessId())
    {
        wchar_t name[64]{};
        return GetClassNameW(window, name, 64) && lstrcmpW(name, kInputWindowClassName) == 0
            ? L"input" : nullptr;
    }
    if (fullscreen::IsShellWindow(window))
    {
        // Only the desktop itself is a boundary. Explorer also owns taskbars
        // and unrelated WorkerW windows that must retain their own ordering.
        return (window == GetShellWindow() || FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr))
            ? L"desktop" : nullptr;
    }
    return !(extended & WS_EX_NOACTIVATE) && IsAppWindow(window, extended) ? L"application" : nullptr;
}

WindowPlacement Placement(HMONITOR monitor, bool maximized, const RECT& frame,
    const MONITORINFO* geometry) noexcept
{
    return {monitor, maximized, geometry &&
        fullscreen::ClientCoversMonitor(frame, geometry->rcMonitor, 2), frame};
}

RECT DesktopCoverage(const fullscreen::WindowSample& window, const MONITORINFO& monitor)
{
    if (window.nonRude ||
        (window.extended & (WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)))
        return {};
    if (!fullscreen::IsFullscreen(window, monitor.rcMonitor) &&
        !(window.maximized && fullscreen::ClientCoversMonitor(window.frame, monitor.rcWork)))
        return {};

    // Only the visible frame can cover desktop pixels. A custom region
    // may expose pixels inside its bounding rectangle.
    RECT visible{}, region{}, covered{};
    if (GetWindowRgnBox(window.window, &region) != ERROR ||
        FAILED(DwmGetWindowAttribute(window.window, DWMWA_EXTENDED_FRAME_BOUNDS,
            &visible, sizeof(visible))) ||
        !fullscreen::ClientCoversMonitor(visible, monitor.rcWork, 2))
        return {};
    IntersectRect(&covered, &visible, &monitor.rcMonitor);
    return covered;
}
}

bool IsBehindDesktop(HWND window, HWND desktopRoot, const RECT& monitor) noexcept
{
    if (!window || !IsWindow(window) || !desktopRoot ||
        !IsWindowVisible(desktopRoot) || IsIconic(desktopRoot)) return false;
    RECT bounds{};
    if (!GetWindowRect(desktopRoot, &bounds) || !fullscreen::CoversMonitorCenter(bounds, monitor)) return false;
    const bool desktopTopmost = (GetWindowLongPtrW(desktopRoot, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool windowTopmost = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (desktopTopmost != windowTopmost) return desktopTopmost;
    for (unsigned visited = 0; window && visited < 4096; ++visited)
    {
        window = GetWindow(window, GW_HWNDPREV);
        if (window == desktopRoot) return true;
    }
    return false;
}

ReservedLayerOrder InspectReservedLayer(HMONITOR monitor, HWND content, HWND backdrop, HWND dockAnchor) noexcept
{
    if (!monitor || !IsWindowVisible(content) || IsIconic(content))
        return {LayerIssue::Unavailable};
    if (!(GetWindowLongPtrW(content, GWL_EXSTYLE) & WS_EX_TOPMOST))
        return {LayerIssue::ContentBand};
    const bool hasVisibleBackdrop = backdrop && IsWindowVisible(backdrop);
    if (hasVisibleBackdrop && (!(GetWindowLongPtrW(backdrop, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
        GetWindow(backdrop, GW_HWNDPREV) != content))
        return {LayerIssue::Backdrop};
    if (dockAnchor && (!IsWindowVisible(dockAnchor) ||
        !(GetWindowLongPtrW(dockAnchor, GWL_EXSTYLE) & WS_EX_TOPMOST)))
        return {LayerIssue::DockAnchor};

    // Walk from the desktop's front, including windows before a surface
    // whose TOPMOST style no longer agrees with its native position.
    bool anchorSeen = !dockAnchor;
    const HWND last = hasVisibleBackdrop ? backdrop : content;
    HWND window = GetTopWindow(nullptr);
    for (unsigned visited = 0; window && visited < 4096; ++visited, window = GetWindow(window, GW_HWNDNEXT))
    {
        if (window == dockAnchor) anchorSeen = true;
        if (window == last) return {anchorSeen ? LayerIssue::None : LayerIssue::DockAnchor};
        const auto* kind = OrdinaryWindowKind(window);
        if (!kind) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
            continue;

        // Preserve the first inversions even if opening a popup repairs them
        // before the user can report the problem. Never log window titles.
        static thread_local unsigned reports = 0;
        if (reports < 8)
        {
            ++reports;
            wchar_t message[256]{};
            swprintf_s(message, L"Reserved layer out of order monitor=%p content=%p dock=%p "
                L"above=%p aboveMonitor=%p kind=%ls", monitor, content, dockAnchor,
                window, MonitorFromWindow(window, MONITOR_DEFAULTTONULL), kind);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Warning);
        }
        return {LayerIssue::OrdinaryAbove, window};
    }
    return {LayerIssue::Unknown};
}

std::optional<WindowPlacement> ObservePlacement(HWND window) noexcept
{
    if (!window || !IsWindowVisible(window) || IsIconic(window) ||
        !IsAppWindow(window, GetWindowLongPtrW(window, GWL_EXSTYLE)))
        return std::nullopt;
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    if (!process || process == GetCurrentProcessId() || fullscreen::IsShellWindow(window))
        return std::nullopt;
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    MONITORINFO info{sizeof(info)};
    RECT frame{};
    const bool geometryKnown = monitor && GetWindowRect(window, &frame) &&
        GetMonitorInfoW(monitor, &info);
    return Placement(monitor, IsZoomed(window) != FALSE, frame, geometryKnown ? &info : nullptr);
}

Snapshot Observe(std::span<const RECT> pages, HWND desktopRoot, HWND coverageRoot)
{
    performance::Scope trace("shared.windows", "observe");
    std::unordered_map<HMONITOR, MONITORINFO> geometry;
    std::vector<HMONITOR> monitors;
    std::vector<std::optional<RECT>> monitorBounds;
    bool monitorsKnown = !pages.empty();
    for (const auto& page : pages)
    {
        const HMONITOR monitor = MonitorFromRect(&page, MONITOR_DEFAULTTONULL);
        MONITORINFO info{sizeof(info)};
        if (IsRectEmpty(&page) || !monitor || !GetMonitorInfoW(monitor, &info) ||
            !EqualRect(&page, &info.rcMonitor))
        {
            monitorsKnown = false;
            continue;
        }
        if (geometry.try_emplace(monitor, info).second)
        {
            monitors.push_back(monitor);
            monitorBounds.emplace_back(info.rcMonitor);
        }
    }
    const int monitorCount = GetSystemMetrics(SM_CMONITORS);
    monitorsKnown = monitorsKnown && monitorCount > 0 &&
        monitors.size() == static_cast<std::size_t>(monitorCount);

    Microsoft::WRL::ComPtr<IVirtualDesktopManager> virtualDesktop;
    CoCreateInstance(CLSID_VirtualDesktopManager, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&virtualDesktop));
    Snapshot result;
    struct Scan
    {
        const std::unordered_map<HMONITOR, MONITORINFO>& geometry;
        Snapshot& result;
        IVirtualDesktopManager* virtualDesktop;
        HWND desktopRoot;
        HWND coverageRoot;
        DWORD ownProcess;
        bool reachedDesktop = false;
        std::vector<fullscreen::WindowSample> samples;
    } scanContext{geometry, result, virtualDesktop.Get(), desktopRoot, coverageRoot,
        GetCurrentProcessId(), false, {}};
    if (!EnumWindows([](HWND window, LPARAM value) -> BOOL {
        auto& scan = *reinterpret_cast<Scan*>(value);
        if (window == scan.coverageRoot) scan.reachedDesktop = true;
        if (window == scan.desktopRoot)
        {
            fullscreen::WindowSample desktop;
            if (IsWindowVisible(window) && !IsIconic(window) && GetWindowRect(window, &desktop.frame))
            {
                desktop.window = window;
                desktop.shell = true;
                scan.samples.push_back(desktop);
            }
            return TRUE;
        }
        const auto sample = fullscreen::SampleWindow(window);
        if (!sample) return TRUE;
        BOOL currentDesktop = TRUE;
        if (scan.virtualDesktop && SUCCEEDED(scan.virtualDesktop->IsWindowOnCurrentVirtualDesktop(
                window, &currentDesktop)) && !currentDesktop)
            return TRUE;
        if (scan.coverageRoot && !scan.reachedDesktop && sample->process != scan.ownProcess &&
            !IsRectEmpty(&sample->frame))
            scan.result.desktopOccluders.emplace(window, sample->frame);
        scan.samples.push_back(*sample);
        if (!IsAppWindow(window, sample->extended)) return TRUE;
        const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
        if (!monitor) return TRUE;
        const auto found = scan.geometry.find(monitor);
        const auto* monitorGeometry = found == scan.geometry.end() ? nullptr : &found->second;
        scan.result.placements.emplace(window, Placement(
            monitor, sample->maximized, sample->frame, monitorGeometry));
        auto& state = scan.result.monitors[monitor];
        state.visible = true;
        if (sample->maximized && !state.maximizedProcess) state.maximizedProcess = sample->process;
        state.maximized = state.maximized || sample->maximized;
        if (!scan.reachedDesktop)
            for (const auto& [display, bounds] : scan.geometry)
            {
                const RECT covered = DesktopCoverage(*sample, bounds);
                if (IsRectEmpty(&covered)) continue;
                auto& displayState = scan.result.monitors[display];
                if (IsRectEmpty(&displayState.desktopCoverage))
                    displayState.desktopCoverage = covered;
            }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&scanContext))) return {};
    result.desktopOccludersKnown = scanContext.reachedDesktop;

    // Fullscreen keeps its own Z-order policy while using the same sample of
    // top-level windows as maximization and desktop coverage.
    const auto sources = fullscreen::ScanMonitors(monitorBounds, [&](const auto& visit) {
        for (const auto& sample : scanContext.samples)
            if (!visit(sample)) break;
        return true;
    }, desktopRoot);
    for (std::size_t i = 0; i < monitors.size(); ++i)
    {
        if (!monitorsKnown && !result.monitors.contains(monitors[i]) &&
            (!sources[i] || !sources[i]->window))
            continue;
        auto& state = result.monitors[monitors[i]];
        if (sources[i])
        {
            state.fullscreenSource = sources[i]->window;
            state.fullscreen = sources[i]->window != nullptr;
        }
        if (!scanContext.reachedDesktop) state.desktopCoverage = {};
        if (!IsRectEmpty(&state.desktopCoverage))
            result.desktopCoverage.push_back(state.desktopCoverage);
    }
    return result;
}

std::optional<fullscreen::WindowSnapshot> RecheckFullscreenSource(
    HMONITOR monitor, HWND knownSource, HWND desktopRoot)
{
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return std::nullopt;
    const auto recheck = [&](HWND window) -> std::optional<fullscreen::WindowSnapshot> {
        const auto sample = fullscreen::SampleWindow(window);
        if (!sample || !fullscreen::IsFullscreen(*sample, info.rcMonitor) ||
            IsBehindDesktop(window, desktopRoot, info.rcMonitor))
            return std::nullopt;
        return fullscreen::WindowSnapshot{window, monitor, sample->process,
            sample->client, info.rcMonitor};
    };
    const HWND foreground = GetForegroundWindow();
    if (foreground && foreground != knownSource &&
        MonitorFromWindow(foreground, MONITOR_DEFAULTTONULL) == monitor)
        if (auto current = recheck(foreground))
            return current;
    // The shared observation already resolved which window is above the
    // others. An ordinary foreground window need not be above that source.
    return recheck(knownSource);
}
}
