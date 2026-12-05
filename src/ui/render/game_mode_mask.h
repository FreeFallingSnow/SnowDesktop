#pragma once

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>

namespace snowdesktop
{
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

    const float size = std::min({18.f * scale, (rect.right - rect.left) * .8f,
        (rect.bottom - rect.top) * .8f});
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
    if (!text || FAILED(text->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format))) return;
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    const auto ink = GetSysColor(COLOR_WINDOWTEXT);
    brush->SetColor(highContrast ? D2D1::ColorF(GetRValue(ink) / 255.f,
        GetGValue(ink) / 255.f, GetBValue(ink) / 255.f) : D2D1::ColorF(light ? 0x202020 : 0xf4f4f4));
    constexpr wchar_t controller[] = L"\U0001F3AE";
    context->DrawTextW(controller, static_cast<UINT32>(ARRAYSIZE(controller) - 1), format.Get(), rect, brush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
}
