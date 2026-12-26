#pragma once

#include "platform/foreground_fullscreen.h"
#include <cstdint>
#include <unordered_map>

namespace snowdesktop::window_observation
{
struct WindowPlacement
{
    HMONITOR monitor = nullptr;
    bool maximized = false;
    bool fullscreenSized = false;
    RECT frame{};

    bool operator==(const WindowPlacement& other) const noexcept
    {
        return monitor == other.monitor && maximized == other.maximized &&
            fullscreenSized == other.fullscreenSized && EqualRect(&frame, &other.frame);
    }
};

struct MonitorState
{
    bool visible = false;
    bool maximized = false;
    bool fullscreen = false;
    DWORD maximizedProcess = 0; // First maximized application in this monitor's Z order.
    [[nodiscard]] bool MaximizedOrFullscreen() const noexcept { return maximized || fullscreen; }
    // An empty optional is unknown. A null HWND is a known clear monitor.
    std::optional<HWND> fullscreenSource;
    RECT desktopCoverage{};
};

struct Snapshot
{
    std::unordered_map<HMONITOR, MonitorState> monitors;
    std::unordered_map<HWND, WindowPlacement> placements;
    std::vector<RECT> desktopCoverage;
    std::unordered_map<HWND, RECT> desktopOccluders;
    bool desktopOccludersKnown = false;
};

// Page and window bounds use physical screen coordinates.
Snapshot Observe(std::span<const RECT> pages, HWND desktopRoot, HWND coverageRoot);
std::optional<WindowPlacement> ObservePlacement(HWND window) noexcept;
bool IsBehindDesktop(HWND window, HWND desktopRoot, const RECT& monitor) noexcept;
enum class LayerIssue { None, Unavailable, ContentBand, Backdrop, DockAnchor, OrdinaryAbove, Unknown };
struct ReservedLayerOrder
{
    LayerIssue issue;
    HWND obstruction = nullptr;
    bool operator==(const ReservedLayerOrder&) const = default;
};
ReservedLayerOrder InspectReservedLayer(HMONITOR monitor, HWND content, HWND backdrop,
    HWND dockAnchor = nullptr) noexcept;

// A synchronous check has no token and cannot authorize a delayed demotion.
struct ReservedLayerPass
{
    std::uint64_t token = 0;
    bool retry = false;
};

// Recheck the known source and foreground at an interaction boundary without
// starting a second enumeration or applying a stale app's exception.
std::optional<fullscreen::WindowSnapshot> RecheckFullscreenSource(
    HMONITOR monitor, HWND knownSource, HWND desktopRoot);
}
