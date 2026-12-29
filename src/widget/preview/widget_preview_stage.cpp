#include "widget_preview_stage.h"
#include "ui/render/blur_sampling_bounds.h"
#include "widget_wallpaper_pixels.h"
#include "ui/render/acrylic_noise_asset.h"
#include "ui/render/smooth_corner_geometry.h"
#include "theme/flat_glass_rim.h"
#include "widget/view/widget_composition_layer_rules.h"

#include <d2d1effects.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <mutex>
#include <string>

namespace snowdesktop::widget_preview
{
namespace
{
using Microsoft::WRL::ComPtr;

struct ScopedCom
{
    ScopedCom()
        : result(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
    }

    ~ScopedCom()
    {
        if (result == S_OK || result == S_FALSE)
            CoUninitialize();
    }

    HRESULT result = E_FAIL;
};

Wallpaper DecodeWallpaperFile(const std::filesystem::path& path)
{
    Wallpaper result;
    if (path.empty()) return result;

    ScopedCom com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
        return result;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr,
            GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        !decoder ||
        FAILED(decoder->GetFrame(0, &frame)) || !frame ||
        FAILED(factory->CreateFormatConverter(&converter)) || !converter ||
        FAILED(converter->Initialize(frame.Get(),
            GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
            0.0, WICBitmapPaletteTypeCustom)))
    {
        return result;
    }
    return DecodeWallpaperPixels(converter.Get());
}

Wallpaper DefaultWallpaperSource()
{
    Wallpaper result;
    result.width = 640;
    result.height = 360;
    result.pixels.resize(static_cast<std::size_t>(result.width) *
        result.height);
    for (int y = 0; y < result.height; ++y)
    {
        const float ny = static_cast<float>(y) /
            static_cast<float>(result.height - 1);
        for (int x = 0; x < result.width; ++x)
        {
            const float nx = static_cast<float>(x) /
                static_cast<float>(result.width - 1);
            const auto glow = [](float xValue, float yValue,
                                  float centerX, float centerY,
                                  float spread) {
                const float dx = xValue - centerX;
                const float dy = yValue - centerY;
                return std::exp(-(dx * dx + dy * dy) / spread);
            };
            const float blueGlow = glow(nx, ny, 0.20f, 0.18f, 0.15f);
            const float tealGlow = glow(nx, ny, 0.84f, 0.72f, 0.20f);
            const float warmGlow = glow(nx, ny, 0.72f, 0.12f, 0.10f);
            const auto channel = [](float value) {
                return static_cast<unsigned>(std::lround(
                    std::clamp(value, 0.0f, 255.0f)));
            };
            const unsigned red = channel(24.0f + 20.0f * blueGlow +
                14.0f * warmGlow + 4.0f * nx);
            const unsigned green = channel(30.0f + 34.0f * tealGlow +
                16.0f * blueGlow + 5.0f * (1.0f - ny));
            const unsigned blue = channel(42.0f + 54.0f * blueGlow +
                26.0f * tealGlow + 7.0f * warmGlow);
            result.pixels[static_cast<std::size_t>(y) * result.width + x] =
                0xff000000u | blue | (green << 8) | (red << 16);
        }
    }
    return result;
}

std::uint8_t Channel(std::uint32_t pixel, unsigned shift)
{
    return static_cast<std::uint8_t>((pixel >> shift) & 0xffu);
}

std::uint32_t SampleBilinear(
    const Wallpaper& source, float sourceX, float sourceY)
{
    sourceX = std::clamp(sourceX, 0.0f,
        static_cast<float>(source.width - 1));
    sourceY = std::clamp(sourceY, 0.0f,
        static_cast<float>(source.height - 1));
    const int x0 = static_cast<int>(std::floor(sourceX));
    const int y0 = static_cast<int>(std::floor(sourceY));
    const int x1 = std::min(x0 + 1, source.width - 1);
    const int y1 = std::min(y0 + 1, source.height - 1);
    const float tx = sourceX - static_cast<float>(x0);
    const float ty = sourceY - static_cast<float>(y0);
    const auto pixelAt = [&](int x, int y) {
        return source.pixels[static_cast<std::size_t>(y) *
            source.width + x];
    };
    const std::uint32_t samples[] = {
        pixelAt(x0, y0), pixelAt(x1, y0),
        pixelAt(x0, y1), pixelAt(x1, y1) };
    const float weights[] = {
        (1.0f - tx) * (1.0f - ty), tx * (1.0f - ty),
        (1.0f - tx) * ty, tx * ty };
    std::uint32_t result = 0xff000000u;
    for (const unsigned shift : { 0u, 8u, 16u })
    {
        float value = 0.0f;
        for (std::size_t index = 0; index < 4; ++index)
            value += static_cast<float>(Channel(samples[index], shift)) *
                weights[index];
        result |= static_cast<std::uint32_t>(
            std::lround(std::clamp(value, 0.0f, 255.0f))) << shift;
    }
    return result;
}

D2D1_RECT_F ToD2DRect(const RECT& rect)
{
    return D2D1::RectF(static_cast<float>(rect.left),
        static_cast<float>(rect.top), static_cast<float>(rect.right),
        static_cast<float>(rect.bottom));
}
}

Wallpaper LoadWallpaperImage(const std::filesystem::path& path)
{
    return DecodeWallpaperFile(path);
}

