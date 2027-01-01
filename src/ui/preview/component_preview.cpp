#include "component_preview.h"
#include "diagnostics/performance_trace.h"
#include "ui/input/private_pointer.h"

#include "ui/menu/menu_icon_render.h"
#include "ui/menu/modern_menu_appearance_rules.h"
#include "widget/preview/widget_preview_stage.h"
#include "platform/runtime_module_policy.h"
#if defined(SNOWDESKTOP_ENABLE_WALLPAPER_ENGINE_CAPTURE)
#include "app/features/wallpaper_engine_capture.h"
#endif

#include <dwmapi.h>
#include <shobjidl_core.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace snowdesktop::component_preview
{

float detail::RoundedRectangleCoverage(float sampleX, float sampleY,
    float left, float top, float right, float bottom, float radius)
{
    const float halfWidth = std::max(0.0f, (right - left) * 0.5f);
    const float halfHeight = std::max(0.0f, (bottom - top) * 0.5f);
    if (halfWidth <= 0.0f || halfHeight <= 0.0f)
        return 0.0f;
    const float resolvedRadius = std::clamp(
        radius, 0.0f, std::min(halfWidth, halfHeight));
    const float centerX = (left + right) * 0.5f;
    const float centerY = (top + bottom) * 0.5f;
    const float qx = std::fabs(sampleX - centerX) -
        (halfWidth - resolvedRadius);
    const float qy = std::fabs(sampleY - centerY) -
        (halfHeight - resolvedRadius);
    // Only the corner region has two positive distance components. On
    // straight edges and inside the rectangle, the same signed distance
    // reduces to max(qx, qy), avoiding hypot for most raster samples.
    const float signedDistance = qx > 0.0f && qy > 0.0f
        ? std::hypot(qx, qy) - resolvedRadius
        : std::max(qx, qy) - resolvedRadius;
    return std::clamp(0.5f - signedDistance, 0.0f, 1.0f);
}

std::uint32_t detail::ComposeSurfacePixel(std::uint32_t rgb, COLORREF background,
    float controlCoverage, unsigned materialAlpha, unsigned contentAlpha,
    float panelCoverage)
{
    const auto backgroundRgb = (static_cast<unsigned>(GetRValue(background)) << 16) |
        (static_cast<unsigned>(GetGValue(background)) << 8) | GetBValue(background);
    float alpha = static_cast<float>(materialAlpha);
    if (controlCoverage > 0)
        alpha += (static_cast<float>(contentAlpha) - static_cast<float>(materialAlpha)) * std::clamp(controlCoverage, 0.0f, 1.0f);
    else if ((rgb & 0xffffffu) != backgroundRgb)
        alpha = static_cast<float>(contentAlpha);
    const auto a = static_cast<unsigned>(std::clamp(std::lround(alpha * panelCoverage), 0L, 255L));
    const auto premultiply = [&](unsigned channel, unsigned backdrop) {
        float value = static_cast<float>(channel) * alpha;
        if (controlCoverage > 0)
        {
            // RoundedBox already blended RGB against the material. Weight
            // those two surfaces by their own opacity to avoid a pale fringe.
            value = static_cast<float>(channel) * static_cast<float>(contentAlpha) +
                static_cast<float>(backdrop) *
                    (static_cast<float>(materialAlpha) - static_cast<float>(contentAlpha)) *
                    (1.0f - std::clamp(controlCoverage, 0.0f, 1.0f));
        }
        return static_cast<unsigned>(std::clamp(std::lround(value * panelCoverage / 255.0f),
            0L, static_cast<long>(a)));
    };
    return premultiply(rgb & 0xffu, GetBValue(background)) |
        (premultiply((rgb >> 8) & 0xffu, GetGValue(background)) << 8) |
        (premultiply((rgb >> 16) & 0xffu, GetRValue(background)) << 16) | (a << 24);
}

namespace
{

using Microsoft::WRL::ComPtr;

constexpr wchar_t kPreviewWindowClass[] =
    L"SnowDesktop.ComponentPreviewPopup";
constexpr UINT kWallpaperEngineFrameReady = WM_APP + 0x349;
constexpr DWORD kWallpaperEngineCaptureTimeoutMs = 2500;
constexpr UINT_PTR kWallpaperEngineCaptureTimer = static_cast<UINT_PTR>(-1);
constexpr UINT_PTR kEntranceTimer = static_cast<UINT_PTR>(-2);
std::atomic_flag wallpaperCaptureInFlight;
std::atomic<UINT_PTR> wallpaperCaptureGeneration{};

struct ScopedComApartment
{
    ScopedComApartment()
        : result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))
    {
    }

    ~ScopedComApartment()
    {
        if (result == S_OK || result == S_FALSE)
            CoUninitialize();
    }

    HRESULT result = E_FAIL;
};

widget_preview::WallpaperPosition ToWallpaperPosition(
    DESKTOP_WALLPAPER_POSITION position)
{
    switch (position)
    {
    case DWPOS_CENTER:
        return widget_preview::WallpaperPosition::Center;
    case DWPOS_TILE:
        return widget_preview::WallpaperPosition::Tile;
    case DWPOS_STRETCH:
        return widget_preview::WallpaperPosition::Stretch;
    case DWPOS_FIT:
        return widget_preview::WallpaperPosition::Fit;
    case DWPOS_SPAN:
        return widget_preview::WallpaperPosition::Span;
    case DWPOS_FILL:
    default:
        return widget_preview::WallpaperPosition::Fill;
    }
}

std::uint32_t ToOpaquePixel(COLORREF color)
{
    return 0xff000000u |
        (static_cast<std::uint32_t>(GetRValue(color)) << 16) |
        (static_cast<std::uint32_t>(GetGValue(color)) << 8) |
        static_cast<std::uint32_t>(GetBValue(color));
}

RECT VirtualDesktopBounds()
{
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return { left, top,
        left + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        top + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
}

std::wstring ReadCurrentUserString(
    const wchar_t* subkey, const wchar_t* valueName)
{
    DWORD byteCount = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, valueName,
            RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, nullptr,
            &byteCount) != ERROR_SUCCESS || byteCount < sizeof(wchar_t))
        return {};
    std::vector<wchar_t> buffer(
        static_cast<std::size_t>(byteCount) / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, valueName,
            RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buffer.data(),
            &byteCount) != ERROR_SUCCESS)
        return {};
    return std::wstring(buffer.data());
}

int ParseInteger(const std::wstring& text, int fallback)
{
    if (text.empty()) return fallback;
    wchar_t* end = nullptr;
    const long value = std::wcstol(text.c_str(), &end, 10);
    return end && end != text.c_str() ? static_cast<int>(value) : fallback;
}

COLORREF ReadLegacyDesktopColor()
{
    const std::wstring value = ReadCurrentUserString(
        L"Control Panel\\Colors", L"Background");
    unsigned red = 0;
    unsigned green = 0;
    unsigned blue = 0;
    if (swscanf_s(value.c_str(), L"%u %u %u",
            &red, &green, &blue) != 3)
        return RGB(0, 0, 0);
    return RGB(std::min(red, 255u), std::min(green, 255u),
        std::min(blue, 255u));
}

struct StaticWallpaperSettings
{
    std::filesystem::path path;
    widget_preview::WallpaperPosition position =
        widget_preview::WallpaperPosition::Fill;
    COLORREF backgroundColor = RGB(0, 0, 0);
};

StaticWallpaperSettings ReadLegacyWallpaperSettings()
{
    StaticWallpaperSettings settings;
    std::array<wchar_t, 32768> wallpaperPath{};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER,
            static_cast<UINT>(wallpaperPath.size()), wallpaperPath.data(), 0) &&
        wallpaperPath[0])
    {
        settings.path = wallpaperPath.data();
    }
    else
    {
        settings.path = ReadCurrentUserString(
            L"Control Panel\\Desktop", L"WallPaper");
    }
    const int wallpaperStyle = ParseInteger(ReadCurrentUserString(
        L"Control Panel\\Desktop", L"WallpaperStyle"), 10);
    const bool tileWallpaper = ParseInteger(ReadCurrentUserString(
        L"Control Panel\\Desktop", L"TileWallpaper"), 0) != 0;
    settings.position =
        widget_preview::WallpaperPositionFromLegacySettings(
            wallpaperStyle, tileWallpaper);
    settings.backgroundColor = ReadLegacyDesktopColor();
    return settings;
}

int Scale(int value, UINT dpi)
{
    return std::max(1, MulDiv(value, static_cast<int>(dpi),
        USER_DEFAULT_SCREEN_DPI));
}

void Fill(HDC dc, const RECT& rect, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    if (brush)
    {
        FillRect(dc, &rect, brush);
        DeleteObject(brush);
    }
}

void BlendRgb(std::uint32_t& pixel, COLORREF color, float coverage)
{
    coverage = std::clamp(coverage, 0.0f, 1.0f);
    if (coverage <= 0.0f) return;
    if (coverage >= 1.0f)
    {
        pixel = (pixel & 0xff000000u) |
            (static_cast<std::uint32_t>(GetRValue(color)) << 16) |
            (static_cast<std::uint32_t>(GetGValue(color)) << 8) |
            static_cast<std::uint32_t>(GetBValue(color));
        return;
    }
    const float inverse = 1.0f - coverage;
    const auto mix = [&](unsigned destination, unsigned source) {
        return static_cast<std::uint32_t>(std::clamp(
            std::lround(destination * inverse + source * coverage),
            0L, 255L));
    };
    const std::uint32_t alpha = pixel & 0xff000000u;
    const std::uint32_t blue = mix(pixel & 0xffu, GetBValue(color));
    const std::uint32_t green = mix(
        (pixel >> 8) & 0xffu, GetGValue(color));
    const std::uint32_t red = mix(
        (pixel >> 16) & 0xffu, GetRValue(color));
    pixel = alpha | blue | (green << 8) | (red << 16);
}

