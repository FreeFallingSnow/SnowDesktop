#pragma once

#include <d2d1.h>
#include <dwrite.h>

namespace snowdesktop
{
namespace color_text_detail
{
template <typename Bounds, typename Draw>
void DrawWithOpacity(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
    Bounds bounds, Draw draw)
{
    const auto color = brush->GetColor();
    const auto brushOpacity = brush->GetOpacity();
    const auto opacity = color.a * brushOpacity;
    if (opacity <= 0.0f) return;
    if (opacity >= 1.0f)
    {
        draw();
        return;
    }

    // Palette glyphs ignore the fill brush's alpha and opacity. Apply them
    // to the whole text layer, including the ordinary glyphs drawn with the brush.
    target->PushLayer(D2D1::LayerParameters(bounds(), nullptr,
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), opacity), nullptr);
    auto opaque = color;
    opaque.a = 1.0f;
    brush->SetColor(opaque);
    brush->SetOpacity(1.0f);
    draw();
    brush->SetColor(color);
    brush->SetOpacity(brushOpacity);
    target->PopLayer();
}
}

inline void DrawColorTextLayout(ID2D1RenderTarget* target, D2D1_POINT_2F origin,
    IDWriteTextLayout* layout, ID2D1SolidColorBrush* brush,
    D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_NONE)
{
    color_text_detail::DrawWithOpacity(target, brush, [&] {
        DWRITE_OVERHANG_METRICS ink{};
        if (FAILED(layout->GetOverhangMetrics(&ink))) return D2D1::InfiniteRect();
        // Allow for grid fitting and antialiasing outside the measured ink.
        constexpr float padding = 2.0f;
        return D2D1::RectF(origin.x - ink.left - padding, origin.y - ink.top - padding,
            origin.x + layout->GetMaxWidth() + ink.right + padding,
            origin.y + layout->GetMaxHeight() + ink.bottom + padding);
    }, [&] {
        target->DrawTextLayout(origin, layout, brush, options | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    });
}

inline void DrawColorText(ID2D1RenderTarget* target, const wchar_t* text, UINT32 length,
    IDWriteTextFormat* format, const D2D1_RECT_F& rect, ID2D1SolidColorBrush* brush,
    D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_NONE)
{
    color_text_detail::DrawWithOpacity(target, brush, [&] {
        return (options & D2D1_DRAW_TEXT_OPTIONS_CLIP) != 0 ? rect : D2D1::InfiniteRect();
    }, [&] {
        target->DrawTextW(text, length, format, rect, brush, options | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    });
}
}
