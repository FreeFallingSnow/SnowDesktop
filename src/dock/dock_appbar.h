#pragma once
#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace snowdesktop
{
struct DockAppBarReservation
{
    HMONITOR monitor = nullptr;
    RECT bounds{};
    UINT edge = 0;
    int thickness = 0;
    bool operator==(const DockAppBarReservation& other) const
    {
        return monitor == other.monitor && EqualRect(&bounds, &other.bounds) &&
            edge == other.edge && thickness == other.thickness;
    }
};

// Hidden Shell registration endpoints; visual/input ownership stays with Dock.
// All methods and callbacks run on the desktop UI thread.
class DockAppBars final
{
public:
    explicit DockAppBars(std::function<void(HMONITOR)> changed,
        std::function<bool(HMONITOR)> shouldYield = {});
    ~DockAppBars();
    void Configure(const std::vector<DockAppBarReservation>& reservations);
    // Requests remain active while a matching application borrows the strip.
    bool HasReservationRequests() const noexcept { return !windows_.empty(); }
    bool RefreshExceptions();
    // Configure supplies only visible, standalone, non-summon-only requests.
    // Presentation follows their effective policy even while the Shell catches up.
    bool ReservesSpace(HMONITOR monitor) const;
    // Shutdown must also release a registration pending removal.
    bool IsRegistered(HMONITOR monitor) const;
    RECT LayoutWorkArea(HMONITOR monitor, RECT work) const;
    RECT RestoreWorkArea(HMONITOR monitor, const RECT& monitorBounds, RECT work) const;
    std::uint64_t LayoutRevision() const { return layoutRevision_; }
    // Layout keeps the last approved strip while yielding. Visuals do not.
    std::optional<RECT> Approved(const DockAppBarReservation& request) const;
    std::optional<RECT> ApprovedArea(HMONITOR monitor) const;
private:
    struct Window;
    const Window* RequestFor(HMONITOR monitor) const;
    void NotifyLayoutChanged(HMONITOR registeredMonitor = nullptr);
    std::uint64_t layoutRevision_ = 0;
    std::function<void(HMONITOR)> changed_;
    std::function<bool(HMONITOR)> shouldYield_;
    std::vector<std::unique_ptr<Window>> windows_;
};
}
