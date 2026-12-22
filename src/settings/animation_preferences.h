#pragma once

#include <array>
#include <cstddef>

namespace snowdesktop::animation
{
inline constexpr int FollowSystem = 0;
inline constexpr int AlwaysOn = 1;
inline constexpr int Disabled = 2;
inline constexpr int DefaultMode = AlwaysOn;
inline constexpr int NoEffect = 0;
inline constexpr int Fade = 1;
inline constexpr int Scale = 2;
inline constexpr int BarSlide = 3;
inline constexpr int Roll = 1;

constexpr int NormalizeBarPopupEffect(int value) noexcept
{
    return value >= NoEffect && value <= BarSlide ? value : BarSlide;
}

enum class SpeedScene : std::size_t
{
    Popup,
    WindowTransition,
    ContextMenu,
    Count,
};

inline constexpr int InheritSpeed = -1;

struct SpeedOverrides
{
    int popup = InheritSpeed;
    int windowTransition = InheritSpeed;
    int contextMenu = InheritSpeed;

    bool operator==(const SpeedOverrides&) const = default;
};

inline constexpr std::array kSpeedOverrideMembers{
    &SpeedOverrides::popup, &SpeedOverrides::windowTransition, &SpeedOverrides::contextMenu,
};
inline constexpr std::array kSpeedOverrideNames{
    "popup", "windowTransition", "contextMenu",
};
static_assert(kSpeedOverrideMembers.size() == static_cast<std::size_t>(SpeedScene::Count) &&
    kSpeedOverrideNames.size() == kSpeedOverrideMembers.size());

constexpr int NormalizeSpeedOverride(int preset) noexcept
{
    return preset >= 0 && preset <= 5 ? preset : InheritSpeed;
}

namespace submenu_effect
{
inline constexpr int Off = 0;
inline constexpr int Slide = 1;
inline constexpr int Fade = 2;
}

constexpr int NormalizeSubmenuEffect(int value) noexcept
{
    return value >= submenu_effect::Off && value <= submenu_effect::Fade
        ? value : submenu_effect::Off;
}

int DefaultSubmenuEffectForCurrentWindows() noexcept;

constexpr int NormalizeWidgetHoverEffect(int value) noexcept
{
    return value == 1 ? 1 : NoEffect;
}

int NormalizeMode(int value) noexcept;
int NormalizePopupEffect(int value) noexcept;
int NormalizeSpeed(int value) noexcept;
int NormalizeFrameLimit(int value) noexcept;
int NormalizeHoverEffect(int value) noexcept;
float NormalizeHoverScale(float value) noexcept;
int NormalizeLaunchEffect(int value) noexcept;
int NormalizeWindowEffect(int value) noexcept;
bool ResolveEnabled(int mode, bool systemEnabled) noexcept;
double DurationScale(int speed) noexcept;
int ResolveFrameLimit(int requested, bool energySaverPreference,
    bool batteryPreference, bool systemEnergySaver, bool onBattery) noexcept;
}
