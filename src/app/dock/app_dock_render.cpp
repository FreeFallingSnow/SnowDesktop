#include "app/app.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_window_thumbnail.h"
#include "desktop/window_edge_reveal.h"
#include "diagnostics/diagnostic_log.h"
#include "common/utils.h"
#include "icons/shell_icon_bitmap.h"
#include "dock/dock_collection_icon_rules.h"
#include "widget/preview/widget_preview_scene.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "dock_platform_helpers.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/render/icon_backdrop_clip.h"
#include "icons/icon_render_rules.h"
#include "widgets/single_cell_widget_rules.h"
#include "app/dock/persistent_dock_host.h"

// Dock controls, entries and running-application rendering.

namespace
{
void DrawDockPendingRestoreIndicator(ID2D1DeviceContext* ctx, ID2D1Brush* brush,
    D2D1_POINT_2F center, float radius, bool vertical)
{
    const float spacing = 2.8f * radius;
    for (const float offset : {-spacing, 0.0f, spacing})
    {
        const auto dot = vertical ? D2D1::Point2F(center.x, center.y + offset) :
            D2D1::Point2F(center.x + offset, center.y);
        ctx->FillEllipse(D2D1::Ellipse(dot, radius, radius), brush);
    }
}
}

void DesktopApp::OnDockFolderIconLoaded(const std::wstring& iconCacheKey,
    std::uint64_t ticket, HBITMAP source, bool refined)
{
    auto bitmap = source ? CreateD2DBitmapFromHBitmap(source, false) : ComPtr<ID2D1Bitmap1>{};
    if (bitmap)
    {
        if (!dockFolderBitmapCache_.Publish(iconCacheKey, ticket, std::move(bitmap), refined)) return;
    }
    else if (!refined || !dockFolderBitmapCache_.PublishFailure(iconCacheKey, ticket, std::chrono::seconds(5))) return;

    bool refreshDocks = false;
    bool recollectGlass = iconBeautifySettings_.enabled && iconBeautifySettings_.glassEnabled;
    std::vector<RECT> desktopFrames;
    for (const auto& widget : widgets_)
    {
        if (ToUpperInvariant(widget.id + L"\n" + widget.sourceFolderPath) != iconCacheKey)
            continue;
        const auto style = ResolveIconAppearance(L"widget:" + widget.id);
        recollectGlass = recollectGlass || (style.enabled && style.glassEnabled);
        // Only this folder's derived source depends on the completed bitmap.
        // The other appearance images, and their style/glass metadata, stay valid.
        const auto appearanceKey = L"widget:" + widget.id + L":" +
            std::to_wstring(snowdesktop::icon_render_rules::kMaximumSourcePixels);
        const auto appearance = dockAppearanceImages_.find(appearanceKey);
        if (appearance != dockAppearanceImages_.end())
        {
            const auto glass = iconGlassBackdrop_.find(appearance->second.bitmap.Get());
            recollectGlass = recollectGlass || (glass != iconGlassBackdrop_.end() && glass->second);
            iconGlassBackdrop_.erase(appearance->second.bitmap.Get());
            iconBitmapStyles_.erase(appearance->second.bitmap.Get());
            dockAppearanceImages_.erase(appearance);
        }
        refreshDocks = refreshDocks || std::any_of(dockEntries_.begin(), dockEntries_.end(),
            [&](const DockEntry& entry) {
                return entry.type == DockEntryType::FolderMapping && entry.reference == widget.id;
            });
        // Widget::Draw uses the same folder cache for standalone icon entrances.
        // Group/pop-up contents and expanded mappings use their own entry icons.
        if (widget.type == DesktopWidgetType::FolderMapping &&
            snowdesktop::single_cell_widget::IsIconMode(widget) && !IsGroupedWidget(widget))
        {
            const RECT frame = GetStandaloneWidgetFrameRect(widget);
            if (!IsRectEmptyRect(frame)) desktopFrames.push_back(frame);
        }
    }
    // Bitmap content cannot move the scene. Retire drag snapshots without
    // forcing unrelated root icons and widget surfaces through a full draw.
    // Native glass can change when a source gains/loses its own plate; keep
    // the complete owner recollection for both the old and requested style.
    if (recollectGlass) InvalidateDragStaticScene();
    else
    {
        dragSession_.InvalidateStaticScene();
        dragRenderCache_.Reset();
    }
    // Every mirrored Dock can consume the same entry. Retain the existing
    // persistent-host immediate presentation and desktop-Dock damage route.
    if (refreshDocks) InvalidateDockRects();
    if (hwnd_)
        for (const RECT& frame : desktopFrames)
            InvalidateRect(hwnd_, &frame, FALSE);
}

