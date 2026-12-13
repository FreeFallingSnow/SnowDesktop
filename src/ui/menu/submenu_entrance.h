#pragma once

#include "settings/animation_settings.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

namespace snowdesktop::modern_menu
{
struct SubmenuEntranceSettings
{
    int effect = animation::submenu_effect::Off;
    double durationScale = 1.0;
};

inline SubmenuEntranceSettings ResolveSubmenuEntranceSettings(int preference) noexcept
{
    const int effect = animation::NormalizeSubmenuEffect(preference);
    if (effect == animation::submenu_effect::Off || !animation::RuntimeAnimationsEnabled())
        return {};
    return { effect, animation::RuntimeDurationScale(animation::SpeedScene::ContextMenu) };
}

struct SubmenuViewport
{
    POINT position;
    SIZE size;
    LONG sourceTop;
};

inline SubmenuViewport ResolveSubmenuViewport(POINT origin, SIZE size, LONG inset) noexcept
{
    // Acrylic follows the HWND bounds. Put the clip into those bounds and
    // reuse the part of the full-sized scene beginning at sourceTop.
    origin.y += inset;
    return {origin, {size.cx, std::max(1L, size.cy - inset)},
        std::min(inset, std::max(0L, size.cy - 1))};
}

class SubmenuEntrance
{
public:
    SubmenuEntrance(SubmenuEntranceSettings settings, UINT dpi) noexcept
        : effect_(settings.effect),
          durationMs_((effect_ == animation::submenu_effect::Slide ? 250.0 : 167.0) *
              settings.durationScale),
          distance_(MulDiv(64, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI))
    {
    }

    void SetTop(LONG top, LONG panelHeight) noexcept
    {
        targetTop_ = top;
        startTop_ = effect_ == animation::submenu_effect::Slide
            ? top - std::min(panelHeight, distance_) : top;
    }

    bool Enabled() const noexcept { return Fades() || startTop_ < targetTop_; }
    bool Fades() const noexcept { return effect_ == animation::submenu_effect::Fade; }
    void Start() noexcept { startedAt_ = Clock::now(); }

    double Remaining() const noexcept
    {
        if (!startedAt_) return 1.0;
        const double elapsed = std::chrono::duration<double, std::milli>(
            Clock::now() - *startedAt_).count();
        const double remaining = 1.0 - std::min(1.0, elapsed / durationMs_);
        return remaining * remaining * remaining;
    }

    LONG Top(double remaining) const noexcept
    {
        return std::lround(std::lerp(static_cast<double>(targetTop_),
            static_cast<double>(startTop_), remaining));
    }

    static BYTE LayeredAlpha(double remaining) noexcept
    {
        // A zero-alpha layered HWND passes hit tests through to the owner.
        return static_cast<BYTE>(std::max(1L, std::lround((1.0 - remaining) * 255.0)));
    }

private:
    using Clock = std::chrono::steady_clock;

    int effect_;
    double durationMs_;
    LONG distance_;
    LONG targetTop_ = 0;
    LONG startTop_ = 0;
    std::optional<Clock::time_point> startedAt_;
};
}
