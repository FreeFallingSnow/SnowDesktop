#pragma once

namespace snowdesktop::acrylic_opacity
{
inline constexpr unsigned kLightMenuPanelAlpha = 39;
inline constexpr unsigned kDarkMenuPanelAlpha = 44;

constexpr float CompensatePresetOpacity(float opacity, bool lightTheme)
{
    const float previousMenuAlpha = lightTheme ? 52.f : 58.f;
    const float menuAlpha = static_cast<float>(
        lightTheme ? kLightMenuPanelAlpha : kDarkMenuPanelAlpha);
    // Apply the same relative increase in backdrop transmission to surfaces
    // whose tint is drawn over plain blur, with their own starting opacity.
    const float transmissionScale = (255.f - menuAlpha) / (255.f - previousMenuAlpha);
    return 1.f - (1.f - opacity) * transmissionScale;
}
}
