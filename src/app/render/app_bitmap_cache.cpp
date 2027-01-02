#include "icons/icon_styled_pixels.h"
#include "icons/icon_bitmap_renderer.h"
#include "icons/icon_backdrop_geometry.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/utils.h"
#include "app/render/desktop_backdrop_update_rules.h"
#include "icons/large_icon_assets.h"
#include "app/dock/persistent_dock_host.h"
#include "diagnostics/performance_trace.h"
#include <algorithm>
#include <d2d1effects.h>

// Styled HBITMAP upload, Direct2D bitmap caching and backdrop rendering.

std::uintptr_t DesktopApp::GetD2DIconCacheKey(HBITMAP hbm, bool beautified) const
{
    std::uintptr_t key = reinterpret_cast<std::uintptr_t>(hbm);
    if (!beautified)
        return key;

    if constexpr (sizeof(std::uintptr_t) >= 8)
        return key ^ static_cast<std::uintptr_t>(0x9e3779b97f4a7c15ull);
    else
        return key ^ static_cast<std::uintptr_t>(0x9e3779b9u);
}

void DesktopApp::EraseD2DIconCacheForBitmap(HBITMAP hbm)
{
    if (!hbm) return;
    preparedIconPixels_.Erase(hbm);
    // A popup retires its own listing on each page change. Only a Dock
    // composite that sampled this handle needs rebuilding before GDI can
    // reuse the handle. Folder shell art and library assets have their own
    // invalidation on publication or removal.
    const auto source = reinterpret_cast<std::uintptr_t>(hbm);
    std::erase_if(dockAppearanceImages_, [&](const auto& entry) {
        const auto& image = entry.second;
        if (std::find(image.sources.begin(), image.sources.end(), source) == image.sources.end())
            return false;
        iconGlassBackdrop_.erase(image.bitmap.Get());
        iconBitmapStyles_.erase(image.bitmap.Get());
        return true;
    });
    for (auto it = styledIconCache_.begin(); it != styledIconCache_.end();)
        if (std::get<0>(it->first) == source)
        { iconGlassBackdrop_.erase(it->second.Get()); iconBitmapStyles_.erase(it->second.Get()); it = styledIconCache_.erase(it); }
        else ++it;
    for (const bool beautified : {false, true})
    {
        const auto it = d2dIconCache_.find(GetD2DIconCacheKey(hbm, beautified));
        if (it != d2dIconCache_.end()) { iconGlassBackdrop_.erase(it->second.Get()); iconBitmapStyles_.erase(it->second.Get()); }
    }
    d2dIconCache_.erase(GetD2DIconCacheKey(hbm, false));
    d2dIconCache_.erase(GetD2DIconCacheKey(hbm, true));
}

ComPtr<ID2D1Bitmap1> DesktopApp::CreateD2DBitmapFromHBitmap(
    HBITMAP hbm, bool beautify, bool managedAlpha)
{
    auto style = iconBeautifySettings_; style.enabled = beautify && style.enabled;
    return CreateStyledD2DBitmap(hbm, style, managedAlpha);
}

ComPtr<ID2D1Bitmap1> DesktopApp::CreateStyledD2DBitmap(HBITMAP hbm,
    const snowdesktop::IconBeautifySettings& style, bool managedAlpha, bool nativeControlSource)
{
    if (!hbm || !d2dContext_)
        return nullptr;

    snowdesktop::icon_styled_pixels::Prepared prepared;
    if (!snowdesktop::icon_styled_pixels::Prepare(hbm, style, managedAlpha, nativeControlSource, prepared, iconShadows_.subject))
        return nullptr;
    return UploadStyledIconPixels(prepared);
}