void RoundedBox(std::uint32_t* pixels, int width, int height,
    const RECT& rect, int radius, COLORREF fill, COLORREF border,
    float* controlCoverage = nullptr)
{
    if (!pixels || width <= 0 || height <= 0 || IsRectEmpty(&rect))
        return;
    GdiFlush();
    const int left = std::clamp(static_cast<int>(rect.left), 0, width);
    const int top = std::clamp(static_cast<int>(rect.top), 0, height);
    const int right = std::clamp(static_cast<int>(rect.right), 0, width);
    const int bottom = std::clamp(static_cast<int>(rect.bottom), 0, height);
    const float outerRadius = static_cast<float>(std::max(0, radius));
    const float innerRadius = std::max(0.0f, outerRadius - 1.0f);
    for (int y = top; y < bottom; ++y)
    {
        for (int x = left; x < right; ++x)
        {
            const float sampleX = static_cast<float>(x) + 0.5f;
            const float sampleY = static_cast<float>(y) + 0.5f;
            const float outerCoverage = detail::RoundedRectangleCoverage(
                sampleX, sampleY,
                static_cast<float>(rect.left),
                static_cast<float>(rect.top),
                static_cast<float>(rect.right),
                static_cast<float>(rect.bottom), outerRadius);
            if (outerCoverage <= 0.0f) continue;
            if (controlCoverage)
            {
                const auto index = static_cast<std::size_t>(y) * width + x;
                controlCoverage[index] = std::max(controlCoverage[index], outerCoverage);
            }
            const float innerCoverage = detail::RoundedRectangleCoverage(
                sampleX, sampleY,
                static_cast<float>(rect.left + 1),
                static_cast<float>(rect.top + 1),
                static_cast<float>(rect.right - 1),
                static_cast<float>(rect.bottom - 1), innerRadius);
            std::uint32_t& pixel = pixels[
                static_cast<std::size_t>(y) * width + x];
            BlendRgb(pixel, border, outerCoverage);
            BlendRgb(pixel, fill, innerCoverage);
        }
    }
}

void RoundedOutline(std::uint32_t* pixels, int width, int height,
    const RECT& rect, int radius, COLORREF border)
{
    if (!pixels || width <= 0 || height <= 0 || IsRectEmpty(&rect))
        return;
    GdiFlush();
    const int left = std::clamp(static_cast<int>(rect.left), 0, width);
    const int top = std::clamp(static_cast<int>(rect.top), 0, height);
    const int right = std::clamp(static_cast<int>(rect.right), 0, width);
    const int bottom = std::clamp(static_cast<int>(rect.bottom), 0, height);
    const float outerRadius = static_cast<float>(std::max(0, radius));
    const float innerRadius = std::max(0.0f, outerRadius - 1.0f);
    const int innerLeft = rect.left + 1;
    const int innerTop = rect.top + 1;
    const int innerRight = rect.right - 1;
    const int innerBottom = rect.bottom - 1;
    const int cornerSpan = static_cast<int>(std::ceil(std::clamp(
        innerRadius, 0.0f, std::min(
            std::max(0.0f, static_cast<float>(innerRight - innerLeft) * 0.5f),
            std::max(0.0f, static_cast<float>(innerBottom - innerTop) * 0.5f)))));
    for (int y = top; y < bottom; ++y)
    {
        // Pixel centers in either straight inner strip have full inner
        // coverage, so the outline contributes exactly zero there.
        const bool insideInner = y >= innerTop && y < innerBottom;
        const bool straightRow = insideInner &&
            y >= innerTop + cornerSpan && y < innerBottom - cornerSpan;
        const int skipLeft = straightRow
            ? innerLeft : innerLeft + cornerSpan;
        const int skipRight = straightRow
            ? innerRight : innerRight - cornerSpan;
        for (int x = left; x < right; ++x)
        {
            if (insideInner && x >= skipLeft && x < skipRight)
            {
                x = skipRight - 1;
                continue;
            }
            const float sampleX = static_cast<float>(x) + 0.5f;
            const float sampleY = static_cast<float>(y) + 0.5f;
            const float outerCoverage = detail::RoundedRectangleCoverage(
                sampleX, sampleY,
                static_cast<float>(rect.left),
                static_cast<float>(rect.top),
                static_cast<float>(rect.right),
                static_cast<float>(rect.bottom), outerRadius);
            const float innerCoverage = detail::RoundedRectangleCoverage(
                sampleX, sampleY,
                static_cast<float>(rect.left + 1),
                static_cast<float>(rect.top + 1),
                static_cast<float>(rect.right - 1),
                static_cast<float>(rect.bottom - 1), innerRadius);
            const float coverage = std::clamp(
                outerCoverage - innerCoverage, 0.0f, 1.0f);
            if (coverage <= 0.0f) continue;
            BlendRgb(pixels[static_cast<std::size_t>(y) * width + x],
                border, coverage);
        }
    }
}

void DrawCenteredText(HDC dc, HFONT font, COLORREF color,
    const std::wstring& text, RECT rect)
{
    HGDIOBJ oldFont = SelectObject(dc, font);
    const COLORREF oldColor = SetTextColor(dc, color);
    const int oldMode = SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS |
            DT_NOPREFIX);
    SetBkMode(dc, oldMode);
    SetTextColor(dc, oldColor);
    if (oldFont) SelectObject(dc, oldFont);
}

void DrawCenteredGlyph(HDC dc, HFONT font, COLORREF color,
    wchar_t glyph, const RECT& rect, RECT& inkBounds)
{
    inkBounds = {};
    HGDIOBJ oldFont = SelectObject(dc, font);
    const COLORREF oldColor = SetTextColor(dc, color);
    const int oldMode = SetBkMode(dc, TRANSPARENT);

    MAT2 identity{};
    identity.eM11.value = 1;
    identity.eM22.value = 1;
    GLYPHMETRICS metrics{};
    if (GetGlyphOutlineW(dc, static_cast<UINT>(glyph), GGO_METRICS,
            &metrics, 0, nullptr, &identity) != GDI_ERROR &&
        metrics.gmBlackBoxX > 0 && metrics.gmBlackBoxY > 0)
    {
        const int inkWidth = static_cast<int>(metrics.gmBlackBoxX);
        const int inkHeight = static_cast<int>(metrics.gmBlackBoxY);
        inkBounds.left = rect.left +
            (rect.right - rect.left - inkWidth) / 2;
        inkBounds.top = rect.top +
            (rect.bottom - rect.top - inkHeight) / 2;
        inkBounds.right = inkBounds.left + inkWidth;
        inkBounds.bottom = inkBounds.top + inkHeight;

        // DrawText centers the font's full line box.  Symbol glyphs have
        // asymmetric side bearings and ascender space, so their visible ink
        // can still look displaced.  Position the baseline from the glyph's
        // actual black box instead.
        const int originX = inkBounds.left - metrics.gmptGlyphOrigin.x;
        const int baselineY = inkBounds.top + metrics.gmptGlyphOrigin.y;
        const UINT oldAlignment = SetTextAlign(
            dc, TA_LEFT | TA_BASELINE | TA_NOUPDATECP);
        ExtTextOutW(dc, originX, baselineY, ETO_CLIPPED, &rect,
            &glyph, 1, nullptr);
        SetTextAlign(dc, oldAlignment);
    }
    else
    {
        RECT fallbackRect = rect;
        DrawTextW(dc, &glyph, 1, &fallbackRect,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    SetBkMode(dc, oldMode);
    SetTextColor(dc, oldColor);
    if (oldFont) SelectObject(dc, oldFont);
}

void DrawWrappedText(HDC dc, HFONT font, COLORREF color,
    const std::wstring& text, RECT rect, UINT flags = DT_LEFT | DT_WORDBREAK)
{
    HGDIOBJ oldFont = SelectObject(dc, font);
    const COLORREF oldColor = SetTextColor(dc, color);
    const int oldMode = SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect,
        flags | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetBkMode(dc, oldMode);
    SetTextColor(dc, oldColor);
    if (oldFont) SelectObject(dc, oldFont);
}

bool HasVisibleText(const std::wstring& text)
{
    return std::any_of(text.begin(), text.end(), [](wchar_t character) {
        return !std::iswspace(character);
    });
}

int MeasureTextHeight(HDC dc, HFONT font, const std::wstring& text,
    int width, UINT flags)
{
    if (!dc || !font || !HasVisibleText(text) || width <= 0)
        return 0;
    HGDIOBJ oldFont = SelectObject(dc, font);
    RECT bounds{ 0, 0, width, 0 };
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &bounds,
        flags | DT_NOPREFIX | DT_CALCRECT);
    if (oldFont) SelectObject(dc, oldFont);
    return std::max(0, static_cast<int>(bounds.bottom - bounds.top));
}

void DrawBitmap(HDC destination, const Bitmap& image, const RECT& bounds)
{
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() != static_cast<size_t>(image.width) *
            image.height)
        return;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = image.width;
    info.bmiHeader.biHeight = -image.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(destination, &info,
        DIB_RGB_COLORS, &pixels, nullptr, 0);
    HDC source = bitmap ? CreateCompatibleDC(destination) : nullptr;
    if (!bitmap || !source || !pixels)
    {
        if (source) DeleteDC(source);
        if (bitmap) DeleteObject(bitmap);
        return;
    }
    std::copy(image.pixels.begin(), image.pixels.end(),
        static_cast<std::uint32_t*>(pixels));
    HGDIOBJ oldBitmap = SelectObject(source, bitmap);
    using AlphaBlendFn = BOOL(WINAPI*)(HDC, int, int, int, int,
        HDC, int, int, int, int, BLENDFUNCTION);
    static const HMODULE alphaModule = LoadLibraryW(L"msimg32.dll");
    static const auto alphaBlend = alphaModule
        ? reinterpret_cast<AlphaBlendFn>(GetProcAddress(
            alphaModule, "AlphaBlend"))
        : nullptr;
    if (alphaBlend)
    {
        const BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        alphaBlend(destination, bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top,
            source, 0, 0, image.width, image.height, blend);
    }
    if (oldBitmap) SelectObject(source, oldBitmap);
    DeleteDC(source);
    DeleteObject(bitmap);
}

void ApplyPremultipliedCoverage(std::uint32_t& pixel, float coverage)
{
    coverage = std::clamp(coverage, 0.0f, 1.0f);
    if (coverage >= 1.0f) return;
    if (coverage <= 0.0f)
    {
        pixel = 0;
        return;
    }
    const auto scale = [&](unsigned channel) {
        return static_cast<std::uint32_t>(std::clamp(
            std::lround(channel * coverage), 0L, 255L));
    };
    const std::uint32_t blue = scale(pixel & 0xffu);
    const std::uint32_t green = scale((pixel >> 8) & 0xffu);
    const std::uint32_t red = scale((pixel >> 16) & 0xffu);
    const std::uint32_t alpha = scale((pixel >> 24) & 0xffu);
    pixel = blue | (green << 8) | (red << 16) | (alpha << 24);
}