WallpaperPosition WallpaperPositionFromLegacySettings(
    int wallpaperStyle, bool tileWallpaper)
{
    if (tileWallpaper) return WallpaperPosition::Tile;
    switch (wallpaperStyle)
    {
    case 2:
        return WallpaperPosition::Stretch;
    case 6:
        return WallpaperPosition::Fit;
    case 10:
        return WallpaperPosition::Fill;
    case 22:
        return WallpaperPosition::Span;
    case 0:
    default:
        return WallpaperPosition::Center;
    }
}

std::uint64_t WallpaperFingerprint(const Wallpaper& wallpaper)
{
    if (wallpaper.width <= 0 || wallpaper.height <= 0 ||
        wallpaper.pixels.empty())
        return 0;
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](std::uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix(static_cast<std::uint64_t>(wallpaper.width));
    mix(static_cast<std::uint64_t>(wallpaper.height));
    const std::size_t step = std::max<std::size_t>(
        1, wallpaper.pixels.size() / 4096);
    for (std::size_t index = 0; index < wallpaper.pixels.size();
         index += step)
        mix(wallpaper.pixels[index]);
    mix(wallpaper.pixels.back());
    return hash;
}

bool WallpaperIsLight(const Wallpaper& wallpaper)
{
    if (wallpaper.pixels.empty()) return false;
    std::uint64_t luminance = 0;
    std::size_t samples = 0;
    const std::size_t step = std::max<std::size_t>(
        1, wallpaper.pixels.size() / 4096);
    for (std::size_t index = 0; index < wallpaper.pixels.size();
         index += step)
    {
        const std::uint32_t pixel = wallpaper.pixels[index];
        const unsigned blue = pixel & 0xffu;
        const unsigned green = (pixel >> 8) & 0xffu;
        const unsigned red = (pixel >> 16) & 0xffu;
        luminance += 54u * red + 183u * green + 19u * blue;
        ++samples;
    }
    return samples > 0 && luminance / samples > 150u * 256u;
}

Wallpaper GenerateWallpaper(int width, int height, bool lightTheme)
{
    return GenerateWallpaper(width, height, lightTheme, {});
}

Wallpaper GenerateWallpaper(int width, int height, bool lightTheme,
    const WallpaperViewport& viewport)
{
    (void)lightTheme;
    static const Wallpaper source = DefaultWallpaperSource();
    return GenerateWallpaper(source, width, height, viewport);
}

Wallpaper GenerateWallpaper(const Wallpaper& source, int width, int height,
    const WallpaperViewport& viewport)
{
    Wallpaper wallpaper;
    if (width <= 0 || height <= 0)
        return wallpaper;
    if (source.width <= 0 || source.height <= 0 || source.pixels.empty() ||
        source.pixels.size() < static_cast<std::size_t>(source.width) *
            source.height)
        return wallpaper;
    wallpaper.width = width;
    wallpaper.height = height;
    wallpaper.pixels.resize(static_cast<std::size_t>(width) * height);
    const int canvasWidth = viewport.canvasWidth > 0
        ? viewport.canvasWidth : width;
    const int canvasHeight = viewport.canvasHeight > 0
        ? viewport.canvasHeight : height;
    const float scale = std::max(
        static_cast<float>(canvasWidth) / source.width,
        static_cast<float>(canvasHeight) / source.height);
    const float visibleWidth = static_cast<float>(canvasWidth) / scale;
    const float visibleHeight = static_cast<float>(canvasHeight) / scale;
    const float sourceLeft =
        (static_cast<float>(source.width) - visibleWidth) * 0.5f;
    const float sourceTop =
        (static_cast<float>(source.height) - visibleHeight) * 0.5f;
    for (int y = 0; y < height; ++y)
    {
        const float normalizedY =
            (static_cast<float>(viewport.offsetY + y) + 0.5f) /
            static_cast<float>(canvasHeight);
        for (int x = 0; x < width; ++x)
        {
            const float normalizedX =
                (static_cast<float>(viewport.offsetX + x) + 0.5f) /
                static_cast<float>(canvasWidth);
            wallpaper.pixels[static_cast<std::size_t>(y) * width + x] =
                SampleBilinear(source,
                    sourceLeft + normalizedX * visibleWidth - 0.5f,
                    sourceTop + normalizedY * visibleHeight - 0.5f);
        }
    }
    return wallpaper;
}

