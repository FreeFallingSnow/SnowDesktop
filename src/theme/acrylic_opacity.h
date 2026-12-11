#pragma once

namespace snowdesktop::acrylic_opacity
{
inline constexpr unsigned kLightMenuPanelAlpha = 39;
inline constexpr unsigned kDarkMenuPanelAlpha = 44;

// In the light menu, the neutral WinUI luminosity blend leaves 15% of the
// grayscale backdrop contrast before the menu panel is composited over it.
// Use the equivalent single tint for presets drawn directly over plain blur.
inline constexpr float kLightPresetOpacity =
    1.f - (1.f - 0.85f) * (1.f - kLightMenuPanelAlpha / 255.f);

// The dark presets share the established global dark backdrop transmission.
inline constexpr float kDarkPresetOpacity =
    1.f - (1.f - 0.80f) * (255.f - kDarkMenuPanelAlpha) / (255.f - 58.f);
}