ComPtr<ID2D1Bitmap1> DesktopApp::UploadStyledIconPixels(
    const snowdesktop::icon_styled_pixels::Prepared& prepared)
{
    if (!d2dContext_) return nullptr;
    const auto& buffer = prepared.buffer;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(d2dContext_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(buffer.width), static_cast<UINT32>(buffer.height)),
            buffer.pixels.data(),
            static_cast<UINT32>(buffer.width * sizeof(std::uint32_t)),
            &props,
            &bitmap)))
    {
        return nullptr;
    }

    iconGlassBackdrop_[bitmap.Get()] = prepared.needsGlassBackdrop;
    iconBitmapStyles_[bitmap.Get()] = prepared.style;
    const auto& subject = prepared.subjectShadow;
    if (!subject.empty())
    {
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Bitmap1> mask;
        if (SUCCEEDED(d2dContext_->CreateBitmap(bitmap->GetPixelSize(), subject.data(),
                static_cast<UINT32>(buffer.width), &properties, &mask)))
            snowdesktop::icon_shadow::AttachSubjectMask(bitmap.Get(), mask.Get());
    }
    return bitmap;
}

void DesktopApp::WarmStyledIconBitmap(HBITMAP bitmap,
    const std::shared_ptr<const snowdesktop::icon_styled_pixels::Prepared>& prepared,
    const snowdesktop::IconBeautifySettings& currentStyle,
    bool managedAlpha, bool nativeControlSource)
{
    if (!bitmap || !prepared || prepared->source != bitmap ||
        prepared->managedAlpha != managedAlpha || prepared->nativeControlSource != nativeControlSource ||
        prepared->subjectMaskRequested != iconShadows_.subject)
        return;
    try
    {
        const auto token = iconStyleCache_.Get(snowdesktop::icon_beautify::Normalize(currentStyle));
        // StyleIdentities compares every normalized field exactly. Equal's float
        // tolerance would admit pixels from a slightly older preview.
        if (iconStyleCache_.Get(snowdesktop::icon_beautify::Normalize(prepared->style)) == token)
            preparedIconPixels_.Put(prepared);
    }
    catch (...) { /* Optional prewarming must not interrupt model acceptance. */ }
}

/**
 * @brief 获取或创建 HBITMAP 对应的 Direct2D 位图（带缓存）。
 * @param hbm HBITMAP 句柄。
 * @return ID2D1Bitmap1 指针，失败返回 nullptr。
 */
ID2D1Bitmap1* DesktopApp::GetOrCreateD2DBitmap(HBITMAP hbm)
{
    return GetOrCreateD2DBitmap(hbm, iconBeautifySettings_.enabled);
}

ID2D1Bitmap1* DesktopApp::GetOrCreateD2DBitmap(HBITMAP hbm, bool beautify)
{
    if (!hbm) return nullptr;
    const auto key = GetD2DIconCacheKey(hbm, beautify);
    auto it = d2dIconCache_.find(key);
    if (it != d2dIconCache_.end()) return it->second.Get();

    ComPtr<ID2D1Bitmap1> bitmap = CreateD2DBitmapFromHBitmap(hbm, beautify);
    if (!bitmap)
        return nullptr;

    auto* result = bitmap.Get();
    d2dIconCache_[key] = std::move(bitmap);
    return result;
}

ID2D1Bitmap* DesktopApp::GetOrCreateD2DBitmap(
    ID2D1RenderTarget* target, HBITMAP hbm, bool beautify)
{
    if (!target || !hbm) return nullptr;

    // 快捷导航改走 DComp 后，target 必为 ID2D1DeviceContext（与桌面同源 d2dDevice_），
    // 统一走 d2dIconCache_；非 device-context 路径已废弃。
    ComPtr<ID2D1DeviceContext> deviceContext;
    if (FAILED(target->QueryInterface(IID_PPV_ARGS(&deviceContext))) || !deviceContext)
        return nullptr;
    return GetOrCreateD2DBitmap(hbm, beautify);
}

ID2D1Bitmap* DesktopApp::GetOrCreateManagedD2DBitmap(ID2D1RenderTarget* target, HBITMAP bitmap, bool beautify)
{
    if (!target || !bitmap) return nullptr;
    const auto key = GetD2DIconCacheKey(bitmap, beautify);
    const auto found = d2dIconCache_.find(key);
    if (found != d2dIconCache_.end()) return found->second.Get();
    auto uploaded = CreateD2DBitmapFromHBitmap(bitmap, beautify, true);
    if (!uploaded) return nullptr;
    auto* result = uploaded.Get(); d2dIconCache_[key] = std::move(uploaded); return result;
}