Wallpaper RenderWallpaperRegion(const Wallpaper& source,
    const RECT& canvasBounds, const RECT& targetBounds,
    WallpaperPosition position, std::uint32_t backgroundColor)
{
    Wallpaper result;
    const int canvasWidth = canvasBounds.right - canvasBounds.left;
    const int canvasHeight = canvasBounds.bottom - canvasBounds.top;
    const int targetWidth = targetBounds.right - targetBounds.left;
    const int targetHeight = targetBounds.bottom - targetBounds.top;
    if (canvasWidth <= 0 || canvasHeight <= 0 || targetWidth <= 0 ||
        targetHeight <= 0 || source.width <= 0 || source.height <= 0 ||
        source.pixels.size() < static_cast<std::size_t>(source.width) *
            source.height)
    {
        return result;
    }

    result.width = targetWidth;
    result.height = targetHeight;
    result.pixels.assign(static_cast<std::size_t>(targetWidth) *
        targetHeight, backgroundColor | 0xff000000u);

    if (position == WallpaperPosition::Tile)
    {
        const auto positiveRemainder = [](int value, int divisor) {
            const int remainder = value % divisor;
            return remainder < 0 ? remainder + divisor : remainder;
        };
        for (int y = 0; y < targetHeight; ++y)
        {
            const int screenY = targetBounds.top + y;
            if (screenY < canvasBounds.top || screenY >= canvasBounds.bottom)
                continue;
            const int sourceY = positiveRemainder(
                screenY - canvasBounds.top, source.height);
            for (int x = 0; x < targetWidth; ++x)
            {
                const int screenX = targetBounds.left + x;
                if (screenX < canvasBounds.left ||
                    screenX >= canvasBounds.right)
                    continue;
                const int sourceX = positiveRemainder(
                    screenX - canvasBounds.left, source.width);
                result.pixels[static_cast<std::size_t>(y) * targetWidth + x] =
                    source.pixels[static_cast<std::size_t>(sourceY) *
                        source.width + sourceX] | 0xff000000u;
            }
        }
        return result;
    }

    float destinationWidth = static_cast<float>(source.width);
    float destinationHeight = static_cast<float>(source.height);
    if (position == WallpaperPosition::Stretch)
    {
        destinationWidth = static_cast<float>(canvasWidth);
        destinationHeight = static_cast<float>(canvasHeight);
    }
    else if (position == WallpaperPosition::Fit ||
             position == WallpaperPosition::Fill ||
             position == WallpaperPosition::Span)
    {
        const float horizontalScale = static_cast<float>(canvasWidth) /
            static_cast<float>(source.width);
        const float verticalScale = static_cast<float>(canvasHeight) /
            static_cast<float>(source.height);
        const float scale = position == WallpaperPosition::Fit
            ? std::min(horizontalScale, verticalScale)
            : std::max(horizontalScale, verticalScale);
        destinationWidth *= scale;
        destinationHeight *= scale;
    }
    const float destinationLeft = static_cast<float>(canvasBounds.left) +
        (static_cast<float>(canvasWidth) - destinationWidth) * 0.5f;
    const float destinationTop = static_cast<float>(canvasBounds.top) +
        (static_cast<float>(canvasHeight) - destinationHeight) * 0.5f;

    for (int y = 0; y < targetHeight; ++y)
    {
        const float screenY = static_cast<float>(targetBounds.top + y) + 0.5f;
        if (screenY < destinationTop ||
            screenY >= destinationTop + destinationHeight ||
            screenY < static_cast<float>(canvasBounds.top) ||
            screenY >= static_cast<float>(canvasBounds.bottom))
            continue;
        const float sourceY =
            (screenY - destinationTop) * source.height /
                destinationHeight - 0.5f;
        for (int x = 0; x < targetWidth; ++x)
        {
            const float screenX =
                static_cast<float>(targetBounds.left + x) + 0.5f;
            if (screenX < destinationLeft ||
                screenX >= destinationLeft + destinationWidth ||
                screenX < static_cast<float>(canvasBounds.left) ||
                screenX >= static_cast<float>(canvasBounds.right))
                continue;
            const float sourceX =
                (screenX - destinationLeft) * source.width /
                    destinationWidth - 0.5f;
            result.pixels[static_cast<std::size_t>(y) * targetWidth + x] =
                SampleBilinear(source, sourceX, sourceY);
        }
    }
    return result;
}

Wallpaper CropWallpaper(const Wallpaper& source, const RECT& sourceBounds,
    const RECT& targetBounds)
{
    Wallpaper result;
    const int sourceWidth = sourceBounds.right - sourceBounds.left;
    const int sourceHeight = sourceBounds.bottom - sourceBounds.top;
    const int targetWidth = targetBounds.right - targetBounds.left;
    const int targetHeight = targetBounds.bottom - targetBounds.top;
    if (sourceWidth <= 0 || sourceHeight <= 0 || targetWidth <= 0 ||
        targetHeight <= 0 || source.width != sourceWidth ||
        source.height != sourceHeight ||
        source.pixels.size() < static_cast<std::size_t>(sourceWidth) *
            sourceHeight || targetBounds.left < sourceBounds.left ||
        targetBounds.top < sourceBounds.top ||
        targetBounds.right > sourceBounds.right ||
        targetBounds.bottom > sourceBounds.bottom)
        return result;
    result.width = targetWidth;
    result.height = targetHeight;
    result.pixels.resize(static_cast<std::size_t>(targetWidth) *
        targetHeight);
    const int sourceX = targetBounds.left - sourceBounds.left;
    const int sourceY = targetBounds.top - sourceBounds.top;
    for (int y = 0; y < targetHeight; ++y)
    {
        const auto* row = source.pixels.data() +
            static_cast<std::size_t>(sourceY + y) * sourceWidth + sourceX;
        std::copy_n(row, targetWidth, result.pixels.data() +
            static_cast<std::size_t>(y) * targetWidth);
    }
    return result;
}

