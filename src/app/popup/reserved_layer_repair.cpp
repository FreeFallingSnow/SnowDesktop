#include "reserved_layer_repair.h"
#include "platform/foreground_fullscreen.h"

namespace snowdesktop::reserved_layer
{
namespace
{
namespace pair = popup_window_pair_z_order;

// Ordinary windows bound the scan even during a Shell reorder. Keep an
// explicitly summoned Dock accessible over the monitor's fullscreen app.
HWND LowestOverlay(HWND lead, HWND next)
{
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(MonitorFromWindow(lead, MONITOR_DEFAULTTONULL), &info))
        return nullptr;
    HWND anchor = nullptr;
    for (unsigned visited = 0; next && visited < 4096; ++visited, next = GetWindow(next, GW_HWNDNEXT))
    {
        if (!pair::IsTopmost(next)) break;
        // Sampling excludes our own process, Shell, minimized and cloaked
        // windows, but deliberately accepts passive and tool windows.
        const auto sample = fullscreen::SampleWindow(next);
        RECT overlap{};
        if (!sample || !IntersectRect(&overlap, &info.rcMonitor, &sample->frame)) continue;
        if (fullscreen::IsFullscreen(*sample, info.rcMonitor)) break;
        anchor = next;
    }
    return anchor;
}

bool Position(HWND content, DesktopBackdropCompositor* backdrop, HWND after, bool restack)
{
    if (GetWindowThreadProcessId(content, nullptr) != GetCurrentThreadId() ||
        (after != HWND_TOPMOST && !pair::IsTopmost(after))) return false;
    if (backdrop) return backdrop->SetPopupWindowPairZOrder(content, after, true, nullptr, restack);
    return pair::Apply(content, nullptr, after, true, POINT{}, SIZE{}) &&
        (after == HWND_TOPMOST || GetWindow(content, GW_HWNDPREV) == after);
}

bool PositionBelowOverlay(HWND lead, DesktopBackdropCompositor* backdrop, HWND anchor, bool fromTop)
{
    if (Position(lead, backdrop, anchor, false)) return true;

    // An external anchor can disappear between the scan and SetWindowPos.
    // Re-resolve once here: a transient Dock's next policy refresh may find
    // an intact topmost pair and legitimately skip all external checks.
    if (GetWindowThreadProcessId(lead, nullptr) != GetCurrentThreadId() || !pair::IsTopmost(lead))
        return false;
    const HWND replacement = LowestOverlay(lead, fromTop ? GetTopWindow(nullptr) : GetWindow(lead, GW_HWNDNEXT));
    if (replacement) return Position(lead, backdrop, replacement, false);
    // Only an explicit restack may raise the strip when no anchor survives.
    return fromTop && Position(lead, backdrop, HWND_TOPMOST, true);
}
}

bool PreserveExternalOverlays(HWND content, DesktopBackdropCompositor* backdrop, HWND dock)
{
    const HWND lead = dock ? dock : content;
    // Leave already higher overlays alone, including their relative order.
    const HWND anchor = LowestOverlay(lead, GetWindow(lead, GW_HWNDNEXT));
    if (!anchor) return true;

    // Only move our own windows. Use the existing synchronous external-anchor
    // path so a disappearing popup cannot leave a deferred batch half built.
    if (!dock) return PositionBelowOverlay(content, backdrop, anchor, false);
    const bool placed = PositionBelowOverlay(dock, nullptr, anchor, false);
    // Rejoin the whole strip even if the external anchor vanished.
    if (GetWindowThreadProcessId(dock, nullptr) != GetCurrentThreadId()) return false;
    return Position(content, backdrop, dock, false) && placed;
}

bool PlaceTopmost(HWND content, DesktopBackdropCompositor* backdrop, bool restack)
{
    const HWND helper = backdrop ? backdrop->PopupBackdropWindow() : nullptr;
    const bool synchronized = pair::IsTopmost(content) &&
        (!helper || (pair::IsTopmost(helper) && pair::IsPaired(content, helper)));
    if (synchronized && !restack)
    {
        // Keep routine refreshes local. A bare HWND_TOPMOST request would
        // raise a glass-free bar even when it is already in the correct band.
        return !helper || Position(content, backdrop, HWND_TOPMOST, false);
    }
    // On a same-band restack, go directly to the first permitted position.
    // Avoid even a transient raise above the overlays during the repair.
    if (synchronized)
        if (const HWND anchor = LowestOverlay(content, GetTopWindow(nullptr)))
            return PositionBelowOverlay(content, backdrop, anchor, true);

    // Establish the band explicitly before using an external HWND. Inserting
    // after the last topmost window alone can leave a window non-topmost.
    const bool placed = Position(content, backdrop, HWND_TOPMOST, restack);
    return pair::IsTopmost(content) && PreserveExternalOverlays(content, backdrop, nullptr) && placed;
}
}