bool DesktopApp::DrawDockControlBackground(
    ID2D1DeviceContext* ctx, RECT rect, int state, bool forceWhiteStyle, std::uintptr_t ownerKey,
    HMONITOR dockMonitor, bool titleGroup, float opacity)
{
    if (!ctx || IsRectEmptyRect(rect) || drawingIconAppearanceSource_) return false;
    const PersonalizationSettings appearance = CurrentDockAppearance(dockMonitor);

    const float luminance = appearance.widgetBgR * 0.2126f +
        appearance.widgetBgG * 0.7152f + appearance.widgetBgB * 0.0722f;
    const bool lightSurface = !forceWhiteStyle &&
        luminance > 0.58f && appearance.widgetAlpha > 0.10f;
    const bool active = state > 0;
    D2D1_COLOR_F fill = forceWhiteStyle
        ? D2D1::ColorF(1.0f, 1.0f, 1.0f, active ? 0.18f : 0.11f)
        : (active
            ? D2D1::ColorF(0.39f, 0.66f, 1.0f, lightSurface ? 0.20f : 0.25f)
            : (lightSurface
                ? D2D1::ColorF(0.08f, 0.11f, 0.16f, 0.075f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f)));
    D2D1_COLOR_F border = forceWhiteStyle
        ? D2D1::ColorF(1.0f, 1.0f, 1.0f, active ? 0.36f : 0.20f)
        : (active
            ? D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.88f)
            : (lightSurface
                ? D2D1::ColorF(0.08f, 0.11f, 0.16f, 0.14f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f)));
    const int width = std::max(1, static_cast<int>(rect.right - rect.left));
    const int height = std::max(1, static_cast<int>(rect.bottom - rect.top));
    const float scale = static_cast<float>(std::min(width, height)) / 52.0f;
    float strokeWidth = (active ? 1.6f : 1.0f) * std::max(0.75f, scale);
    if (!active && iconBeautifySettings_.enabled && (iconBeautifySettings_.glassEnabled || titleGroup))
    {
        // Controls share the icon material; their former fixed 11% fill and
        // 20% outline made search/folder tiles heavier than neighboring icons.
        fill = D2D1::ColorF(iconBeautifySettings_.backgroundStartR,
            iconBeautifySettings_.backgroundStartG,
            iconBeautifySettings_.backgroundStartB,
            iconBeautifySettings_.backgroundOpacity);
        border = D2D1::ColorF(iconBeautifySettings_.outlineR,
            iconBeautifySettings_.outlineG, iconBeautifySettings_.outlineB,
            iconBeautifySettings_.outlineEnabled ? iconBeautifySettings_.outlineOpacity : 0.0f);
        strokeWidth = iconBeautifySettings_.outlineWidth * scale;
    }
    DrawBeautifiedIconPlate(ctx, rect, fill, border,
        strokeWidth, ownerKey, titleGroup, opacity);
    return lightSurface;
}

void DesktopApp::DrawDockSelectionIndicator(
    ID2D1DeviceContext* ctx, RECT iconRect, bool lightTheme, HMONITOR monitor)
{
    if (!ctx || IsRectEmptyRect(iconRect))
        return;

    const float iconSize = static_cast<float>(std::max<LONG>(1, std::min(
        iconRect.right - iconRect.left,
        iconRect.bottom - iconRect.top)));
    const float halfSize = std::clamp(iconSize * 0.06f, 3.0f, 5.0f);
    const float gap = std::max(3.0f, iconSize * 0.06f);
    const float centerX = (iconRect.left + iconRect.right) * 0.5f;
    const float centerY = (iconRect.top + iconRect.bottom) * 0.5f;
    D2D1_POINT_2F tip{};
    D2D1_POINT_2F baseA{};
    D2D1_POINT_2F baseB{};
    switch (DockLayoutForMonitor(monitor).position)
    {
    case DockPosition::Top:
    {
        const float y = static_cast<float>(iconRect.top) - gap;
        tip = D2D1::Point2F(centerX, y + halfSize);
        baseA = D2D1::Point2F(centerX - halfSize, y - halfSize);
        baseB = D2D1::Point2F(centerX + halfSize, y - halfSize);
        break;
    }
    case DockPosition::Left:
    {
        const float x = static_cast<float>(iconRect.left) - gap;
        tip = D2D1::Point2F(x + halfSize, centerY);
        baseA = D2D1::Point2F(x - halfSize, centerY - halfSize);
        baseB = D2D1::Point2F(x - halfSize, centerY + halfSize);
        break;
    }
    case DockPosition::Right:
    {
        const float x = static_cast<float>(iconRect.right) + gap;
        tip = D2D1::Point2F(x - halfSize, centerY);
        baseA = D2D1::Point2F(x + halfSize, centerY - halfSize);
        baseB = D2D1::Point2F(x + halfSize, centerY + halfSize);
        break;
    }
    case DockPosition::Bottom:
    default:
    {
        const float y = static_cast<float>(iconRect.bottom) + gap;
        tip = D2D1::Point2F(centerX, y - halfSize);
        baseA = D2D1::Point2F(centerX - halfSize, y + halfSize);
        baseB = D2D1::Point2F(centerX + halfSize, y + halfSize);
        break;
    }
    }

    ComPtr<ID2D1Factory> factory;
    ctx->GetFactory(&factory);
    if (!factory)
        return;
    ComPtr<ID2D1PathGeometry> geometry;
    if (FAILED(factory->CreatePathGeometry(&geometry)) || !geometry)
        return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geometry->Open(&sink)) || !sink)
        return;
    sink->BeginFigure(tip, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(baseA);
    sink->AddLine(baseB);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close()))
        return;

    ComPtr<ID2D1SolidColorBrush> brush;
    const D2D1_COLOR_F color = lightTheme
        ? D2D1::ColorF(0.08f, 0.42f, 0.94f, 0.96f)
        : D2D1::ColorF(0.35f, 0.68f, 1.0f, 1.0f);
    if (SUCCEEDED(ctx->CreateSolidColorBrush(color, &brush)) && brush)
        ctx->FillGeometry(geometry.Get(), brush.Get());
}

