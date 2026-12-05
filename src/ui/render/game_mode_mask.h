#pragma once

#include <d2d1_1.h>
#include <wrl/client.h>

namespace snowdesktop
{
inline void DrawGameModeBarMask(ID2D1DeviceContext* context, RECT bounds, float radius,
    bool light, bool highContrast)
{
    if (!context || IsRectEmpty(&bounds)) return;
    constexpr float opacity = .28f;
    const auto systemColor = GetSysColor(COLOR_WINDOW);
    const auto color = highContrast
        ? D2D1::ColorF(GetRValue(systemColor) / 255.f,
            GetGValue(systemColor) / 255.f, GetBValue(systemColor) / 255.f, opacity)
        : D2D1::ColorF(light ? 0xf2f2f2 : 0x252525, opacity);
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(context->CreateSolidColorBrush(color, &brush))) return;
    const auto rect = D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
        static_cast<float>(bounds.right), static_cast<float>(bounds.bottom));
    if (radius > 0.f) context->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush.Get());
    else context->FillRectangle(rect, brush.Get());
}
}
