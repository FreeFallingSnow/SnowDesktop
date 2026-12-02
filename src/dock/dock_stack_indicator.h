#pragma once

#include "dock/dock_layout_settings.h"
#include "dock/dock_widget_regions.h"

#include <d2d1_1.h>
#include <wrl/client.h>

namespace snowdesktop
{
namespace dock_stack_indicator
{
struct Metrics
{
    LONG gap;
    LONG padding;
    LONG dot;
};

inline Metrics ForDpi(UINT dpi) noexcept
{
    const auto scale = [dpi](int dip) -> LONG { return std::max(1, MulDiv(dip, static_cast<int>(dpi), 96)); };
    return {scale(2), scale(2), scale(6)};
}

constexpr bool IsVertical(DockPosition edge) noexcept
{
    return edge == DockPosition::Left || edge == DockPosition::Right;
}
}

inline int DockStackIndicatorProtrusion(UINT dpi) noexcept
{
    const auto metrics = dock_stack_indicator::ForDpi(dpi);
    return metrics.gap + metrics.dot + 2 * metrics.padding;
}

inline RECT ExpandDockStackIndicatorVisualBounds(RECT bar, DockPosition edge, UINT dpi) noexcept
{
    const LONG extension = DockStackIndicatorProtrusion(dpi);
    switch (edge)
    {
    case DockPosition::Top:    bar.bottom += extension; break;
    case DockPosition::Left:   bar.right += extension;  break;
    case DockPosition::Right:  bar.left -= extension;   break;
    case DockPosition::Bottom: bar.top -= extension;    break;
    }
    return bar;
}

inline DockStackIndicatorLayout LayoutDockStackIndicator(RECT visibleSlot, RECT bar,
    DockPosition edge, UINT dpi, DockStackIndicator stack) noexcept
{
    if (stack.count < 2 || IsRectEmpty(&visibleSlot) || IsRectEmpty(&bar)) return {};
    const auto metrics = dock_stack_indicator::ForDpi(dpi);
    const bool vertical = dock_stack_indicator::IsVertical(edge);
    const LONG length = DockWidgetAxisEnd(visibleSlot, vertical) - DockWidgetAxisStart(visibleSlot, vertical);
    const LONG pitch = metrics.dot + metrics.gap;
    const LONG fit = std::max(1L, (length - 2 * metrics.padding + metrics.gap) / pitch);

    const auto count = std::min(stack.count, static_cast<std::size_t>(fit));
    const auto active = std::min(stack.active, stack.count - 1);
    const auto first = std::min(active - std::min(active, count / 2), stack.count - count);
    const LONG thickness = metrics.dot + 2 * metrics.padding;
    const LONG width = std::max(thickness, static_cast<LONG>(count) * pitch - metrics.gap + 2 * metrics.padding);
    const LONG start = DockWidgetAxisStart(visibleSlot, vertical) + (length - width) / 2;
    RECT bounds = DockWidgetAxisRect(visibleSlot, vertical, start, start + width);
    switch (edge)
    {
    case DockPosition::Top:
        bounds.top = bar.bottom + metrics.gap;
        bounds.bottom = bounds.top + thickness;
        break;
    case DockPosition::Left:
        bounds.left = bar.right + metrics.gap;
        bounds.right = bounds.left + thickness;
        break;
    case DockPosition::Right:
        bounds.right = bar.left - metrics.gap;
        bounds.left = bounds.right - thickness;
        break;
    case DockPosition::Bottom:
        bounds.bottom = bar.top - metrics.gap;
        bounds.top = bounds.bottom - thickness;
        break;
    }
    return {bounds, count, active - first};
}

inline void DrawDockStackIndicator(ID2D1DeviceContext* context, DockStackIndicatorLayout layout,
    DockPosition edge, UINT dpi, bool darkInk)
{
    if (!context || !layout.count || IsRectEmpty(&layout.bounds)) return;
    const auto metrics = dock_stack_indicator::ForDpi(dpi);
    const bool vertical = dock_stack_indicator::IsVertical(edge);
    const auto& bounds = layout.bounds;
    const float corner = static_cast<float>(metrics.dot + 2 * metrics.padding) / 2.f;
    const auto rounded = D2D1::RoundedRect(D2D1::RectF(static_cast<float>(bounds.left),
        static_cast<float>(bounds.top), static_cast<float>(bounds.right), static_cast<float>(bounds.bottom)),
        corner, corner);
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const auto systemColor = [](int index) {
        const COLORREF color = GetSysColor(index);
        return D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f, GetBValue(color) / 255.f);
    };
    const D2D1_COLOR_F background = highContrast ? systemColor(COLOR_WINDOW) :
        (darkInk ? D2D1::ColorF(0xffffff, .86f) : D2D1::ColorF(0x202020, .83f));
    const D2D1_COLOR_F ink = highContrast ? systemColor(COLOR_WINDOWTEXT) :
        (darkInk ? D2D1::ColorF(0x202020) : D2D1::ColorF(0xffffff));
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(context->CreateSolidColorBrush(background, &brush))) return;
    context->FillRoundedRectangle(rounded, brush.Get());
    brush->SetColor(ink);
    if (highContrast) context->DrawRoundedRectangle(rounded, brush.Get(), 1.f);

    const float width = static_cast<float>(DockWidgetAxisEnd(bounds, vertical) - DockWidgetAxisStart(bounds, vertical));
    const float radius = std::min(static_cast<float>(metrics.dot) * .32f, width * .38f);
    const float cross = vertical ? static_cast<float>(bounds.left + bounds.right) / 2.f :
        static_cast<float>(bounds.top + bounds.bottom) / 2.f;
    const float axis = static_cast<float>(DockWidgetAxisStart(bounds, vertical)) +
        (layout.count == 1 ? width / 2.f : static_cast<float>(metrics.padding) + static_cast<float>(metrics.dot) / 2.f);
    for (std::size_t i = 0; i < layout.count; ++i)
    {
        const float center = axis + static_cast<float>(i) * static_cast<float>(metrics.dot + metrics.gap);
        const auto dot = D2D1::Ellipse(vertical ? D2D1::Point2F(cross, center) : D2D1::Point2F(center, cross),
            radius, radius);
        const bool active = i == layout.active;
        brush->SetOpacity(highContrast || active ? 1.f : .65f);
        if (active) context->FillEllipse(dot, brush.Get());
        else context->DrawEllipse(dot, brush.Get(), std::max(1.f, radius * .45f));
    }
}
}
