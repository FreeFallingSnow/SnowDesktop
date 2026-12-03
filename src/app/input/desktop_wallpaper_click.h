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
    ~DesktopWallpaperClick();

    void BeginPress(POINT point) { press_ = point; }
    void ObserveMove(POINT point);
    [[nodiscard]] bool EndPress(POINT point);
    void CancelPress() { press_.reset(); }

    void Defer(UiAnimationScheduler& scheduler, POINT point,
        UiAnimationScheduler::TimerCallback callback);
    [[nodiscard]] std::optional<POINT> TakePending(UiAnimationScheduler& scheduler);
    void Cancel(UiAnimationScheduler& scheduler);
    [[nodiscard]] static bool IsReplayedButtonMessage(UINT message);
    void Forward(UiAnimationScheduler& scheduler, HWND overlay, POINT screenPoint);

private:
    void RestoreReplayRegion();

    std::optional<POINT> press_;
    std::optional<POINT> pending_;
    UiScheduleToken timer_ = 0;
    UiScheduleToken replayTimer_ = 0;
    HWND replayWindow_ = nullptr;
    HRGN originalRegion_ = nullptr;
};

} // namespace snowdesktop