void DesktopApp::DrawIconBitmap(ID2D1RenderTarget* target,
    ID2D1Bitmap* bitmap, RECT destination, float opacity,
    std::uintptr_t ownerKey, bool preserveAspectRatio, bool shareWidgetBackdrop)
{
    if (!target || !bitmap || IsRectEmptyRect(destination))
        return;

    const D2D1_SIZE_U source = bitmap->GetPixelSize();
    const auto plan = snowdesktop::icon_bitmap_renderer::Prepare(
        static_cast<int>(source.width), static_cast<int>(source.height),
        destination, preserveAspectRatio);
    if (IsRectEmpty(&plan.bounds))
        return;

    const auto glass = iconGlassBackdrop_.find(bitmap);
    const auto styled = iconBitmapStyles_.find(bitmap);
    const auto& style = styled == iconBitmapStyles_.end() ? iconBeautifySettings_ : styled->second;
    const bool translucentMaterial = glass != iconGlassBackdrop_.end() && glass->second &&
        style.enabled && style.glassEnabled;
    if (translucentMaterial) RegisterIconBackdrop(target, plan.bounds, opacity, ownerKey, &style, shareWidgetBackdrop);
    snowdesktop::icon_bitmap_renderer::Draw(target, bitmap, plan, opacity, translucentMaterial);
    (void)snowdesktop::icon_shadow::SubjectScope::Draw(target, bitmap, ToD2DRect(plan.bounds), opacity);
}

void DesktopApp::RegisterIconBackdrop(ID2D1RenderTarget* target, RECT frame,
    float opacity, std::uintptr_t ownerKey, const snowdesktop::IconBeautifySettings* style, bool shareWidgetBackdrop)
{
    if (drawingIconAppearanceSource_ || dragPreviewCompositionPaintInProgress_ ||
        target == iconShadowRecorder_.Get()) return;
    frame = snowdesktop::ScopedIconBackdropPlacement::MapBounds(frame,
        snowdesktop::ScopedIconBackdropPlacement::Current(target));
    const auto& appearance = style ? *style : iconBeautifySettings_;
    if (snowdesktop::CollectionPopupIconMaterials::DrawScope::Collect(target, frame, opacity, appearance)) return;
    // Popup/quick-navigation backdrops are collected by their own animation
    // transaction. Icons inherit that panel rather than adding a second blur.
    if (renderingFloatingPopup_ || quickNavigation_->compositionPaintInProgress) return;
    DesktopBackdropCompositor* compositor = &desktopBackdropCompositor_;
    const bool parentSuppliesGlass = desktopWidgetCompositionDrawInProgress_ &&
        desktopWidgetBackdropRequestedDuringDraw_;
    auto contentClip = snowdesktop::ScopedIconBackdropClip::Current(target);
    if (shareWidgetBackdrop && !parentSuppliesGlass)
    {
        if (desktopWidgetIconBackdropsDrawing_ && opacity > 0.f)
            desktopWidgetIconBackdropsDrawing_->CollectShared({frame, appearance.shape,
                appearance.glassBlurRadius, std::move(contentClip), opacity});
        return;
    }
    if (desktopWidgetIconBackdropsDrawing_)
    {
        if (opacity > 0.0f)
            desktopWidgetIconBackdropsDrawing_->Collect({frame,
                appearance.shape, appearance.glassBlurRadius,
                opacity, parentSuppliesGlass, std::move(contentClip)});
        return;
    }
    if (renderingPersistentDockHost_)
    {
        auto& host = *renderingPersistentDockHost_;
        snowdesktop::PanelBackdropIcon icon{frame, appearance.shape,
            appearance.glassBlurRadius, std::move(contentClip), opacity};
        if (host.collectingPanelIcons && host.collectingMergedGlass)
        {
            if (opacity > 0.0f)
            {
                icon.Offset(virtualLeft_, virtualTop_);
                host.mergedGlassIcons.push_back(std::move(icon));
            }
            return;
        }
        compositor = &host.backdrop;
        icon.Offset(-host.sourceRect.left, -host.sourceRect.top);
        if (host.collectingPanelIcons && opacity > 0.0f &&
            compositor->CollectStagedPanelIcon(reinterpret_cast<std::uintptr_t>(host.container), icon)) return;
        frame = icon.frame;
        contentClip = std::move(icon.clip);
    }
    const auto key = ownerKey ? ownerKey | 1u : 0;
    snowdesktop::desktop_backdrop_update_rules::ReconcileIconPanel(*compositor,
        frame, appearance.shape, appearance.glassBlurRadius,
        opacity, key, parentSuppliesGlass, contentClip ? &*contentClip : nullptr);
}

