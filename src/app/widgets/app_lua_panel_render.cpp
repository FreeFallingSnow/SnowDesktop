#include "app/app.h"
#include "widget/runtime/widget_engine.h"
#include "widget/view/widget_clip_geometry.h"
#include "layout/popup_round_geometry.h"
#include "common/utils.h"
#include "app/navigation/quick_navigation_theme.h"
#include "app/popup/popup_opacity_scope.h"
#include "app/popup/popup_resize_transition.h"
#include "settings/animation_settings.h"
#include "system/panel/system_panel_placement.h"

// Lua-widget panel layout and rendering.

RECT DesktopApp::GetLuaWidgetPanelLayoutRect() const
{
    if (luaWidgetPanelRequest_.widgetId.empty())
        return {};
    // The anchor belongs to the rendered opener, including a Lua stack's
    // visible frame. The member's stored grid page can be on another display.
    RECT work{};
    for (const auto& page : gridPages_)
    {
        if (PtInRect(&page.bounds, luaWidgetPanelAnchorPoint_))
        {
            work = page.workArea;
            break;
        }
    }
    if (IsRectEmpty(&work))
    {
        const POINT screenAnchor{
            luaWidgetPanelAnchorPoint_.x + virtualLeft_,
            luaWidgetPanelAnchorPoint_.y + virtualTop_,
        };
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromPoint(screenAnchor, MONITOR_DEFAULTTONEAREST), &monitor))
        {
            work = monitor.rcWork;
            OffsetRect(&work, -virtualLeft_, -virtualTop_);
        }
        else if (const auto* page = GetFirstPageGridPage())
            work = page->workArea;
    }
    if (IsRectEmpty(&work))
        return {};

    const int workWidth = work.right - work.left;
    const int workHeight = work.bottom - work.top;
    if (luaWidgetPanelRequest_.barPopupEdge && luaWidgetPanelRequest_.hasAnchor)
    {
        using namespace snowdesktop;
        const auto edge = *luaWidgetPanelRequest_.barPopupEdge;
        const RECT anchor = luaWidgetPanelRequest_.anchorRect;
        const float scale = luaWidgetPanelRequest_.LayoutScale();
        const LONG availableDepth = std::max(1L, SystemPanelAvailableDepth(anchor, work, edge) -
            std::lround(kSystemPanelGap * scale));
        const bool verticalDock = edge == DockPosition::Left || edge == DockPosition::Right;
        const LONG maximumWidth = verticalDock ? availableDepth : workWidth;
        const LONG maximumHeight = verticalDock ? workHeight : availableDepth;
        const LONG width = luaWidgetPanelRequest_.LayoutPixels(luaWidgetPanelRequest_.width);
        const LONG height = luaWidgetPanelRequest_.LayoutPixels(luaWidgetPanelRequest_.height);
        return PlaceSystemPanel(anchor, {
            std::clamp(width, 1L, maximumWidth), std::clamp(height, 1L, maximumHeight)},
            work, edge, scale, SystemPanelAlignment::IconCenter);
    }
    const int marginX = std::min(12, (workWidth - 1) / 2);
    const int marginY = std::min(12, (workHeight - 1) / 2);
    const int availableWidth = workWidth - 2 * marginX;
    const int availableHeight = workHeight - 2 * marginY;
    const bool popover =
        luaWidgetPanelRequest_.surface == "popover";
    const int width = std::clamp(
        luaWidgetPanelRequest_.width,
        std::min(popover ? 200 : 320, availableWidth),
        availableWidth);
    const int height = std::clamp(
        luaWidgetPanelRequest_.height,
        std::min(popover ? 120 : 280, availableHeight),
        availableHeight);
    if (luaWidgetPanelRequest_.surface == "dialog")
    {
        const int left = work.left +
            (workWidth - width) / 2;
        const int top = work.top +
            (workHeight - height) / 2;
        return MakeRect(
            left, top, left + width, top + height);
    }
    if (popover && luaWidgetPanelRequest_.hasAnchor)
    {
        constexpr int gap = 8;
        const RECT anchor = luaWidgetPanelRequest_.anchorRect;
        std::string placement = luaWidgetPanelRequest_.placement;
        if (placement == "auto")
        {
            if (work.bottom - anchor.bottom >= height + gap)
                placement = "bottomStart";
            else if (anchor.top - work.top >= height + gap)
                placement = "topStart";
            else if (work.right - anchor.right >= width + gap)
                placement = "right";
            else if (anchor.left - work.left >= width + gap)
                placement = "left";
            else
                placement = "bottomStart";
        }
        else if (placement.starts_with("bottom") &&
            work.bottom - anchor.bottom < height + gap &&
            anchor.top - work.top >= height + gap)
        {
            placement.replace(0, 6, "top");
        }
        else if (placement.starts_with("top") &&
            anchor.top - work.top < height + gap &&
            work.bottom - anchor.bottom >= height + gap)
        {
            placement.replace(0, 3, "bottom");
        }
        else if (placement == "right" &&
            work.right - anchor.right < width + gap &&
            anchor.left - work.left >= width + gap)
        {
            placement = "left";
        }
        else if (placement == "left" &&
            anchor.left - work.left < width + gap &&
            work.right - anchor.right >= width + gap)
        {
            placement = "right";
        }
        int left = anchor.left;
        int top = anchor.bottom + gap;
        if (placement == "top" || placement == "bottom")
            left = (anchor.left + anchor.right - width) / 2;
        else if (placement == "topEnd" ||
            placement == "bottomEnd")
            left = anchor.right - width;
        else if (placement == "left")
        {
            left = anchor.left - width - gap;
            top = (anchor.top + anchor.bottom - height) / 2;
        }
        else if (placement == "right")
        {
            left = anchor.right + gap;
            top = (anchor.top + anchor.bottom - height) / 2;
        }
        if (placement == "top" || placement == "topStart" ||
            placement == "topEnd")
            top = anchor.top - height - gap;
        left = std::clamp(left,
            static_cast<int>(work.left + marginX),
            static_cast<int>(work.right - width - marginX));
        top = std::clamp(top,
            static_cast<int>(work.top + marginY),
            static_cast<int>(work.bottom - height - marginY));
        return MakeRect(
            left, top, left + width, top + height);
    }
    int left =
        luaWidgetPanelAnchorPoint_.x + 12;
    int top =
        luaWidgetPanelAnchorPoint_.y + 12;
    if (!IsRectEmpty(&luaWidgetPanelResizeOrigin_))
    {
        const RECT& origin = luaWidgetPanelResizeOrigin_;
        // Keep the edge facing the original opener fixed through resizes.
        left = origin.right <= luaWidgetPanelAnchorPoint_.x ? origin.right - width : origin.left;
        top = origin.bottom <= luaWidgetPanelAnchorPoint_.y ? origin.bottom - height : origin.top;
    }
    else
    {
        if (left + width > work.right - marginX)
            left = luaWidgetPanelAnchorPoint_.x - width - 12;
        if (top + height > work.bottom - marginY)
            top = luaWidgetPanelAnchorPoint_.y - height - 12;
    }
    left = std::clamp(
        left,
        static_cast<int>(work.left + marginX),
        static_cast<int>(work.right - width - marginX));
    top = std::clamp(
        top,
        static_cast<int>(work.top + marginY),
        static_cast<int>(work.bottom - height - marginY));
    return MakeRect(
        left, top, left + width, top + height);
}

