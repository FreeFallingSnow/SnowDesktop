#pragma once

#include "placement_preview.h"

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>

#include <algorithm>
#include <span>

namespace snowdesktop
{
inline constexpr D2D1_COLOR_F kBarWidgetPlacementStroke{0.39f, 0.66f, 1.f, 0.95f};
inline const D2D1_COLOR_F kBarWholeStackStroke = D2D1::ColorF(kWholeStackMoveColor, .98f);
inline constexpr float kBarWidgetPlacementFillOpacity = .08f;

struct BarWidgetDropGuide
{
    RECT bounds{};
    bool verticalLine = false;
    bool wholeStack = false;
};

inline void DrawBarWidgetDropGuides(ID2D1RenderTarget* context, std::span<const BarWidgetDropGuide> guides,
    UINT dpi, D2D1_COLOR_F color = kBarWidgetPlacementStroke,
    D2D1_COLOR_F stackColor = kBarWholeStackStroke)
{
    if (std::none_of(guides.begin(), guides.end(), [](const auto& guide) {
        return !IsRectEmpty(&guide.bounds);
    })) return;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dashed;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    context->GetFactory(&factory);
    const auto properties = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
        D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_ROUND, 10.f, D2D1_DASH_STYLE_DASH);
    if (!factory || FAILED(factory->CreateStrokeStyle(properties, nullptr, 0, &dashed)) ||
        FAILED(context->CreateSolidColorBrush(color, &brush))) return;
    const float scale = (dpi ? dpi : 96u) / 96.f;
    for (const auto& guide : guides)
    {
        const auto& bounds = guide.bounds;
        if (IsRectEmpty(&bounds)) continue;
        brush->SetColor(guide.wholeStack ? stackColor : color);
        const float left = static_cast<float>(bounds.left), top = static_cast<float>(bounds.top);
        const float right = static_cast<float>(bounds.right), bottom = static_cast<float>(bounds.bottom);
        const float width = static_cast<float>(bounds.right - bounds.left);
        const float height = static_cast<float>(bounds.bottom - bounds.top);
        const float inset = std::min(3.f * scale, std::min(width, height) * .25f);
        const float stroke = 1.5f * scale;
        if (guide.verticalLine)
        {
            const float x = left + width * .5f;
            context->DrawLine({x, top + inset}, {x, bottom - inset}, brush.Get(), stroke, dashed.Get());
        }
        else
        {
            const float radius = std::min(5.f * scale, std::min(width, height) * .25f);
            context->DrawRoundedRectangle(D2D1::RoundedRect({left + inset, top + inset,
                right - inset, bottom - inset}, radius, radius), brush.Get(), stroke, dashed.Get());
        }
    }
}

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
    D2D1_COLOR_F color, float fillOpacity)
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
    if (fillOpacity > 0.f)
    {
        brush->SetOpacity(fillOpacity);
        context->FillRoundedRectangle(rounded, brush.Get());
        brush->SetOpacity(1.f);
    }
    context->DrawRoundedRectangle(rounded, brush.Get(), stroke);
}

inline void DrawBarWidgetStackPlacementFrame(ID2D1RenderTarget* context, RECT bounds, UINT dpi)
{
    DrawBarWidgetPlacementFrame(context, bounds, dpi, kWidgetStackPlacementStroke,
        kWidgetStackPlacementFill.a / kWidgetStackPlacementStroke.a);
}
}
