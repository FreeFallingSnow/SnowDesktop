#pragma once

#include <d2d1_1.h>
#include <cmath>

namespace snowdesktop::tray_icon_sampling
{
inline float SidePixels(float scale)
{
    return std::round(18.f * scale);
}

// Compare physical pixel extents, independent of the panel's DIP transform.
inline D2D1_INTERPOLATION_MODE Mode(UINT32 width, UINT32 height, float targetWidth, float targetHeight)
{
    const auto sourceWidth = static_cast<float>(width);
    const auto sourceHeight = static_cast<float>(height);
    if (targetWidth == sourceWidth && targetHeight == sourceHeight)
        return D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;
    if (targetWidth < sourceWidth || targetHeight < sourceHeight)
        return D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
    return D2D1_INTERPOLATION_MODE_CUBIC;
}
}