bool OptionValue(const ApplySettings& settings, OptionSetting setting)
{
    switch (setting)
    {
    case OptionSetting::ListMode: return settings.listMode;
    case OptionSetting::ScrollContainerMode:
        return settings.scrollContainerMode;
    case OptionSetting::LargeFolderTitleless:
        return settings.largeFolderTitleless;
    case OptionSetting::DateHeaders: return settings.dateHeaders;
    case OptionSetting::ShowFileCategories:
        return settings.showFileCategories;
    case OptionSetting::ShowSearchBox: return settings.showSearchBox;
    case OptionSetting::BarSide: return IsTrailingWidgetPosition(settings.barPosition);
    }
    return false;
}

bool IsOptionVisible(const Card& card, const Option& option)
{
    // A collection's list layout belongs to its scrolling-container mode.
    // Large-folder rendering has no list variant in the production menu.
    if (card.applySettings.kind == ApplyKind::Collection &&
        option.setting == OptionSetting::ListMode)
        return card.applySettings.scrollContainerMode && !card.applySettings.largeFolderTitleless;
    if (card.applySettings.kind == ApplyKind::Collection &&
        option.setting == OptionSetting::LargeFolderTitleless)
        return card.applySettings.columns > 1 || card.applySettings.rows > 1;
    return true;
}

void SetOptionValue(ApplySettings& settings,
    OptionSetting setting, bool value)
{
    switch (setting)
    {
    case OptionSetting::ListMode: settings.listMode = value; break;
    case OptionSetting::ScrollContainerMode:
        settings.scrollContainerMode = value; break;
    case OptionSetting::LargeFolderTitleless:
        settings.largeFolderTitleless = value; break;
    case OptionSetting::DateHeaders: settings.dateHeaders = value; break;
    case OptionSetting::ShowFileCategories:
        settings.showFileCategories = value; break;
    case OptionSetting::ShowSearchBox:
        settings.showSearchBox = value; break;
    case OptionSetting::BarSide:
        settings.barPosition = IsDockWidgetPosition(settings.barPosition)
            ? (value ? WidgetBarPosition::DockTrailing : WidgetBarPosition::DockLeading)
            : (value ? WidgetBarPosition::StatusTrailing : WidgetBarPosition::StatusLeading);
        break;
    }
}

std::wstring SettingsCacheSuffix(
    const ApplySettings& settings, bool hovered)
{
    return std::wstring(L":settings:") +
        (settings.listMode ? L"1" : L"0") +
        (settings.scrollContainerMode ? L"1" : L"0") +
        (settings.largeFolderTitleless ? L"1" : L"0") +
        (settings.dateHeaders ? L"1" : L"0") +
        (settings.showFileCategories ? L"1" : L"0") +
        (settings.showSearchBox ? L"1" : L"0") +
        L":bar:" + std::to_wstring(static_cast<int>(settings.barPosition)) +
        (hovered ? L":hover" : L":idle");
}

enum class WindowCompositionAttribute
{
    AccentPolicy = 19,
};

enum class AccentState
{
    Disabled = 0,
    BlurBehind = 3,
    AcrylicBlurBehind = 4,
};

struct AccentPolicy
{
    AccentState state = AccentState::Disabled;
    DWORD flags = 0;
    DWORD gradientColor = 0;
    DWORD animationId = 0;
};

struct WindowCompositionAttributeData
{
    WindowCompositionAttribute attribute =
        WindowCompositionAttribute::AccentPolicy;
    void* data = nullptr;
    size_t size = 0;
};

using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(
    HWND, WindowCompositionAttributeData*);
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(
    HWND, DWORD, const void*, DWORD);
using DwmExtendFrameIntoClientAreaFn = HRESULT(WINAPI*)(
    HWND, const MARGINS*);

bool PresentLayeredFrame(HWND hwnd, modern_menu::SubmenuViewport viewport, HDC dc, BYTE alpha)
{
    performance::Scope trace("menu.preview.present", "layered-window");
    performance::Value("menu.preview.present", "pixels", {},
        static_cast<double>(viewport.size.cx) * viewport.size.cy);
    POINT source{0, viewport.sourceTop};
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    return UpdateLayeredWindow(hwnd, nullptr, &viewport.position, &viewport.size, dc, &source,
        0, &blend, ULW_ALPHA) != FALSE;
}

} // namespace

struct Window::OpeningFrame
{
    explicit OpeningFrame(modern_menu::SubmenuEntrance transition) : motion(transition) {}
    ~OpeningFrame() { ReleaseBitmap(); }
    OpeningFrame(const OpeningFrame&) = delete;
    OpeningFrame& operator=(const OpeningFrame&) = delete;

    void ReplaceBitmap(HDC dc, HBITMAP bitmap, HGDIOBJ previous)
    {
        ReleaseBitmap();
        sourceDc = dc;
        sourceBitmap = bitmap;
        originalBitmap = previous;
    }

    void ReleaseBitmap()
    {
        if (sourceDc)
        {
            if (originalBitmap) SelectObject(sourceDc, originalBitmap);
            DeleteDC(sourceDc);
            DeleteObject(sourceBitmap);
        }
    }

    modern_menu::SubmenuEntrance motion;
    POINT target{};
    SIZE size{};
    LONG shownSourceTop = 0;
    BYTE shownAlpha = 255;
    HDC sourceDc = nullptr;
    HBITMAP sourceBitmap = nullptr;
    HGDIOBJ originalBitmap = nullptr;
};

Window::Window(WallpaperBackdropCaptureHandler captureHandler,
    UiAnimationScheduler* animationScheduler)
    : animationScheduler_(animationScheduler),
      wallpaperBackdropCaptureHandler_(std::move(captureHandler))
{
}

Window::~Window()
{
    Close();
}