void DesktopApp::DrawDockAttentionDot(
    ID2D1DeviceContext* ctx, RECT iconRect, float opacity)
{
    if (!ctx || IsRectEmptyRect(iconRect) || opacity <= 0.0f) return;
    const float size = static_cast<float>(std::min(
        iconRect.right - iconRect.left, iconRect.bottom - iconRect.top));
    const auto geometry = snowdesktop::dock_attention_dot::Resolve(size,
        dockSettings_.attentionDotSizeScale, dockSettings_.attentionDotOffset);
    const float radius = geometry.radius;
    const float cornerInset = geometry.cornerInset;
    const auto ellipse = D2D1::Ellipse(D2D1::Point2F(
        static_cast<float>(iconRect.right) - cornerInset,
        static_cast<float>(iconRect.top) + cornerInset), radius, radius);
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(ctx->CreateSolidColorBrush(
            D2D1::ColorF(0.94f, 0.20f, 0.23f, opacity), &brush)) || !brush)
        return;
    ctx->FillEllipse(ellipse, brush.Get());
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, opacity * 0.9f));
    ctx->DrawEllipse(ellipse, brush.Get(), std::max(1.0f, size * 0.018f));
}

void DesktopApp::DrawDockEntry(ID2D1DeviceContext* ctx,
    const DockEntry& entry, RECT rect, int state, int requestedIconSize,
    const DesktopWidget* widgetSource, snowdesktop::WidgetPreviewScene* previewScene, HMONITOR dockMonitor)
{
    if (!ctx) return;
    const auto layout = DockLayoutForMonitor(dockMonitor);
    const int scaledSpacing = std::max(1, static_cast<int>(std::round(
        kDockSpacing * ClampDockScale(layout.thicknessScale))));
    const int iconSize = requestedIconSize > 0 ? requestedIconSize :
        std::max(1, static_cast<int>(std::min(
            rect.right - rect.left, rect.bottom - rect.top)) - scaledSpacing);
    RECT iconRect{
        rect.left + (rect.right - rect.left - iconSize) / 2,
        rect.top + (rect.bottom - rect.top - iconSize) / 2,
        rect.left + (rect.right - rect.left + iconSize) / 2,
        rect.top + (rect.bottom - rect.top + iconSize) / 2
    };
    const RECT indicatorIconRect = iconRect;
    const bool lt = (CurrentDockAppearance(dockMonitor).contentTheme == 1);

    const auto drawDockIcon = [&](RECT bounds, const auto& drawIcon) {
        if (previewScene)
            drawIcon(ctx);
        else
            DrawIconWithShadows(ctx, bounds, GetItemLayoutScale(bounds), iconShadows_.DockStrength(), drawIcon);
    };
    auto drawDesktopItem = [&](ID2D1DeviceContext* destination, const DesktopItem& item, RECT target,
        const DesktopWidget* demoCollection, bool applyShadow) {
        RECT bitmapTarget = target;
        const bool recycleBin = _wcsicmp(item.desktopIconClsid.c_str(),
            kDesktopIconClsidRecycleBin) == 0;
        auto* bitmap = GetSmallCustomIcon(destination, item.layoutKey, target.right - target.left);
        const bool defaultRecycleIcon = recycleBin && !bitmap && !drawingIconAppearanceSource_ &&
            !ResolveIconAppearance(item.layoutKey).enabled;
        const bool separateRecyclePlate = defaultRecycleIcon &&
            (entry.type != DockEntryType::DesktopItem || dockSettings_.recycleBinIconBorder ||
                iconOverrides_.contains(ResolveIconTarget(item.layoutKey)));
        if (separateRecyclePlate)
        {
            const int shortSide = std::max(1, static_cast<int>(std::min(
                target.right - target.left, target.bottom - target.top)));
            const int inset = std::max(1, static_cast<int>(std::round(shortSide * 0.16f)));
            InflateRect(&bitmapTarget, -inset, -inset);
        }
        const float alpha = item.isCut ? 0.4f : 1.0f;
        const bool useDemoIdentity = demoCollection
            ? ShouldUseDemoCollectionIdentity(demoCollection)
            : ShouldUseDemoIdentity(item);
        const std::wstring_view demoIdentity = item.layoutKey.empty()
            ? std::wstring_view(item.parsingName)
            : std::wstring_view(item.layoutKey);
        if (!useDemoIdentity && !bitmap && item.iconBitmap)
            bitmap = GetTargetIconBitmap(destination, item.iconBitmap, item.layoutKey, item.iconIsMediaThumbnail);
        const bool shortcut = !useDemoIdentity &&
            ShouldDrawShortcutArrow(item.isShortcut, item.isApplicationShortcut) &&
            (item.iconBitmap || item.iconState != IconState::Loading);
        const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
            if (separateRecyclePlate)
                DrawDockControlBackground(drawing, target, 0, !lt,
                    reinterpret_cast<std::uintptr_t>(&entry), dockMonitor);
            if (useDemoIdentity)
            {
                if (demoCollection)
                    DrawDemoCollectionIdentityIcon(drawing, *demoCollection, demoIdentity, bitmapTarget, alpha);
                else
                    DrawDemoIdentityIcon(drawing, demoIdentity, bitmapTarget, alpha);
            }
            else if (bitmap)
                DrawIconBitmap(drawing, bitmap, bitmapTarget, alpha, reinterpret_cast<std::uintptr_t>(&item));
            else
                DrawPlaceholderIcon(drawing, item.sysIconIndex, bitmapTarget, alpha, !defaultRecycleIcon);
            if (shortcut)
                DrawShortcutArrowOverlay(drawing, bitmapTarget, alpha);
        };
        if (applyShadow && !previewScene)
        {
            const auto source = useDemoIdentity || separateRecyclePlate ? nullptr : bitmap;
            DrawIconWithShadows(destination, target, GetItemLayoutScale(target),
                iconShadows_.DockStrength(), drawIcon, {source, alpha, shortcut});
        }
        else
            drawIcon(destination);
    };

    if (entry.type == DockEntryType::DesktopItem)
    {
        size_t index = FindItemIndexByKey(entry.reference);
        if (index >= items_.size())
        {
            for (const auto& pending : pendingLandingCaches_)
            {
                if (!pending.active || pending.waitingForFiles || !pending.dockMonitor) continue;
                const auto landing = std::ranges::find_if(pending.entries, [&](const auto& candidate) {
                    return PathsEqualInsensitive(entry.reference, candidate.createdPath);
                });
                if (landing == pending.entries.end()) continue;
                const auto* file = pending.FindFile(landing->sourceIndex);
                if (file && file->appearance)
                {
                    const auto& visual = *file->appearance;
                    auto* bitmap = GetSmallCustomIcon(ctx, entry.reference, iconSize);
                    if (!bitmap && visual.iconBitmap)
                        bitmap = GetTargetIconBitmap(ctx, visual.iconBitmap, entry.reference, visual.iconIsMediaThumbnail);
                    if (bitmap)
                        DrawIconBitmap(ctx, bitmap, iconRect, 1.0f, reinterpret_cast<std::uintptr_t>(&visual));
                    else
                        DrawPlaceholderIcon(ctx, visual.sysIconIndex, iconRect, 1.0f);
                    return;
                }
            }
            if (initialShellReadPending_ || IsStoredDesktopContentPath(entry.reference))
                DrawPlaceholderIcon(ctx, -1, iconRect, 1.0f);
            return;
        }
        const float launchOffset =
            GetDockLaunchBounceOffset(index, iconSize, dockMonitor);
        const float launchScale = GetDockLaunchPulseScale(index, dockMonitor);
        float launchOffsetX = 0.0f;
        float launchOffsetY = 0.0f;
        switch (layout.position)
        {
        case DockPosition::Top:
            launchOffsetY = launchOffset;
            break;
        case DockPosition::Left:
            launchOffsetX = launchOffset;
            break;
        case DockPosition::Right:
            launchOffsetX = -launchOffset;
            break;
        case DockPosition::Bottom:
        default:
            launchOffsetY = -launchOffset;
            break;
        }
        D2D1_MATRIX_3X2_F previousTransform{};
        ctx->GetTransform(&previousTransform);
        const bool launchTransformApplied =
            std::abs(launchOffsetX) > 0.001f ||
            std::abs(launchOffsetY) > 0.001f ||
            std::abs(launchScale - 1.0f) > 0.001f;
        if (launchTransformApplied)
        {
            ctx->SetTransform(
                D2D1::Matrix3x2F::Scale(
                    launchScale, launchScale,
                    D2D1::Point2F(
                        (iconRect.left + iconRect.right) * 0.5f,
                        (iconRect.top + iconRect.bottom) * 0.5f)) *
                D2D1::Matrix3x2F::Translation(
                    launchOffsetX,
                    launchOffsetY) *
                previousTransform);
        }
        drawDesktopItem(ctx, items_[index], iconRect, nullptr, true);
        const auto running = dockRunningWindows_.find(DockItemWindowKey(items_[index]));
        if (running != dockRunningWindows_.end() &&
            dockWindowAttention_.HasAny(
                running->second.window, running->second.trackedWindows))
            DrawDockAttentionDot(ctx, iconRect);
        if (state == 2)
            DrawDockSelectionIndicator(ctx, iconRect, lt, dockMonitor);
        if (launchTransformApplied)
            ctx->SetTransform(previousTransform);

        const DockWindowVisualState windowState = GetDockWindowVisualState(index);
        if (windowState != DockWindowVisualState::Closed && state != 2)
        {
            const bool pendingRestore = windowEdgeReveal_ && running != dockRunningWindows_.end() &&
                windowEdgeReveal_->HasPendingRestore(running->second.window, running->second.trackedWindows);
            const bool minimized = windowState == DockWindowVisualState::Minimized;
            const bool foreground = windowState == DockWindowVisualState::Foreground;
            const bool verticalDock = layout.position == DockPosition::Left ||
                layout.position == DockPosition::Right;
            const float dotRadius = std::max(1.7f, iconSize * 0.038f);
            const float indicatorGap = std::max(3.0f, iconSize * 0.06f);
            D2D1_POINT_2F center{};
            switch (layout.position)
            {
            case DockPosition::Top:
                center = D2D1::Point2F((rect.left + rect.right) * 0.5f,
                    static_cast<float>(indicatorIconRect.top) - indicatorGap);
                break;
            case DockPosition::Left:
                center = D2D1::Point2F(static_cast<float>(indicatorIconRect.left) - indicatorGap,
                    (rect.top + rect.bottom) * 0.5f);
                break;
            case DockPosition::Right:
                center = D2D1::Point2F(static_cast<float>(indicatorIconRect.right) + indicatorGap,
                    (rect.top + rect.bottom) * 0.5f);
                break;
            case DockPosition::Bottom:
            default:
                center = D2D1::Point2F((rect.left + rect.right) * 0.5f,
                    static_cast<float>(indicatorIconRect.bottom) + indicatorGap);
                break;
            }

            ComPtr<ID2D1SolidColorBrush> indicatorBrush;
            const auto indicator =
                snowdesktop::dock_window_rules::
                    ResolveDockRunningIndicatorColor(
                        lt, foreground, minimized);
            const D2D1_COLOR_F indicatorColor =
                D2D1::ColorF(
                    indicator.red,
                    indicator.green,
                    indicator.blue,
                    indicator.alpha);
            if (SUCCEEDED(ctx->CreateSolidColorBrush(indicatorColor, &indicatorBrush)) &&
                indicatorBrush)
            {
                if (pendingRestore)
                {
                    DrawDockPendingRestoreIndicator(ctx, indicatorBrush.Get(), center, dotRadius, verticalDock);
                }
                else if (minimized)
                {
                    ctx->FillEllipse(D2D1::Ellipse(
                        center, dotRadius, dotRadius), indicatorBrush.Get());
                }
                else
                {
                    const float longHalf = foreground
                        ? std::max(6.0f, iconSize * 0.14f)
                        : std::max(4.0f, iconSize * 0.09f);
                    const float shortHalf = foreground
                        ? std::max(1.45f, iconSize * 0.031f)
                        : std::max(1.2f, iconSize * 0.026f);
                    const D2D1_RECT_F bar = verticalDock
                        ? D2D1::RectF(center.x - shortHalf, center.y - longHalf,
                            center.x + shortHalf, center.y + longHalf)
                        : D2D1::RectF(center.x - longHalf, center.y - shortHalf,
                            center.x + longHalf, center.y + shortHalf);
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(
                        bar, shortHalf, shortHalf), indicatorBrush.Get());
                }
            }
        }
        return;
    }

    if (!widgetSource)
    {
        const size_t widgetIndex = FindWidgetIndexById(entry.reference);
        if (widgetIndex >= widgets_.size()) return;
        widgetSource = &widgets_[widgetIndex];
    }
    const DesktopWidget& widget = *widgetSource;
    if (!previewScene && widget.dockIconAssetId.empty() && DrawIndependentDockIcon(ctx, entry, iconRect, state)) return;
    if (entry.type == DockEntryType::FolderMapping)
    {
        if (auto custom = GetDockCustomIcon(ctx, widget.dockIconAssetId, iconSize, L"widget:" + widget.id))
        {
            drawDockIcon(iconRect, [&](auto* drawing) {
                DrawIconBitmap(drawing, custom, iconRect, 1.f, reinterpret_cast<std::uintptr_t>(&widget));
            });
            if (state == 2) DrawDockSelectionIndicator(ctx, iconRect, lt, dockMonitor);
            return;
        }
        if (previewScene)
        {
            DrawPrivacyFaIcon(ctx, iconRect, true);
            if (ShouldDrawShortcutArrow(true, false)) DrawShortcutArrowOverlay(ctx, iconRect, 1.0f);
            return;
        }
        const std::wstring iconCacheKey =
            ToUpperInvariant(entry.reference + L"\n" + widget.sourceFolderPath);
        const int requestedSize = GetMaximumShellIconBitmapSize();
        const auto local = dockFolderBitmapCache_.Read(iconCacheKey, std::to_wstring(requestedSize));
        if (!local.fresh)
        {
            const auto queuedAt = GetTickCount64();
            dockIconWork_.Submit(L"dock-folder:" + iconCacheKey + L"\n" + std::to_wstring(local.ticket),
                [path = widget.sourceFolderPath, requestedSize, queuedAt] {
                    const auto started = GetTickCount64();
                    auto result = std::make_shared<snowdesktop::BackgroundBitmap>();
                    result->bitmap = GetLocalIconResourceBitmap(path, result->size, requestedSize);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, (L"Dock local folder icon: queueMs=" + std::to_wstring(started - queuedAt) +
                        L" readMs=" + std::to_wstring(GetTickCount64() - started) + L" bitmap=" +
                        std::to_wstring(result->bitmap ? 1 : 0) + L" path=" + path).c_str());
                    return result;
                }, [path = widget.sourceFolderPath, requestedSize, queuedAt] {
                    const auto started = GetTickCount64();
                    auto result = std::make_shared<snowdesktop::BackgroundBitmap>();
                    result->bitmap = CreateDockShellIconBitmap(path, result->size, requestedSize);
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, (L"Dock Shell folder icon: queueMs=" + std::to_wstring(started - queuedAt) +
                        L" readMs=" + std::to_wstring(GetTickCount64() - started) + L" bitmap=" +
                        std::to_wstring(result->bitmap ? 1 : 0) + L" path=" + path).c_str());
                    return result;
                }, [this, iconCacheKey, ticket = local.ticket](auto result, bool refined) {
                    OnDockFolderIconLoaded(iconCacheKey, ticket,
                        result ? result->bitmap : nullptr, refined);
                }, hwnd_, kBackgroundShellReadyMessage);
        }
        const auto drawFolderIcon = [&](ID2D1DeviceContext* drawing) {
            if (local.value && local.value->Get())
                DrawIconBitmap(drawing, local.value->Get(), iconRect,
                    1.0f, reinterpret_cast<std::uintptr_t>(&widget));
            else if (local.fresh)
                DrawPrivacyFaIcon(drawing, iconRect, true);
            else
                DrawPlaceholderIcon(drawing, -1, iconRect, 1.0f, true);
            if (!drawingIconAppearanceSource_ && ShouldDrawShortcutArrow(true, false))
                DrawShortcutArrowOverlay(
                    drawing, iconRect, 1.0f);
        };
        drawDockIcon(iconRect, drawFolderIcon);
        if (state == 2)
            DrawDockSelectionIndicator(
                ctx, iconRect, lt, dockMonitor);
        return;
    }
    auto* custom = widget.dockIconAssetId.empty() ? nullptr : GetDockCustomIcon(ctx, widget.dockIconAssetId, iconSize, L"widget:" + widget.id);
    const auto drawCollectionIcon = [&](ID2D1DeviceContext* drawing) {
        if (custom)
            DrawIconBitmap(drawing, custom, iconRect, 1.f, reinterpret_cast<std::uintptr_t>(&widget));
        else
        {
            const auto collectionLayout =
                snowdesktop::dock_collection_icon_rules::
                    CalculateLayout(iconRect);
            DrawDockControlBackground(
                drawing, collectionLayout.background,
                0, !lt, reinterpret_cast<std::uintptr_t>(&widget), dockMonitor);
            struct PreviewItem { const DesktopWidget* owner; const std::wstring* key; const FolderEntry* folder; };
            std::vector<PreviewItem> previewItems;
            const auto resolveItem = [&](const std::wstring& key) -> DesktopItem* {
                if (previewScene) return previewScene->FindDesktopItem(key);
                const auto index = FindItemIndexByKey(key);
                return index < items_.size() ? &items_[index] : nullptr;
            };
            auto appendPreview = [&](const DesktopWidget& source) {
                if (source.type == DesktopWidgetType::FolderMapping)
                {
                    for (const auto& folder : source.folderEntries)
                    {
                        if (previewItems.size() == 4) break;
                        if (!previewScene && !drawingIconAppearanceSource_ && IsPendingMovedFile(folder.fullPath)) continue;
                        previewItems.push_back({ &source, nullptr, &folder });
                    }
                }
                else
                    for (const auto& key : source.itemKeys)
                    {
                        if (previewItems.size() == 4) break;
                        const auto* item = resolveItem(key);
                        if (!previewScene && !drawingIconAppearanceSource_ &&
                            IsPendingMovedFile(item ? item->parsingName : key, key)) continue;
                        if (item || (!previewScene && initialShellReadPending_))
                            previewItems.push_back({ &source, &key, nullptr });
                    }
            };
            if (IsGroupWidgetType(widget.type))
                for (const auto& id : widget.childWidgetIds)
                {
                    const auto childIndex = FindWidgetIndexById(id);
                    const auto* child = previewScene ? previewScene->FindWidget(id)
                        : (childIndex < widgets_.size() ? &widgets_[childIndex] : nullptr);
                    if (child) appendPreview(*child);
                    if (previewItems.size() == 4) break;
                }
            else appendPreview(widget);
            D2D1_MATRIX_3X2_F transform{};
            drawing->GetTransform(&transform);
            for (size_t i = 0; i < previewItems.size(); ++i)
            {
                const auto& preview = previewItems[i];
                const auto* item = preview.key ? resolveItem(*preview.key) : nullptr;
                int col = static_cast<int>(i % 2);
                int row = static_cast<int>(i / 2);
                const RECT cell =
                    snowdesktop::dock_collection_icon_rules::
                        CellRect(
                            collectionLayout,
                            col, row);
                if (IsRectEmpty(&cell)) continue;
                const auto precise = snowdesktop::dock_collection_icon_rules::PreciseCellRect(iconRect, col, row);
                // Keep the integer source near its device position for the
                // icon and backdrop APIs, then place the art at the exact
                // shared scale of the four-tile layout.
                const float cellScale = precise.size / (cell.right - cell.left);
                const auto placement = D2D1::Matrix3x2F::Scale(cellScale, cellScale,
                    D2D1::Point2F(static_cast<float>(cell.left), static_cast<float>(cell.top))) *
                    D2D1::Matrix3x2F::Translation(precise.left - cell.left, precise.top - cell.top);
                const snowdesktop::ScopedIconBackdropPlacement glassPlacement(drawing, placement);
                drawing->SetTransform(placement * transform);
                if (item)
                    drawDesktopItem(drawing, *item, cell, preview.owner, false);
                else if (auto previewIcon = preview.folder ? GetSmallCustomIcon(drawing, preview.folder->fullPath, cell.right - cell.left) : nullptr)
                    DrawIconBitmap(drawing, previewIcon, cell);
                else if (preview.folder && preview.folder->iconBitmap)
                {
                    if (auto* bitmap = GetTargetIconBitmap(drawing, preview.folder->iconBitmap, preview.folder->fullPath, preview.folder->iconIsMediaThumbnail))
                        DrawIconBitmap(drawing, bitmap, cell);
                }
                else if (preview.folder)
                    DrawPlaceholderIcon(drawing, preview.folder->sysIconIndex, cell, 1.0f);
                else if (initialShellReadPending_)
                    DrawPlaceholderIcon(drawing, -1, cell, 1.0f);
            }
            drawing->SetTransform(transform);
        }
        if (IsGroupDockEntryType(entry.type) && !custom && !drawingIconAppearanceSource_) DrawDockGroupBadge(drawing, iconRect);
    };
    drawDockIcon(iconRect, drawCollectionIcon);
    if (state == 2)
        DrawDockSelectionIndicator(ctx, iconRect, lt, dockMonitor);
}

