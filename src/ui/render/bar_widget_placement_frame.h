#pragma once

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>

#include <algorithm>

namespace snowdesktop
{
inline constexpr D2D1_COLOR_F kBarWidgetPlacementStroke{0.39f, 0.66f, 1.f, 0.95f};

// Keep the complete frame in its lane, including when the insertion boundary
// is at a scroll edge or the incoming card is wider than the whole viewport.
inline RECT BarWidgetPlacementFrame(RECT viewport, bool vertical,
    LONG boundary, LONG itemExtent, bool emptyLane)
{
    if (IsRectEmpty(&viewport)) return {};
    auto& begin = vertical ? viewport.top : viewport.left;
    auto& end = vertical ? viewport.bottom : viewport.right;
    const LONG length = std::clamp(itemExtent, 1L, end - begin);
    const LONG start = std::clamp(boundary - (emptyLane ? length / 2 : 0L),
        begin, end - length);
    begin = start;
    end = start + length;
    return viewport;
}

inline void DrawBarWidgetPlacementFrame(ID2D1RenderTarget* context, RECT bounds, UINT dpi,
    D2D1_COLOR_F color = kBarWidgetPlacementStroke, bool fill = false)
{
    if (!context || IsRectEmpty(&bounds)) return;
    const float width = static_cast<float>(bounds.right - bounds.left);
    const float height = static_cast<float>(bounds.bottom - bounds.top);
    const float extent = std::min(width, height);
    if (extent <= 2.f) return;
    const float scale = static_cast<float>(dpi ? dpi : 96u) / 96.f;
    const float stroke = std::min(1.5f * scale, extent * .2f);
    const float inset = std::min(2.f * scale, extent * .2f) + stroke / 2.f;
    const float radius = std::min(5.f * scale, extent / 2.f - inset);
    const auto rect = D2D1::RectF(static_cast<float>(bounds.left) + inset,
        static_cast<float>(bounds.top) + inset, static_cast<float>(bounds.right) - inset,
        static_cast<float>(bounds.bottom) - inset);
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(context->CreateSolidColorBrush(color, &brush))) return;
    const auto rounded = D2D1::RoundedRect(rect, radius, radius);
    if (fill)
    {
        brush->SetOpacity(0.08f);
        context->FillRoundedRectangle(rounded, brush.Get());
        brush->SetOpacity(1.f);
    }
    context->DrawRoundedRectangle(rounded, brush.Get(), stroke);
}
}
