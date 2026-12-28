#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>

namespace snowdesktop::display_topology_refresh
{
// Replacing a Windows timer restarts its wait. Cap a burst at two
// intervals, then let the already due timer run even under more traffic.
struct RefreshDebounce
{
    std::uint64_t deadline = 0;

    constexpr unsigned Delay(std::uint64_t now, unsigned interval)
    {
        if (!deadline || now > deadline + interval) deadline = now + 2ULL * interval;
        if (now >= deadline) return 0;
        return static_cast<unsigned>(std::min<std::uint64_t>(interval, deadline - now));
    }
};

enum class Action
{
    None,
    ApplyTopology,
    ResynchronizeWindow,
};

struct Bounds
{
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

// A monitor's grid must use its own work area, never the desktop HWND's
// transient client extent. Reject unusable samples before committing pages.
inline std::optional<Bounds> ResolveMonitorWorkArea(
    const Bounds& monitor, const Bounds& work)
{
    const Bounds result{
        std::max(monitor.left, work.left),
        std::max(monitor.top, work.top),
        std::min(monitor.right, work.right),
        std::min(monitor.bottom, work.bottom) };
    if (result.right <= result.left || result.bottom <= result.top)
        return std::nullopt;
    return result;
}

/**
 * @brief Return true when the new virtual desktop exposes pixels outside the
 *        native window's original allocation.
 *
 * A layered DirectComposition child can be resized successfully while its
 * effective input surface remains clipped to the allocation it had when its
 * HWND/target was created. Shrinking or rearranging inside the old bounds does
 * not require that heavier recreation path.
 */
constexpr bool ExtendsBeyond(const Bounds& previous, const Bounds& current)
{
    return current.left < previous.left || current.top < previous.top ||
        current.right > previous.right || current.bottom > previous.bottom;
}

/**
 * @brief Decide whether a display notification needs layout work or only a
 *        second native-window synchronization pass.
 *
 * Explorer can finish resizing its desktop host after the monitor APIs already
 * expose the new topology. The follow-up pass therefore must not be discarded
 * merely because the topology signature is unchanged.
 */
constexpr Action ResolveAction(
    bool topologyChanged,
    bool windowSynchronizationPending,
    bool windowBoundsOutOfSync)
{
    if (topologyChanged)
        return Action::ApplyTopology;
    if (windowSynchronizationPending || windowBoundsOutOfSync)
        return Action::ResynchronizeWindow;
    return Action::None;
}

using PageIdSet = std::unordered_set<std::wstring>;

/**
 * @brief Track pages that disappeared specifically because the active display
 *        topology lost a mapped monitor.
 *
 * Ordinary virtual pages are absent from both mapped-page snapshots and are
 * therefore never added. A page stays classified as topology-hidden until a
 * later display topology maps it again.
 */
inline PageIdSet ReconcileHiddenPages(
    const PageIdSet& hiddenPages,
    const PageIdSet& previousMappedPages,
    const PageIdSet& currentMappedPages)
{
    PageIdSet result = hiddenPages;
    for (const auto& pageId : previousMappedPages)
    {
        if (!pageId.empty() && !currentMappedPages.contains(pageId))
            result.insert(pageId);
    }
    for (const auto& pageId : currentMappedPages)
        result.erase(pageId);
    return result;
}
} // namespace snowdesktop::display_topology_refresh