void Window::PrefetchDesktopWallpaperBackdrop(
    HWND owner, POINT screenPoint)
{
    if (!EnsureCreated(owner)) return;
    const HMONITOR selectedMonitor = MonitorFromPoint(
        screenPoint, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor{ sizeof(monitor) };
    if (!selectedMonitor ||
        !GetMonitorInfoW(selectedMonitor, &monitor))
        return;
    StartWallpaperEngineBackdropCapture(monitor.rcMonitor);
}

bool Window::EnsureCreated(HWND owner)
{
    static const bool registered = [] {
        WNDCLASSEXW windowClass{ sizeof(windowClass) };
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kPreviewWindowClass;
        return RegisterClassExW(&windowClass) != 0 ||
            GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    if (!registered) return false;
    if (hwnd_ && IsWindow(hwnd_)) return true;
    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kPreviewWindowClass, L"", WS_POPUP,
        0, 0, 1, 1, owner, nullptr, GetModuleHandleW(nullptr), this);
    return hwnd_ != nullptr;
}

bool Window::Show(const Model& model, const modern_menu::HoverInfo& anchor,
    HWND owner, UINT dpi, bool lightTheme, ApplyHandler onApply,
    modern_menu::Appearance appearance, modern_menu::SubmenuEntranceSettings entrance)
{
    CancelScheduledShow();
    if (model.Empty()) return false;
    if (!EnsureCreated(owner))
        return false;

    dpi_ = dpi ? dpi : USER_DEFAULT_SCREEN_DPI;
    const modern_menu::Appearance effectiveAppearance =
        modern_menu::appearance_rules::ResolveForCurrentWindows(
            appearance, lightTheme);
    lightTheme_ = modern_menu::appearance_rules::IsLightTheme(
        effectiveAppearance, lightTheme);
    blurEnabled_ = modern_menu::appearance_rules::UsesSystemBlur(
        effectiveAppearance);
    menuPanelPaddingDip_ = modern_menu::appearance_rules::PanelPaddingDip(
        effectiveAppearance);
    panelRadiusDip_ = modern_menu::appearance_rules::CompanionPanelRadiusDip(
        effectiveAppearance);
    onApply_ = std::move(onApply);
    entranceSettings_ = entrance;
    ApplyWindowAppearance();
    return ShowModel(model, anchor);
}

bool Window::ShowModel(Model model, const modern_menu::HoverInfo& anchor)
{
    std::wstring identity = ModelIdentity(model);
    if (!IsOpen() || identity != modelIdentity_)
    {
        currentCard_ = std::min(model.initialCard, model.cards.size() - 1);
        modelIdentity_ = std::move(identity);
        model_ = std::move(model);
    }
    anchor_ = anchor;
    componentHovered_ = false;
    waitingForWallpaperEngineFrame_ = false;
    currentCard_ = std::min(currentCard_, model_.cards.size() - 1);
    if (!IsWindowVisible(hwnd_))
    {
        desktopWallpaper_ = {};
        desktopWallpaperBounds_ = {};
        desktopWallpaperEngineFrame_.reset();
        if (std::any_of(model_.cards.begin(), model_.cards.end(),
                [](const Card& value) {
                    return value.useDesktopWallpaperStage;
                }))
        {
            if (LoadDesktopWallpaperBackdrop() ==
                WallpaperBackdropLoadResult::WaitingForCapture)
            {
                waitingForWallpaperEngineFrame_ = true;
                return true;
            }
        }
    }
    return ShowCurrent();
}

bool Window::ShowCurrent()
{
    const bool firstFrame = !IsWindowVisible(hwnd_);
    if (!RenderCurrent(firstFrame))
    {
        Hide();
        return false;
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    if (firstFrame && opening_)
    {
        opening_->motion.Start();
        if (animationScheduler_ && animationScheduler_->WaitHandle())
            entranceFrame_ = animationScheduler_->StartAnimation(UiAnimationSurface::Popup,
                [this](double) { return AdvanceEntrance(); });
        if (!entranceFrame_ && !SetTimer(hwnd_, kEntranceTimer, USER_TIMER_MINIMUM, nullptr))
            FinishEntrance();
    }
    return true;
}

bool Window::PresentEntrance(double remaining)
{
    auto& frame = *opening_;
    const LONG top = frame.motion.Top(remaining);
    const auto viewport = modern_menu::ResolveSubmenuViewport(
        {frame.target.x, top}, frame.size, frame.target.y - top);
    const BYTE alpha = frame.motion.Fades()
        ? modern_menu::SubmenuEntrance::LayeredAlpha(remaining) : BYTE{255};
    if (viewport.sourceTop == frame.shownSourceTop && alpha == frame.shownAlpha) return true;
    // Crop from the existing premultiplied frame and resize in the same update.
    if (!PresentLayeredFrame(hwnd_, viewport, frame.sourceDc, alpha))
        return false;
    frame.shownSourceTop = viewport.sourceTop;
    frame.shownAlpha = alpha;
    return true;
}

bool Window::AdvanceEntrance()
{
    if (!opening_) return false;
    const double remaining = opening_->motion.Remaining();
    if (remaining > 0.0 && PresentEntrance(remaining))
        return true;
    entranceFrame_ = 0; // Returning false retires the scheduler callback.
    FinishEntrance();
    return false;
}

void Window::FinishEntrance()
{
    const bool settled = PresentEntrance(0.0);
    CancelEntrance();
    if (!settled && !RenderCurrent())
        Hide();
}

void Window::CancelEntrance()
{
    if (!opening_) return;
    if (entranceFrame_)
        animationScheduler_->Cancel(std::exchange(entranceFrame_, 0));
    else
        KillTimer(hwnd_, kEntranceTimer);
    opening_.reset();
}

void Window::ScheduleShow(const Model& model,
    const modern_menu::HoverInfo& anchor)
{
    if (!IsOpen()) return;
    CancelScheduledShow();
    if (model.Empty()) return;
    if (ModelIdentity(model) == modelIdentity_)
    {
        anchor_ = anchor;
        return;
    }

    pendingModel_ = model;
    pendingAnchor_ = anchor;
    StartHoverTimer(modern_menu::kSubmenuOpenDelayMs);
}

bool Window::IsOpen() const
{
    return hwnd_ && (IsWindowVisible(hwnd_) || waitingForWallpaperEngineFrame_);
}

void Window::StartHoverTimer(UINT delay)
{
    // KillTimer cannot retract a queued WM_TIMER. Give each transition its
    // own ID so an older notification cannot commit a newer hover target.
    if (++nextHoverTimerId_ == 0) ++nextHoverTimerId_;
    hoverTimer_ = SetTimer(hwnd_, nextHoverTimerId_, delay, nullptr);
}

void Window::CancelScheduledShow()
{
    if (hoverTimer_)
        KillTimer(hwnd_, std::exchange(hoverTimer_, 0));
    pendingModel_ = {};
    pendingAnchor_ = {};
}

void Window::Hide()
{
    CancelScheduledShow();
    CancelEntrance();
    if (hwnd_ && IsWindow(hwnd_))
    {
        // Hiding the window may be followed by a queued mouse-leave notification.
        waitingForWallpaperEngineFrame_ = false;
        ShowWindow(hwnd_, SW_HIDE);
        pointerTracking_ = false;
        componentHovered_ = false;
        desktopWallpaper_ = {};
        desktopWallpaperBounds_ = {};
        desktopWallpaperEngineFrame_.reset();
    }
}

void Window::Close()
{
    CancelScheduledShow();
    CancelEntrance();
    CancelWallpaperEngineBackdropCapture();
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    width_ = 0;
    height_ = 0;
    model_ = {};
    modelIdentity_.clear();
    onApply_ = {};
    anchor_ = {};
    cardFrameCache_.clear();
    cardFrameCacheBytes_ = 0;
    cardFrameUseSerial_ = 0;
    desktopWallpaper_ = {};
    desktopWallpaperBounds_ = {};
    wallpaperEngineCache_.reset();
    wallpaperEngineCacheBounds_ = {};
    desktopWallpaperEngineFrame_.reset();
    waitingForWallpaperEngineFrame_ = false;
}

RECT Window::OptionBoundsForTesting(
    OptionSetting setting, bool value) const
{
    const auto match = std::find_if(
        optionHits_.begin(), optionHits_.end(),
        [&](const OptionHit& hit) {
            return hit.setting == setting && hit.value == value;
        });
    return match == optionHits_.end() ? RECT{} : match->bounds;
}

std::wstring Window::ModelIdentity(const Model& model) const
{
    std::wstring result = model.title + L"|" +
        std::to_wstring(model.cards.size()) + L"|initial:" +
        std::to_wstring(model.initialCard);
    for (const Card& card : model.cards)
    {
        result += L"|" + card.cacheKey +
            (card.lightStage ? L":stage-light" : L":stage-dark") + L":" +
            std::to_wstring(widget_preview::WallpaperFingerprint(
                card.stageWallpaper ? *card.stageWallpaper :
                    widget_preview::Wallpaper{})) +
            (card.useDesktopWallpaperStage ? L":desktop-wallpaper" : L"");
    }
    return result;
}

Window::WallpaperBackdropLoadResult
Window::LoadDesktopWallpaperBackdrop()
{
    if (!runtime_modules::Allowed(runtime_modules::Module::WallpaperPreview))
    {
        CancelWallpaperEngineBackdropCapture();
        wallpaperEngineCache_.reset();
        desktopWallpaperEngineFrame_.reset();
    }
    const RECT sample = model_.cards[currentCard_].barBackdropBounds.value_or(anchor_.popupScreenRect);
    const POINT anchor{
        (sample.left + sample.right) / 2,
        (sample.top + sample.bottom) / 2,
    };
    const HMONITOR selectedMonitor = MonitorFromPoint(anchor,
        MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor{ sizeof(monitor) };
    if (!selectedMonitor || !GetMonitorInfoW(selectedMonitor, &monitor))
        return WallpaperBackdropLoadResult::Ready;
    const int width = monitor.rcMonitor.right - monitor.rcMonitor.left;
    const int height = monitor.rcMonitor.bottom - monitor.rcMonitor.top;
    if (width <= 0 || height <= 0)
        return WallpaperBackdropLoadResult::Ready;

    if (wallpaperEngineCaptureState_)
        FinishWallpaperEngineBackdropCapture(wallpaperEngineCaptureState_->generation);

    if (wallpaperEngineCache_ &&
        EqualRect(&wallpaperEngineCacheBounds_, &monitor.rcMonitor))
    {
        desktopWallpaperEngineFrame_ = wallpaperEngineCache_;
        desktopWallpaperBounds_ = monitor.rcMonitor;
        return WallpaperBackdropLoadResult::Ready;
    }

    if (wallpaperEngineCaptureState_ &&
        EqualRect(&wallpaperEngineCaptureState_->requestedBounds, &monitor.rcMonitor))
        return WallpaperBackdropLoadResult::WaitingForCapture;

    StaticWallpaperSettings settings = ReadLegacyWallpaperSettings();
    ScopedComApartment com;
    ComPtr<IDesktopWallpaper> wallpaperApi;
    if ((SUCCEEDED(com.result) || com.result == RPC_E_CHANGED_MODE) &&
        FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wallpaperApi))))
        wallpaperApi.Reset();

    if (wallpaperApi)
    {
        COLORREF backgroundColor{};
        if (SUCCEEDED(wallpaperApi->GetBackgroundColor(&backgroundColor)))
            settings.backgroundColor = backgroundColor;
        DESKTOP_WALLPAPER_POSITION systemPosition{};
        if (SUCCEEDED(wallpaperApi->GetPosition(&systemPosition)))
            settings.position = ToWallpaperPosition(systemPosition);
    }

    std::wstring monitorId;
    UINT monitorCount = 0;
    if (wallpaperApi && SUCCEEDED(
            wallpaperApi->GetMonitorDevicePathCount(&monitorCount)))
    {
        for (UINT index = 0; index < monitorCount; ++index)
        {
            LPWSTR rawMonitorId = nullptr;
            if (FAILED(wallpaperApi->GetMonitorDevicePathAt(
                    index, &rawMonitorId)) || !rawMonitorId)
                continue;
            RECT candidate{};
            const bool matches = SUCCEEDED(wallpaperApi->GetMonitorRECT(
                    rawMonitorId, &candidate)) &&
                MonitorFromRect(&candidate, MONITOR_DEFAULTTONULL) ==
                    selectedMonitor;
            if (matches)
                monitorId = rawMonitorId;
            CoTaskMemFree(rawMonitorId);
            if (matches) break;
        }
    }

    if (wallpaperApi)
    {
        LPWSTR rawWallpaperPath = nullptr;
        HRESULT pathResult = wallpaperApi->GetWallpaper(
            settings.position == widget_preview::WallpaperPosition::Span
                ? nullptr
                : (monitorId.empty() ? nullptr : monitorId.c_str()),
            &rawWallpaperPath);
        if ((FAILED(pathResult) || pathResult == S_FALSE ||
                !rawWallpaperPath || !*rawWallpaperPath) &&
            settings.position == widget_preview::WallpaperPosition::Span &&
            !monitorId.empty())
        {
            if (rawWallpaperPath) CoTaskMemFree(rawWallpaperPath);
            rawWallpaperPath = nullptr;
            pathResult = wallpaperApi->GetWallpaper(
                monitorId.c_str(), &rawWallpaperPath);
        }
        if (pathResult == S_OK)
            settings.path = rawWallpaperPath
                ? std::filesystem::path(rawWallpaperPath)
                : std::filesystem::path{};
        if (rawWallpaperPath) CoTaskMemFree(rawWallpaperPath);
    }

    const widget_preview::Wallpaper source =
        widget_preview::LoadWallpaperImage(settings.path);
    if (source.pixels.empty())
    {
        desktopWallpaper_.width = width;
        desktopWallpaper_.height = height;
        desktopWallpaper_.pixels.assign(
            static_cast<std::size_t>(width) * height,
            ToOpaquePixel(settings.backgroundColor));
    }
    else
    {
        const RECT canvasBounds =
            settings.position == widget_preview::WallpaperPosition::Tile ||
                settings.position == widget_preview::WallpaperPosition::Span
            ? VirtualDesktopBounds()
            : monitor.rcMonitor;
        desktopWallpaper_ = widget_preview::RenderWallpaperRegion(
            source, canvasBounds, monitor.rcMonitor, settings.position,
            ToOpaquePixel(settings.backgroundColor));
    }
    desktopWallpaperBounds_ = monitor.rcMonitor;
    return WallpaperBackdropLoadResult::Ready;
}

