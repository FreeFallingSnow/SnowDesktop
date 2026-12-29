#include "icons/icon_hbitmap_pixels.h"
#include "icons/icon_bitmap_renderer.h"
#include "icons/icon_backdrop_geometry.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/utils.h"
#include "app/render/desktop_backdrop_update_rules.h"
#include "icons/large_icon_assets.h"
#include "app/dock/persistent_dock_host.h"
#include "desktop_backdrop_update_rules.h"
#include "diagnostics/performance_trace.h"
#include <algorithm>
#include <d2d1effects.h>

// HBITMAP analysis, icon beautification and Direct2D bitmap caching.

namespace
{
    struct IconVisibleBounds
    {
        bool hasVisiblePixels = false;
        int left = 0;
        int top = 0;
        int right = 0;
        int bottom = 0;
    };

    struct IconBackgroundColor
    {
        int r = 246;
        int g = 247;
        int b = 250;
    };

    std::uint8_t PixelA(std::uint32_t pixel)
    {
        return static_cast<std::uint8_t>((pixel >> 24) & 0xff);
    }

    std::uint32_t PackBgra(int b, int g, int r, int a)
    {
        return (static_cast<std::uint32_t>(std::clamp(a, 0, 255)) << 24) |
            (static_cast<std::uint32_t>(std::clamp(r, 0, 255)) << 16) |
            (static_cast<std::uint32_t>(std::clamp(g, 0, 255)) << 8) |
            static_cast<std::uint32_t>(std::clamp(b, 0, 255));
    }

    std::uint32_t PackPremultipliedRgb(int r, int g, int b, int a)
    {
        return PackBgra(
            (b * a + 127) / 255,
            (g * a + 127) / 255,
            (r * a + 127) / 255,
            a);
    }

