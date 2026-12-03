#pragma once

#include "ui/render/ui_animation_scheduler.h"

#include <optional>
#include <windows.h>

namespace snowdesktop
{

// Tracks a plain click alongside the desktop's ordinary mouse handling.
class DesktopWallpaperClick
{
public:
    void BeginPress(POINT point) { press_ = point; }
    void ObserveMove(POINT point);
    [[nodiscard]] bool EndPress(POINT point);
    void CancelPress() { press_.reset(); }

    void Defer(UiAnimationScheduler& scheduler, POINT point,
        UiAnimationScheduler::TimerCallback callback);
    [[nodiscard]] std::optional<POINT> TakePending(UiAnimationScheduler& scheduler);
    void Cancel(UiAnimationScheduler& scheduler);
    [[nodiscard]] bool IsForwardingHitTest(POINT point) const;
    void Forward(HWND overlay, POINT screenPoint);

private:
    std::optional<POINT> press_;
    std::optional<POINT> pending_;
    std::optional<POINT> hitTestPoint_;
    UiScheduleToken timer_ = 0;
};

} // namespace snowdesktop