const AcrylicNoisePixels& GenerateAcrylicNoise(bool /*lightTheme*/)
{
    // Decode the original, embedded PNG once on the heap. A 256x256 BGRA tile
    // must not create large return-value copies on render/test thread stacks.
    static const AcrylicNoisePixels pixels = [] {
        ScopedCom com;
        if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
            return AcrylicNoisePixels{};
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory ||
            FAILED(factory->CreateStream(&stream)) || !stream ||
            FAILED(stream->InitializeFromMemory(
                const_cast<BYTE*>(acrylic_noise_asset::Png.data()),
                static_cast<DWORD>(acrylic_noise_asset::Png.size()))) ||
            FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr,
                WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder ||
            FAILED(decoder->GetFrame(0, &frame)) || !frame ||
            FAILED(factory->CreateFormatConverter(&converter)) || !converter ||
            FAILED(converter->Initialize(frame.Get(),
                GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            return AcrylicNoisePixels{};
        UINT width = 0;
        UINT height = 0;
        if (FAILED(converter->GetSize(&width, &height)) ||
            width != AcrylicNoiseSize || height != AcrylicNoiseSize)
            return AcrylicNoisePixels{};
        AcrylicNoisePixels decoded(AcrylicNoiseSize * AcrylicNoiseSize);
        if (FAILED(converter->CopyPixels(nullptr,
                static_cast<UINT>(AcrylicNoiseSize * sizeof(std::uint32_t)),
                static_cast<UINT>(decoded.size() * sizeof(std::uint32_t)),
                reinterpret_cast<BYTE*>(decoded.data()))))
            return AcrylicNoisePixels{};
        return decoded;
    }();
    return pixels;
}

bool DrawStage(ID2D1DeviceContext* context, const RECT& bounds,
    const StageStyle& style, const WallpaperViewport& viewport,
    const Wallpaper* source, ID2D1Geometry* outline)
{
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (!context || width <= 0 || height <= 0)
        return false;
    const int margin = style.glassEnabled ? static_cast<int>(blur_sampling::KernelMargin(style.blurRadius)) : 0;
    WallpaperViewport samplingViewport = viewport;
    if (samplingViewport.canvasWidth <= 0) samplingViewport.canvasWidth = width;
    if (samplingViewport.canvasHeight <= 0) samplingViewport.canvasHeight = height;
    samplingViewport.offsetX -= margin;
    samplingViewport.offsetY -= margin;
    const int samplingWidth = width + 2 * margin;
    const int samplingHeight = height + 2 * margin;
    const Wallpaper wallpaper = source && !source->pixels.empty()
        ? GenerateWallpaper(*source, samplingWidth, samplingHeight, samplingViewport)
        : GenerateWallpaper(samplingWidth, samplingHeight, style.lightTheme, samplingViewport);
    if (wallpaper.pixels.empty()) return false;

    const D2D1_BITMAP_PROPERTIES1 bitmapProperties =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> sourceBitmap;
    if (FAILED(context->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(samplingWidth),
                static_cast<UINT32>(samplingHeight)),
            wallpaper.pixels.data(),
            static_cast<UINT32>(samplingWidth * sizeof(std::uint32_t)),
            &bitmapProperties, &sourceBitmap)) || !sourceBitmap)
        return false;

    const auto displaySource = D2D1::RectF(static_cast<float>(margin), static_cast<float>(margin),
        static_cast<float>(margin + width), static_cast<float>(margin + height));
    const auto displayBounds = ToD2DRect(bounds);
    context->DrawBitmap(sourceBitmap.Get(), &displayBounds, 1.0f,
        D2D1_INTERPOLATION_MODE_LINEAR, &displaySource, nullptr);
    if (margin <= 0)
        return true;

    ComPtr<ID2D1Effect> blur;
    if (FAILED(context->CreateEffect(CLSID_D2D1GaussianBlur, &blur)) ||
        !blur)
        return true;
    blur->SetInput(0, sourceBitmap.Get());
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION,
        std::clamp(style.blurRadius, 0.0f, 48.0f));
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION,
        D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED);
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE,
        D2D1_BORDER_MODE_HARD);

    ComPtr<ID2D1Factory> factory;
    context->GetFactory(&factory);
    const float radius = std::max(0.0f, style.cornerRadius);
    const auto rounded = outline ? nullptr :
        smooth_corners::Geometry(factory.Get(), displayBounds, radius);
    auto* clip = outline ? outline : rounded.Get();
    if (!clip) return true;
    context->PushLayer(D2D1::LayerParameters(displayBounds, clip), nullptr);
    context->DrawImage(blur.Get(), D2D1::Point2F(
        static_cast<float>(bounds.left), static_cast<float>(bounds.top)),
        displaySource, D2D1_INTERPOLATION_MODE_LINEAR,
        D2D1_COMPOSITE_MODE_SOURCE_OVER);
    context->PopLayer();
    return true;
}

void DrawAcrylicNoise(ID2D1DeviceContext* context, const RECT& bounds,
    float cornerRadius, bool lightTheme, POINT pixelOrigin)
{
    if (!context || IsRectEmpty(&bounds)) return;
    const auto& pixels = GenerateAcrylicNoise(lightTheme);
    if (pixels.empty()) return;
    const D2D1_BITMAP_PROPERTIES1 bitmapProperties =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(context->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(AcrylicNoiseSize),
                static_cast<UINT32>(AcrylicNoiseSize)), pixels.data(),
            static_cast<UINT32>(AcrylicNoiseSize * sizeof(std::uint32_t)),
            &bitmapProperties, &bitmap)) || !bitmap)
        return;
    const D2D1_BITMAP_BRUSH_PROPERTIES1 brushProperties =
        D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_WRAP,
            D2D1_EXTEND_MODE_WRAP,
            D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    ComPtr<ID2D1BitmapBrush1> brush;
    if (FAILED(context->CreateBitmapBrush(bitmap.Get(), &brushProperties,
            nullptr, &brush)) || !brush)
        return;
    brush->SetOpacity(AcrylicNoiseOpacity);
    brush->SetTransform(D2D1::Matrix3x2F::Translation(
        -static_cast<float>(pixelOrigin.x),
        -static_cast<float>(pixelOrigin.y)));
    const float radius = std::max(0.0f, cornerRadius);
    smooth_corners::Fill(context, ToD2DRect(bounds), radius, brush.Get());
}