void DesktopApp::DrawDockRunningApp(ID2D1DeviceContext* ctx,
    const DockRunningAppInfo& app, RECT rect, int state, int requestedIconSize, HMONITOR dockMonitor, float presence)
{
    if (!ctx) return;
    const auto layout = DockLayoutForMonitor(dockMonitor);
    if (presence <= 0.0f) return;
    const int scaledSpacing = std::max(1, static_cast<int>(std::round(
        kDockSpacing * ClampDockScale(layout.thicknessScale))));
    const int baseIconSize = requestedIconSize > 0 ? requestedIconSize :
        std::max(1, static_cast<int>(std::min(
            rect.right - rect.left, rect.bottom - rect.top)) - scaledSpacing);
    const int iconSize = std::max(1, static_cast<int>(std::lround(baseIconSize * presence)));
    RECT iconRect{
        rect.left + (rect.right - rect.left - iconSize) / 2,
        rect.top + (rect.bottom - rect.top - iconSize) / 2,
        rect.left + (rect.right - rect.left + iconSize) / 2,
        rect.top + (rect.bottom - rect.top + iconSize) / 2
    };
    const bool darkText = CurrentDockAppearance(dockMonitor).contentTheme == 1;
    const bool verticalDock = layout.position == DockPosition::Left ||
        layout.position == DockPosition::Right;
    if (app.minimizedThumbnail)
    {
        const float edge = static_cast<float>(iconSize);
        const auto frame = snowdesktop::dock_window_thumbnail::CardFrame(rect, iconSize, verticalDock);
        ComPtr<ID2D1SolidColorBrush> fill;
        const bool haveBrush = SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0.f), &fill));
        std::optional<D2D1_RECT_F> liveImage;
        if (auto* host = renderingPersistentDockHost_; host &&
            host->collectingPanelIcons && host->drawLiveThumbnails && dcompDevice_ &&
            haveBrush && presence >= 1.0f && !app.thumbnailMotion && app.minimizedThumbnail->HasLiveDwmFrame())
        {
            liveImage = host->liveThumbnails.Place(host->hwnd, *dcompDevice_.Get(),
                app.minimizedThumbnail->Source(), frame, {host->sourceRect.left, host->sourceRect.top});
        }
        auto* thumbnail = liveImage ? nullptr : app.minimizedThumbnail->Bitmap(*ctx);
        // The slot grows beneath the moving window. Until we have a real
        // image, show the moving window on its own, without an empty face.
        if (!thumbnail && app.thumbnailMotion) return;
        const float imageOpacity = app.thumbnailMotion ? 1.0f : presence;
        const float width = frame.right - frame.left;
        const float height = frame.bottom - frame.top;

        const float placeholder = darkText ? 0.88f : 0.20f;
        const auto backdrop = thumbnail || liveImage
            ? D2D1::ColorF(darkText ? D2D1::ColorF::White : D2D1::ColorF::Black, 0.24f * presence)
            : D2D1::ColorF(placeholder, placeholder, placeholder, 0.84f * presence);
        if (haveBrush)
        {
            const float radius = edge * 0.07f;
            fill->SetColor(backdrop);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(frame, radius, radius), fill.Get());
        }
        if (liveImage)
        {
            // The DWM visual is below this surface. Clear its fitted rectangle
            // before drawing the badge, which stays in the precomposed scene.
            fill->SetColor(D2D1::ColorF(0, 0.f));
            const auto blend = ctx->GetPrimitiveBlend();
            ctx->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
            ctx->FillRectangle(*liveImage, fill.Get());
            ctx->SetPrimitiveBlend(blend);
        }
        else if (thumbnail)
        {
            const auto source = thumbnail->GetSize();
            const float scale = std::min(width / source.width, height / source.height);
            const float xMargin = (width - source.width * scale) * 0.5f;
            const float yMargin = (height - source.height * scale) * 0.5f;
            const auto image = D2D1::RectF(frame.left + xMargin, frame.top + yMargin,
                frame.right - xMargin, frame.bottom - yMargin);
            ctx->DrawBitmap(thumbnail, &image, imageOpacity, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
        }
        else if (fill)
        {
            const float detail = darkText ? 0.47f : 0.68f;
            fill->SetColor(D2D1::ColorF(detail, detail, detail, 0.7f * imageOpacity));
            ctx->DrawLine(D2D1::Point2F(frame.left + width * 0.16f, frame.top + height * 0.22f),
                D2D1::Point2F(frame.left + width * 0.84f, frame.top + height * 0.22f), fill.Get());
        }
        const long badgeSize = std::max(1L, std::lround(edge * 0.40f));
        const long badgeRight = std::min(verticalDock ? iconRect.right : rect.right,
            std::lround(frame.right) + badgeSize / 5);
        const long badgeBottom = std::min(iconRect.bottom, std::lround(frame.bottom) + badgeSize / 5);
        const RECT badge{badgeRight - badgeSize, badgeBottom - badgeSize, badgeRight, badgeBottom};
        auto* appIcon = GetOrCreateD2DBitmap(app.iconBitmap);
        const auto drawBadge = [&](ID2D1DeviceContext* drawing) {
            if (appIcon)
                DrawIconBitmap(drawing, appIcon, badge, presence, reinterpret_cast<std::uintptr_t>(&app));
            else
                DrawPlaceholderIcon(drawing, -1, badge, presence, true);
        };
        DrawIconShadow(ctx, badge, GetItemLayoutScale(badge),
            iconShadows_.DockThumbnailBadgeStrength(), 0, drawBadge, {appIcon, presence});
        drawBadge(ctx);
        return;
    }

    const bool useDemoIdentity = generalSettings_.demoModeEnabled && demoIdentityAssetsAvailable_;
    auto* bitmap = useDemoIdentity ? nullptr : GetOrCreateD2DBitmap(app.iconBitmap);
    const auto drawIcon = [&](ID2D1DeviceContext* drawing) {
        if (useDemoIdentity)
        {
            const std::wstring_view identity = app.identityKey.empty()
                ? std::wstring_view(app.executablePath)
                : std::wstring_view(app.identityKey);
            DrawDemoIdentityIcon(drawing, identity, iconRect);
        }
        else if (bitmap)
            DrawIconBitmap(drawing, bitmap, iconRect,
                presence, reinterpret_cast<std::uintptr_t>(&app));
        else
            DrawPlaceholderIcon(drawing, -1, iconRect, presence, true);
    };
    DrawIconWithShadows(ctx, iconRect, GetItemLayoutScale(iconRect), iconShadows_.DockStrength(),
        drawIcon, {bitmap, presence});
    if (dockWindowAttention_.HasAny(app.window, app.trackedWindows))
        DrawDockAttentionDot(ctx, iconRect, presence);
    if (state == 2)
    {
        DrawDockSelectionIndicator(ctx, iconRect, darkText, dockMonitor);
        return;
    }

    const bool pendingRestore = windowEdgeReveal_ &&
        windowEdgeReveal_->HasPendingRestore(app.window, app.trackedWindows);
    const float dotRadius = std::max(1.7f, iconSize * 0.038f);
    const float indicatorGap = std::max(3.0f, iconSize * 0.06f);
    D2D1_POINT_2F center{};
    switch (layout.position)
    {
    case DockPosition::Top:
        center = D2D1::Point2F((rect.left + rect.right) * 0.5f,
            static_cast<float>(iconRect.top) - indicatorGap);
        break;
    case DockPosition::Left:
        center = D2D1::Point2F(static_cast<float>(iconRect.left) - indicatorGap,
            (rect.top + rect.bottom) * 0.5f);
        break;
    case DockPosition::Right:
        center = D2D1::Point2F(static_cast<float>(iconRect.right) + indicatorGap,
            (rect.top + rect.bottom) * 0.5f);
        break;
    case DockPosition::Bottom:
    default:
        center = D2D1::Point2F((rect.left + rect.right) * 0.5f,
            static_cast<float>(iconRect.bottom) + indicatorGap);
        break;
    }

    ComPtr<ID2D1SolidColorBrush> brush;
    const auto indicator =
        snowdesktop::dock_window_rules::
            ResolveDockRunningIndicatorColor(
                darkText, app.foreground, app.minimized);
    const D2D1_COLOR_F color =
        D2D1::ColorF(
            indicator.red,
            indicator.green,
            indicator.blue,
            indicator.alpha * presence);
    if (FAILED(ctx->CreateSolidColorBrush(color, &brush)) || !brush) return;
    if (pendingRestore)
    {
        DrawDockPendingRestoreIndicator(ctx, brush.Get(), center, dotRadius, verticalDock);
        return;
    }
    if (app.minimized)
    {
        ctx->FillEllipse(D2D1::Ellipse(center, dotRadius, dotRadius), brush.Get());
        return;
    }

    const float longHalf = app.foreground
        ? std::max(6.0f, iconSize * 0.14f)
        : std::max(4.0f, iconSize * 0.09f);
    const float shortHalf = app.foreground
        ? std::max(1.45f, iconSize * 0.031f)
        : std::max(1.2f, iconSize * 0.026f);
    const D2D1_RECT_F bar = verticalDock
        ? D2D1::RectF(center.x - shortHalf, center.y - longHalf,
            center.x + shortHalf, center.y + longHalf)
        : D2D1::RectF(center.x - longHalf, center.y - shortHalf,
            center.x + longHalf, center.y + shortHalf);
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(bar, shortHalf, shortHalf), brush.Get());
}

