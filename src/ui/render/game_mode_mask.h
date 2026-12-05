#pragma once

#include "common/utils.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>

namespace snowdesktop
{
struct GameModeMaskLayout
{
    LONG titleTop = 0;
    LONG titleHeight = 0;
    LONG lineHeight = 0;
    RECT extremeButton{};
};

inline GameModeMaskLayout GetGameModeMaskLayout(RECT bounds, UINT dpi)
{
    const auto scale = static_cast<float>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI;
    const LONG titleHeight = static_cast<LONG>(36.f * scale);
    const LONG lineHeight = static_cast<LONG>(21.f * scale);
    const LONG buttonMargin = static_cast<LONG>(12.f * scale);
    const LONG buttonHeight = static_cast<LONG>(36.f * scale);
    const LONG totalHeight = titleHeight + lineHeight * 3 + buttonMargin + buttonHeight;
    const LONG titleTop = bounds.top + (bounds.bottom - bounds.top - totalHeight) / 2;
    const LONG buttonTop = titleTop + titleHeight + lineHeight * 3 + buttonMargin;
    const LONG availableWidth = std::max<LONG>(0, bounds.right - bounds.left);
    const LONG width = std::min(availableWidth, static_cast<LONG>(280.f * scale));
    const LONG left = bounds.left + (availableWidth - width) / 2;
    return {titleTop, titleHeight, lineHeight, {left, buttonTop, left + width, buttonTop + buttonHeight}};
}

inline void DrawGameModeIcon(ID2D1DeviceContext* context, IDWriteFactory* text,
    RECT bounds, float fontSize, const D2D1_COLOR_F& ink)
{
    if (!context || !text || IsRectEmpty(&bounds)) return;
    const auto rect = D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
        static_cast<float>(bounds.right), static_cast<float>(bounds.bottom));
    const float size = std::min({fontSize, (rect.right - rect.left) * .8f, rect.bottom - rect.top});
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
    format.Attach(CreateFluentTextFormat(text, size));
    if (!format) return;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(context->CreateSolidColorBrush(ink, &brush))) return;
    constexpr wchar_t icon[] = L"\uF451"; // Fluent System Icons Games 24 Regular
    context->DrawTextW(icon, 1, format.Get(), rect, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

inline void DrawGameModeBarMask(ID2D1DeviceContext* context, IDWriteFactory* text, RECT bounds,
    float radius, float scale, bool light, bool highContrast)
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

    const auto systemInk = GetSysColor(COLOR_WINDOWTEXT);
    const auto ink = highContrast ? D2D1::ColorF(GetRValue(systemInk) / 255.f,
        GetGValue(systemInk) / 255.f, GetBValue(systemInk) / 255.f) : D2D1::ColorF(light ? 0x202020 : 0xf4f4f4);
    DrawGameModeIcon(context, text, bounds, 22.f * scale, ink);
}
}
