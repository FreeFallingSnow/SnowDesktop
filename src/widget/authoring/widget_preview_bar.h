#pragma once

#include "common/constants.h"
#include "dock/dock_widget_regions.h"
#include "resources/resource.h"
#include "resources/module.h"
#include "system/panel/system_panel_placement.h"
#include "widget/preview/widget_preview_status_bar.h"

#include <d2d1_3.h>
#include <objidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>

namespace snowdesktop::widget_authoring
{
// The component owns only the slot. The host owns the island, neighbours
// and popup placement, all in the same physical pixel coordinate system.
struct PreviewBarScene
{
    int width = 0, height = 0;
    RECT frame{}, mainFrame{}, slot{}, popup{};
    RECT browser{}, folder{}, mail{};
};

inline PreviewBarScene LayoutPreviewBar(SIZE slot, SIZE popup, int margin,
    bool status, bool vertical, float scale, bool decoration, bool singleIsland)
{
    PreviewBarScene scene;
    const bool island = decoration && !status;
    const int spacing = kDockSpacing;
    const int cross = island ? DockWidgetPadding(spacing) : 0;
    const LONG ends = status && decoration ? std::max<LONG>(3 * margin, widget_preview::StatusPreviewSideWidth(scale))
        : island ? DockWidgetEndPadding(cross) : 0;
    const LONG thickness = vertical ? slot.cx : slot.cy;
    const LONG icon = std::max(1L, thickness + 2 * cross - 2 * spacing);
    const LONG islandGap = island && !singleIsland ? DockWidgetIslandGap(spacing) : 0;
    // Terminate the image inside the third icon, independent of padding.
    const LONG neighbours = island ? 2 * (spacing + icon) + spacing + (icon + 2) / 3 + islandGap : 0;
    const LONG insetX = vertical ? cross : ends;
    const LONG insetY = vertical ? ends : cross;
    const LONG frameWidth = slot.cx + 2 * insetX + (vertical ? 0 : neighbours);
    const LONG frameHeight = slot.cy + 2 * insetY + (vertical ? neighbours : 0);
    const bool hasPopup = popup.cx > 0 && popup.cy > 0;
    const LONG gap = hasPopup ? std::lround(kSystemPanelGap * scale) : 0;
    const LONG innerWidth = vertical ? frameWidth + gap + popup.cx : std::max(frameWidth, popup.cx);
    const LONG innerHeight = vertical ? std::max(frameHeight, popup.cy) : frameHeight + gap + popup.cy;
    const LONG top = status ? 0 : margin;
    scene.width = innerWidth + 2 * margin;
    scene.height = innerHeight + top + margin;
    if (island)
    {
        if (vertical) scene.height = std::max(frameHeight + margin, popup.cy + 2 * margin);
        else scene.width = std::max(frameWidth + margin, popup.cx + 2 * margin);
    }
    // Keep an unexpanded status strip flush with both edges as before.
    if (status && !hasPopup) scene.width = innerWidth;
    const LONG x = status ? 0 : island && !vertical ? scene.width - frameWidth : margin;
    const LONG y = island && vertical ? scene.height - frameHeight : top + (status ? 0 : popup.cy + gap);
    scene.frame = {x, y, status ? scene.width : x + frameWidth, y + frameHeight};
    const LONG slotX = status ? (scene.width - slot.cx) / 2 : x + insetX;
    const LONG slotY = y + insetY;
    scene.slot = {slotX, slotY, slotX + slot.cx, slotY + slot.cy};
    if (island)
    {
        const int widgetEnd = DockWidgetAxisEnd(scene.slot, vertical) + ends;
        const int mainStart = widgetEnd + islandGap;
        const int crop = vertical ? scene.height : scene.width;
        const int beyond = crop + (vertical ? frameWidth : frameHeight);
        const int start = DockWidgetAxisStart(scene.frame, vertical);
        scene.frame = DockWidgetAxisRect(scene.frame, vertical, start, singleIsland ? beyond : widgetEnd);
        if (!singleIsland)
            scene.mainFrame = DockWidgetAxisRect(scene.frame, vertical, mainStart, beyond);
        const LONG middle = (thickness + 2 * cross - icon) / 2;
        const LONG left = vertical ? x + middle : mainStart + spacing;
        const LONG upper = vertical ? mainStart + spacing : y + middle;
        scene.browser = {left, upper, left + icon, upper + icon};
        scene.folder = scene.browser;
        OffsetRect(&scene.folder, vertical ? 0 : icon + spacing, vertical ? icon + spacing : 0);
        scene.mail = scene.folder;
        OffsetRect(&scene.mail, vertical ? 0 : icon + spacing, vertical ? icon + spacing : 0);
    }
    if (hasPopup)
    {
        const auto edge = status ? DockPosition::Top : vertical ? DockPosition::Left : DockPosition::Bottom;
        const RECT work{margin, top, scene.width - margin, scene.height - margin};
        // Anchor along the item and clear the full thickness of its bar.
        RECT anchor = scene.slot;
        if (vertical) anchor.right = scene.frame.right;
        else if (!status) anchor.top = scene.frame.top;
        scene.popup = PlaceSystemPanel(anchor, popup, work, edge, scale, SystemPanelAlignment::IconCenter);
    }
    return scene;
}

// Use the application samples embedded in SnowDesktop. Never inspect
// installed apps, pinned items or the developer's live Dock.
inline bool DrawDockSampleIcon(ID2D1DeviceContext5* context, int id, RECT bounds)
{
    using Microsoft::WRL::ComPtr;
    const auto module = SnowDesktopResourceModule();
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    const auto size = resource ? SizeofResource(module, resource) : 0;
    const auto memory = resource ? LoadResource(module, resource) : nullptr;
    const auto bytes = memory ? LockResource(memory) : nullptr;
    ComPtr<IStream> stream;
    ULONG written = 0;
    if (!bytes || !size || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(stream->Write(bytes, size, &written)) || written != size ||
        FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) return false;
    const float side = static_cast<float>(bounds.right - bounds.left);
    ComPtr<ID2D1SvgDocument> svg;
    if (FAILED(context->CreateSvgDocument(stream.Get(), D2D1::SizeF(side, side), &svg))) return false;
    ComPtr<ID2D1SvgElement> root;
    svg->GetRoot(&root);
    const D2D1_SVG_LENGTH length{side, D2D1_SVG_LENGTH_UNITS_NUMBER};
    if (!root || FAILED(root->SetAttributeValue(L"width", length)) ||
        FAILED(root->SetAttributeValue(L"height", length))) return false;
    D2D1_MATRIX_3X2_F previous;
    context->GetTransform(&previous);
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(bounds.left), static_cast<float>(bounds.top)));
    context->DrawSvgDocument(svg.Get());
    context->SetTransform(previous);
    return true;
}

inline bool DrawDockNeighbours(ID2D1DeviceContext* context, const PreviewBarScene& scene)
{
    Microsoft::WRL::ComPtr<ID2D1DeviceContext5> svg;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&svg))) ||
        !DrawDockSampleIcon(svg.Get(), IDR_ICON_PREVIEW_BROWSER, scene.browser) ||
        !DrawDockSampleIcon(svg.Get(), IDR_ICON_PREVIEW_FOLDER, scene.folder) ||
        !DrawDockSampleIcon(svg.Get(), IDR_ICON_PREVIEW_MAIL, scene.mail)) return false;
    return true;
}
} // namespace snowdesktop::widget_authoring
