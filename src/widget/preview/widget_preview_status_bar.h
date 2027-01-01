#pragma once

#include "system/status_bar/status_bar_glyphs.h"
#include "system/status_bar/status_bar_view.h"

#include <algorithm>
#include <cmath>

namespace snowdesktop::widget_preview
{
// Two 28 DIP status cells, the bar's outer padding and a gap to the widget.
inline LONG StatusPreviewSideWidth(float scale)
{
    return static_cast<LONG>(std::ceil(76.f * scale));
}

// Reuse the status bar's font, icon metrics, colors and placement without
// reading the user's tray or reserving any part of the component's slot.
inline void DrawStatusNeighbours(ID2D1DeviceContext* context, IDWriteFactory* text,
    RECT bar, RECT slot, float scale, const PersonalizationSettings& appearance, bool merged)
{
    using namespace status_bar_glyphs;
    const LONG space = std::min(slot.left - bar.left, bar.right - slot.right);
    if (space < std::ceil(48.f * scale)) return;
    const bool pair = space >= StatusPreviewSideWidth(scale);
    std::vector<StatusBarItem> items;
    items.push_back({L"", StatusBarAction::SystemMenu, {}, {}, "menu", kMenu, {}, true});
    if (pair)
    {
        if (merged)
            items.push_back({L"", StatusBarAction::TaskView, {}, {}, "taskView", kTaskView, {}, true});
        else
            items.push_back({L"", StatusBarAction::QuickSearch, {}, {}, "quickSearch", kSearch, {}, true});
    }
    items.push_back({L"", StatusBarAction::ControlCenter, {}, {}, "controlCenter"});
    if (pair) items.back().controlGlyphs = {kWifi, kSpeaker, L""};
    else items.back().glyph = kControls;

    D2D1_MATRIX_3X2_F previous{};
    context->GetTransform(&previous);
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(bar.left), static_cast<float>(bar.top)));
    DrawStatusBarContent(context, text, items, bar.right - bar.left, bar.bottom - bar.top,
        scale, appearance, {}, {}, false, 0, merged);
    context->SetTransform(previous);
}
}
