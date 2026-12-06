#pragma once

#include <d2d1_1.h>
#include <wrl/client.h>

namespace snowdesktop
{
inline void DrawDockSeparator(ID2D1DeviceContext* context, float x, float y, bool vertical, bool light, float opacity)
{
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    context->CreateSolidColorBrush(light ? D2D1::ColorF(0, 0, 0, 0.18f * opacity) :
        D2D1::ColorF(1, 1, 1, 0.28f * opacity), &brush);
    if (!brush) return;
    const float dx = vertical ? 14.0f : 0.0f;
    const float dy = vertical ? 0.0f : 14.0f;
    context->DrawLine(D2D1::Point2F(x - dx, y - dy), D2D1::Point2F(x + dx, y + dy), brush.Get(), 1.0f);
}
}