RECT DesktopApp::GetLuaWidgetPanelRect() const
{
    const RECT layout = GetLuaWidgetPanelLayoutRect();
    return luaWidgetPanelResize_ ? luaWidgetPanelResize_->Panel(layout) : layout;
}

bool DesktopApp::LuaWidgetPanelContains(const RECT& panel, POINT point) const
{
    if (!PtInRect(&panel, point)) return false;
    const auto radius = static_cast<float>(luaWidgetPanelRequest_.CornerRadius(panel));
    return snowdesktop::popup_round_geometry::Contains(
        snowdesktop::popup_round_geometry::Resolve(panel, radius),
        D2D1::Point2F(static_cast<float>(point.x) + .5f, static_cast<float>(point.y) + .5f));
}

bool DesktopApp::IsPointOccludedByLuaWidgetPanel(POINT point) const
{
    if (luaWidgetPanelRequest_.widgetId.empty() || luaWidgetPanelAnimation_.IsHidden())
        return false;
    if (luaWidgetPanelRequest_.modal) return true;
    const RECT panel = GetLuaWidgetPanelVisualRect();
    return LuaWidgetPanelContains(panel, point);
}

RECT DesktopApp::GetLuaWidgetPanelReservedRect() const
{
    const RECT layout = GetLuaWidgetPanelLayoutRect();
    return GetLuaWidgetPanelSlideViewport(
        luaWidgetPanelResize_ ? luaWidgetPanelResize_->ReservedPanel(layout) : layout);
}