    IconVisibleBounds AnalyzeIconVisibleBounds(const std::vector<std::uint32_t>& pixels,
        int width, int height)
    {
        IconVisibleBounds bounds{};
        bounds.left = width;
        bounds.top = height;
        bounds.right = -1;
        bounds.bottom = -1;

        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                const std::uint8_t a = PixelA(pixels[static_cast<size_t>(y) * width + x]);
                if (a > 16)
                {
                    bounds.hasVisiblePixels = true;
                    bounds.left = std::min(bounds.left, x);
                    bounds.top = std::min(bounds.top, y);
                    bounds.right = std::max(bounds.right, x);
                    bounds.bottom = std::max(bounds.bottom, y);
                }
            }
        }

        return bounds;
    }

    bool DetectSolidEdgeBackground(const std::vector<std::uint32_t>& pixels,
        int width, int height, IconBackgroundColor& color)
    {
        const auto detected = snowdesktop::icon_beautify::DetectPlateFill(pixels, width, height);
        if (!detected) return false;
        color = {detected->r, detected->g, detected->b};
        return true;
    }

    int RoundedRectMaskAlpha(int x, int y, int width, int height, float radius)
    {
        const float px = static_cast<float>(x) + 0.5f;
        const float py = static_cast<float>(y) + 0.5f;
        const float left = radius;
        const float top = radius;
        const float right = static_cast<float>(width) - radius;
        const float bottom = static_cast<float>(height) - radius;

        float dx = 0.0f;
        if (px < left) dx = left - px;
        else if (px > right) dx = px - right;

        float dy = 0.0f;
        if (py < top) dy = top - py;
        else if (py > bottom) dy = py - bottom;

        // Superellipse corner: the larger radius offsets the softer continuous curve.
        const float distance = std::pow(
            std::pow(dx, kIconBeautifyCornerExponent) +
                std::pow(dy, kIconBeautifyCornerExponent),
            1.0f / kIconBeautifyCornerExponent);
        const float coverage = std::clamp(radius + 0.5f - distance, 0.0f, 1.0f);
        return static_cast<int>(std::round(coverage * 255.0f));
    }

    std::uint32_t ScalePremultipliedPixel(std::uint32_t pixel, int scale)
    {
        if (scale <= 0 || PixelA(pixel) == 0)
            return 0;
        if (scale >= 255)
            return pixel;

        const int b = static_cast<int>(pixel & 0xff);
        const int g = static_cast<int>((pixel >> 8) & 0xff);
        const int r = static_cast<int>((pixel >> 16) & 0xff);
        const int a = static_cast<int>((pixel >> 24) & 0xff);
        return PackBgra(
            (b * scale + 127) / 255,
            (g * scale + 127) / 255,
            (r * scale + 127) / 255,
            (a * scale + 127) / 255);
    }

    std::uint32_t SourceOverPremultiplied(std::uint32_t src, std::uint32_t dst)
    {
        const int sa = PixelA(src);
        if (sa == 0) return dst;
        if (sa == 255) return src;

        const int inv = 255 - sa;
        const int sb = static_cast<int>(src & 0xff);
        const int sg = static_cast<int>((src >> 8) & 0xff);
        const int sr = static_cast<int>((src >> 16) & 0xff);
        const int db = static_cast<int>(dst & 0xff);
        const int dg = static_cast<int>((dst >> 8) & 0xff);
        const int dr = static_cast<int>((dst >> 16) & 0xff);
        const int da = PixelA(dst);

        return PackBgra(
            sb + (db * inv + 127) / 255,
            sg + (dg * inv + 127) / 255,
            sr + (dr * inv + 127) / 255,
            sa + (da * inv + 127) / 255);
    }

    std::uint32_t SampleBgraBilinear(const std::vector<std::uint32_t>& pixels,
        int width, int height, float x, float y)
    {
        x = std::clamp(x, 0.0f, static_cast<float>(std::max(0, width - 1)));
        y = std::clamp(y, 0.0f, static_cast<float>(std::max(0, height - 1)));

        const int x0 = static_cast<int>(std::floor(x));
        const int y0 = static_cast<int>(std::floor(y));
        const int x1 = std::min(width - 1, x0 + 1);
        const int y1 = std::min(height - 1, y0 + 1);
        const float fx = x - static_cast<float>(x0);
        const float fy = y - static_cast<float>(y0);

        const std::uint32_t p00 = pixels[static_cast<size_t>(y0) * width + x0];
        const std::uint32_t p10 = pixels[static_cast<size_t>(y0) * width + x1];
        const std::uint32_t p01 = pixels[static_cast<size_t>(y1) * width + x0];
        const std::uint32_t p11 = pixels[static_cast<size_t>(y1) * width + x1];

        auto channel = [&](int shift) {
            const float c00 = static_cast<float>((p00 >> shift) & 0xff);
            const float c10 = static_cast<float>((p10 >> shift) & 0xff);
            const float c01 = static_cast<float>((p01 >> shift) & 0xff);
            const float c11 = static_cast<float>((p11 >> shift) & 0xff);
            const float top = c00 + (c10 - c00) * fx;
            const float bottom = c01 + (c11 - c01) * fx;
            return static_cast<int>(std::round(top + (bottom - top) * fy));
        };

        return PackBgra(channel(0), channel(8), channel(16), channel(24));
    }

    struct IconBackgroundPaint
    {
        IconBackgroundColor start{};
        IconBackgroundColor end{};
        IconBackgroundColor border{};
        int opacity = 255;
        bool gradient = false;
        int gradientDirection = 0;
    };

    int IconColorLuma(const IconBackgroundColor& color)
    {
        return (color.r * 299 + color.g * 587 + color.b * 114) / 1000;
    }

    IconBackgroundColor MixIconColor(
        const IconBackgroundColor& start,
        const IconBackgroundColor& end,
        float amount)
    {
        amount = std::clamp(amount, 0.0f, 1.0f);
        return IconBackgroundColor{
            std::clamp(static_cast<int>(std::round(
                static_cast<float>(start.r) + static_cast<float>(end.r - start.r) * amount)), 0, 255),
            std::clamp(static_cast<int>(std::round(
                static_cast<float>(start.g) + static_cast<float>(end.g - start.g) * amount)), 0, 255),
            std::clamp(static_cast<int>(std::round(
                static_cast<float>(start.b) + static_cast<float>(end.b - start.b) * amount)), 0, 255)
        };
    }

    IconBackgroundColor AutoIconBorderColor(
        const IconBackgroundColor& start,
        const IconBackgroundColor& end)
    {
        const IconBackgroundColor mid = MixIconColor(start, end, 0.5f);
        const int delta = IconColorLuma(mid) >= 128 ? -34 : 34;
        return IconBackgroundColor{
            std::clamp(mid.r + delta, 0, 255),
            std::clamp(mid.g + delta, 0, 255),
            std::clamp(mid.b + delta, 0, 255)
        };
    }

    IconBackgroundColor IconColorFromFloats(float r, float g, float b)
    {
        return IconBackgroundColor{
            std::clamp(static_cast<int>(std::round(std::clamp(r, 0.0f, 1.0f) * 255.0f)), 0, 255),
            std::clamp(static_cast<int>(std::round(std::clamp(g, 0.0f, 1.0f) * 255.0f)), 0, 255),
            std::clamp(static_cast<int>(std::round(std::clamp(b, 0.0f, 1.0f) * 255.0f)), 0, 255)
        };
    }

    void FillRoundedIconBackground(std::vector<std::uint32_t>& output,
        int width,
        int height,
        float radius,
        const IconBackgroundPaint& paint)
    {
        for (int y = 0; y < height; ++y)
        {
            const float yT = height > 1
                ? static_cast<float>(y) / static_cast<float>(height - 1)
                : 0.0f;
            for (int x = 0; x < width; ++x)
            {
                const float xT = width > 1
                    ? static_cast<float>(x) / static_cast<float>(width - 1)
                    : 0.0f;
                float gradientT = 0.0f;
                if (paint.gradient)
                {
                    switch (paint.gradientDirection)
                    {
                    case 1: gradientT = xT; break;
                    case 2: gradientT = (xT + yT) * 0.5f; break;
                    case 3: gradientT = (xT + (1.0f - yT)) * 0.5f; break;
                    default: gradientT = yT; break;
                    }
                }
                const IconBackgroundColor fill = MixIconColor(paint.start, paint.end, gradientT);
                const int mask = RoundedRectMaskAlpha(x, y, width, height, radius);
                const int innerWidth = std::max(1, width - 2);
                const int innerHeight = std::max(1, height - 2);
                const int innerMask = RoundedRectMaskAlpha(
                    x - 1, y - 1, innerWidth, innerHeight, std::max(1.0f, radius - 1.0f));
                const float borderMix = mask > 0
                    ? static_cast<float>(std::clamp(mask - innerMask, 0, 255)) / static_cast<float>(mask)
                    : 0.0f;
                const int r = static_cast<int>(std::round(
                    static_cast<float>(fill.r) + static_cast<float>(paint.border.r - fill.r) * borderMix));
                const int g = static_cast<int>(std::round(
                    static_cast<float>(fill.g) + static_cast<float>(paint.border.g - fill.g) * borderMix));
                const int b = static_cast<int>(std::round(
                    static_cast<float>(fill.b) + static_cast<float>(paint.border.b - fill.b) * borderMix));
                const int alpha = (mask * paint.opacity + 127) / 255;
                output[static_cast<size_t>(y) * width + x] = PackPremultipliedRgb(r, g, b, alpha);
            }
        }
    }

    void ApplyRoundedIconOutline(std::vector<std::uint32_t>& output,
        int width,
        int height,
        float radius,
        IconBackgroundColor stroke,
        int opacity)
    {
        const int innerWidth = std::max(1, width - 2);
        const int innerHeight = std::max(1, height - 2);
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                const int mask = RoundedRectMaskAlpha(x, y, width, height, radius);
                if (mask <= 0)
                    continue;

                const int innerMask = RoundedRectMaskAlpha(
                    x - 1, y - 1, innerWidth, innerHeight, std::max(1.0f, radius - 1.0f));
                const int edgeAlpha = std::clamp(mask - innerMask, 0, 255);
                if (edgeAlpha <= 0)
                    continue;

                const int alpha = (edgeAlpha * opacity + 127) / 255;
                std::uint32_t& dst = output[static_cast<size_t>(y) * width + x];
                dst = SourceOverPremultiplied(
                    PackPremultipliedRgb(stroke.r, stroke.g, stroke.b, alpha),
                    dst);
            }
        }
    }

    struct IconShadowPass
    {
        int dx = 0;
        int dy = 0;
        int opacity = 0;
    };

    std::uint32_t MakeIconSourceShadow(std::uint32_t sampled, int mask, int opacity)
    {
        if (mask <= 0 || opacity <= 0)
            return 0;

        const int alpha = PixelA(sampled);
        if (alpha <= 0)
            return 0;

        const int shadowAlpha = (alpha * mask * opacity + 255 * 255 / 2) / (255 * 255);
        return PackPremultipliedRgb(48, 58, 72, shadowAlpha);
    }

    std::vector<std::uint32_t> BeautifyIconPixels(
        const std::vector<std::uint32_t>& source,
        int width,
        int height,
        const IconBackgroundPaint& backgroundPaint,
        float cornerRadius,
        bool smartRecognitionEnabled)
    {
        const IconVisibleBounds bounds = AnalyzeIconVisibleBounds(source, width, height);
        if (!bounds.hasVisiblePixels)
            return source;

        const float radius = cornerRadius;
        IconBackgroundColor edgeFill{};
        const bool clipWithEdgeFill = smartRecognitionEnabled &&
            DetectSolidEdgeBackground(source, width, height, edgeFill);
        std::vector<std::uint32_t> output(static_cast<size_t>(width) * static_cast<size_t>(height), 0);

        if (clipWithEdgeFill)
        {
            const std::uint32_t background = PackPremultipliedRgb(edgeFill.r, edgeFill.g, edgeFill.b, 255);
            for (int y = 0; y < height; ++y)
            {
                for (int x = 0; x < width; ++x)
                {
                    const int mask = RoundedRectMaskAlpha(x, y, width, height, radius);
                    const std::uint32_t composed = SourceOverPremultiplied(
                        source[static_cast<size_t>(y) * width + x], background);
                    output[static_cast<size_t>(y) * width + x] =
                        ScalePremultipliedPixel(composed, mask);
                }
            }
            if (IconColorLuma(edgeFill) >= 232)
            {
                ApplyRoundedIconOutline(output, width, height, radius,
                    IconBackgroundColor{ 190, 199, 214 }, 150);
            }
            return output;
        }

        FillRoundedIconBackground(output, width, height, radius, backgroundPaint);

        const int sourceW = std::max(1, bounds.right - bounds.left + 1);
        const int sourceH = std::max(1, bounds.bottom - bounds.top + 1);
        const int padding = std::max(5, static_cast<int>(std::round(std::min(width, height) * 0.16f)));
        const int maxW = std::max(1, width - padding * 2);
        const int maxH = std::max(1, height - padding * 2);
        const float scale = std::min(
            static_cast<float>(maxW) / static_cast<float>(sourceW),
            static_cast<float>(maxH) / static_cast<float>(sourceH));
        const int destW = std::max(1, static_cast<int>(std::round(sourceW * scale)));
        const int destH = std::max(1, static_cast<int>(std::round(sourceH * scale)));
        const int destLeft = (width - destW) / 2;
        const int destTop = (height - destH) / 2;

        constexpr IconShadowPass kShadowPasses[] = {
            { 0, 1, 42 },
            { -1, 1, 22 },
            { 1, 1, 22 },
            { 0, 2, 18 },
            { -1, 0, 14 },
            { 1, 0, 14 },
            { 0, -1, 10 },
        };

        for (int y = 0; y < destH; ++y)
        {
            for (int x = 0; x < destW; ++x)
            {
                const float sx = static_cast<float>(bounds.left) +
                    ((static_cast<float>(x) + 0.5f) / static_cast<float>(destW)) *
                    static_cast<float>(sourceW) - 0.5f;
                const float sy = static_cast<float>(bounds.top) +
                    ((static_cast<float>(y) + 0.5f) / static_cast<float>(destH)) *
                    static_cast<float>(sourceH) - 0.5f;
                const std::uint32_t sampled = SampleBgraBilinear(source, width, height, sx, sy);
                if (PixelA(sampled) == 0)
                    continue;

                const int outX = destLeft + x;
                const int outY = destTop + y;
                for (const IconShadowPass& pass : kShadowPasses)
                {
                    const int shadowX = outX + pass.dx;
                    const int shadowY = outY + pass.dy;
                    if (shadowX < 0 || shadowY < 0 || shadowX >= width || shadowY >= height)
                        continue;

                    const int mask = RoundedRectMaskAlpha(shadowX, shadowY, width, height, radius);
                    std::uint32_t shadow = MakeIconSourceShadow(sampled, mask, pass.opacity);
                    std::uint32_t& dst = output[static_cast<size_t>(shadowY) * width + shadowX];
                    dst = SourceOverPremultiplied(shadow, dst);
                }
            }
        }

        for (int y = 0; y < destH; ++y)
        {
            for (int x = 0; x < destW; ++x)
            {
                const float sx = static_cast<float>(bounds.left) +
                    ((static_cast<float>(x) + 0.5f) / static_cast<float>(destW)) *
                    static_cast<float>(sourceW) - 0.5f;
                const float sy = static_cast<float>(bounds.top) +
                    ((static_cast<float>(y) + 0.5f) / static_cast<float>(destH)) *
                    static_cast<float>(sourceH) - 0.5f;
                std::uint32_t sampled = SampleBgraBilinear(source, width, height, sx, sy);

                const int outX = destLeft + x;
                const int outY = destTop + y;
                if (outX < 0 || outY < 0 || outX >= width || outY >= height)
                    continue;

                const int mask = RoundedRectMaskAlpha(outX, outY, width, height, radius);
                sampled = ScalePremultipliedPixel(sampled, mask);
                std::uint32_t& dst = output[static_cast<size_t>(outY) * width + outX];
                dst = SourceOverPremultiplied(sampled, dst);
            }
        }

        return output;
    }
}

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