void DesktopApp::ClearStyledIconCache()
{
    bitmapIconShadows_.Clear();
    preparedIconPixels_.Clear();
    for (const auto& [key, bitmap] : styledIconCache_)
    { (void)key; iconGlassBackdrop_.erase(bitmap.Get()); iconBitmapStyles_.erase(bitmap.Get()); }
    ClearDockAppearanceImages();
    styledIconCache_.clear(); iconStyleCache_.Clear();
}
ID2D1Bitmap* DesktopApp::GetStyledD2DBitmap(ID2D1RenderTarget* context, HBITMAP bitmap,
    const snowdesktop::IconBeautifySettings& requested, bool managedAlpha, bool nativeControlSource)
{
    if (!context || !bitmap) return nullptr;
    auto style = snowdesktop::icon_beautify::Normalize(requested);
    const auto token = iconStyleCache_.Get(style);
    const auto key = std::tuple{reinterpret_cast<std::uintptr_t>(bitmap), token, managedAlpha, nativeControlSource};
    const auto found = styledIconCache_.find(key);
    if (found != styledIconCache_.end()) return found->second.Get();
    const auto prepared = preparedIconPixels_.Take(bitmap);
    const bool preparedMatches = prepared && prepared->source == bitmap &&
        prepared->managedAlpha == managedAlpha && prepared->nativeControlSource == nativeControlSource &&
        prepared->subjectMaskRequested == iconShadows_.subject &&
        iconStyleCache_.Get(snowdesktop::icon_beautify::Normalize(prepared->style)) == token;
    auto uploaded = preparedMatches ? UploadStyledIconPixels(*prepared) :
        CreateStyledD2DBitmap(bitmap, style, managedAlpha, nativeControlSource);
    if (!uploaded) return nullptr;
    auto* result = uploaded.Get(); styledIconCache_[key] = std::move(uploaded); return result;
}
ID2D1Bitmap* DesktopApp::GetTargetIconBitmap(ID2D1RenderTarget* context, HBITMAP bitmap,
    std::wstring_view identity, bool media)
{
    return GetStyledD2DBitmap(context, bitmap, ResolveIconAppearance(identity, media));
}

namespace
{
template<class Paint>
ComPtr<ID2D1CommandList> RecordIconScene(ID2D1DeviceContext* recorder, Paint paint)
{
    ComPtr<ID2D1Image> previous;
    recorder->GetTarget(&previous);
    if (previous) return {};
    ComPtr<ID2D1CommandList> recording;
    if (FAILED(recorder->CreateCommandList(&recording))) return {};
    D2D1_MATRIX_3X2_F transform{};
    recorder->GetTransform(&transform);
    recorder->SetTarget(recording.Get());
    recorder->SetTransform(D2D1::Matrix3x2F::Identity());
    recorder->BeginDraw();
    paint();
    const HRESULT draw = recorder->EndDraw();
    recorder->SetTarget(nullptr);
    recorder->SetTransform(transform);
    return SUCCEEDED(draw) && SUCCEEDED(recording->Close()) ? recording : nullptr;
}

bool IconSceneOverlaps(const RECT& a, const RECT& b)
{
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

ComPtr<ID2D1Effect> CreateIconSceneBlur(ID2D1DeviceContext* context, ID2D1Image* ink, int radius, bool cached)
{
    ComPtr<ID2D1Effect> effect;
    if (!ink || FAILED(context->CreateEffect(CLSID_D2D1GaussianBlur, &effect))) return {};
    effect->SetInput(0, ink);
    (void)effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, static_cast<float>(radius));
    (void)effect->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED);
    if (cached) (void)effect->SetValue(D2D1_PROPERTY_CACHED, TRUE);
    return effect;
}
}