namespace
{
constexpr std::size_t kMaximumEdgeHighlightMaskCacheEntries = 32;
static_assert(flat_glass_rim::kPanelOverdraw <=
    widget_composition_layer_rules::kWidgetSurfaceBorderOverdraw);

struct RoundedRectDistance
{
    float distance = 0.0f;
};

struct EdgeHighlightMaskKey
{
    std::uintptr_t device = 0;
    UINT32 width = 0;
    UINT32 height = 0;
    std::uint32_t radiusSixteenths = 0;
    std::uint32_t depthSixteenths = 0;
    EdgeLightSettings edgeLight;
    bool occlusion = false;
    HighlightEdge edge = HighlightEdge::All;
    bool smoothCorners = false;
    std::array<LONG, 4> lightingFrame{};

    bool operator==(const EdgeHighlightMaskKey&) const = default;
};

struct EdgeHighlightMaskCacheEntry
{
    EdgeHighlightMaskKey key;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1Bitmap1> bitmap;
    std::uint64_t lastUse = 0;
};

std::mutex g_edgeHighlightMaskCacheMutex;
std::vector<EdgeHighlightMaskCacheEntry> g_edgeHighlightMaskCache;
std::uint64_t g_edgeHighlightMaskCacheClock = 0;

float SmoothStep(float lower, float upper, float value)
{
    const float t = std::clamp(
        (value - lower) / (upper - lower), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

RoundedRectDistance EvaluateRoundedRectDistance(float x, float y,
    float width, float height, float cornerRadius)
{
    const float halfWidth = width * .5f, halfHeight = height * .5f;
    const float radius = std::clamp(cornerRadius, 0.f, std::min(halfWidth, halfHeight));
    const float qx = std::abs(x - halfWidth) - halfWidth + radius;
    const float qy = std::abs(y - halfHeight) - halfHeight + radius;
    const float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    const float outside = ox > 0.f && oy > 0.f ? std::sqrt(ox * ox + oy * oy) : std::max(ox, oy);
    return {std::min(std::max(qx, qy), 0.f) + outside - radius};
}

std::uint32_t QuantizeSixteenths(float value)
{
    return static_cast<std::uint32_t>(std::lround(
        std::clamp(value, 0.0f, 65535.0f) * 16.0f));
}

// Resizing normally moves the four corners without changing their contour.
// Cache only distances on the existing quarter-pixel sampling grid. Lighting
// still uses the actual position in this frame, including for the shadow.
struct RimCornerDistances
{
    float radius = -1.f;
    float extent = 0.f;
    UINT32 stride = 0;
    std::vector<float> values;

    void Prepare(const smooth_corners::Corner& corner)
    {
        if (radius == corner.radius && extent == corner.extent) return;
        radius = corner.radius;
        extent = corner.extent;
        stride = 4u * (static_cast<UINT32>(std::ceil(extent)) + flat_glass_rim::kPanelOverdraw);
        values.assign(static_cast<std::size_t>(stride) * stride, (std::numeric_limits<float>::max)());
    }

    float At(const smooth_corners::Distance& contour, float x, float y)
    {
        constexpr float padding = static_cast<float>(flat_glass_rim::kPanelOverdraw);
        const auto column = static_cast<UINT32>((x + padding) * 4.f);
        const auto row = static_cast<UINT32>((y + padding) * 4.f);
        float& distance = values[static_cast<std::size_t>(row) * stride + column];
        if (distance == (std::numeric_limits<float>::max)()) distance = contour.At(x, y);
        return distance;
    }
};

std::vector<std::uint8_t> GenerateEdgeHighlightMask(
    UINT32 width, UINT32 height, float cornerRadius, float bevelDepth,
    const EdgeLightSettings& edgeLight, bool occlusion, HighlightEdge edge, bool smoothCorners,
    const std::array<LONG, 4>& lightingFrame)
{
    constexpr UINT32 padding = flat_glass_rim::kPanelOverdraw;
    const UINT32 bitmapWidth = width + padding * 2, bitmapHeight = height + padding * 2;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(bitmapWidth) * bitmapHeight, 0u);
    if (width == 0 || height == 0 || bevelDepth <= 0.f) return pixels;
    const flat_glass_rim::Evaluator material(edgeLight);
    const float innerSupport = material.InnerSupport(bevelDepth, occlusion);
    constexpr std::array<float, 2> offsets{.25f, .75f};
    const float wf = static_cast<float>(width), hf = static_cast<float>(height);
    const float lightWidth = lightingFrame[2] > lightingFrame[0]
        ? static_cast<float>(lightingFrame[2] - lightingFrame[0]) : wf;
    const float lightHeight = lightingFrame[3] > lightingFrame[1]
        ? static_cast<float>(lightingFrame[3] - lightingFrame[1]) : hf;
    const smooth_corners::Distance smoothDistance(wf, hf, cornerRadius);
    const smooth_corners::Corner corner(cornerRadius, std::min(wf, hf) * .5f);
    RimCornerDistances* distances = nullptr;
    if (edge == HighlightEdge::All && smoothCorners && corner.extent <= 64.f)
    {
        // One bounded CPU table per painting thread. Large radii use the
        // original contour directly and never grow this allocation.
        thread_local RimCornerDistances cache;
        cache.Prepare(corner);
        distances = &cache;
    }
    const auto distanceAt = [&](float x, float y) {
        // Keep the reflection peak on the actual allocation boundary. Clip
        // its exterior half below; shifting the peak inward changes the visual
        // content center despite leaving the layout and AppBar height intact.
        if (edge == HighlightEdge::Top) return -y;
        if (edge == HighlightEdge::Bottom) return y - hf;
        if (edge == HighlightEdge::Left) return -x;
        if (edge == HighlightEdge::Right) return x - wf;
        if (!smoothCorners) return EvaluateRoundedRectDistance(x, y, wf, hf, cornerRadius).distance;
        const float u = std::min(x, wf - x), v = std::min(y, hf - y);
        if (u >= corner.extent || v >= corner.extent) return -std::min(u, v);
        return distances ? distances->At(smoothDistance, u, v) : smoothDistance.At(x, y);
    };
    // The central rectangle is beyond the support of both the straight
    // edges and the curved corners. Leave its already-zero bytes untouched.
    const UINT32 inset = padding + static_cast<UINT32>(std::ceil(innerSupport + 1.f));
    const UINT32 cornerBand = padding + static_cast<UINT32>(std::ceil(
        smoothCorners ? corner.extent : cornerRadius));
    for (UINT32 y = 0; y < bitmapHeight; ++y)
    {
        const UINT32 rowDepth = std::min(y, bitmapHeight - 1 - y);
        const UINT32 band = rowDepth < cornerBand ? std::max(inset, cornerBand) : inset;
        const bool skipBody = edge == HighlightEdge::All && rowDepth >= inset && band < bitmapWidth / 2;
        for (UINT32 x = 0; x < bitmapWidth; ++x)
        {
            if (skipBody && x == band) x = bitmapWidth - band;
            const float px = static_cast<float>(x) - static_cast<float>(padding);
            const float py = static_cast<float>(y) - static_cast<float>(padding);
            if (edge != HighlightEdge::All && (px < 0.f || py < 0.f || px >= wf || py >= hf)) continue;
            // The rounded-rectangle SDF is 1-Lipschitz. All four subpixel
            // samples stay within .36px of the center. Skip the entire body
            // before fan masks, powers and exponential shadow calculations.
            const float centerDistance = distanceAt(px + .5f, py + .5f);
            if (centerDistance < -innerSupport - .36f || centerDistance > static_cast<float>(padding) + .36f) continue;
            float accumulated = 0.f;
            for (float sy : offsets) for (float sx : offsets)
            {
                const float distance = distanceAt(px + sx, py + sy);
                if (distance < -innerSupport || distance > static_cast<float>(padding)) continue;
                const float lighting = material.Lighting(
                    (px + sx - static_cast<float>(lightingFrame[0])) / lightWidth,
                    (py + sy - static_cast<float>(lightingFrame[1])) / lightHeight);
                accumulated += occlusion
                    ? (1.f - SmoothStep(-.55f, .45f, distance)) * material.Occlusion(-distance, bevelDepth, lighting)
                    : material.Intensity(-distance, bevelDepth, lighting);
            }
            pixels[static_cast<std::size_t>(y) * bitmapWidth + x] =
                static_cast<std::uint8_t>(std::lround(std::clamp(accumulated * .25f, 0.f, 1.f) * 255.f));
        }
    }
    return pixels;
}

ComPtr<ID2D1Bitmap1> FindCachedEdgeHighlightMask(
    const EdgeHighlightMaskKey& key)
{
    std::lock_guard lock(g_edgeHighlightMaskCacheMutex);
    for (auto& entry : g_edgeHighlightMaskCache)
    {
        if (entry.key == key)
        {
            entry.lastUse = ++g_edgeHighlightMaskCacheClock;
            return entry.bitmap;
        }
    }
    return nullptr;
}

void CacheEdgeHighlightMask(const EdgeHighlightMaskKey& key,
    ID2D1Device* device, ID2D1Bitmap1* bitmap)
{
    std::lock_guard lock(g_edgeHighlightMaskCacheMutex);
    for (auto& entry : g_edgeHighlightMaskCache)
    {
        if (entry.key == key)
        {
            entry.lastUse = ++g_edgeHighlightMaskCacheClock;
            entry.bitmap = bitmap;
            return;
        }
    }
    if (g_edgeHighlightMaskCache.size() >=
        kMaximumEdgeHighlightMaskCacheEntries)
    {
        const auto oldest = std::min_element(
            g_edgeHighlightMaskCache.begin(),
            g_edgeHighlightMaskCache.end(),
            [](const auto& left, const auto& right) {
                return left.lastUse < right.lastUse;
            });
        g_edgeHighlightMaskCache.erase(oldest);
    }
    g_edgeHighlightMaskCache.push_back({
        .key = key,
        .device = device,
        .bitmap = bitmap,
        .lastUse = ++g_edgeHighlightMaskCacheClock,
    });
}

ComPtr<ID2D1Bitmap1> GetEdgeHighlightMask(ID2D1DeviceContext* context,
    UINT32 width, UINT32 height, float cornerRadius, float bevelDepth,
    const EdgeLightSettings& edgeLight, bool occlusion = false,
    HighlightEdge edge = HighlightEdge::All, bool smoothCorners = false,
    const std::array<LONG, 4>& lightingFrame = {})
{
    if (!context || width == 0 || height == 0 ||
        !context->IsDxgiFormatSupported(DXGI_FORMAT_A8_UNORM))
    {
        return nullptr;
    }
    ComPtr<ID2D1Device> device;
    context->GetDevice(&device);
    if (!device)
        return nullptr;

    const EdgeHighlightMaskKey key{
        .device = reinterpret_cast<std::uintptr_t>(device.Get()),
        .width = width,
        .height = height,
        .radiusSixteenths = QuantizeSixteenths(cornerRadius),
        .depthSixteenths = QuantizeSixteenths(bevelDepth),
        .edgeLight = NormalizeEdgeLight(edgeLight),
        .occlusion = occlusion,
        .edge = edge,
        .smoothCorners = smoothCorners,
        .lightingFrame = lightingFrame,
    };
    if (auto cached = FindCachedEdgeHighlightMask(key))
        return cached;

    const float quantizedRadius =
        static_cast<float>(key.radiusSixteenths) / 16.0f;
    const float quantizedDepth =
        static_cast<float>(key.depthSixteenths) / 16.0f;
    const std::vector<std::uint8_t> pixels = GenerateEdgeHighlightMask(
        width, height, quantizedRadius, quantizedDepth, key.edgeLight, occlusion, edge, smoothCorners,
        key.lightingFrame);
    constexpr UINT32 padding = flat_glass_rim::kPanelOverdraw;
    const UINT32 bitmapWidth = width + padding * 2;
    const UINT32 bitmapHeight = height + padding * 2;
    float dpiX = 96.0f;
    float dpiY = 96.0f;
    context->GetDpi(&dpiX, &dpiY);
    ComPtr<ID2D1Bitmap1> bitmap;
    const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(
            DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpiX, dpiY);
    if (FAILED(context->CreateBitmap(D2D1::SizeU(bitmapWidth, bitmapHeight),
            pixels.data(), bitmapWidth, properties, &bitmap)) || !bitmap)
    {
        return nullptr;
    }
    CacheEdgeHighlightMask(key, device.Get(), bitmap.Get());
    return bitmap;
}
} // namespace

D2D1_COLOR_F ResolveEdgeHighlightReflection(
    D2D1_COLOR_F material, float effectStrength)
{
    const float strength = std::clamp(effectStrength, 0.0f, 1.0f);
    const auto mix = [](float value, float target, float amount) {
        return std::clamp(
            value + (target - value) * amount, 0.0f, 1.0f);
    };
    // The live desktop color behind a transparent panel is unavailable to
    // this shared renderer. White is the neutral incident-light estimate:
    // surface = material * opacity + white * (1 - opacity).
    const float materialOpacity = std::clamp(material.a, 0.0f, 1.0f);
    const D2D1_COLOR_F surface = D2D1::ColorF(
        mix(1.0f, material.r, materialOpacity),
        mix(1.0f, material.g, materialOpacity),
        mix(1.0f, material.b, materialOpacity),
        1.0f);
    const float whiteMix = 0.42f + 0.16f * strength;
    return D2D1::ColorF(
        mix(surface.r, 1.0f, whiteMix),
        mix(surface.g, 1.0f, whiteMix),
        mix(surface.b, 1.0f, whiteMix),
        0.05f + 0.34f * strength);
}

bool DrawEdgeHighlight(ID2D1DeviceContext* context, const RECT& bounds,
    float cornerRadius, D2D1_COLOR_F color, float strokeWidth,
    float effectStrength, const EdgeLightSettings& edgeLight, HighlightEdge edge, bool smoothCorners,
    const RECT* lightingBounds, const RECT* resizeTarget)
{
    const float strength = std::clamp(effectStrength, 0.0f, 1.0f);
    if (!context || strength <= 0.0005f ||
        IsRectEmpty(&bounds))
        return false;
    const LONG pixelWidth = bounds.right - bounds.left;
    const LONG pixelHeight = bounds.bottom - bounds.top;
    if (pixelWidth <= 0 || pixelHeight <= 0)
        return false;
    const D2D1_RECT_F outerRect = ToD2DRect(bounds);
    const float availableDepth = std::max(0.0f,
        std::min(outerRect.right - outerRect.left,
            outerRect.bottom - outerRect.top) * 0.5f - 0.01f);
    strokeWidth = std::min(std::max(0.5f, strokeWidth), availableDepth);
    if (strokeWidth <= 0.0f)
        return false;
    // Preserve the panel hue so the light feels embedded in the material.
    // The previous near-white tint made a transparent border color look like
    // an unrelated outline even when the border itself was disabled.
    D2D1_COLOR_F reflected =
        ResolveEdgeHighlightReflection(color, strength);
    reflected.a = strength;
    const auto material = NormalizeEdgeLight(edgeLight);
    ComPtr<ID2D1SolidColorBrush> reflectionBrush;
    if (FAILED(context->CreateSolidColorBrush(
            reflected, &reflectionBrush)) || !reflectionBrush)
        return false;
    std::array<LONG, 4> lightingFrame{};
    if (lightingBounds && !IsRectEmpty(lightingBounds))
        lightingFrame = {lightingBounds->left - bounds.left, lightingBounds->top - bounds.top,
            lightingBounds->right - bounds.left, lightingBounds->bottom - bounds.top};
    // During a collapse the destination rim is normally already in the cache.
    // Keep corners and thickness at 1:1. Only the straight spans change length.
    // Small panels and non-local lighting require the exact current contour.
    LONG maskWidth = pixelWidth, maskHeight = pixelHeight;
    float slice = 0.f;
    if (resizeTarget && !lightingBounds && edge == HighlightEdge::All && smoothCorners &&
        !IsRectEmpty(resizeTarget))
    {
        const LONG w = resizeTarget->right - resizeTarget->left;
        const LONG h = resizeTarget->bottom - resizeTarget->top;
        if (w <= pixelWidth && h <= pixelHeight && (w < pixelWidth || h < pixelHeight))
        {
            const float half = .5f * static_cast<float>(std::min(w, h));
            const smooth_corners::Corner corner(cornerRadius, half);
            const flat_glass_rim::Evaluator rim(material);
            const float band = std::ceil(std::max({corner.extent, rim.InnerSupport(strokeWidth, false),
                material.shadowStrength > 0.f ? rim.InnerSupport(strokeWidth, true) : 0.f}) + 1.f);
            if (band < half)
            {
                slice = band + static_cast<float>(flat_glass_rim::kPanelOverdraw);
                maskWidth = w;
                maskHeight = h;
            }
        }
    }
    const ComPtr<ID2D1Bitmap1> mask = GetEdgeHighlightMask(context,
        static_cast<UINT32>(maskWidth), static_cast<UINT32>(maskHeight),
        cornerRadius, strokeWidth, material, false, edge, smoothCorners, lightingFrame);
    const ComPtr<ID2D1Bitmap1> shadowMask = material.shadowStrength > 0.f
        ? GetEdgeHighlightMask(context, static_cast<UINT32>(maskWidth),
            static_cast<UINT32>(maskHeight), cornerRadius, strokeWidth, material, true,
            edge, smoothCorners, lightingFrame)
        : nullptr;
    ComPtr<ID2D1SolidColorBrush> shadowBrush;
    if (shadowMask)
        (void)context->CreateSolidColorBrush(
            D2D1::ColorF(0.015f, 0.025f, 0.035f, material.shadowStrength * strength), &shadowBrush);
    if (!mask)
    {
        // A8 opacity masks are optional on some Direct2D devices. Preserve a
        // visible edge instead of dropping the treatment entirely, but keep
        // the fallback inset so a maximum-width stroke is not clipped by a
        // tightly bounded render target.
        const float inset = strokeWidth * 0.5f;
        const D2D1_RECT_F fallbackRect = D2D1::RectF(
            outerRect.left + inset, outerRect.top + inset,
            outerRect.right - inset, outerRect.bottom - inset);
        if (fallbackRect.right <= fallbackRect.left ||
            fallbackRect.bottom <= fallbackRect.top)
            return false;
        const float fallbackRadius = std::max(0.0f,
            cornerRadius - inset);
        if (edge != HighlightEdge::All)
        {
            if (edge == HighlightEdge::Left || edge == HighlightEdge::Right)
            {
                const float x = edge == HighlightEdge::Left ? fallbackRect.left : fallbackRect.right;
                context->DrawLine(D2D1::Point2F(x, outerRect.top), D2D1::Point2F(x, outerRect.bottom), reflectionBrush.Get(), strokeWidth);
                return true;
            }
            const float y = edge == HighlightEdge::Top ? fallbackRect.top : fallbackRect.bottom;
            context->DrawLine(D2D1::Point2F(outerRect.left, y), D2D1::Point2F(outerRect.right, y), reflectionBrush.Get(), strokeWidth);
            return true;
        }
        if (smoothCorners)
            smooth_corners::Stroke(context, fallbackRect, fallbackRadius, reflectionBrush.Get(), strokeWidth);
        else context->DrawRoundedRectangle(D2D1::RoundedRect(fallbackRect,
            fallbackRadius, fallbackRadius), reflectionBrush.Get(), strokeWidth);
        return true;
    }

    // The transparent sheet keeps a legible rim and halo on every edge. Its
    // neighboring dark seam separates that light from the flat glass body.
    const D2D1_PRIMITIVE_BLEND previousBlend = context->GetPrimitiveBlend();
    const D2D1_ANTIALIAS_MODE previousAntialias =
        context->GetAntialiasMode();
    // Thin glass reflects incident light over the wallpaper. Additive light
    // clips bright colors and made panels glow more than their icon plates.
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    auto reflectionBounds = outerRect;
    {
        const float padding = static_cast<float>(flat_glass_rim::kPanelOverdraw);
        reflectionBounds = D2D1::RectF(outerRect.left - padding,
            outerRect.top - padding, outerRect.right + padding, outerRect.bottom + padding);
    }
    const auto paintRim = [&](ID2D1Bitmap1* bitmap, ID2D1Brush* brush) {
        if (slice <= 0.f)
        {
            context->FillOpacityMask(bitmap, brush, &reflectionBounds, nullptr);
            return;
        }
        const auto size = bitmap->GetPixelSize();
        const auto cuts = [slice](float low, float high) {
            return std::array{low, low + slice, high - slice, high};
        };
        const auto sx = cuts(0.f, static_cast<float>(size.width));
        const auto sy = cuts(0.f, static_cast<float>(size.height));
        const auto dx = cuts(reflectionBounds.left, reflectionBounds.right);
        const auto dy = cuts(reflectionBounds.top, reflectionBounds.bottom);
        for (size_t row = 0; row < 3; ++row)
            for (size_t col = 0; col < 3; ++col)
            {
                if (row == 1 && col == 1) continue;
                const auto src = D2D1::RectF(sx[col], sy[row], sx[col + 1], sy[row + 1]);
                const auto dst = D2D1::RectF(dx[col], dy[row], dx[col + 1], dy[row + 1]);
                context->FillOpacityMask(bitmap, brush, &dst, &src);
            }
    };
    paintRim(mask.Get(), reflectionBrush.Get());
    if (shadowMask && shadowBrush)
        paintRim(shadowMask.Get(), shadowBrush.Get());
    context->SetAntialiasMode(previousAntialias);
    context->SetPrimitiveBlend(previousBlend);
    return true;
}

} // namespace snowdesktop::widget_preview