POINT DesktopApp::GetLuaWidgetPanelAnimationAnchor(const RECT& panel) const
{
    if (luaWidgetPanelRequest_.surface == "dialog")
        return { (panel.left + panel.right) / 2, (panel.top + panel.bottom) / 2 };
    return { std::clamp(luaWidgetPanelAnchorPoint_.x, panel.left, panel.right),
        std::clamp(luaWidgetPanelAnchorPoint_.y, panel.top, panel.bottom) };
}

RECT DesktopApp::GetLuaWidgetPanelSlideViewport(RECT panel) const
{
    if (!luaWidgetPanelRequest_.barPopupEdge || IsRectEmpty(&panel)) return panel;
    const auto& anchor = luaWidgetPanelRequest_.anchorRect;
    switch (*luaWidgetPanelRequest_.barPopupEdge)
    {
    case DockPosition::Bottom: panel.bottom = std::max(panel.bottom, anchor.top); break;
    case DockPosition::Left: panel.left = std::min(panel.left, anchor.right); break;
    case DockPosition::Right: panel.right = std::max(panel.right, anchor.left); break;
    default: panel.top = std::min(panel.top, anchor.bottom); break;
    }
    return panel;
}

POINT DesktopApp::GetLuaWidgetPanelSlideTravel(const RECT& panel) const
{
    if (!luaWidgetPanelRequest_.barPopupEdge) return {};
    const RECT viewport = GetLuaWidgetPanelSlideViewport(panel);
    switch (*luaWidgetPanelRequest_.barPopupEdge)
    {
    case DockPosition::Bottom: return {0, viewport.bottom - panel.top};
    case DockPosition::Left: return {viewport.left - panel.right, 0};
    case DockPosition::Right: return {viewport.right - panel.left, 0};
    default: return {0, viewport.top - panel.bottom};
    }
}

POINT DesktopApp::GetLuaWidgetPanelSlideOffset(const RECT& panel) const
{
    if (!luaWidgetPanelRequest_.barPopupEdge || !luaWidgetPanelAnimation_.IsAnimating() ||
        snowdesktop::animation::RuntimeBarPopupEffect() != snowdesktop::animation::BarSlide)
        return {};
    const float progress = luaWidgetPanelAnimationCompositorDriven_
        ? luaWidgetPanelAnimation_.SpringPositionAt(static_cast<std::uint64_t>(
            snowdesktop::UiAnimationScheduler::MonotonicMilliseconds()))
        : luaWidgetPanelAnimation_.GetVisual().scale;
    const float remaining = 1.f - std::clamp(progress, 0.f, 1.f);
    const auto travel = GetLuaWidgetPanelSlideTravel(panel);
    return {std::lround(remaining * static_cast<float>(travel.x)),
        std::lround(remaining * static_cast<float>(travel.y))};
}

RECT DesktopApp::GetLuaWidgetPanelVisualRect() const
{
    const RECT panel = GetLuaWidgetPanelRect();
    const POINT offset = GetLuaWidgetPanelSlideOffset(panel);
    if (!offset.x && !offset.y) return panel;
    RECT translated = panel;
    OffsetRect(&translated, offset.x, offset.y);
    const RECT viewport = GetLuaWidgetPanelSlideViewport(panel);
    RECT visible{};
    IntersectRect(&visible, &viewport, &translated);
    return visible;
}