void snowdesktop::WidgetIconBackdrops::ClearRearScene()
{
    rearIcons_.clear();
    rearBounds_ = {};
    rearInk_.Reset();
    rearBlurs_.clear();
}

void snowdesktop::WidgetIconBackdrops::CollectRearIcon(ID2D1Bitmap* bitmap,
    const RECT& bounds, float opacity, bool depthSorted)
{
    if (!bitmap || IsRectEmpty(&bounds) || opacity <= 0.f) return;
    if (rearInk_ && !depthSorted) return; // The legacy sample pass follows the rear icon pass.
    rearIcons_.push_back({bitmap, bounds, opacity});
    UnionRect(&rearBounds_, &rearBounds_, &bounds);
}

void snowdesktop::WidgetIconBackdrops::DrawRearIconSample(ID2D1DeviceContext* context,
    ID2D1DeviceContext* recorder, const RECT& bounds, const RECT& clip, IconBeautifyShape shape,
    float blurRadius, float opacity, bool depthSorted)
{
    if (!recorder || recorder == context || rearIcons_.empty() || opacity <= 0.f) return;
    const int radius = static_cast<int>(std::lround(std::clamp(blurRadius, 0.f, 48.f)));
    RECT visible{};
    if (!radius || !IntersectRect(&visible, &bounds, &clip)) return;

    const auto recordInk = [&](const RECT* area) {
        return RecordIconScene(recorder, [&] {
            if (area) recorder->PushAxisAlignedClip(ToD2DRect(*area), D2D1_ANTIALIAS_MODE_ALIASED);
            for (const auto& icon : rearIcons_)
                if (!area || IconSceneOverlaps(*area, icon.bounds))
                    recorder->DrawBitmap(icon.bitmap.Get(), ToD2DRect(icon.bounds), icon.opacity,
                        D2D1_INTERPOLATION_MODE_LINEAR);
            if (area) recorder->PopAxisAlignedClip();
        });
    };

    ComPtr<ID2D1Effect> blur;
    if (depthSorted)
    {
        if (!IconSceneOverlaps(visible, rearBounds_) ||
            std::none_of(rearIcons_.begin(), rearIcons_.end(), [&](const auto& icon) {
                return IconSceneOverlaps(visible, icon.bounds);
            })) return;
        // Record only the neighborhood sampled by the glass under this icon.
        // Later icons sample a new prefix of the depth-ordered scene.
        RECT padded = visible, sampling{};
        InflateRect(&padded, radius*3, radius*3);
        if (!IntersectRect(&sampling, &padded, &clip)) return;
        const auto ink = recordInk(&sampling);
        blur = CreateIconSceneBlur(context, ink.Get(), radius, false);
    }
    else
    {
        RECT padded = rearBounds_;
        InflateRect(&padded, radius*3, radius*3);
        if (!IconSceneOverlaps(visible, padded)) return;
        if (!rearInk_) rearInk_ = recordInk(nullptr);
        auto& cached = rearBlurs_[radius];
        if (!cached) cached = CreateIconSceneBlur(context, rearInk_.Get(), radius, true);
        blur = cached;
    }
    if (!blur) return;
    ComPtr<ID2D1Factory> factory;
    context->GetFactory(&factory);
    ComPtr<ID2D1Geometry> local;
    const IconBackdropClip viewport{clip, {}};
    if (FAILED(CreateIconBackdropGeometry(factory.Get(), shape, bounds, &viewport, local))) return;
    ComPtr<ID2D1TransformedGeometry> geometry;
    if (FAILED(factory->CreateTransformedGeometry(local.Get(), D2D1::Matrix3x2F::Translation(
            static_cast<float>(bounds.left), static_cast<float>(bounds.top)), &geometry))) return;
    ComPtr<ID2D1SolidColorBrush> coverage;
    if (FAILED(recorder->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White, opacity), &coverage))) return;
    const auto mask = RecordIconScene(recorder, [&] { recorder->FillGeometry(geometry.Get(), coverage.Get()); });
    if (!mask) return;

    ComPtr<ID2D1Effect> sample;
    if (FAILED(context->CreateEffect(CLSID_D2D1Composite, &sample)) ||
        FAILED(sample->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_DESTINATION_IN))) return;
    sample->SetInputEffect(0, blur.Get());
    sample->SetInput(1, mask.Get());
    const auto destination = D2D1::Point2F(static_cast<float>(visible.left), static_cast<float>(visible.top));
    const auto source = ToD2DRect(visible);
    // Blend from the sharp scene to the blurred rear ink using the same
    // silhouette on both terms. The forward icon is painted after this pass.
    context->DrawImage(mask.Get(), destination, source, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_DESTINATION_OUT);
    context->DrawImage(sample.Get(), destination, source, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_PLUS);
}