void DesktopApp::DrawDockGroupBadge(ID2D1DeviceContext* ctx, RECT iconRect)
{
    if (!groupComponentBadges_) return;
    // Match the beautified shortcut badge's geometry and palette.
    const int iconHeight = std::max(1, static_cast<int>(iconRect.bottom - iconRect.top));
    const int iconWidth = std::max(1, static_cast<int>(iconRect.right - iconRect.left));
    const float scale = static_cast<float>(iconHeight) / 64.0f;
    const int pad = std::max(1, static_cast<int>(std::round(2.0f * scale)));
    const int badgeSize = std::clamp(static_cast<int>(std::round(17.0f * scale)),
        9, std::max(9, iconWidth));
    const RECT badge{iconRect.left + pad, iconRect.bottom - badgeSize - pad,
        iconRect.left + pad + badgeSize, iconRect.bottom - pad};
    const D2D1_ELLIPSE badgeEllipse = D2D1::Ellipse(
        D2D1::Point2F((badge.left + badge.right) * 0.5f, (badge.top + badge.bottom) * 0.5f),
        badgeSize * 0.5f, badgeSize * 0.5f);
    ComPtr<ID2D1SolidColorBrush> fillBrush;
    ComPtr<ID2D1SolidColorBrush> strokeBrush;
    if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0.86f, 0.89f, 0.94f, 0.96f), &fillBrush)) &&
        fillBrush && SUCCEEDED(ctx->CreateSolidColorBrush(
            D2D1::ColorF(0.54f, 0.61f, 0.72f, 0.58f), &strokeBrush)) && strokeBrush)
    {
        ctx->FillEllipse(badgeEllipse, fillBrush.Get());
        ctx->DrawEllipse(badgeEllipse, strokeBrush.Get(), std::max(1.0f, 1.1f * scale));
    }
    const std::wstring glyph = L"\uE192"; // bookmark_multiple_16_regular
    ComPtr<IDWriteTextLayout> layout;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (fluentIconTextFormat_ && dwriteFactory_ && SUCCEEDED(dwriteFactory_->CreateTextLayout(
            glyph.c_str(), static_cast<UINT32>(glyph.size()), fluentIconTextFormat_.Get(),
            static_cast<float>(badgeSize), static_cast<float>(badgeSize), &layout)) &&
        SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0.18f, 0.30f, 0.48f, 0.92f), &brush)) && brush)
    {
        layout->SetFontSize(badgeSize * 0.66f, {0, static_cast<UINT32>(glyph.size())});
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ctx->DrawTextLayout(D2D1::Point2F(static_cast<float>(badge.left), static_cast<float>(badge.top)),
            layout.Get(), brush.Get());
    }
}