RECT DesktopApp::GetLuaWidgetPanelContentRect() const
{
    const RECT panel = GetLuaWidgetPanelRect();
    if (IsRectEmptyRect(panel))
        return {};
    const bool showHeader = luaWidgetPanelRequest_.showHeader;
    const bool compact = luaWidgetPanelRequest_.surface == "popover" || !showHeader;
    const int defaultSide = compact ? 14 : 18;
    const LONG horizontalSpace = panel.right - panel.left - 1;
    const LONG verticalSpace = panel.bottom - panel.top - 1;
    const auto& padding = luaWidgetPanelRequest_.padding;
    const auto pixels = [this](int value) { return luaWidgetPanelRequest_.LayoutPixels(value); };
    const LONG header = std::min<LONG>(showHeader ? pixels(50) : 0, verticalSpace);
    const LONG left = std::min<LONG>(pixels(padding.left.value_or(defaultSide)), horizontalSpace);
    const LONG right = std::min<LONG>(pixels(padding.right.value_or(defaultSide)), horizontalSpace - left);
    const LONG top = header + std::min<LONG>(pixels(padding.top.value_or(showHeader ? 6 : 14)), verticalSpace - header);
    const LONG bottom = std::min<LONG>(pixels(padding.bottom.value_or(defaultSide)), verticalSpace - top);
    return MakeRect(
        panel.left + left, panel.top + top, panel.right - right, panel.bottom - bottom);
}

RECT DesktopApp::GetLuaWidgetPanelCloseRect() const
{
    const RECT panel = GetLuaWidgetPanelRect();
    if (IsRectEmptyRect(panel))
        return {};
    if (!luaWidgetPanelRequest_.showHeader)
        return {};
    const auto pixels = [this](int value) { return luaWidgetPanelRequest_.LayoutPixels(value); };
    const auto radius = static_cast<float>(luaWidgetPanelRequest_.CornerRadius(panel));
    const snowdesktop::smooth_corners::Corner corner(radius,
        static_cast<float>(std::min(panel.right - panel.left, panel.bottom - panel.top)) * .5f);
    const LONG inset = std::max<LONG>(pixels(14),
        static_cast<LONG>(std::ceil(corner.Inset(static_cast<float>(pixels(12))))));
    return MakeRect(panel.right - inset - pixels(36), panel.top + pixels(12),
        panel.right - inset, panel.top + pixels(48));
}

void DesktopApp::ResetLuaWidgetPanelAnimationCache()
{
    if (luaWidgetPanelAnimationCompletionToken_)
    {
        uiAnimationScheduler_.Cancel(
            luaWidgetPanelAnimationCompletionToken_);
    }
    luaWidgetPanelAnimationCompletionToken_ = 0;
    luaWidgetPanelAnimationCompositorDriven_ = false;
    if (luaWidgetPanelRequest_.barPopupEdge)
        collectionPopupBackdropCompositor_.StopPopupSlide(
            reinterpret_cast<std::uintptr_t>(&luaWidgetPanelAnimationOverlay_),
            reinterpret_cast<std::uintptr_t>(&luaWidgetPanelAnimation_));
    ResetCompositionAnimationOverlay(
        luaWidgetPanelAnimationOverlay_);
    luaWidgetPanelAnimationRenderCache_.Invalidate();
    luaWidgetPanelAnimationCacheRect_ = {};
}