bool DesktopApp::DrawLuaCollectionIcon(ID2D1DeviceContext* context, const LuaCollectionIconSource& source,
    RECT bounds, RECT clip, float opacity, LuaCollectionIconPass pass, ID2D1Bitmap* fallback)
{
    if (!iconBeautifySettings_.enabled || IsRectEmpty(&bounds)) return false;
    auto* scene = desktopWidgetIconBackdropsDrawing_;
    const bool depthSorted = pass == LuaCollectionIconPass::Depth;
    if (fallback)
    {
        if (scene && (depthSorted || pass == LuaCollectionIconPass::Rear))
            scene->CollectRearIcon(fallback, bounds, opacity, depthSorted);
        return false;
    }
    if (pass == LuaCollectionIconPass::Sample && !scene) return true;
    HBITMAP sourceBitmap = nullptr;
    bool media = false;
    if (!source.folderWidgetId.empty())
    {
        const auto index = FindWidgetIndexById(source.folderWidgetId);
        if (index >= widgets_.size() || source.folderIndex >= widgets_[index].folderEntries.size()) return false;
        const auto& entry = widgets_[index].folderEntries[source.folderIndex];
        if (entry.fullPath != source.key) return false;
        sourceBitmap = entry.iconBitmap;
        media = entry.iconIsMediaThumbnail;
    }
    else if (const auto index = FindItemIndexByKey(source.key); index < items_.size())
    {
        sourceBitmap = items_[index].iconBitmap;
        media = items_[index].iconIsMediaThumbnail;
    }
    auto* bitmap = GetSmallCustomIcon(context, source.key, bounds.right - bounds.left);
    if (!bitmap && sourceBitmap) bitmap = GetTargetIconBitmap(context, sourceBitmap, source.key, media);
    if (!bitmap) return false;
    if (scene && pass != LuaCollectionIconPass::Paint)
    {
        const auto size = bitmap->GetPixelSize();
        const auto plan = snowdesktop::icon_bitmap_renderer::Prepare(
            static_cast<int>(size.width), static_cast<int>(size.height), bounds, true);
        if (pass == LuaCollectionIconPass::Rear) scene->CollectRearIcon(bitmap, plan.bounds, opacity);
        else
        {
            const auto glass = iconGlassBackdrop_.find(bitmap);
            const auto styled = iconBitmapStyles_.find(bitmap);
            const auto& style = styled == iconBitmapStyles_.end() ? iconBeautifySettings_ : styled->second;
            if (glass != iconGlassBackdrop_.end() && glass->second && style.enabled && style.glassEnabled)
                scene->DrawRearIconSample(context, GetIconShadowRecorder(), plan.bounds, clip,
                    style.shape, style.glassBlurRadius, opacity, depthSorted);
            if (!depthSorted) return true;
            scene->CollectRearIcon(bitmap, plan.bounds, opacity, true);
        }
    }
    const snowdesktop::ScopedIconBackdropClip materialClip(context, clip);
    DrawIconBitmap(context, bitmap, bounds, opacity, 0, true, true);
    return true;
}