void Window::StartWallpaperEngineBackdropCapture(
    const RECT& monitorBounds)
{
    if (!hwnd_ || !IsWindow(hwnd_))
        return;
    if (!runtime_modules::Allowed(runtime_modules::Module::WallpaperPreview)) return;
    WallpaperBackdropCaptureHandler captureHandler =
        wallpaperBackdropCaptureHandler_;
#if defined(SNOWDESKTOP_ENABLE_WALLPAPER_ENGINE_CAPTURE)
    if (!captureHandler)
    {
        captureHandler = [](const RECT& bounds, DWORD timeoutMs,
                             const std::atomic_bool* cancelled) {
            WallpaperBackdropCaptureResult capture;
            auto result =
                wallpaper_engine_capture::CaptureOneShotForMonitor(
                    bounds, timeoutMs, cancelled);
            capture.wallpaper.width = result.backdrop.width;
            capture.wallpaper.height = result.backdrop.height;
            capture.wallpaper.pixels =
                std::move(result.backdrop.pixels);
            capture.desktopBounds = result.backdrop.desktopBounds;
            return capture;
        };
    }
#endif
    if (!captureHandler)
        return;
    if (wallpaperEngineCaptureState_)
    {
        FinishWallpaperEngineBackdropCapture(wallpaperEngineCaptureState_->generation);
        if (wallpaperEngineCaptureState_)
            return;
    }

    auto state = std::make_shared<WallpaperEngineCaptureState>();
    state->policyRevision = runtime_modules::Revision(runtime_modules::Module::WallpaperPreview);
    state->generation = ++wallpaperCaptureGeneration;
    state->requestedBounds = monitorBounds;
    state->deadline = GetTickCount64() + kWallpaperEngineCaptureTimeoutMs;

    // The driver can outlive a cancelled request. Permit only one outstanding
    // worker across preview windows so reopening cannot overlap GPU sessions.
    if (wallpaperCaptureInFlight.test_and_set())
        return;
    if (!SetTimer(hwnd_, kWallpaperEngineCaptureTimer, kWallpaperEngineCaptureTimeoutMs, nullptr))
    {
        wallpaperCaptureInFlight.clear();
        return;
    }

    wallpaperEngineCaptureState_ = state;
    const HWND notifyWindow = hwnd_;
    try
    {
        std::thread([state, monitorBounds, notifyWindow,
                        captureHandler = std::move(captureHandler)] {
            WallpaperBackdropCaptureResult result;
            try
            {
                result = captureHandler(monitorBounds, kWallpaperEngineCaptureTimeoutMs,
                    &state->cancelled);
            }
            catch (...)
            {
                // Let the preview use its static backdrop if capture fails.
            }
            std::lock_guard lock(state->mutex);
            state->completed = true;
            wallpaperCaptureInFlight.clear();
            if (!state->cancelled.load(std::memory_order_relaxed))
            {
                state->wallpaper = std::move(result.wallpaper);
                state->desktopBounds = result.desktopBounds;
                PostMessageW(notifyWindow, kWallpaperEngineFrameReady, state->generation, 0);
            }
        }).detach();
    }
    catch (...)
    {
        wallpaperCaptureInFlight.clear();
        CancelWallpaperEngineBackdropCapture();
    }
}

void Window::FinishWallpaperEngineBackdropCapture(UINT_PTR generation)
{
    if (!wallpaperEngineCaptureState_ ||
        wallpaperEngineCaptureState_->generation != generation)
        return;
    widget_preview::Wallpaper wallpaper;
    RECT desktopBounds{};
    {
        auto& state = *wallpaperEngineCaptureState_;
        std::lock_guard lock(state.mutex);
        if (!state.completed && GetTickCount64() < state.deadline)
            return;
        if (state.completed &&
            runtime_modules::Allowed(runtime_modules::Module::WallpaperPreview) &&
            state.policyRevision == runtime_modules::Revision(runtime_modules::Module::WallpaperPreview))
        {
            wallpaper = std::move(state.wallpaper);
            desktopBounds = state.desktopBounds;
        }
    }
    CancelWallpaperEngineBackdropCapture();
    const bool waitingForFrame = waitingForWallpaperEngineFrame_;
    waitingForWallpaperEngineFrame_ = false;
    if (!wallpaper.pixels.empty())
    {
        auto sharedWallpaper =
            std::make_shared<widget_preview::Wallpaper>(
                std::move(wallpaper));
        wallpaperEngineCache_ = sharedWallpaper;
        wallpaperEngineCacheBounds_ = desktopBounds;
        if (hwnd_ &&
            (IsWindowVisible(hwnd_) || waitingForFrame))
        {
            desktopWallpaper_ = {};
            desktopWallpaperEngineFrame_ =
                std::move(sharedWallpaper);
            desktopWallpaperBounds_ = desktopBounds;
            if (waitingForFrame)
                ShowCurrent();
            else
                RenderCurrent();
        }
        return;
    }
    if (!waitingForFrame || !hwnd_ || model_.Empty())
        return;
    LoadDesktopWallpaperBackdrop();
    ShowCurrent();
}

void Window::CancelWallpaperEngineBackdropCapture()
{
    auto state = std::exchange(wallpaperEngineCaptureState_, {});
    if (!state)
        return;
    KillTimer(hwnd_, kWallpaperEngineCaptureTimer);
    // Serialize with the worker posting completion to this HWND. The worker
    // never holds this lock while calling the capture backend.
    std::lock_guard lock(state->mutex);
    state->cancelled.store(true, std::memory_order_relaxed);
}