void DesktopApp::PrepareLuaWidgetPanelAnimationCache()
{
    ResetLuaWidgetPanelAnimationCache();
    if (!d2dDevice_ ||
        luaWidgetPanelRequest_.widgetId.empty())
        return;

    luaWidgetPanelAnimationCacheRect_ =
        GetLuaWidgetPanelRect();
    InflateRect(&luaWidgetPanelAnimationCacheRect_, 4, 4);
    const UINT width = static_cast<UINT>(std::max<LONG>(
        1,
        luaWidgetPanelAnimationCacheRect_.right -
            luaWidgetPanelAnimationCacheRect_.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(
        1,
        luaWidgetPanelAnimationCacheRect_.bottom -
            luaWidgetPanelAnimationCacheRect_.top));

    const bool ready =
        luaWidgetPanelAnimationRenderCache_.Ensure(
            d2dDevice_.Get(), D2D1::SizeU(width, height), 1,
            [&](ID2D1DeviceContext* cacheContext) {
                cacheContext->SetTransform(
                    D2D1::Matrix3x2F::Translation(
                        static_cast<float>(
                            -luaWidgetPanelAnimationCacheRect_.left),
                        static_cast<float>(
                            -luaWidgetPanelAnimationCacheRect_.top)));
                DrawLuaWidgetPanel(cacheContext, false);
            });
    if (!ready)
        luaWidgetPanelAnimationCacheRect_ = {};
    else
    {
        (void)PrepareCompositionAnimationOverlay(
            luaWidgetPanelAnimationOverlay_,
            luaWidgetPanelAnimationRenderCache_,
            luaWidgetPanelAnimationCacheRect_,
            UiCompositionAnimationHost::FloatingPopup);
    }
    drawing_.Reset();
}

void DesktopApp::DrawLuaWidgetPanel(
    ID2D1DeviceContext* ctx,
    bool applyAnimation)
{
    if (!ctx || !widgetEngine_ ||
        luaWidgetPanelRequest_.widgetId.empty())
        return;
    luaWidgetPanelRect_ = GetLuaWidgetPanelRect();
    const RECT content =
        GetLuaWidgetPanelContentRect();
    if (IsRectEmptyRect(luaWidgetPanelRect_) ||
        IsRectEmptyRect(content))
        return;

    const auto animation =
        luaWidgetPanelAnimation_.GetVisual();
    if (applyAnimation && !animation.visible)
        return;
    if (applyAnimation &&
        luaWidgetPanelAnimationOverlay_.active)
        return;
    D2D1_MATRIX_3X2_F previousTransform{};
    PopupOpacityScope opacity(ctx, applyAnimation, animation.opacity);
    const bool animationApplied = applyAnimation && (luaWidgetPanelRequest_.barPopupEdge
        ? luaWidgetPanelAnimation_.IsAnimating() : animation.progress < 1.0f);
    const bool animatedSlide = animationApplied && luaWidgetPanelRequest_.barPopupEdge &&
        snowdesktop::animation::RuntimeBarPopupEffect() == snowdesktop::animation::BarSlide;
    if (animationApplied)
    {
        ctx->GetTransform(&previousTransform);
        if (animatedSlide)
        {
            const POINT offset = GetLuaWidgetPanelSlideOffset(luaWidgetPanelRect_);
            ctx->PushAxisAlignedClip(ToD2DRect(GetLuaWidgetPanelSlideViewport(luaWidgetPanelRect_)),
                D2D1_ANTIALIAS_MODE_ALIASED);
            ctx->SetTransform(D2D1::Matrix3x2F::Translation(
                static_cast<float>(offset.x), static_cast<float>(offset.y)) * previousTransform);
        }
        else
        {
            const POINT anchor = GetLuaWidgetPanelAnimationAnchor(luaWidgetPanelRect_);
            const auto origin = D2D1::Point2F(
                static_cast<float>(anchor.x), static_cast<float>(anchor.y));
            ctx->SetTransform(D2D1::Matrix3x2F::Scale(
                animation.scale, animation.scale, origin) * previousTransform);
        }
        if (!IsRectEmptyRect(
                luaWidgetPanelAnimationCacheRect_) &&
            luaWidgetPanelAnimationRenderCache_.DrawAt(
                ctx,
                D2D1::Point2F(
                    static_cast<float>(
                        luaWidgetPanelAnimationCacheRect_.left),
                    static_cast<float>(
                        luaWidgetPanelAnimationCacheRect_.top)),
                D2D1_INTERPOLATION_MODE_LINEAR))
        {
            ctx->SetTransform(previousTransform);
            if (animatedSlide) ctx->PopAxisAlignedClip();
            return;
        }
    }

    const auto& appearance = GetLuaWidgetPanelAppearance();
    const auto foreground = (appearance.contentTheme == 1 ? kQuickNavLight : kQuickNavDark).popupTitle;
    const float scale = luaWidgetPanelRequest_.LayoutScale();
    const auto pixels = [this](int value) { return luaWidgetPanelRequest_.LayoutPixels(value); };
    const auto radius = static_cast<float>(luaWidgetPanelRequest_.CornerRadius(luaWidgetPanelRect_));
    DrawWidgetPanelBackground(ctx, luaWidgetPanelRect_, radius,
        D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB,
            std::clamp(appearance.widgetAlpha, 0.0f, 1.0f)),
        D2D1::ColorF(appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB,
            std::clamp(appearance.widgetBorderAlpha, 0.0f, 1.0f)),
        false, std::clamp(appearance.widgetBorderWidth,
            kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth),
        &appearance, false);

    if (luaWidgetPanelRequest_.showHeader)
    {
        const RECT closeRect = GetLuaWidgetPanelCloseRect();
        const LONG inset = luaWidgetPanelRect_.right - closeRect.right;
        RECT titleRect = MakeRect(
            luaWidgetPanelRect_.left + inset + pixels(8),
            luaWidgetPanelRect_.top + pixels(13),
            closeRect.left - pixels(8),
            luaWidgetPanelRect_.top + pixels(49));
        auto* titleFormat = luaWidgetPanelRequest_.barPopupEdge
            ? GetCollectionPopupTextFormat(scale, true) : itemTitleRenderer_.GridFormat();
        if (!IsRectEmpty(&titleRect))
        {
            DrawD2DTextEllipsis(
                ctx, luaWidgetPanelRequest_.title,
                titleRect, titleFormat,
                foreground,
                DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        const bool closeHovered =
            PtInRect(&closeRect, lastMousePoint_) != FALSE;
        if (closeHovered)
        {
            DrawD2DRoundedRectangle(
                ctx, closeRect, 9.0f * scale,
                D2D1::ColorF(
                    foreground.r, foreground.g,
                    foreground.b, 0.12f),
                D2D1::ColorF(
                    foreground.r, foreground.g,
                    foreground.b, 0.0f),
                0.0f);
        }
        auto* closeFormat = luaWidgetPanelRequest_.barPopupEdge
            ? GetCollectionPopupTextFormat(scale, false) : itemTitleRenderer_.GridFormat();
        DrawD2DTextEllipsis(
            ctx, L"×", closeRect,
            closeFormat, foreground,
            DWRITE_TEXT_ALIGNMENT_CENTER,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
            false);
    }

    const auto source = std::find_if(
        widgets_.begin(), widgets_.end(),
        [&](const DesktopWidget& widget) {
            return widget.id ==
                luaWidgetPanelRequest_.widgetId &&
                widget.type ==
                    DesktopWidgetType::LuaScript;
        });
    if (source == widgets_.end())
    {
        if (animationApplied)
            ctx->SetTransform(previousTransform);
        if (animatedSlide) ctx->PopAxisAlignedClip();
        return;
    }
    widgetEngine_->EnsureWidgetLoaded(
        source->id, source->packageId);
    // Preserve Lua content metrics while letting outer tracks use host gutters.
    RECT scrollbarBounds = content;
    scrollbarBounds.right = std::max(content.left + 1, luaWidgetPanelRect_.right - pixels(4));
    scrollbarBounds.bottom = std::max(content.top + 1, luaWidgetPanelRect_.bottom - pixels(4));
    RECT clipBounds{};
    UnionRect(&clipBounds, &content, &scrollbarBounds);
    ctx->PushAxisAlignedClip(
        ToD2DRect(clipBounds),
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    {
        snowdesktop::WidgetPanelCornerClip clip(ctx, luaWidgetPanelRect_, clipBounds, radius);
        widgetEngine_->RenderWidgetPanel(
            source->id, ctx, content,
            luaWidgetPanelRequest_.surface, &scrollbarBounds,
            luaWidgetPanelRequest_.statusBarPanel,
            luaWidgetPanelRequest_.statusBarMonitor, luaWidgetPanelRequest_.statusBarDpi,
            luaWidgetPanelRequest_.LayoutDpi());
    }
    ctx->PopAxisAlignedClip();
    if (animationApplied)
        ctx->SetTransform(previousTransform);
    if (animatedSlide) ctx->PopAxisAlignedClip();
}

extern inline RECT GetGridRect(const std::vector<GridPage>& pages, const GridCell& cell, GridSpan span);

// ── Static background layer (icons + widget chrome + popup) ──
