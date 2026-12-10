#pragma once

#include "settings/animation_settings.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace snowdesktop::modern_menu
{
struct SubmenuEntranceSettings
{
    int effect = animation::submenu_effect::Off;
    double durationScale = 1.0;
};

inline SubmenuEntranceSettings ResolveSubmenuEntranceSettings(int preference,
    animation::SpeedScene scene) noexcept
{
    const int effect = animation::NormalizeSubmenuEffect(preference);
    if (effect == animation::submenu_effect::Off || !animation::RuntimeAnimationsEnabled())
        return {};
    return { effect, animation::RuntimeDurationScale(scene) };
}

// The displaced HWND keeps the final surface's top edge as its clip boundary.
// A supplied material region is consumed here or transferred to the HWND.
inline bool ApplySubmenuEntranceClip(HWND window, SIZE size, LONG inset, HRGN region = nullptr)
{
    if (inset > 0)
    {
        const HRGN viewport = CreateRectRgn(0, std::min(inset, size.cy), size.cx, size.cy);
        if (!viewport)
        {
            if (region) DeleteObject(region);
            return false;
        }
        if (region)
        {
            const int result = CombineRgn(region, region, viewport, RGN_AND);
            DeleteObject(viewport);
            if (result == ERROR)
            {
                DeleteObject(region);
                return false;
            }
        }
        else
            region = viewport;
    }
    if (SetWindowRgn(window, region, IsWindowVisible(window)))
        return true;
    if (region) DeleteObject(region);
    return false;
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
    void Start() noexcept { startedAt_ = GetTickCount64(); }

    double Remaining() const noexcept
    {
        if (!startedAt_) return 1.0;
        const double elapsed = static_cast<double>(GetTickCount64() - startedAt_);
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
    int effect_;
    double durationMs_;
    LONG distance_;
    LONG targetTop_ = 0;
    LONG startTop_ = 0;
    ULONGLONG startedAt_ = 0;
};
}