bool Window::RenderCurrent(bool playEntrance)
{
    if (!hwnd_ || model_.Empty() || currentCard_ >= model_.cards.size())
        return false;
    performance::Scope trace("menu.preview.render", playEntrance ? "opening" : "update");
    Card& card = model_.cards[currentCard_];
    const bool barPreview = card.applySettings.barPosition != WidgetBarPosition::Desktop;
    const int padding = Scale(16, dpi_);
    const int gap = Scale(8, dpi_);
    const auto insetFor = [&](const Card& page) {
        return page.applySettings.barPosition == WidgetBarPosition::Desktop ? Scale(8, dpi_) : 0;
    };
    const auto pointerSpaceFor = [&](const Card& page) {
        return page.applySettings.barPosition != WidgetBarPosition::Desktop &&
            page.previewWidth >= page.previewHeight ? Scale(10, dpi_) : 0;
    };
    const int previewInset = insetFor(card);
    const int titleHeight = Scale(24, dpi_);
    const int pagerHeight = model_.cards.size() > 1 ? Scale(28, dpi_) : 0;
    const int optionHeight = Scale(30, dpi_);
    const int controlMargin = Scale(4, dpi_);
    const int previewWidth = std::max(1, card.previewWidth);
    const int previewHeight = std::max(1, card.previewHeight);
    // Place the pager against one shared header. Use the widest card for
    // horizontal placement and the tallest for work-area clamping only.
    // The visible window still ends immediately after the current controls.
    width_ = Scale(360, dpi_);
    for (const auto& page : model_.cards)
        width_ = std::max(width_, page.previewWidth + (padding + insetFor(page)) * 2);

    HFONT titleFont = CreateFontW(-Scale(17, dpi_), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT cardTitleFont = CreateFontW(-Scale(13, dpi_), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT bodyFont = CreateFontW(-Scale(11, dpi_), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT glyphFont = CreateFontW(-Scale(15, dpi_), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Symbol");

    HDC measureDc = CreateCompatibleDC(nullptr);
    const int textWidth = width_ - padding * 2;
    const int introductionHeight = MeasureTextHeight(measureDc, bodyFont,
        model_.introduction, textWidth, DT_LEFT | DT_WORDBREAK);
    const int resizeHintHeight = MeasureTextHeight(measureDc, bodyFont,
        model_.resizeHint, textWidth, DT_LEFT | DT_SINGLELINE);
    const auto& applyLabel = card.applyLabel.empty() ? model_.applyLabel : card.applyLabel;
    const bool hasApplyButton = HasVisibleText(applyLabel);
    const int applyButtonHeight = Scale(32, dpi_);
    const int cardHeaderHeight = Scale(21, dpi_);
    const int headerHeight = padding + titleHeight +
        (introductionHeight ? Scale(4, dpi_) + introductionHeight : 0) +
        (resizeHintHeight ? Scale(2, dpi_) + resizeHintHeight : 0) +
        (pagerHeight ? gap + pagerHeight : 0);
    struct PageLayout
    {
        int height, metadata, description;
        bool hasHeader, hasDescription;
    };
    const auto measurePage = [&](const Card& page) {
        const bool header = HasVisibleText(page.title) || HasVisibleText(page.sizeLabel);
        const bool description = HasVisibleText(page.description);
        const int text = MeasureTextHeight(measureDc, bodyFont, page.description, textWidth, DT_LEFT | DT_WORDBREAK);
        const int metadata = (header ? cardHeaderHeight : 0) +
            (header && description ? Scale(2, dpi_) : 0) + (description ? text : 0);
        const auto options = static_cast<int>(std::count_if(page.options.begin(), page.options.end(),
            [&](const Option& option) { return IsOptionVisible(page, option); }));
        const bool apply = HasVisibleText(page.applyLabel.empty() ? model_.applyLabel : page.applyLabel);
        const int height = headerHeight + gap + std::max(1, page.previewHeight) +
            pointerSpaceFor(page) + 2 * insetFor(page) +
            (metadata ? gap + metadata : 0) +
            (options ? gap + options * optionHeight + (options - 1) * controlMargin : 0) +
            (apply ? gap + applyButtonHeight : 0) + padding;
        return PageLayout{height, metadata, text, header, description};
    };
    const auto [pageHeight, metadataHeight, descriptionHeight, hasCardHeader, hasDescription] = measurePage(card);
    height_ = pageHeight;
    int placementHeight = height_;
    for (const auto& page : model_.cards)
        if (&page != &card) placementHeight = std::max(placementHeight, measurePage(page).height);
    if (measureDc) DeleteDC(measureDc);
    const POINT destination = ResolvePosition(anchor_.popupScreenRect, dpi_, placementHeight);

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width_;
    info.bmiHeader.biHeight = -height_;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* rawPixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info,
        DIB_RGB_COLORS, &rawPixels, nullptr, 0);
    HDC dc = bitmap ? CreateCompatibleDC(nullptr) : nullptr;
    if (!bitmap || !dc || !rawPixels)
    {
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        if (titleFont) DeleteObject(titleFont);
        if (cardTitleFont) DeleteObject(cardTitleFont);
        if (bodyFont) DeleteObject(bodyFont);
        if (glyphFont) DeleteObject(glyphFont);
        return false;
    }
    HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    auto* pixels = static_cast<std::uint32_t*>(rawPixels);
    std::vector<float> controlCoverage(static_cast<size_t>(width_) * height_, 0.0f);
    std::fill_n(pixels, static_cast<size_t>(width_) * height_, 0u);

    const auto palette = menu_icon::ResolvePalette(lightTheme_);
    RECT panel{ 0, 0, width_, height_ };
    Fill(dc, panel, palette.background);

    int cursorY = padding;
    RECT titleRect{ padding, cursorY, width_ - padding,
        cursorY + titleHeight };
    const int closeButtonSize = Scale(24, dpi_);
    closeRect_ = { titleRect.right - closeButtonSize, titleRect.top,
        titleRect.right, titleRect.top + closeButtonSize };
    titleRect.right = closeRect_.left - Scale(8, dpi_);
    DrawWrappedText(dc, titleFont, palette.text, model_.title, titleRect,
        DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawWrappedText(dc, titleFont, palette.text, L"\u00D7", closeRect_,
        DT_CENTER | DT_SINGLELINE);
    cursorY = titleRect.bottom;
    if (introductionHeight)
    {
        cursorY += Scale(4, dpi_);
        RECT introductionRect{ padding, cursorY, width_ - padding,
            cursorY + introductionHeight };
        DrawWrappedText(dc, bodyFont, palette.disabledText,
            model_.introduction, introductionRect);
        cursorY = introductionRect.bottom;
    }
    if (resizeHintHeight)
    {
        cursorY += Scale(2, dpi_);
        RECT resizeHintRect{ padding, cursorY, width_ - padding,
            cursorY + resizeHintHeight };
        DrawWrappedText(dc, bodyFont, palette.disabledText,
            model_.resizeHint, resizeHintRect,
            DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        cursorY = resizeHintRect.bottom;
    }
    previousButton_ = {};
    nextButton_ = {};
    previousGlyphRect_ = {};
    nextGlyphRect_ = {};
    pagerRect_ = {};
    if (pagerHeight)
    {
        cursorY += gap;
        pagerRect_ = { padding, cursorY,
            width_ - padding, cursorY + pagerHeight };
        const int buttonWidth = Scale(42, dpi_);
        previousButton_ = pagerRect_;
        previousButton_.right = previousButton_.left + buttonWidth;
        nextButton_ = pagerRect_;
        nextButton_.left = nextButton_.right - buttonWidth;
        RECT statusRect{ previousButton_.right, pagerRect_.top,
            nextButton_.left, pagerRect_.bottom };
        RoundedBox(pixels, width_, height_, previousButton_, Scale(6, dpi_),
            palette.hoverBackground, palette.separator, controlCoverage.data());
        RoundedBox(pixels, width_, height_, nextButton_, Scale(6, dpi_),
            palette.hoverBackground, palette.separator, controlCoverage.data());
        DrawCenteredGlyph(dc, glyphFont,
            currentCard_ > 0 ? palette.text : palette.disabledText,
            L'\u2039', previousButton_, previousGlyphRect_);
        DrawCenteredText(dc, bodyFont, palette.text,
            std::to_wstring(currentCard_ + 1) + L" / " +
                std::to_wstring(model_.cards.size()), statusRect);
        DrawCenteredGlyph(dc, glyphFont,
            currentCard_ + 1 < model_.cards.size()
                ? palette.text : palette.disabledText,
            L'\u203a', nextButton_, nextGlyphRect_);
        cursorY = pagerRect_.bottom;
    }

    cursorY += gap;
    const int cardTop = cursorY + pointerSpaceFor(card);
    const int previewLeft = (width_ - previewWidth) / 2;
    previewRect_ = { previewLeft, cardTop + previewInset,
        previewLeft + previewWidth, cardTop + previewInset + previewHeight };
    cardRect_ = barPreview ? previewRect_ : RECT{ padding, cardTop, width_ - padding,
        previewRect_.bottom + previewInset };
    const int cardWidth = cardRect_.right - cardRect_.left;
    const int cardHeight = cardRect_.bottom - cardRect_.top;
    const int cardRadius = Scale(std::min(8, panelRadiusDip_), dpi_);
    snowdesktop::widget_preview::Wallpaper wallpaper;
    bool lightStage = card.lightStage;
    const widget_preview::Wallpaper* desktopWallpaper = desktopWallpaperEngineFrame_
        ? desktopWallpaperEngineFrame_.get() : &desktopWallpaper_;
    if (!barPreview)
    {
        if (card.useDesktopWallpaperStage && !desktopWallpaper->pixels.empty())
        {
            RECT screenCard = cardRect_;
            OffsetRect(&screenCard, destination.x, destination.y);
            wallpaper = snowdesktop::widget_preview::CropWallpaper(
                *desktopWallpaper, desktopWallpaperBounds_, screenCard);
        }
        if (wallpaper.pixels.empty() && card.stageWallpaper && !card.stageWallpaper->pixels.empty())
            wallpaper = snowdesktop::widget_preview::GenerateWallpaper(
                *card.stageWallpaper, cardWidth, cardHeight);
        if (wallpaper.pixels.empty())
            wallpaper = snowdesktop::widget_preview::GenerateWallpaper(
                cardWidth, cardHeight, card.lightStage);
        if (card.useDesktopWallpaperStage)
            lightStage = snowdesktop::widget_preview::WallpaperIsLight(wallpaper);
        Bitmap cardStage{wallpaper.width, wallpaper.height, wallpaper.pixels};
        for (int y = 0; y < cardStage.height; ++y)
        {
            for (int x = 0; x < cardStage.width; ++x)
            {
                const float coverage = detail::RoundedRectangleCoverage(
                    static_cast<float>(x) + 0.5f,
                    static_cast<float>(y) + 0.5f,
                    0.0f, 0.0f,
                    static_cast<float>(cardStage.width),
                    static_cast<float>(cardStage.height),
                    static_cast<float>(cardRadius));
                ApplyPremultipliedCoverage(cardStage.pixels[
                    static_cast<size_t>(y) * cardStage.width + x], coverage);
            }
        }
        DrawBitmap(dc, cardStage, cardRect_);
        RoundedOutline(pixels, width_, height_, previewRect_, Scale(6, dpi_),
            menu_icon::ResolvePalette(lightStage).separator);
    }

    StagePlacement stagePlacement{
        cardWidth, cardHeight,
        previewRect_.left - cardRect_.left,
        previewRect_.top - cardRect_.top,
        lightStage,
        barPreview ? nullptr : &wallpaper, barPreview };
    if (barPreview && card.barBackdropBounds && !desktopWallpaper->pixels.empty())
    {
        const RECT& bounds = *card.barBackdropBounds;
        const POINT center{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
        if (PtInRect(&desktopWallpaperBounds_, center))
        {
            stagePlacement.canvasWidth = desktopWallpaper->width;
            stagePlacement.canvasHeight = desktopWallpaper->height;
            stagePlacement.offsetX = bounds.left - desktopWallpaperBounds_.left;
            stagePlacement.offsetY = bounds.top - desktopWallpaperBounds_.top;
            stagePlacement.wallpaper = desktopWallpaper;
        }
    }

    std::wstring frameCacheKey = card.cacheKey.empty()
        ? std::wstring{}
        : card.cacheKey + SettingsCacheSuffix(
            card.applySettings, componentHovered_);
    if (!frameCacheKey.empty())
    {
        frameCacheKey += L":stage:" + std::to_wstring(cardWidth) + L"x" +
            std::to_wstring(cardHeight) + L"@" +
            std::to_wstring(stagePlacement.offsetX) + L"," +
            std::to_wstring(stagePlacement.offsetY) +
            (stagePlacement.lightTheme ? L":light" : L":dark") + L":" +
            std::to_wstring(
                stagePlacement.wallpaper ? snowdesktop::widget_preview::WallpaperFingerprint(
                    *stagePlacement.wallpaper) : 0);
    }
    Bitmap rendered;
    if (!frameCacheKey.empty())
    {
        const auto cached = cardFrameCache_.find(frameCacheKey);
        if (cached != cardFrameCache_.end())
        {
            cached->second.lastUse = ++cardFrameUseSerial_;
            rendered = cached->second.bitmap;
        }
    }
    if (rendered.pixels.empty() && card.render)
    {
        rendered = card.render(previewWidth, previewHeight, dpi_,
            stagePlacement, card.applySettings, componentHovered_);
        if (!frameCacheKey.empty() && !rendered.pixels.empty())
        {
            // Full-resolution frames vary with grid span and monitor DPI.
            // Keep recent previews warm without retaining 128 large rasters.
            constexpr std::size_t maximumBytes = 32ull * 1024 * 1024;
            const auto frameBytes = rendered.pixels.size() * sizeof(std::uint32_t);
            while (!cardFrameCache_.empty() &&
                (cardFrameCache_.size() >= 128 ||
                    cardFrameCacheBytes_ > maximumBytes ||
                    frameBytes > maximumBytes - cardFrameCacheBytes_))
            {
                const auto oldest = std::min_element(
                    cardFrameCache_.begin(), cardFrameCache_.end(),
                    [](const auto& a, const auto& b) {
                        return a.second.lastUse < b.second.lastUse;
                    });
                cardFrameCacheBytes_ -= oldest->second.bitmap.pixels.size() *
                    sizeof(std::uint32_t);
                cardFrameCache_.erase(oldest);
            }
            // A single unusually large active frame stays warm; the next
            // distinct frame evicts it before any other raster is retained.
            cardFrameCache_.emplace(frameCacheKey,
                CachedCardFrame{rendered, ++cardFrameUseSerial_});
            cardFrameCacheBytes_ += frameBytes;
        }
    }
    DrawBitmap(dc, rendered, previewRect_);
    if (barPreview && !IsRectEmpty(&rendered.barTarget))
    {
        // Point at the measured item without tinting its foreground or glass.
        GdiFlush();
        const auto& slot = rendered.barTarget;
        const bool vertical = rendered.verticalBar;
        const int center = vertical ? previewRect_.top + (slot.top + slot.bottom) / 2 :
            previewRect_.left + (slot.left + slot.right) / 2;
        const int tip = (vertical ? previewRect_.left : previewRect_.top) - Scale(3, dpi_);
        const int depth = Scale(7, dpi_);
        for (int row = 0; row < depth; ++row)
        {
            const float half = (row + .5f) * .9f;
            for (int col = -row - 1; col <= row + 1; ++col)
            {
                const float coverage = std::clamp(half + .5f - std::abs(static_cast<float>(col)), 0.f, 1.f);
                const int x = vertical ? tip - row : center + col;
                const int y = vertical ? center + col : tip - row;
                if (x < 0 || y < 0 || x >= width_ || y >= height_) continue;
                const auto index = static_cast<size_t>(y) * width_ + x;
                BlendRgb(pixels[index], lightTheme_ ? RGB(0, 95, 184) : RGB(117, 190, 255), coverage);
                controlCoverage[index] = coverage;
            }
        }
    }
    if (!barPreview)
        RoundedOutline(pixels, width_, height_, cardRect_, cardRadius,
            menu_icon::ResolvePalette(lightStage).separator);

    int controlsY = cardRect_.bottom;
    metadataRect_ = {};
    if (metadataHeight)
    {
        controlsY += gap;
        metadataRect_ = { padding, controlsY, width_ - padding,
            controlsY + metadataHeight };
        const int metadataLeft = padding;
        const int metadataRight = width_ - padding;
        int metadataY = controlsY;
        if (hasCardHeader)
        {
            RECT cardTitle{ metadataLeft, metadataY, metadataRight,
                metadataY + cardHeaderHeight };
            if (HasVisibleText(card.sizeLabel))
            {
                RECT badge = cardTitle;
                badge.left = std::max(
                    badge.left, badge.right - Scale(58, dpi_));
                RoundedBox(pixels, width_, height_, badge, Scale(7, dpi_),
                    palette.hoverBackground, palette.separator, controlCoverage.data());
                DrawCenteredText(dc, bodyFont, palette.disabledText,
                    card.sizeLabel, badge);
                cardTitle.right = badge.left - Scale(6, dpi_);
            }
            if (HasVisibleText(card.title))
            {
                DrawWrappedText(dc, cardTitleFont, palette.text, card.title,
                    cardTitle, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            metadataY += cardHeaderHeight;
        }
        if (hasDescription)
        {
            if (hasCardHeader) metadataY += Scale(2, dpi_);
            RECT descriptionRect{ metadataLeft, metadataY, metadataRight,
                metadataY + descriptionHeight };
            DrawWrappedText(dc, bodyFont, palette.disabledText,
                card.description, descriptionRect);
            metadataY = descriptionRect.bottom;
        }
        controlsY = metadataY;
    }

    optionHits_.clear();
    bool firstOption = true;
    for (const Option& option : card.options)
    {
        if (!IsOptionVisible(card, option)) continue;
        controlsY += firstOption ? gap : controlMargin;
        firstOption = false;
        RECT row{ padding, controlsY,
            width_ - padding, controlsY + optionHeight };
        const int choiceWidth = Scale(70, dpi_);
        const int choiceGap = Scale(6, dpi_);
        RECT onRect{ row.right - choiceWidth, row.top,
            row.right, row.bottom };
        RECT offRect{ onRect.left - choiceGap - choiceWidth, row.top,
            onRect.left - choiceGap, row.bottom };
        RECT labelRect{ row.left, row.top,
            offRect.left - Scale(8, dpi_), row.bottom };
        const bool enabled = OptionValue(card.applySettings, option.setting);
        DrawWrappedText(dc, bodyFont, palette.text,
            option.label, labelRect,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        const int capsuleRadius = optionHeight / 2;
        RoundedBox(pixels, width_, height_, offRect, capsuleRadius,
            enabled ? palette.background : palette.hoverBackground,
            enabled ? palette.separator : palette.accent, controlCoverage.data());
        RoundedBox(pixels, width_, height_, onRect, capsuleRadius,
            enabled ? palette.hoverBackground : palette.background,
            enabled ? palette.accent : palette.separator, controlCoverage.data());
        DrawCenteredText(dc, bodyFont,
            enabled ? palette.disabledText : palette.accent,
            option.offLabel, offRect);
        DrawCenteredText(dc, bodyFont,
            enabled ? palette.accent : palette.disabledText,
            option.onLabel, onRect);
        optionHits_.push_back({ offRect, option.setting, false });
        optionHits_.push_back({ onRect, option.setting, true });
        controlsY = row.bottom;
    }

    applyRect_ = {};
    if (hasApplyButton)
    {
        controlsY += gap;
        applyRect_ = { padding, controlsY, width_ - padding,
            controlsY + applyButtonHeight };
        RoundedBox(pixels, width_, height_, applyRect_, Scale(8, dpi_),
            palette.accent, palette.accent, controlCoverage.data());
        DrawCenteredText(dc, cardTitleFont, RGB(255, 255, 255),
            applyLabel, applyRect_);
    }

    if (titleFont) DeleteObject(titleFont);
    if (cardTitleFont) DeleteObject(cardTitleFont);
    if (bodyFont) DeleteObject(bodyFont);
    if (glyphFont) DeleteObject(glyphFont);

    GdiFlush();
    const int radius = Scale(panelRadiusDip_, dpi_);
    // Opaque companion panels have no DWM outline. Match the menu's visible
    // one-pixel frame, including its small Win10 rounded corners.
    if (!blurEnabled_)
        RoundedOutline(pixels, width_, height_, panel, radius,
            lightTheme_ ? RGB(215, 215, 215) : RGB(73, 73, 73));
    const unsigned contentAlpha = blurEnabled_ ? 246u : 255u;
    const unsigned materialAlpha = blurEnabled_
        ? modern_menu::appearance_rules::BlurPanelAlpha(lightTheme_)
        : 255u;
    const auto background = palette.background;
    const std::uint32_t backgroundRgb = (static_cast<std::uint32_t>(GetRValue(background)) << 16) |
        (static_cast<std::uint32_t>(GetGValue(background)) << 8) | GetBValue(background);
    const auto materialPixel = detail::ComposeSurfacePixel(backgroundRgb,
        background, 0.0f, materialAlpha, contentAlpha, 1.0f);
    for (int y = 0; y < height_; ++y)
    {
        const bool cornerRow = y < radius || y >= height_ - radius;
        for (int x = 0; x < width_; ++x)
        {
            const size_t index = static_cast<size_t>(y) * width_ + x;
            auto& pixel = pixels[index];
            // Straight edges are on integer boundaries, so only corner
            // pixels need fractional coverage at their pixel centers.
            if (cornerRow && (x < radius || x >= width_ - radius))
            {
                const float coverage = detail::RoundedRectangleCoverage(
                    static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f,
                    0.0f, 0.0f, static_cast<float>(width_),
                    static_cast<float>(height_), static_cast<float>(radius));
                pixel = coverage > 0.0f ? detail::ComposeSurfacePixel(pixel, background,
                    controlCoverage[index], materialAlpha, contentAlpha, coverage) : 0;
            }
            else if (!blurEnabled_)
            {
                pixel |= 0xff000000u;
            }
            else if (controlCoverage[index] == 0.0f && (pixel & 0xffffffu) == backgroundRgb)
            {
                pixel = materialPixel;
            }
            else
            {
                pixel = detail::ComposeSurfacePixel(pixel, background,
                    controlCoverage[index], materialAlpha, contentAlpha, 1.0f);
            }
        }
    }

    // Per-pixel alpha owns the rounded outline.
    if (paintObserverForTesting_) paintObserverForTesting_(pixels, width_, height_);

    std::optional<modern_menu::SubmenuEntrance> motion;
    if (opening_)
        motion = opening_->motion;
    else if (playEntrance && entranceSettings_.effect != animation::submenu_effect::Off)
        motion.emplace(entranceSettings_, dpi_);
    double remaining = 0.0;
    if (motion)
    {
        motion->SetTop(destination.y, height_);
        if (motion->Enabled())
            remaining = motion->Remaining();
        if (remaining == 0.0)
            motion.reset();
    }

    const bool fades = motion && motion->Fades();
    const BYTE alpha = fades ? modern_menu::SubmenuEntrance::LayeredAlpha(remaining) : BYTE{255};
    const POINT position{ destination.x, motion ? motion->Top(remaining) : destination.y };
    const SIZE size{ width_, height_ };
    const auto viewport = modern_menu::ResolveSubmenuViewport(position, size, destination.y - position.y);
    bool updated = PresentLayeredFrame(hwnd_, viewport, dc, alpha);
    if (!updated && motion)
    {
        motion.reset();
        updated = PresentLayeredFrame(hwnd_, {destination, size, 0}, dc, 255);
    }
    if (updated)
    {
        committedPositions_.push_back(destination);
        if (motion)
        {
            if (!opening_) opening_ = std::make_unique<OpeningFrame>(*motion);
            opening_->motion = *motion;
            opening_->target = destination;
            opening_->size = size;
            opening_->shownSourceTop = viewport.sourceTop;
            opening_->shownAlpha = alpha;
            opening_->ReplaceBitmap(dc, bitmap, oldBitmap);
            return true;
        }
        else
            CancelEntrance();
    }
    if (oldBitmap) SelectObject(dc, oldBitmap);
    DeleteDC(dc);
    DeleteObject(bitmap);
    return updated;
}

void Window::SelectRelative(int delta)
{
    if (model_.cards.empty()) return;
    const int next = std::clamp(
        static_cast<int>(currentCard_) + delta, 0,
        static_cast<int>(model_.cards.size()) - 1);
    if (next == static_cast<int>(currentCard_)) return;
    currentCard_ = static_cast<size_t>(next);
    componentHovered_ = false;
    const Card& nextCard = model_.cards[currentCard_];
    const RECT sample = nextCard.barBackdropBounds.value_or(anchor_.popupScreenRect);
    const POINT center{(sample.left + sample.right) / 2, (sample.top + sample.bottom) / 2};
    if (nextCard.useDesktopWallpaperStage && !PtInRect(&desktopWallpaperBounds_, center))
    {
        desktopWallpaperEngineFrame_.reset();
        if (LoadDesktopWallpaperBackdrop() == WallpaperBackdropLoadResult::WaitingForCapture)
        {
            waitingForWallpaperEngineFrame_ = true;
            return;
        }
    }
    RenderCurrent();
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
}

void Window::SetOption(OptionSetting setting, bool value)
{
    if (currentCard_ >= model_.cards.size()) return;
    ApplySettings& settings = model_.cards[currentCard_].applySettings;
    if (OptionValue(settings, setting) == value) return;
    SetOptionValue(settings, setting, value);
    if (settings.kind == ApplyKind::Collection &&
        setting == OptionSetting::ScrollContainerMode && !value)
        settings.listMode = false;
    RenderCurrent();
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
}

void Window::ApplyCurrent()
{
    if (!onApply_ || currentCard_ >= model_.cards.size()) return;
    const ApplySettings settings = model_.cards[currentCard_].applySettings;
    if (settings.kind != ApplyKind::None)
        onApply_(settings);
}

void Window::ApplyWindowAppearance()
{
    if (!hwnd_) return;
    static const HMODULE dwmModule = LoadLibraryW(L"dwmapi.dll");
    static const auto setDwmWindowAttribute = dwmModule
        ? reinterpret_cast<DwmSetWindowAttributeFn>(
            GetProcAddress(dwmModule, "DwmSetWindowAttribute"))
        : nullptr;
    static const auto extendDwmFrame = dwmModule
        ? reinterpret_cast<DwmExtendFrameIntoClientAreaFn>(
            GetProcAddress(dwmModule, "DwmExtendFrameIntoClientArea"))
        : nullptr;
    const BOOL darkMode = lightTheme_ ? FALSE : TRUE;
    const DWM_WINDOW_CORNER_PREFERENCE corner = blurEnabled_
        ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    const DWM_SYSTEMBACKDROP_TYPE backdrop = blurEnabled_
        ? DWMSBT_TRANSIENTWINDOW : DWMSBT_NONE;
    if (setDwmWindowAttribute)
    {
        setDwmWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE,
            &darkMode, sizeof(darkMode));
        setDwmWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE,
            &corner, sizeof(corner));
        setDwmWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE,
            &backdrop, sizeof(backdrop));
        const DWMNCRENDERINGPOLICY ncRendering = blurEnabled_
            ? DWMNCRP_ENABLED : DWMNCRP_DISABLED;
        setDwmWindowAttribute(hwnd_, DWMWA_NCRENDERING_POLICY,
            &ncRendering, sizeof(ncRendering));
        const COLORREF borderColor = blurEnabled_
            ? DWMWA_COLOR_DEFAULT : DWMWA_COLOR_NONE;
        setDwmWindowAttribute(hwnd_, DWMWA_BORDER_COLOR,
            &borderColor, sizeof(borderColor));
    }
    const MARGINS margins = blurEnabled_
        ? MARGINS{ -1, -1, -1, -1 }
        : MARGINS{};
    if (extendDwmFrame) extendDwmFrame(hwnd_, &margins);

    static const auto setWindowCompositionAttribute =
        reinterpret_cast<SetWindowCompositionAttributeFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"),
                "SetWindowCompositionAttribute"));
    if (!setWindowCompositionAttribute) return;
    if (!blurEnabled_)
    {
        AccentPolicy accent;
        accent.state = AccentState::Disabled;
        WindowCompositionAttributeData data;
        data.data = &accent;
        data.size = sizeof(accent);
        setWindowCompositionAttribute(hwnd_, &data);
        return;
    }
    const COLORREF tint =
        menu_icon::ResolvePalette(lightTheme_).background;
    const DWORD tintAlpha = modern_menu::appearance_rules::BlurTintAlpha(lightTheme_);
    AccentPolicy accent;
    accent.state = AccentState::AcrylicBlurBehind;
    accent.flags = 2;
    accent.gradientColor = (tintAlpha << 24) |
        (static_cast<DWORD>(GetBValue(tint)) << 16) |
        (static_cast<DWORD>(GetGValue(tint)) << 8) |
        static_cast<DWORD>(GetRValue(tint));
    WindowCompositionAttributeData data;
    data.data = &accent;
    data.size = sizeof(accent);
    if (!setWindowCompositionAttribute(hwnd_, &data))
    {
        accent.state = AccentState::BlurBehind;
        accent.gradientColor = 0;
        setWindowCompositionAttribute(hwnd_, &data);
    }
}

POINT Window::ResolvePosition(const RECT& menuBounds, UINT dpi, int placementHeight) const
{
    const int overlap = Scale(modern_menu::kSubmenuOverlapDip, dpi);
    const int panelPadding = Scale(menuPanelPaddingDip_, dpi);
    const LONG remainingSlideY = anchor_.remainingSlideY;
    const POINT monitorPoint{
        (menuBounds.left + menuBounds.right) / 2,
        (menuBounds.top + menuBounds.bottom) / 2 + remainingSlideY,
    };
    MONITORINFO info{ sizeof(info) };
    if (!GetMonitorInfoW(MonitorFromPoint(monitorPoint,
            MONITOR_DEFAULTTONEAREST), &info))
    {
        info.rcWork = { 0, 0, GetSystemMetrics(SM_CXSCREEN),
            GetSystemMetrics(SM_CYSCREEN) };
    }
    int left = menuBounds.right - overlap;
    if (left + width_ > info.rcWork.right)
        left = menuBounds.left - width_ + overlap;
    left = std::clamp(left, static_cast<int>(info.rcWork.left),
        std::max(static_cast<int>(info.rcWork.left),
            static_cast<int>(info.rcWork.right) - width_));
    const int anchorTop = IsRectEmpty(&anchor_.itemScreenRect)
        ? menuBounds.top : anchor_.itemScreenRect.top - panelPadding;
    const int top = std::clamp(anchorTop + static_cast<int>(remainingSlideY),
        static_cast<int>(info.rcWork.top),
        std::max(static_cast<int>(info.rcWork.top),
            static_cast<int>(info.rcWork.bottom) - placementHeight));
    return { left, top };
}

LRESULT CALLBACK Window::WindowProc(
    HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<Window*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (!private_pointer::MessageAllowed(hwnd, message, wParam, lParam)) return 0;

    switch (message)
    {
    case WM_MOUSEMOVE:
    {
        self->CancelScheduledShow();
        if (!self->pointerTracking_)
        {
            TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE,
                hwnd, 0 };
            private_pointer::TrackLeave(&tracking);
            self->pointerTracking_ = true;
        }
        const LONG sourceTop = self->opening_ ? self->opening_->shownSourceTop : 0;
        const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) + sourceTop };
        const bool componentHovered =
            PtInRect(&self->previewRect_, point) != FALSE;
        if (componentHovered != self->componentHovered_)
        {
            self->componentHovered_ = componentHovered;
            self->RenderCurrent();
        }
        const bool optionClickable = std::any_of(
            self->optionHits_.begin(), self->optionHits_.end(),
            [&](const OptionHit& hit) {
                return PtInRect(&hit.bounds, point) != FALSE;
            });
        const bool clickable = PtInRect(&self->previousButton_, point) ||
            PtInRect(&self->nextButton_, point) ||
            PtInRect(&self->closeRect_, point) ||
            PtInRect(&self->applyRect_, point) || optionClickable;
        private_pointer::Cursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSELEAVE:
        self->pointerTracking_ = false;
        if (self->componentHovered_)
        {
            self->componentHovered_ = false;
            self->RenderCurrent();
        }
        return 0;
    case WM_CANCELMODE:
        self->pointerTracking_ = false;
        self->componentHovered_ = false;
        self->Hide();
        return 0;
    case WM_LBUTTONUP:
    {
        const LONG sourceTop = self->opening_ ? self->opening_->shownSourceTop : 0;
        const POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) + sourceTop };
        if (PtInRect(&self->closeRect_, point))
            self->Hide();
        else if (PtInRect(&self->previousButton_, point))
            self->SelectRelative(-1);
        else if (PtInRect(&self->nextButton_, point))
            self->SelectRelative(1);
        else
        {
            for (const auto& hit : self->optionHits_)
            {
                if (PtInRect(&hit.bounds, point))
                {
                    self->SetOption(hit.setting, hit.value);
                    return 0;
                }
            }
            if (PtInRect(&self->pagerRect_, point))
                return 0;
            if (PtInRect(&self->applyRect_, point))
                self->ApplyCurrent();
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE)
        {
            if (!(lParam & (1LL << 30))) self->Hide();
        }
        else if (wParam == VK_LEFT) self->SelectRelative(-1);
        else if (wParam == VK_RIGHT) self->SelectRelative(1);
        else if (wParam == VK_RETURN || wParam == VK_SPACE)
            self->ApplyCurrent();
        return 0;
    case WM_TIMER:
        if (wParam == kEntranceTimer)
        {
            if (!self->entranceFrame_) self->AdvanceEntrance();
        }
        else if (wParam == kWallpaperEngineCaptureTimer && self->wallpaperEngineCaptureState_)
            self->FinishWallpaperEngineBackdropCapture(self->wallpaperEngineCaptureState_->generation);
        else if (wParam == self->hoverTimer_ && self->hoverTimer_)
        {
            Model model = std::move(self->pendingModel_);
            const auto anchor = self->pendingAnchor_;
            self->CancelScheduledShow();

            POINT point{};
            if (!model.Empty() && IsWindowVisible(anchor.popupWindow) &&
                (anchor.keyboard ||
                    (private_pointer::CursorPosition(&point) &&
                        PtInRect(&anchor.itemScreenRect, point) &&
                        private_pointer::WindowAtPoint(point) == anchor.popupWindow)))
                self->ShowModel(std::move(model), anchor);
        }
        return 0;
    case kWallpaperEngineFrameReady:
        self->FinishWallpaperEngineBackdropCapture(wParam);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_SETCURSOR:
        private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_NCDESTROY:
        self->CancelEntrance();
        self->CancelWallpaperEngineBackdropCapture();
        self->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace snowdesktop::component_preview