namespace
{
// Identities exist only during this UI-thread snapshot. No resource is retained
// and no pointer is treated as an identity across samples.
struct IconMemorySample
{
    size_t references = 0, unknownSize = 0;
    std::uint64_t bytes = 0;
    std::unordered_set<const void*> unique;

    void Add(HBITMAP bitmap, SIZE size)
    {
        if (!bitmap) return;
        ++references;
        if (!unique.insert(bitmap).second) return;
        if (size.cx <= 0 || size.cy <= 0) ++unknownSize;
        else bytes += static_cast<std::uint64_t>(size.cx) * size.cy * 4;
    }
    void Add(ID2D1Bitmap* bitmap)
    {
        if (!bitmap) return;
        ++references;
        if (!unique.insert(bitmap).second) return;
        const auto size = bitmap->GetPixelSize();
        bytes += static_cast<std::uint64_t>(size.width) * size.height * 4;
    }
};
}

void DesktopApp::RecordIconTextResources() const
{
    using snowdesktop::performance::Value;
    if (!snowdesktop::performance::Enabled()) return;
    snowdesktop::performance::Scope sample("profiler", "sample.icon_text_resources");
    const auto value = [](std::string_view module, const std::string& name, auto amount) {
        Value(module, name, {}, static_cast<double>(amount));
    };
    const auto sources = [&](const char* name, auto visit) {
        IconMemorySample usage;
        visit([&](HBITMAP bitmap, SIZE size) { usage.Add(bitmap, size); });
        const std::string prefix(name);
        value("native.icon.memory", prefix + "_source_references", usage.references);
        value("native.icon.memory", prefix + "_source_unique_count", usage.unique.size());
        value("native.icon.memory", prefix + "_source_unknown_size_count", usage.unknownSize);
        value("native.icon.memory", prefix + "_source_bgra_bytes_estimate", usage.bytes);
    };
    sources("desktop", [&](auto add) {
        for (const auto& item : items_) add(item.iconBitmap, item.iconBitmapSize);
    });
    sources("folder", [&](auto add) {
        for (const auto& widget : widgets_)
            for (const auto& entry : widget.folderEntries) add(entry.iconBitmap, entry.iconBitmapSize);
        for (const auto& entry : dockFolderPopupWidget_.folderEntries) add(entry.iconBitmap, entry.iconBitmapSize);
    });
    sources("dock_running", [&](auto add) {
        for (const auto& app : dockUnpinnedRunningApps_) add(app.iconBitmap, app.iconBitmapSize);
    });
    sources("quick_nav_app", [&](auto add) {
        for (const auto& app : quickNavigation_->appEntries) add(app.iconBitmap, app.iconBitmapSize);
    });
    sources("control", [&](auto add) {
        for (const auto& [key, source] : iconControlSources_)
        { (void)key; if (source) add(source->bitmap, source->size); }
    });
    sources("large_runtime", [&](auto add) {
        const auto asset = [&](const auto& source) {
            if (source) add(source->bitmap, SIZE{source->width, source->height});
        };
        for (const auto& [key, runtime] : largeIconRuntime_)
        { (void)key; asset(runtime.asset); for (const auto& preview : runtime.previews) asset(preview); }
    });
    sources("menu", [&](auto add) {
        for (const auto& entry : menuIconPool_) if (entry) add(entry->imageBitmap, SIZE{});
    });
    RecordIconLibraryResources();

    IconMemorySample allBitmaps;
    const auto bitmaps = [&](const char* name, auto visit) {
        IconMemorySample usage;
        visit([&](ID2D1Bitmap* bitmap) { usage.Add(bitmap); allBitmaps.Add(bitmap); });
        const std::string prefix(name);
        value("native.bitmap.memory", prefix + "_references", usage.references);
        value("native.bitmap.memory", prefix + "_unique_count", usage.unique.size());
        value("native.bitmap.memory", prefix + "_bgra_bytes_estimate", usage.bytes);
    };
    const auto mapBitmaps = [&](const char* name, const auto& cache) {
        bitmaps(name, [&](auto add) { for (const auto& [key, bitmap] : cache) { (void)key; add(bitmap.Get()); } });
    };
    mapBitmaps("legacy_icon", d2dIconCache_);
    mapBitmaps("styled_icon", styledIconCache_);
    mapBitmaps("placeholder", placeholderIconCache_);
    mapBitmaps("quick_nav_system", quickNavigation_->sysIconCache);
    mapBitmaps("quick_nav_app", quickNavigation_->appIconCache);
    bitmaps("grid_text_shadow", [&](auto add) { itemTitleRenderer_.VisitShadowBitmaps(false, add); });
    bitmaps("list_text_shadow", [&](auto add) { itemTitleRenderer_.VisitShadowBitmaps(true, add); });
    bitmaps("dock_appearance", [&](auto add) {
        for (const auto& [key, image] : dockAppearanceImages_) { (void)key; add(image.bitmap.Get()); }
    });
    bitmaps("dock_folder", [&](auto add) {
        dockFolderBitmapCache_.VisitValues([&](const auto& bitmap) { add(bitmap.Get()); });
    });
    bitmaps("reflection", [&](auto add) {
        iconReflectionCache_.VisitValues([&](const auto& bitmap) { add(bitmap.Get()); });
    });
    bitmaps("fixed", [&](auto add) {
        for (const auto& bitmap : quickNavigation_->actionIconCache) add(bitmap.Get());
        for (const auto& bitmap : demoIdentityIconBitmaps_) add(bitmap.Get());
        add(privacyFileIconBitmap_.Get()); add(privacyFolderIconBitmap_.Get()); add(shortcutArrowBitmap_.Get());
    });
    value("native.bitmap.memory", "observed_unique_count", allBitmaps.unique.size());
    value("native.bitmap.memory", "observed_unique_bgra_bytes_estimate", allBitmaps.bytes);
    value("native.icon.memory", "prepared_entries", preparedIconPixels_.Size());
    value("native.icon.memory", "prepared_payload_bytes", preparedIconPixels_.Bytes());
    value("native.icon.memory", "prepared_capacity_bytes", preparedIconPixels_.CapacityBytes());
    value("native.icon.memory", "style_metadata_entries", iconBitmapStyles_.size());
    value("native.icon.memory", "glass_metadata_entries", iconGlassBackdrop_.size());
    value("native.icon.memory", "fan_command_entries", popupFanIconDrawings_.size());

    size_t fanInput = 0;
    for (const auto& [key, layout] : popupFanTextLayouts_)
    { (void)layout; fanInput += key.size() * sizeof(wchar_t); }
    const auto grid = itemTitleRenderer_.GetLayoutCacheUsage(false);
    const auto list = itemTitleRenderer_.GetLayoutCacheUsage(true);
    value("native.text.memory", "grid_layout_entries", grid.entries);
    value("native.text.memory", "grid_layout_input_bytes", grid.inputBytes);
    value("native.text.memory", "list_layout_entries", list.entries);
    value("native.text.memory", "list_layout_input_bytes", list.inputBytes);
    value("native.text.memory", "fan_layout_entries", popupFanTextLayouts_.size());
    value("native.text.memory", "fan_layout_input_bytes", fanInput);
    const auto masks = snowdesktop::icon_beautify::TryGetMaskCacheStatistics();
    value("native.icon.memory", "mask_sample_available", masks.available ? 1 : 0);
    if (masks.available)
    {
        value("native.icon.memory", "mask_entries", masks.entries);
        value("native.icon.memory", "mask_payload_bytes", masks.payloadBytes);
        value("native.icon.memory", "mask_capacity_bytes", masks.capacityBytes);
    }
}
