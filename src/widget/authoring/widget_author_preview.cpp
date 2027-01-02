#include "widget_author_preview.h"
#include "platform/process_image.h"
#include "widget_preview_bar.h"
#include "widgets/lua_scrollbars.h"
#include "common/utils.h"

#include "common/constants.h"
#include "common/json_value.h"
#include <tuple>
#include "data/data_paths.h"
#include "platform/auto_start_launch.h"
#include "common/l10n.h"
#include "dock/dock_layout_settings.h"
#include "layout/collection_popup_layout.h"
#include "system/status_bar/status_bar_view.h"
#include "theme/personalization.h"
#include "theme/panel_gradient_renderer.h"
#include "widget/api/widget_panel_options.h"
#include "widget/runtime/widget_engine.h"
#include "widget/view/widget_clip_geometry.h"
#include "widget/view/widget_panel_layout.h"
#include "widget/packages/widget_package.h"
#include "widget/packages/widget_package_manager.h"
#include "widget/packages/widget_package_validation.h"
#include "widget/preview/widget_preview_context.h"
#include "widget/preview/widget_preview_stage.h"
#include "widget/view/widget_outline.h"
#include "ui/preview/preview_png_writer.h"
#include "ui/render/native_tooltip_content.h"
#include "ui/render/app_font.h"
#include "ui/render/d2d_drawing.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string_view>
#include <system_error>
#include <vector>

namespace snowdesktop::widget_authoring
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr wchar_t kHostSwitch[] = L"--widget-author-preview";
constexpr wchar_t kPreviewWidgetId[] = L"__snowwidget_author_preview__";

class ScopedComInitialization
{
public:
    ScopedComInitialization()
        : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
    }

    ~ScopedComInitialization()
    {
        if (SUCCEEDED(result_)) CoUninitialize();
    }

    bool Ready() const
    {
        return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }
    HRESULT Result() const { return result_; }

private:
    HRESULT result_ = E_FAIL;
};

std::string PreviewUtf8(std::wstring_view value)
{
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
        static_cast<int>(value.size()), result.data(), length,
        nullptr, nullptr);
    return result;
}

std::string JsonString(std::string_view value)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.push_back('"');
    for (const unsigned char character : value)
    {
        switch (character)
        {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (character < 0x20)
            {
                result += "\\u00";
                result.push_back(hex[character >> 4]);
                result.push_back(hex[character & 0x0f]);
            }
            else
                result.push_back(static_cast<char>(character));
            break;
        }
    }
    result.push_back('"');
    return result;
}

std::string HresultText(HRESULT value)
{
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "HRESULT 0x%08X",
        static_cast<unsigned>(value));
    return buffer;
}

bool ParsePositiveInteger(std::wstring_view text, int minimum,
    int maximum, int& output)
{
    if (text.empty()) return false;
    const std::wstring owned(text);
    wchar_t* end = nullptr;
    errno = 0;
    const long value = std::wcstol(owned.c_str(), &end, 10);
    if (errno != 0 || !end || *end != L'\0' ||
        value < minimum || value > maximum)
        return false;
    output = static_cast<int>(value);
    return true;
}

bool InitializeGraphics(ComPtr<ID2D1Device>& d2dDevice,
    ComPtr<ID2D1DeviceContext>& context,
    ComPtr<IDWriteFactory>& dwriteFactory, std::string& error)
{
    ComPtr<ID3D11Device> d3dDevice;
    D3D_FEATURE_LEVEL featureLevel{};
    HRESULT result = D3D11CreateDevice(nullptr,
        D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
        D3D11_SDK_VERSION, &d3dDevice, &featureLevel, nullptr);
    if (FAILED(result))
    {
        result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &d3dDevice, &featureLevel, nullptr);
    }
    if (FAILED(result))
    {
        error = "cannot create the D3D11 preview device: " +
            HresultText(result);
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    result = d3dDevice.As(&dxgiDevice);
    if (FAILED(result))
    {
        error = "cannot query the DXGI preview device: " +
            HresultText(result);
        return false;
    }
    D2D1_FACTORY_OPTIONS options{};
    ComPtr<ID2D1Factory1> factory;
    result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1), &options,
        reinterpret_cast<void**>(factory.GetAddressOf()));
    if (FAILED(result))
    {
        error = "cannot create the Direct2D preview factory: " +
            HresultText(result);
        return false;
    }
    result = factory->CreateDevice(dxgiDevice.Get(), &d2dDevice);
    if (FAILED(result))
    {
        error = "cannot create the Direct2D preview device: " +
            HresultText(result);
        return false;
    }
    result = d2dDevice->CreateDeviceContext(
        D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context);
    if (FAILED(result))
    {
        error = "cannot create the Direct2D preview context: " +
            HresultText(result);
        return false;
    }
    result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwriteFactory.GetAddressOf()));
    if (FAILED(result))
    {
        error = "cannot create the DirectWrite preview factory: " +
            HresultText(result);
        return false;
    }
    return true;
}

struct PreviewAppearance
{
    PersonalizationSettings settings;
    std::string theme;
    bool lightStage = false;
};

std::optional<PreviewAppearance> ParseAppearance(std::string_view name)
{
    if (name == "dark")
        return PreviewAppearance{
            PersonalizationSettings::DarkPreset(), "dark", false };
    if (name == "light")
        return PreviewAppearance{
            PersonalizationSettings::LightPreset(), "light", true };
    if (name == "glass-dark")
        return PreviewAppearance{
            PersonalizationSettings::GlassDarkPreset(), "dark", false };
    if (name == "glass-light")
        return PreviewAppearance{
            PersonalizationSettings::GlassLightPreset(), "light", true };
    if (name == "glass-transparent")
        return PreviewAppearance{
            PersonalizationSettings::GlassTransparentPreset(), "dark", false };
    if (name == "acrylic-dark")
        return PreviewAppearance{
            PersonalizationSettings::AcrylicDarkPreset(), "dark", false };
    if (name == "acrylic-light")
        return PreviewAppearance{
            PersonalizationSettings::AcrylicLightPreset(), "light", true };
    return std::nullopt;
}

LuaWidgetTheme ThemeFromAppearance(const PersonalizationSettings& settings)
{
    const auto rgb = [](float red, float green, float blue) {
        const auto channel = [](float value) {
            return static_cast<int>(std::lround(
                std::clamp(value, 0.0f, 1.0f) * 255.0f));
        };
        return (channel(red) << 16) | (channel(green) << 8) |
            channel(blue);
    };
    LuaWidgetTheme theme;
    theme.bg = rgb(settings.widgetBgR, settings.widgetBgG,
        settings.widgetBgB);
    theme.border = rgb(settings.widgetBorderR, settings.widgetBorderG,
        settings.widgetBorderB);
    theme.alpha = settings.widgetAlpha;
    theme.borderAlpha = settings.widgetBorderAlpha;
    theme.gradientEndA = settings.gradientEndA;
    theme.cornerRadius = settings.cornerRadius;
    theme.contentTheme = settings.contentTheme;
    return theme;
}

struct ResolvedPreviewStyle
{
    LuaWidgetTheme theme;
    PersonalizationSettings material;
    bool lightStage = false;
};

ResolvedPreviewStyle ResolvePreviewStyle(WidgetEngine& engine,
    const PreviewAppearance& appearance)
{
    ResolvedPreviewStyle resolved;
    resolved.theme = engine.RuntimeGetWidgetTheme(kPreviewWidgetId);
    resolved.material = appearance.settings;
    resolved.lightStage = appearance.lightStage;
    bool customStyle = engine.HasCustomStyle(kPreviewWidgetId);
    if (customStyle)
    {
        const std::string follow = engine.RuntimeGetStorageValue(
            kPreviewWidgetId, "followPersonalization");
        if (follow == "1" || follow == "true") customStyle = false;
    }
    if (!customStyle)
        resolved.theme = ThemeFromAppearance(appearance.settings);
    if (customStyle)
    {
        resolved.material = PersonalizationSettings::DarkPreset();
        resolved.material.glassBlurRadius =
            appearance.settings.glassBlurRadius;
        resolved.material.contentTheme = appearance.settings.contentTheme;
        resolved.theme.cornerRadius = appearance.settings.cornerRadius;
        float bgR = 0.0f, bgG = 0.0f, bgB = 0.0f;
        float borderR = 1.0f, borderG = 1.0f, borderB = 1.0f;
        float borderWidth = 1.0f;
        bool edgeHighlightEnabled = false;
        float edgeHighlightWidth = kDefaultEdgeHighlightWidth;
        float edgeHighlightStrength = kDefaultEdgeHighlightStrength;
        float gradient = resolved.theme.gradientEndA;
        bool glass = false, acrylic = false;
        if (engine.ReadCustomColors(kPreviewWidgetId,
                bgR, bgG, bgB, resolved.theme.alpha,
                borderR, borderG, borderB, resolved.theme.borderAlpha,
                borderWidth, edgeHighlightEnabled, edgeHighlightWidth,
                edgeHighlightStrength,
                gradient, glass, acrylic, &resolved.material.panelGradient, &resolved.material.edgeLight))
        {
            resolved.theme.bg =
                (static_cast<int>(std::lround(bgR * 255.0f)) << 16) |
                (static_cast<int>(std::lround(bgG * 255.0f)) << 8) |
                static_cast<int>(std::lround(bgB * 255.0f));
            resolved.theme.border =
                (static_cast<int>(std::lround(borderR * 255.0f)) << 16) |
                (static_cast<int>(std::lround(borderG * 255.0f)) << 8) |
                static_cast<int>(std::lround(borderB * 255.0f));
            resolved.theme.gradientEndA = gradient;
            resolved.material.widgetBorderWidth = borderWidth;
            resolved.material.widgetEdgeHighlightEnabled =
                edgeHighlightEnabled;
            resolved.material.widgetEdgeHighlightWidth =
                edgeHighlightWidth;
            resolved.material.widgetEdgeHighlightStrength =
                edgeHighlightStrength;
            resolved.material.glassEnabled = glass;
            resolved.material.acrylicEnabled = glass && acrylic;

        }
        const std::string storedTheme = engine.RuntimeGetStorageValue(
            kPreviewWidgetId, "__contentTheme");
        if (storedTheme == "0" || storedTheme == "1")
            resolved.material.contentTheme = storedTheme[0] - '0';
        resolved.theme.contentTheme = resolved.material.contentTheme;
    }
    return resolved;
}

void DrawHostBackground(ID2D1DeviceContext* context,
    const ResolvedPreviewStyle& resolved, const RECT& bounds, float scale,
    bool drawMaterial, bool drawOverlay, ID2D1Geometry* outline)
{
    const LuaWidgetTheme& theme = resolved.theme;
    const auto color = [](int rgb, float alpha) {
        return D2D1::ColorF(
            static_cast<float>((rgb >> 16) & 0xff) / 255.0f,
            static_cast<float>((rgb >> 8) & 0xff) / 255.0f,
            static_cast<float>(rgb & 0xff) / 255.0f,
            std::clamp(alpha, 0.0f, 1.0f));
    };
    ComPtr<ID2D1SolidColorBrush> fill;
    ComPtr<ID2D1SolidColorBrush> border;
    if (FAILED(context->CreateSolidColorBrush(
            color(theme.bg, theme.alpha), &fill)) ||
        FAILED(context->CreateSolidColorBrush(
            color(theme.border, theme.borderAlpha), &border)))
        return;
    const float radius = std::max(0.0f, theme.cornerRadius * scale);
    const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(
        D2D1::RectF(static_cast<float>(bounds.left),
            static_cast<float>(bounds.top),
            static_cast<float>(bounds.right),
            static_cast<float>(bounds.bottom)), radius, radius);
    if (drawMaterial && !DrawPanelGradient(context, rounded.rect, radius,
            resolved.material.panelGradient, 1.f, true) && theme.alpha > 0.0f)
        smooth_corners::Fill(context, rounded.rect, radius, fill.Get());
    if (drawOverlay && resolved.material.glassEnabled &&
        resolved.material.acrylicEnabled)
    {
        snowdesktop::widget_preview::DrawAcrylicNoise(
            context, bounds, radius,
            resolved.material.contentTheme == 1);
    }
    if (drawOverlay && theme.borderAlpha > 0.0f)
    {
        const float strokeWidth = std::clamp(
            resolved.material.widgetBorderWidth,
            kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth) * scale;
        if (outline)
        {
            widget_runtime::DrawWidgetOutlineBorder(context, outline,
                color(theme.border, theme.borderAlpha), strokeWidth * 2.0f);
            return;
        }
        const float borderInset = strokeWidth * 0.5f;
        const auto borderBounds = D2D1::RectF(
            rounded.rect.left + borderInset, rounded.rect.top + borderInset,
            rounded.rect.right - borderInset, rounded.rect.bottom - borderInset);
        if (borderBounds.right > borderBounds.left &&
            borderBounds.bottom > borderBounds.top)
        {
            const float borderRadius = std::max(
                0.0f, radius - borderInset);
            smooth_corners::Stroke(context, borderBounds, borderRadius, border.Get(), strokeWidth);
        }
    }
}

void DrawHostEdgeHighlight(ID2D1DeviceContext* context,
    const ResolvedPreviewStyle& resolved, const RECT& bounds, float scale,
    ID2D1Geometry* outline)
{
    if (!resolved.material.widgetEdgeHighlightEnabled ||
        resolved.material.widgetEdgeHighlightStrength <= 0.0005f)
        return;
    const LuaWidgetTheme& theme = resolved.theme;
    const auto color = [](int rgb, float alpha) {
        return D2D1::ColorF(
            static_cast<float>((rgb >> 16) & 0xff) / 255.0f,
            static_cast<float>((rgb >> 8) & 0xff) / 255.0f,
            static_cast<float>(rgb & 0xff) / 255.0f,
            std::clamp(alpha, 0.0f, 1.0f));
    };
    const float radius = std::max(0.0f, theme.cornerRadius * scale);
    const float edgeWidth = std::clamp(
        resolved.material.widgetEdgeHighlightWidth,
        kMinimumWidgetBorderWidth, kMaximumWidgetBorderWidth) * scale;
    if (outline)
    {
        widget_runtime::DrawWidgetOutlineHighlight(context, outline,
            D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
                static_cast<float>(bounds.right), static_cast<float>(bounds.bottom)),
            color(theme.bg, theme.alpha), edgeWidth,
            resolved.material.widgetEdgeHighlightStrength, resolved.material.edgeLight);
        return;
    }
    (void)snowdesktop::widget_preview::DrawEdgeHighlight(
        context, bounds, radius, color(theme.bg, theme.alpha), edgeWidth,
        resolved.material.widgetEdgeHighlightStrength,
        resolved.material.edgeLight, snowdesktop::widget_preview::HighlightEdge::All, true);
}

void WriteOpener(std::ostream& output, const PreviewOpener& opener)
{
    output << ",\"opener\":{\"surface\":" << JsonString(opener.surface)
        << ",\"x\":" << opener.x << ",\"y\":" << opener.y
        << ",\"width\":" << opener.width << ",\"height\":" << opener.height << '}';
}

void DrawPreviewPlate(ID2D1DeviceContext* context, const RECT& frame, bool status,
    const PreviewRenderResult& result, const ResolvedPreviewStyle& style, float scale,
    const widget_preview::Wallpaper* wallpaper)
{
    auto fill = style;
    if (status) fill.material = StatusBarFillAppearance(style.material);
    fill.theme = ThemeFromAppearance(fill.material);
    const float shortSide = static_cast<float>(std::min(frame.right - frame.left, frame.bottom - frame.top));
    fill.theme.cornerRadius = status ? 0.f : std::min(fill.theme.cornerRadius, shortSide * .5f);
    if (fill.material.glassEnabled)
        widget_preview::DrawStage(context, frame,
            {style.lightStage, true, fill.material.glassBlurRadius, fill.theme.cornerRadius},
            {result.width, result.height, static_cast<int>(frame.left), static_cast<int>(frame.top)}, wallpaper);
    DrawHostBackground(context, fill, frame, status ? scale : 1.f, true, true, nullptr);
    if (status)
        DrawStatusBarEdge(context, frame, style.material, scale, DockPosition::Top);
    else
        DrawHostEdgeHighlight(context, fill, frame, 1.f, nullptr);
}

void DrawPreviewBar(ID2D1DeviceContext* context, IDWriteFactory* text, const PreviewBarScene& scene, bool status, bool merged,
    const PreviewRenderResult& result, const ResolvedPreviewStyle& style, float scale,
    const widget_preview::Wallpaper* wallpaper)
{
    widget_preview::DrawStage(context, {0, 0, result.width, result.height},
        {style.lightStage, false, 0.f, 0.f}, {}, wallpaper);
    DrawPreviewPlate(context, scene.frame, status, result, style, scale, wallpaper);
    if (status)
        widget_preview::DrawStatusNeighbours(context, text, scene.frame, scene.slot, scale, style.material, merged);
    if (!IsRectEmpty(&scene.mainFrame))
        DrawPreviewPlate(context, scene.mainFrame, false, result, style, scale, wallpaper);
}

bool DrawPanelHeader(ID2D1DeviceContext* context, IDWriteFactory* factory,
    const LuaWidgetPanelRequest& panel, RECT frame, bool darkInk)
{
    const auto close = widget_panel_layout::CloseButton(panel, frame);
    const auto title = widget_panel_layout::Title(panel, frame, close);
    const float scale = panel.LayoutScale();
    const auto ink = darkInk ? D2D1::ColorF(.10f, .12f, .16f) : D2D1::ColorF(1.f, 1.f, 1.f);
    D2DDrawing drawing;
    const auto draw = [&](const std::wstring& text, RECT bounds, bool heading) {
        if (text.empty() || IsRectEmpty(&bounds)) return true;
        ComPtr<IDWriteTextFormat> format;
        const float size = heading ? collection_popup_layout::ResolveTitleFontSize(scale)
                                   : collection_popup_layout::ResolveControlFontSize(scale);
        if (FAILED(app_fonts::CreateTextFormat(factory, L"Segoe UI",
                heading ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &format)))
            return false;
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        drawing.DrawTextEllipsis(context, factory, text, bounds, format.Get(), ink,
            heading ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER,
            DWRITE_PARAGRAPH_ALIGNMENT_CENTER, heading, nullptr);
        return true;
    };
    context->PushAxisAlignedClip(ToD2DRect(frame), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const bool ok = draw(panel.title, title, true) && draw(L"×", close, false);
    context->PopAxisAlignedClip();
    return ok;
}

std::string FirstValidationError(
    const snowdesktop::widget::ValidationReport& report)
{
    for (const auto& issue : report.issues)
    {
        if (issue.severity ==
            snowdesktop::widget::ValidationSeverity::Error)
            return issue.code + ": " + issue.message;
    }
    return "component package validation failed";
}

bool SaveProfileEvaluation(const std::filesystem::path& path, std::string_view json)
{
    if (json.size() > 65536) return false;
    const auto partial = std::filesystem::path(path.wstring() + L".partial");
    const auto file = CreateFileW(partial.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool saved = WriteFile(file, json.data(), static_cast<DWORD>(json.size()), &written, nullptr) &&
        written == json.size() && FlushFileBuffers(file);
    CloseHandle(file);
    return saved && MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
}

void WriteResultFile(const std::filesystem::path& path,
    const PreviewRenderResult& result)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (output) output << result.ToJson() << '\n';
}

// Only the requested PNG may replace an existing file. Claim a fresh directory
// for the implicit outputs, including when two preview requests run together.
std::filesystem::path CreateComparisonDirectory(const std::filesystem::path& output, bool desktop)
{
    const auto base = output.stem().wstring() + (desktop ? L".grids" : L".bars");
    for (int index = 1; index <= 1000; ++index)
    {
        const auto directory = output.parent_path() /
            (index == 1 ? base : base + L"-" + std::to_wstring(index));
        std::error_code error;
        if (std::filesystem::create_directory(directory, error)) return directory;
        if (error && error != std::errc::file_exists) break;
    }
    return {};
}

PreviewRenderResult RenderComparison(PreviewRenderRequest request)
{
    auto primary = RenderWidgetPreview(request);
    if (!primary.ok) return primary;
    const bool desktop = request.surface == "desktop";
    const auto directory = CreateComparisonDirectory(request.outputPng, desktop);
    if (directory.empty())
    {
        primary.ok = false;
        primary.stage = "png.variants";
        primary.error = "cannot create a new preview comparison directory";
        return primary;
    }
    // Every companion starts with the same storage, clock and data. Its own
    // callbacks measure and draw the allocation for that orientation or mode.
    const auto append = [&](const std::filesystem::path& filename) {
        request.outputPng = directory / filename;
        const auto variant = RenderWidgetPreview(request);
        if (!variant.ok)
        {
            primary.ok = false;
            primary.stage = variant.stage;
            primary.error = PreviewUtf8(request.outputPng.wstring()) + ": " + variant.error;
            return;
        }
        primary.variants.insert(primary.variants.end(), variant.variants.begin(), variant.variants.end());
    };
    if (desktop)
    {
        request.cellRatio = PreviewCellRatio{3, 5};
        append(L"3x5.png");
        if (primary.ok)
        {
            request.cellRatio = PreviewCellRatio{1, 1};
            append(L"1x1.png");
        }
    }
    else if (request.surface == "status-bar" || request.surface == "status-panel")
    {
        request.merged = !request.merged;
        append(request.merged ? L"merged.png" : L"standalone.png");
    }
    else
    {
        const bool popup = request.surface == "dock-panel" || request.surface == "dock-panel-vertical";
        const bool firstVertical = request.surface == "dock-vertical" || request.surface == "dock-panel-vertical";
        const auto dockView = [&](bool vertical, bool addLayoutSuffix) {
            if (!primary.ok) return;
            request.surface = popup ? (vertical ? "dock-panel-vertical" : "dock-panel")
                                    : (vertical ? "dock-vertical" : "dock-horizontal");
            std::wstring name = popup ? L"dock-panel-" : L"dock-";
            name += vertical ? L"vertical" : L"horizontal";
            if (addLayoutSuffix) name += L"-single-island";
            append(name + L".png");
        };
        dockView(!firstVertical, false);
        if (!request.singleIsland.has_value())
        {
            request.singleIsland = true;
            dockView(firstVertical, true);
            dockView(!firstVertical, true);
        }
    }
    return primary;
}

void WritePreviewReview(std::ostream& output, const PreviewRenderResult& result)
{
    if (!result.ok || result.performance) return;

    // Grouped results include the primary PNG.
    const auto& images = result.variants;
    const auto count = images.empty() ? 1u : images.size();
    std::ostringstream guidance;
    if (count > 1)
    {
        guidance << "Open each of the " << count << " images in variants[].output at native size (";
        for (std::size_t index = 0; index < count; ++index)
        {
            if (index) guidance << ", ";
            const auto& image = images[index];
            if (image.ratio)
                guidance << image.ratio->width << ':' << image.ratio->height;
            else if (image.surface == "status-bar" || image.surface == "status-panel")
                guidance << (image.merged ? "merged" : "standalone");
            else
                guidance << image.surface << (image.singleIsland.value_or(false) ? " single-island" : " multi-island");
        }
        guidance << "). ";
        if (result.surface == "desktop")
            guidance << "Compare text wrapping, spacing and clipping across grid ratios.";
        else if (result.opener)
            guidance << "Check each popup against its opener, including the gap, alignment, header and content edges.";
        else
            guidance << "Compare label visibility, control spacing and clipping in each bar layout.";
    }
    else
    {
        guidance << "Open the PNG from output at native size. ";
        if (result.tooltip)
            guidance << "Check tooltip placement and readability near the hovered control.";
        else if (result.canvasSize)
            guidance << "Check the crop, margins and readability at the exported size.";
        else if (result.contentOnly)
            guidance << "Check the isolated content for clipping and alignment.";
        else if (result.opener)
            guidance << "Check the popup and its opening bar together for spacing, alignment and clipping.";
        else if (result.panelLayout)
        {
            if (result.panelLayout->showHeader) guidance << "Check the header and close button. ";
            guidance << "Check the first and last controls against panelLayout. "
                "Verify dynamic panel options in the live host.";
        }
        else
            guidance << "Check text, control spacing and clipping in this layout.";
    }
    output << ",\"review\":{\"imageCount\":" << count
        << ",\"guidance\":" << JsonString(guidance.str()) << '}';
}
} // namespace

std::string PreviewRenderResult::ToJson() const
{
    std::ostringstream output;
    output << "{\"ok\":" << (ok ? "true" : "false")
        << ",\"stage\":" << JsonString(stage)
        << ",\"error\":" << JsonString(error)
        << ",\"output\":"
        << JsonString(PreviewUtf8(outputPng.wstring()));
    WritePreviewReview(output, *this);
    output << ",\"width\":" << width
        << ",\"height\":" << height
        << ",\"componentWidth\":" << componentWidth
        << ",\"componentHeight\":" << componentHeight
        << ",\"canvasSize\":" << canvasSize
        << ",\"padding\":" << padding
        << ",\"placementX\":" << placementX
        << ",\"placementY\":" << placementY
        << ",\"placementWidth\":" << placementWidth
        << ",\"placementHeight\":" << placementHeight
        << ",\"cornerRadius\":" << cornerRadius
        << ",\"columns\":" << columns
        << ",\"rows\":" << rows
        << ",\"dpi\":" << dpi
        << ",\"locale\":" << JsonString(locale)
        << ",\"theme\":" << JsonString(theme)
        << ",\"appearance\":" << JsonString(appearance)
        << ",\"contentTheme\":" << contentTheme
        << ",\"foregroundTheme\":" << JsonString(foregroundTheme)
        << ",\"dataState\":" << JsonString(dataState)
        << ",\"background\":"
        << JsonString(PreviewUtf8(backgroundImage.wstring()))
        << ",\"contentOnly\":" << (contentOnly ? "true" : "false");
    if (!variants.empty())
    {
        output << ",\"variants\":[";
        bool first = true;
        for (const auto& image : variants)
        {
            if (!first) output << ',';
            first = false;
            output << "{\"output\":" << JsonString(PreviewUtf8(image.output.wstring()))
                << ",\"surface\":" << JsonString(image.surface)
                << ",\"width\":" << image.width << ",\"height\":" << image.height
                << ",\"placementX\":" << image.placementX << ",\"placementY\":" << image.placementY
                << ",\"componentWidth\":" << image.componentWidth << ",\"componentHeight\":" << image.componentHeight;
            if (image.ratio)
                output << ",\"cellRatio\":\"" << image.ratio->width << ':' << image.ratio->height
                    << "\",\"cellWidth\":" << image.cellWidth << ",\"cellHeight\":" << image.cellHeight;
            if (image.barThickness) output << ",\"barThickness\":" << image.barThickness;
            if (image.singleIsland.has_value())
                output << ",\"dockLayout\":\"" << (*image.singleIsland ? "single-island" : "multi-island") << '"';
            if (image.opener) WriteOpener(output, *image.opener);
            if (image.surface == "status-bar" || image.surface == "status-panel") output << ",\"merged\":" << (image.merged ? "true" : "false");
            output << '}';
        }
        output << ']';
    }
    if (surface != "desktop")
        output << ",\"surface\":" << JsonString(surface)
               << ",\"barThickness\":" << barThickness;
    if (singleIsland.has_value())
        output << ",\"dockLayout\":\"" << (*singleIsland ? "single-island" : "multi-island") << '"';
    if (opener) WriteOpener(output, *opener);
    if (surface == "status-bar" || surface == "status-panel") output << ",\"merged\":" << (merged ? "true" : "false");
    if (panelLayout)
        output << ",\"panelLayout\":{\"showHeader\":" << (panelLayout->showHeader ? "true" : "false")
            << ",\"x\":" << panelLayout->x << ",\"y\":" << panelLayout->y
            << ",\"width\":" << panelLayout->width << ",\"height\":" << panelLayout->height << '}';
    if (!barChoice.empty()) output << ",\"barChoice\":" << JsonString(barChoice);
    if (!variant.empty()) output << ",\"variant\":" << JsonString(variant);
    if (!floatingId.empty()) output << ",\"floatingId\":" << JsonString(floatingId);
    if (requestedCornerRadius) output << ",\"requestedCornerRadius\":" << *requestedCornerRadius;
    if (tooltip)
        output << ",\"tooltip\":{\"key\":" << JsonString(tooltip->key)
               << ",\"title\":" << JsonString(PreviewUtf8(tooltip->title))
               << ",\"text\":" << JsonString(PreviewUtf8(tooltip->text))
               << ",\"x\":" << tooltip->x << ",\"y\":" << tooltip->y
               << ",\"width\":" << tooltip->width << ",\"height\":" << tooltip->height << '}';
    if (!pointerState.empty())
        output << ",\"pointer\":{\"state\":" << JsonString(pointerState)
               << ",\"target\":" << JsonString(pointerTarget) << '}';
    if (!scrolls.empty())
    {
        output << ",\"scrolls\":[";
        bool first = true;
        for (const auto& scroll : scrolls)
        {
            if (!first) output << ',';
            first = false;
            output << "{\"key\":" << JsonString(scroll.key)
                   << ",\"offset\":" << scroll.offset << ",\"maximum\":" << scroll.maximum
                   << ",\"horizontal\":" << (scroll.horizontal ? "true" : "false") << '}';
        }
        output << ']';
    }
    if (timeMs) output << ",\"timeMs\":" << *timeMs;
    if (elapsedMs) output << ",\"elapsedMs\":" << *elapsedMs;
    if (performance) output << ",\"performance\":" << performance->ToJson();
    output << '}';
    return output.str();
}

static bool LoadPreviewHistory(std::string_view json, std::int64_t now,
    widget_runtime::WidgetResourceHistory& history, std::string& error)
{
    using namespace widget_runtime;
    JsonValue streams;
    if (!ParseJson(json, streams, &error) || !streams.IsArray() || streams.array.empty() ||
        streams.array.size() > 64)
    {
        error = "history must be a JSON array of 1 to 64 streams";
        return false;
    }
    std::vector<std::tuple<std::string, std::string, HistorySeries>> seen;
    for (const auto& stream : streams.array)
    {
        const auto* topic = stream.Find("topic");
        const auto* contract = topic && topic->IsString() ? FindResourceHistoryContract(topic->string) : nullptr;
        const auto* samples = stream.Find("samples");
        const auto* id = stream.Find("id");
        const auto* metric = stream.Find("metric");
        if (!contract || !samples || !samples->IsArray() || samples->array.empty() ||
            samples->array.size() > WidgetResourceHistory::MaxPoints + 1 ||
            (id && (!contract->deviceKey || !id->IsString() || id->string.empty())) ||
            (contract->requiresAdapterId && !id) ||
            stream.object.size() != 2u + (id ? 1u : 0u) + (metric ? 1u : 0u))
        {
            error = "supply a history topic, matching device id if needed, and 1 to 62 samples";
            return false;
        }
        const std::string identity = id ? id->string : std::string{};
        const WidgetHistoryMetric* channel = nullptr;
        if (metric)
        {
            for (const auto& candidate : contract->metrics)
                if (metric->IsString() && metric->string == candidate.name) channel = &candidate;
            if (!channel || (channel->deviceOnly && !id))
            {
                error = "invalid history metric or missing device id";
                return false;
            }
        }
        const auto series = channel ? channel->series : HistorySeries::Default;
        const auto key = std::make_tuple(topic->string, identity, series);
        if (std::find(seen.begin(), seen.end(), key) != seen.end())
        {
            error = "duplicate history stream, combine both channels in one sample";
            return false;
        }
        seen.push_back(key);
        std::int64_t previous = -1;
        for (const auto& sample : samples->array)
        {
            const auto& fields = sample.array;
            if (!sample.IsArray() || fields.size() < 2 || fields.size() > 3 ||
                !fields[0].IsNumber() || fields[0].number < 0 || fields[0].number > 120000 ||
                std::floor(fields[0].number) != fields[0].number || fields[0].number >= static_cast<double>(now) ||
                (fields.size() == 3 && (channel || !contract->secondary)) ||
                std::any_of(fields.begin() + 1, fields.end(), [](const auto& field) {
                    return !field.IsNull() && (!field.IsNumber() || !std::isfinite(field.number)); }))
            {
                error = "expected [ageMs,value,optionalSecondary] with integer age from 0 to 120000";
                return false;
            }
            WidgetResourcePoint point;
            point.timestampMs = now - static_cast<std::int64_t>(fields[0].number);
            const auto bucket = point.timestampMs / WidgetResourceHistory::BucketMs;
            if (bucket <= previous)
            {
                error = "supply one sample per second, oldest first";
                return false;
            }
            previous = bucket;
            if (fields[1].IsNumber())
                (channel && channel->secondary ? point.secondary : point.primary) = fields[1].number;
            if (fields.size() == 3 && fields[2].IsNumber()) point.secondary = fields[2].number;
            history.Append(topic->string, identity, point, series);
        }
    }
    return true;
}

PreviewRenderResult RenderWidgetPreview(
    const PreviewRenderRequest& request)
{
    PreviewRenderResult result;
    result.outputPng = request.outputPng;
    result.columns = request.columns;
    result.rows = request.rows;
    result.dpi = request.dpi;
    result.locale = request.locale;
    result.theme = request.theme;
    result.appearance = request.appearance;
    result.dataState = request.dataState;
    result.backgroundImage = request.backgroundImage;
    result.canvasSize = request.canvasSize;
    result.padding = request.padding;
    result.contentOnly = request.contentOnly;
    result.surface = request.surface;
    result.merged = request.merged;
    result.floatingId = request.floatingId;
    result.variant = request.variant;
    result.timeMs = request.timeMs;
    result.elapsedMs = request.elapsedMs;
    const bool desktop = request.surface == "desktop";
    const bool status = request.surface == "status-bar";
    const bool statusPanel = request.surface == "status-panel";
    const bool dockPanel = request.surface == "dock-panel" || request.surface == "dock-panel-vertical";
    const bool withOpener = (statusPanel || dockPanel) && !request.panelOnly &&
        !request.contentOnly && !request.canvasSize;
    const bool floating = request.surface == "floating";
    const bool standalone = request.surface == "panel" || request.surface == "dialog" ||
        request.surface == "popover";
    const bool panel = standalone || statusPanel || dockPanel || floating;
    int panelRadius = widget_api::kPanelCornerRadius;
    result.requestedCornerRadius = request.panelCornerRadius;
    const bool vertical = request.surface == "dock-vertical" || request.surface == "dock-panel-vertical";
    const bool dock = request.surface == "dock-vertical" || request.surface == "dock-horizontal";
    const bool bar = status || dock;
    const bool hover = request.hoverX >= 0 && request.hoverY >= 0;
    const bool barHover = hover && bar && !request.pressed;
    const bool framedDock = (dock || (dockPanel && withOpener)) && !request.canvasSize && !request.contentOnly;
    if (framedDock) result.singleIsland = request.singleIsland.value_or(false);
    if ((request.singleIsland.has_value() && !framedDock) || (!desktop && !bar && !panel) ||
        (request.panelOnly && !(statusPanel || dockPanel)) ||
        (!bar && !withOpener && request.barThickness != 0) ||
        (request.merged && !status && !(statusPanel && withOpener)) ||
        (request.barThickness != 0 && (request.barThickness < 16 || request.barThickness > 192)) ||
        (request.profile && (!desktop || hover || request.elapsedMs || !request.scrollKey.empty())) ||
        (request.elapsedMs && (*request.elapsedMs < 0 || *request.elapsedMs > 3600000)) ||
        (hover && bar && request.canvasSize > 0) || (request.pressed && !hover) ||
        (!request.scrollKey.empty() && bar) ||
        (!request.variant.empty() && (!panel || floating || request.variant.size() > 128)) ||
        (floating != !request.floatingId.empty()) || request.floatingId.size() > 128 ||
        (request.panelCornerRadius && (!panel || request.contentOnly || *request.panelCornerRadius < 0 ||
            *request.panelCornerRadius > widget_api::kMaxPanelCornerRadius)) ||
        (!dockPanel && !floating && !standalone && (request.panelWidth > 0 || request.panelHeight > 0)))
    {
        result.stage = "request.surface";
        result.error = "invalid surface, bar thickness, or preview-only options";
        return result;
    }
    if (bar || withOpener)
        result.barThickness = request.barThickness != 0 ? request.barThickness :
            (status || statusPanel ? (request.merged ? 40 : 28) : 60);

    if (request.contentOnly && !request.backgroundImage.empty())
    {
        result.stage = "request.background";
        result.error = "content-only previews cannot use a background image";
        return result;
    }

    const auto appearance = ParseAppearance(request.appearance);
    if (!appearance)
    {
        result.stage = "request.appearance";
        result.error = "preview appearance is not supported";
        return result;
    }
    if (request.theme != appearance->theme)
    {
        result.stage = "request.theme";
        result.error = "preview theme does not match the appearance";
        return result;
    }
    widget_preview::Wallpaper background;
    if (!request.backgroundImage.empty())
    {
        background = widget_preview::LoadWallpaperImage(
            request.backgroundImage);
        if (background.pixels.empty())
        {
            result.stage = "request.background";
            result.error = "preview background cannot be decoded";
            return result;
        }
    }
    const auto parseDataState = [](std::string_view state)
        -> std::optional<LuaWidgetPreviewDataState> {
        if (state == "ready") return LuaWidgetPreviewDataState::Ready;
        if (state == "empty") return LuaWidgetPreviewDataState::Empty;
        if (state == "loading") return LuaWidgetPreviewDataState::Loading;
        if (state == "error") return LuaWidgetPreviewDataState::Error;
        if (state == "stale") return LuaWidgetPreviewDataState::Stale;
        if (state == "permission-denied")
            return LuaWidgetPreviewDataState::PermissionDenied;
        return std::nullopt;
    };
    const auto dataState = parseDataState(request.dataState);
    if (!dataState)
    {
        result.stage = "request.dataState";
        result.error = "preview data state is not supported";
        return result;
    }

    const std::filesystem::path languageDirectory =
        std::filesystem::path(GetExecutableDirectoryPath()) / L"lang";
    Locale::Instance().Init(languageDirectory.c_str());
    if (!Locale::Instance().HasLanguage(request.locale))
    {
        result.stage = "request.locale";
        result.error = "preview locale is not installed in the host";
        return result;
    }
    Locale::Instance().SetLanguage(request.locale.c_str());

    snowdesktop::widget::WidgetPackageValidator validator;
    snowdesktop::widget::PackageManifest manifest;
    const auto validation = validator.ValidateDirectory(
        request.sourceDirectory, &manifest);
    if (!validation.Ok())
    {
        result.stage = "package.validate";
        result.error = FirstValidationError(validation);
        return result;
    }
    if (desktop && (request.columns < manifest.minColumns ||
        request.rows < manifest.minRows ||
        (manifest.maxColumns > 0 &&
            request.columns > manifest.maxColumns) ||
        (manifest.maxRows > 0 && request.rows > manifest.maxRows)))
    {
        result.stage = "request.size";
        result.error = "preview size is outside the component manifest bounds";
        return result;
    }

    const float dpiScale = static_cast<float>(request.dpi) / 96.0f;
    const auto ratio = request.cellRatio.value_or(PreviewCellRatio{kCellWidth, kMinCellHeight});
    // Keep the original DPI rounding on the baseline. A custom ratio changes
    // only the width, independent of the developer's monitor and grid settings.
    const int cellWidth = request.cellRatio
        ? MulDiv(kMinCellHeight * static_cast<int>(request.dpi), ratio.width, 96 * ratio.height)
        : static_cast<int>(std::lround(kCellWidth * dpiScale));
    const int cellHeight = std::max(4,
        static_cast<int>(std::lround(kMinCellHeight * dpiScale)));
    const int gap = std::max(0,
        static_cast<int>(std::lround(8.0f * dpiScale)));
    const int barHeight = std::max(1,
        static_cast<int>(std::lround(24.0f * dpiScale)));
    result.componentWidth = request.columns * cellWidth +
        (request.columns - 1) * gap;
    result.componentHeight = request.rows * cellHeight +
        (request.rows - 1) * gap;
    const int thicknessPx = std::max(1, MulDiv(result.barThickness,
        static_cast<int>(request.dpi), USER_DEFAULT_SCREEN_DPI));
    if (status || dock)
        result.componentWidth = result.componentHeight = thicknessPx;
    if (request.canvasSize < 0 || request.canvasSize > 8192 ||
        (request.canvasSize > 0 && request.canvasSize < 64) ||
        request.padding < 0 || request.padding > 4096 ||
        (request.padding > 0 && request.canvasSize == 0 && (request.contentOnly || request.profile)) ||
        (request.canvasSize > 0 &&
            request.padding * 2 >= request.canvasSize))
    {
        result.stage = "request.canvas";
        result.error = "preview canvas size or padding is outside the supported range";
        return result;
    }
    ScopedComInitialization com;
    if (!com.Ready())
    {
        result.stage = "graphics.com";
        result.error = "cannot initialize COM: " +
            HresultText(com.Result());
        return result;
    }

    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<IDWriteFactory> dwrite;
    if (!InitializeGraphics(device, context, dwrite, result.error))
    {
        result.stage = "graphics.initialize";
        return result;
    }

    D2D1_SIZE_U bitmapSize{};
    const auto pixelFormat = D2D1::PixelFormat(
        DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const auto targetProperties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        pixelFormat, 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> target;
    ComPtr<ID2D1Bitmap1> componentTarget;
    HRESULT graphicsResult = S_OK;
    PreviewBarScene openerScene;
    const auto prepareFrame = [&]() {
        const int inset = !request.canvasSize && !bar ? request.padding : 0;
        if (result.componentWidth <= 0 || result.componentHeight <= 0 ||
            result.componentWidth + 2 * inset > 8192 || result.componentHeight + 2 * inset > 8192)
        {
            result.stage = "request.pixels";
            result.error = "preview pixel dimensions exceed the renderer limit";
            return false;
        }
        result.width = request.canvasSize > 0
            ? request.canvasSize : result.componentWidth + 2 * inset;
        result.height = request.canvasSize > 0
            ? request.canvasSize : result.componentHeight + 2 * inset;
        if (request.canvasSize > 0)
        {
            const int available = request.canvasSize - request.padding * 2;
            const double scale = std::min(
                static_cast<double>(available) / result.componentWidth,
                static_cast<double>(available) / result.componentHeight);
            result.placementWidth = std::max(1,
                static_cast<int>(std::lround(result.componentWidth * scale)));
            result.placementHeight = std::max(1,
                static_cast<int>(std::lround(result.componentHeight * scale)));
            result.placementWidth = std::min(available, result.placementWidth);
            result.placementHeight = std::min(available, result.placementHeight);
            result.placementX = (request.canvasSize - result.placementWidth) / 2;
            result.placementY = (request.canvasSize - result.placementHeight) / 2;
        }
        else
        {
            result.placementX = result.placementY = inset;
            result.placementWidth = result.componentWidth;
            result.placementHeight = result.componentHeight;
        }

        if (withOpener)
        {
            result.width = openerScene.width;
            result.height = openerScene.height;
            result.placementX = openerScene.popup.left;
            result.placementY = openerScene.popup.top;
            if (result.width > 8192 || result.height > 8192)
            {
                result.stage = "request.pixels";
                result.error = "combined bar and popup exceed the renderer limit";
                return false;
            }
        }
        bitmapSize = D2D1::SizeU(
            static_cast<UINT32>(result.width), static_cast<UINT32>(result.height));
        graphicsResult = context->CreateBitmap(bitmapSize,
            nullptr, 0, &targetProperties, &target);
        if (FAILED(graphicsResult))
        {
            result.stage = "graphics.target";
            result.error = "cannot create the preview render target: " +
                HresultText(graphicsResult);
            return false;
        }
        if (request.canvasSize > 0)
        {
            const D2D1_SIZE_U componentBitmapSize = D2D1::SizeU(
                static_cast<UINT32>(result.componentWidth),
                static_cast<UINT32>(result.componentHeight));
            graphicsResult = context->CreateBitmap(componentBitmapSize,
                nullptr, 0, &targetProperties, &componentTarget);
            if (FAILED(graphicsResult))
            {
                result.stage = "graphics.componentTarget";
                result.error = "cannot create the transparent component render target: " +
                    HresultText(graphicsResult);
                return false;
            }
        }
        context->SetTarget(componentTarget ? componentTarget.Get() : target.Get());
        return true;
    };
    if (desktop && !prepareFrame()) return result;

    context->SetDpi(static_cast<float>(request.dpi),
        static_cast<float>(request.dpi));
    context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);

    const widget_runtime::PreviewWallClockScope clock(
        request.timeMs.value_or(widget_runtime::PreviewWallClockMilliseconds));
    WidgetEngine engine;
    if (!engine.InitPreview(context.Get(), dwrite.Get()))
    {
        result.stage = "engine.initialize";
        result.error = "cannot initialize the API v2 preview engine";
        context->SetTarget(nullptr);
        return result;
    }
    if (!request.historyJson.empty())
    {
        auto history = std::make_unique<widget_runtime::WidgetResourceHistory>();
        if (!LoadPreviewHistory(request.historyJson,
            request.timeMs.value_or(widget_runtime::PreviewWallClockMilliseconds), *history, result.error))
        {
            result.stage = "request.history";
            engine.Shutdown();
            return result;
        }
        engine.SetPreviewHistory(std::move(history));
    }
    std::unique_ptr<WidgetAuthorProfile> profiler;
    if (request.profile)
    {
        profiler = std::make_unique<WidgetAuthorProfile>(engine);
        if (!profiler->Initialize(*request.profile, result.error))
        {
            result.stage = "performance.initialize";
            engine.Shutdown(); context->SetTarget(nullptr); return result;
        }
    }
    LuaWidgetAuthorPreviewConfiguration previewConfiguration;
    previewConfiguration.bounds = {
        0, 0, result.componentWidth, result.componentHeight };
    previewConfiguration.columns = request.columns;
    previewConfiguration.rows = request.rows;
    previewConfiguration.cellWidth = cellWidth;
    previewConfiguration.cellHeight = cellHeight;
    previewConfiguration.gap = gap;
    previewConfiguration.barHeight = barHeight;
    previewConfiguration.surface.dpiX = request.dpi;
    previewConfiguration.surface.dpiY = request.dpi;
    previewConfiguration.surface.monitorAvailable = false;
    previewConfiguration.surface.primaryMonitor = false;
    previewConfiguration.dataState = *dataState;
    previewConfiguration.theme = ThemeFromAppearance(appearance->settings);
    if (!request.barChoice.empty())
    {
        if (!(bar || dockPanel || statusPanel) || std::find(manifest.barChoices.begin(),
            manifest.barChoices.end(), request.barChoice) == manifest.barChoices.end())
        {
            result.stage = "request.barChoice";
            result.error = "select a declared bar choice on a bar item or its panel";
            engine.Shutdown();
            return result;
        }
        engine.SetBarChoiceProvider([choice = request.barChoice](const std::wstring&) { return choice; });
    }
    if (!engine.EnsureWidgetDirectoryPreviewLoaded(kPreviewWidgetId,
            request.sourceDirectory, request.storage,
            &previewConfiguration))
    {
        result.stage = "engine.load";
        const auto failure = engine.GetWidgetRuntimeFailure(kPreviewWidgetId);
        result.error = failure && !failure->detail.empty()
            ? failure->detail : "the component failed to load";
        engine.Shutdown();
        context->SetTarget(nullptr);
        return result;
    }
    LuaWidgetPanelRequest popup;
    const UINT panelLayoutDpi = panel && !standalone ? request.dpi : 0;
    bool transparentFloating = false;
    if (!desktop)
    {
        const auto presentation = engine.GetBarPresentation(kPreviewWidgetId);
        if ((bar || dockPanel || statusPanel) &&
            (!presentation || ((dock || dockPanel) && !presentation->dock) ||
            ((status || statusPanel) && !presentation->statusContent && presentation->statusGlyph.empty())))
        {
            result.stage = "request.surface";
            result.error = "the component does not declare the requested bar surface";
            engine.Shutdown();
            return result;
        }
        if (bar || dockPanel || statusPanel) result.barChoice = engine.CurrentBarChoice(kPreviewWidgetId);
        if (panel)
        {
            if (statusPanel && presentation->statusPanel)
            {
                if (!request.variant.empty())
                {
                    result.stage = "request.variant";
                    result.error = "a declared status panel does not accept --variant";
                    engine.Shutdown();
                    return result;
                }
                popup = widget_panel_layout::StatusPanel(*presentation, request.dpi, DockPosition::Top);
            }
            else
            {
                if (dockPanel || statusPanel)
                {
                    popup.title = presentation->title;
                    popup.barPopupEdge = statusPanel ? DockPosition::Top :
                        vertical ? DockPosition::Left : DockPosition::Bottom;
                    popup.statusBarDpi = request.dpi;
                }
                if (!engine.ResolvePreviewSurface(kPreviewWidgetId, request.surface,
                    floating ? request.floatingId : request.variant, previewConfiguration.bounds,
                    request.dpi, request.merged, popup, transparentFloating, result.error))
                {
                    result.stage = "request.surface";
                    engine.Shutdown();
                    return result;
                }
            }
            panelRadius = popup.cornerRadius;
            result.componentWidth = request.panelWidth > 0 ? request.panelWidth : popup.LayoutPixels(popup.width);
            result.componentHeight = request.panelHeight > 0 ? request.panelHeight : popup.LayoutPixels(popup.height);
        }
        if (bar || withOpener)
        {
            const bool onStatus = status || statusPanel;
            const int length = onStatus && !presentation->statusContent
                ? static_cast<int>(std::ceil(28.f * dpiScale)) : onStatus
                ? engine.MeasureWidgetStatusBar(kPreviewWidgetId, nullptr, request.dpi, thicknessPx, request.merged)
                : engine.MeasureWidgetDock(kPreviewWidgetId, nullptr, request.dpi, thicknessPx, vertical);
            const int width = vertical ? thicknessPx : length;
            const int height = vertical ? length : thicknessPx;
            if (withOpener)
            {
                if (length < 1 || length > 8192)
                {
                    result.stage = "request.opener";
                    result.error = "cannot measure the opening bar item";
                    engine.Shutdown();
                    return result;
                }
                openerScene = LayoutPreviewBar({width, height}, {result.componentWidth, result.componentHeight},
                    result.padding, statusPanel, vertical, dpiScale, true, request.singleIsland.value_or(false));
                result.opener = PreviewOpener{statusPanel ? "status-bar" : vertical ? "dock-vertical" : "dock-horizontal",
                    static_cast<int>(openerScene.slot.left), static_cast<int>(openerScene.slot.top), width, height};
            }
            else
            {
                result.componentWidth = width;
                result.componentHeight = height;
            }
        }
    }
    if (!desktop && !prepareFrame())
    {
        engine.Shutdown();
        return result;
    }
    RECT componentBounds{0, 0, result.componentWidth, result.componentHeight};
    if (!request.canvasSize) OffsetRect(&componentBounds, result.placementX, result.placementY);
    ResolvedPreviewStyle resolvedStyle = ResolvePreviewStyle(engine, *appearance);
    ComPtr<ID2D1Factory> outlineFactory;
    ComPtr<ID2D1Geometry> outline;
    if (desktop)
    {
        context->GetFactory(&outlineFactory);
        outline = engine.ResolveWidgetOutline(kPreviewWidgetId, outlineFactory.Get(),
            D2D1::RectF(static_cast<float>(componentBounds.left), static_cast<float>(componentBounds.top),
                static_cast<float>(componentBounds.right), static_cast<float>(componentBounds.bottom))).positioned;
    }
    else
    {
        resolvedStyle.material = appearance->settings;
        resolvedStyle.theme = ThemeFromAppearance(appearance->settings);
        if (panel)
        {
            panelRadius = request.contentOnly || transparentFloating ? 0 : widget_api::ResolvePanelCornerRadius(
                request.panelCornerRadius.value_or(panelRadius), result.componentWidth, result.componentHeight);
            resolvedStyle.theme.cornerRadius = static_cast<float>(panelRadius);
            if (!floating || (!request.contentOnly && !transparentFloating))
                engine.SetPanelTheme(appearance->settings, panelRadius, floating);
        }
    }
    if (outline) resolvedStyle.theme.cornerRadius = 0.f;
    const float outputScale = request.canvasSize > 0
        ? std::min(
            static_cast<float>(result.placementWidth) /
                result.componentWidth,
            static_cast<float>(result.placementHeight) /
                result.componentHeight)
        : 1.0f;
    // The frame is already in pixels. Canvas placement is the only
    // additional scale that applies to a Lua panel's physical radius.
    const float radius = std::max(0.f, resolvedStyle.theme.cornerRadius * (panel ? 1.f : dpiScale));
    RECT panelContent = componentBounds;
    RECT scrollbars = componentBounds;
    RECT panelClip = componentBounds;
    if (panel && !floating)
    {
        popup.cornerRadius = panelRadius;
        panelContent = widget_panel_layout::Content(popup, componentBounds);
        scrollbars = widget_panel_layout::Scrollbars(popup, componentBounds, panelContent);
        UnionRect(&panelClip, &panelContent, &scrollbars);
        result.panelLayout = PreviewPanelLayout{popup.showHeader,
            static_cast<int>(panelContent.left - componentBounds.left),
            static_cast<int>(panelContent.top - componentBounds.top),
            static_cast<int>(panelContent.right - panelContent.left),
            static_cast<int>(panelContent.bottom - panelContent.top)};
    }
    result.cornerRadius = bar ? 0 : static_cast<int>(std::lround(radius * outputScale));
    result.contentTheme = resolvedStyle.theme.contentTheme;
    result.foregroundTheme = result.contentTheme == 1 ? "dark" : "light";
    // Keep component theme APIs and declarative semantic tokens in sync with
    // the independently resolved custom material/foreground preview settings.
    engine.SetWidgetTheme(kPreviewWidgetId, resolvedStyle.theme);
    const std::string inputSurface = desktop ? "desktop" : status ? "statusBar" :
        dock ? "dock" : floating ? "floating:" + request.floatingId : popup.surface;
    bool pointerActive = false;
    const auto renderFrame = [&]() {
        context->BeginDraw();
        context->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        if (request.canvasSize == 0 && !request.contentOnly && !bar)
        {
            const auto* wallpaper = background.pixels.empty() ? nullptr : &background;
            if (withOpener)
            {
                DrawPreviewBar(context.Get(), dwrite.Get(), openerScene, statusPanel, request.merged,
                    result, resolvedStyle, dpiScale, wallpaper);
                const bool drawn = statusPanel
                    ? engine.RenderWidgetStatusBar(kPreviewWidgetId, context.Get(), openerScene.slot,
                        nullptr, request.dpi, result.contentTheme, request.merged)
                    : DrawDockNeighbours(context.Get(), openerScene) &&
                        engine.RenderWidgetDock(kPreviewWidgetId, context.Get(), openerScene.slot,
                            nullptr, request.dpi, vertical, result.contentTheme);
                if (!drawn)
                {
                    (void)context->EndDraw();
                    return E_FAIL;
                }
            }
            else if (request.padding > 0)
                widget_preview::DrawStage(context.Get(), {0, 0, result.width, result.height},
                    {resolvedStyle.lightStage, false, 0.f, 0.f}, {}, wallpaper);
            if ((!withOpener && !request.padding) || resolvedStyle.material.glassEnabled)
                widget_preview::DrawStage(context.Get(), componentBounds,
                    {resolvedStyle.lightStage, resolvedStyle.material.glassEnabled,
                        resolvedStyle.material.glassBlurRadius, radius},
                    {result.width, result.height, result.placementX, result.placementY}, wallpaper, outline.Get());
        }
        if (!desktop)
        {
            // Dock and status items draw as foreground on the shared bar background.
            if (panel && !request.contentOnly && !transparentFloating)
            {
                DrawHostBackground(context.Get(), resolvedStyle, componentBounds,
                    1.f, true, true, nullptr);
                DrawHostEdgeHighlight(context.Get(), resolvedStyle, componentBounds, 1.f, nullptr);
                if (!floating && popup.showHeader &&
                    !DrawPanelHeader(context.Get(), dwrite.Get(), popup, componentBounds, result.contentTheme == 1))
                {
                    (void)context->EndDraw();
                    return E_FAIL;
                }
            }
            bool rendered;
            if (status)
                rendered = engine.RenderWidgetStatusBar(kPreviewWidgetId, context.Get(),
                    componentBounds, nullptr, request.dpi, result.contentTheme, request.merged);
            else if (panel)
            {
                const std::string surface = floating ? "floating:" + request.floatingId : popup.surface;
                context->PushAxisAlignedClip(ToD2DRect(panelClip), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                {
                    WidgetPanelCornerClip clip(context.Get(), componentBounds, panelClip, radius);
                    rendered = engine.RenderWidgetPanel(kPreviewWidgetId, context.Get(),
                        panelContent, surface, floating ? nullptr : &scrollbars, popup.statusBarPanel,
                        nullptr, request.dpi, panelLayoutDpi);
                }
                context->PopAxisAlignedClip();
            }
            else
                rendered = engine.RenderWidgetDock(kPreviewWidgetId, context.Get(),
                    componentBounds, nullptr, request.dpi, vertical, result.contentTheme);
            graphicsResult = context->EndDraw();
            if (!rendered && SUCCEEDED(graphicsResult)) graphicsResult = E_FAIL;
            return graphicsResult;
        }
        if (outline)
            context->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), outline.Get()), nullptr);
        const bool hasBackgroundLayer =
            engine.HasBackgroundLayer(kPreviewWidgetId);
        if (request.contentOnly)
        {
            if (hasBackgroundLayer)
            {
                (void)engine.RenderWidgetBackgroundLayer(kPreviewWidgetId,
                    context.Get(), componentBounds, request.columns,
                    request.rows, 0.0f,
                    std::max(0.0f,
                        resolvedStyle.theme.cornerRadius * dpiScale));
            }
        }
        else if (hasBackgroundLayer)
        {
            DrawHostBackground(context.Get(), resolvedStyle, componentBounds,
                dpiScale, true, false, outline.Get());
            (void)engine.RenderWidgetBackgroundLayer(kPreviewWidgetId,
                context.Get(), componentBounds, request.columns, request.rows,
                resolvedStyle.material.glassEnabled
                    ? resolvedStyle.material.glassBlurRadius : 0.0f,
                std::max(0.0f,
                    resolvedStyle.theme.cornerRadius * dpiScale));
            DrawHostBackground(context.Get(), resolvedStyle, componentBounds,
                dpiScale, false, true, outline.Get());
        }
        else
        {
            DrawHostBackground(context.Get(), resolvedStyle, componentBounds,
                dpiScale, true, true, outline.Get());
        }
        engine.RenderWidget(kPreviewWidgetId, L"", context.Get(), componentBounds,
            request.columns, request.rows);
        if (!request.contentOnly)
        {
            DrawLuaScrollbars(context.Get(), componentBounds, engine, kPreviewWidgetId,
                engine.GetScrollControls(kPreviewWidgetId), pointerActive,
                result.contentTheme == 1, CalculateWidgetCellScale(cellWidth, cellHeight), "desktop");
            DrawHostEdgeHighlight(
                context.Get(), resolvedStyle, componentBounds, dpiScale, outline.Get());
        }
        if (outline) context->PopLayer();
        graphicsResult = context->EndDraw();
        return graphicsResult;
    };
    // Register actual controls, then reflow at the requested offset before
    // targeting a region. Only the final state is exported.
    graphicsResult = renderFrame();
    const auto frameValid = [&] {
        return SUCCEEDED(graphicsResult) && !engine.GetWidgetRuntimeFailure(kPreviewWidgetId);
    };
    const auto rejectInput = [&](const char* stage, const std::string& error) {
        result.stage = stage;
        result.error = error;
        engine.Shutdown();
        context->SetTarget(nullptr);
    };
    if (!request.scrollKey.empty() && frameValid())
    {
        const auto controls = engine.GetScrollControls(kPreviewWidgetId, inputSurface);
        if (std::none_of(controls.begin(), controls.end(),
                [&](const auto& target) { return target.id == request.scrollKey; }))
        {
            rejectInput("request.scroll", "scrollTargetNotFound");
            return result;
        }
        // The same offset path handles list viewports and multiline editors.
        const int before = engine.RuntimeGetScrollOffset(kPreviewWidgetId, request.scrollKey, inputSurface);
        engine.RuntimeSetScrollOffset(kPreviewWidgetId, request.scrollKey, request.scrollOffset, inputSurface);
        if (before != engine.RuntimeGetScrollOffset(kPreviewWidgetId, request.scrollKey, inputSurface))
            graphicsResult = renderFrame();
    }
    widget_runtime::PreviewFrameInput sample{inputSurface, request.elapsedMs, -1, -1, false, {}};
    if (hover && frameValid())
    {
        const int x = request.hoverX - static_cast<int>(panelContent.left - componentBounds.left);
        const int y = request.hoverY - static_cast<int>(panelContent.top - componentBounds.top);
        if (x < 0 || y < 0 || x >= panelContent.right - panelContent.left ||
            y >= panelContent.bottom - panelContent.top ||
            !engine.SetPreviewPointer(kPreviewWidgetId, inputSurface, x, y,
                request.pressed, result.pointerTarget))
        {
            rejectInput("request.hover", "pointer outside component content or no pressable region");
            return result;
        }
        result.pointerState = request.pressed ? "pressed" : "hover";
        pointerActive = true;
        sample.x = x;
        sample.y = y;
        sample.pressed = request.pressed;
        sample.targetKey = result.pointerTarget;
    }
    if ((pointerActive || request.elapsedMs) && frameValid())
    {
        const widget_runtime::PreviewFrameScope sampleScope(sample);
        graphicsResult = renderFrame();
    }
    if (FAILED(graphicsResult))
    {
        result.stage = "engine.render";
        result.error = "Direct2D rejected the component render: " +
            HresultText(graphicsResult);
        engine.Shutdown();
        context->SetTarget(nullptr);
        return result;
    }
    if (const auto failure = engine.GetWidgetRuntimeFailure(kPreviewWidgetId))
    {
        result.stage = "engine.render";
        result.error = failure->detail.empty()
            ? "the component reported a render failure" : failure->detail;
        engine.Shutdown();
        context->SetTarget(nullptr);
        return result;
    }
    if (!bar && !profiler)
    {
        for (const auto& ctrl : engine.GetScrollControls(kPreviewWidgetId, inputSurface))
        {
            const int maximum = ctrl.horizontal ? ctrl.contentWidth - ctrl.viewportWidth
                                                : ctrl.contentHeight - ctrl.viewportHeight;
            if (ctrl.type == LuaWidget::HostControl::Type::Input && maximum <= 0) continue;
            result.scrolls.push_back({ctrl.id, engine.RuntimeGetScrollOffset(
                kPreviewWidgetId, ctrl.id, inputSurface), std::max(0, maximum), ctrl.horizontal});
        }
    }
    if (profiler)
    {
        engine.SetWidgetDesktopVisible(kPreviewWidgetId, true, true);
        result.performance = profiler->Measure([&] {
            return SUCCEEDED(renderFrame()) && !engine.GetWidgetRuntimeFailure(kPreviewWidgetId);
        });
        if (!result.performance->error.empty() || result.performance->quality == "invalid" || result.performance->report.empty())
        {
            result.stage = "performance.measure";
            result.error = result.performance->error.empty() ? "profileDataInvalid" : result.performance->error;
            engine.Shutdown(); context->SetTarget(nullptr); return result;
        }
    }
    if (barHover || (bar && !request.contentOnly && !request.canvasSize))
    {
        PreviewTooltip tooltip;
        const bool hasTooltip = barHover && engine.GetBarInteractionTooltip(kPreviewWidgetId, nullptr,
            dock, request.hoverX, request.hoverY, tooltip.key, tooltip.title, tooltip.text);
        NativeTooltipTextLayout measured{};
        if (hasTooltip && dock)
            graphicsResult = MeasureDockWidgetTooltip(dwrite.Get(), tooltip.title,
                tooltip.text, dpiScale, {}, measured);
        else if (hasTooltip)
        {
            ComPtr<IDWriteTextFormat> format;
            graphicsResult = CreateNativeTooltipTextFormat(dwrite.Get(), &format, dpiScale);
            if (SUCCEEDED(graphicsResult))
            {
                graphicsResult = MeasureNativeTooltip(dwrite.Get(), format.Get(), tooltip.title,
                    tooltip.text, 280.f * dpiScale, 192.f * dpiScale, measured, {dpiScale});
            }
        }
        ComPtr<ID2D1Bitmap1> combined;
        PreviewBarScene barScene;
        if (SUCCEEDED(graphicsResult))
        {
            if (hasTooltip)
            {
                tooltip.width = static_cast<int>(std::ceil(measured.width));
                tooltip.height = static_cast<int>(std::ceil(measured.height));
            }
            barScene = LayoutPreviewBar({result.componentWidth, result.componentHeight},
                {tooltip.width, tooltip.height}, result.padding, status, vertical, dpiScale, !request.contentOnly,
                request.singleIsland.value_or(false));
            result.width = barScene.width;
            result.height = barScene.height;
            result.placementX = barScene.slot.left;
            result.placementY = barScene.slot.top;
            tooltip.x = barScene.popup.left;
            tooltip.y = barScene.popup.top;
            if (result.width > 8192 || result.height > 8192)
                graphicsResult = E_INVALIDARG;
            else
            {
                bitmapSize = D2D1::SizeU(static_cast<UINT32>(result.width),
                    static_cast<UINT32>(result.height));
                graphicsResult = context->CreateBitmap(bitmapSize, nullptr, 0, &targetProperties, &combined);
            }
        }
        if (SUCCEEDED(graphicsResult))
        {
            context->SetTarget(combined.Get());
            context->BeginDraw();
            context->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
            if (!request.contentOnly)
                DrawPreviewBar(context.Get(), dwrite.Get(), barScene, status, request.merged, result, resolvedStyle, dpiScale,
                    background.pixels.empty() ? nullptr : &background);
            if (dock && !request.contentOnly &&
                !DrawDockNeighbours(context.Get(), barScene))
            {
                (void)context->EndDraw();
                result.stage = "graphics.dock";
                result.error = "cannot render the embedded Dock preview icons";
                engine.Shutdown();
                context->SetTarget(nullptr);
                return result;
            }
            context->DrawBitmap(target.Get(),
                D2D1::RectF(static_cast<float>(result.placementX), static_cast<float>(result.placementY),
                    static_cast<float>(result.placementX + result.componentWidth),
                    static_cast<float>(result.placementY + result.componentHeight)),
                1.f, D2D1_INTERPOLATION_MODE_LINEAR);
            if (hasTooltip)
                DrawNativeTooltip(context.Get(),
                    D2D1::RectF(static_cast<float>(tooltip.x), static_cast<float>(tooltip.y),
                        static_cast<float>(tooltip.x + tooltip.width),
                        static_cast<float>(tooltip.y + tooltip.height)),
                    measured, appearance->settings, dpiScale);
            graphicsResult = context->EndDraw();
        }
        if (FAILED(graphicsResult))
        {
            result.stage = hasTooltip ? "graphics.tooltip" : "graphics.bar";
            result.error = "cannot compose the bar preview: " + HresultText(graphicsResult);
            engine.Shutdown();
            context->SetTarget(nullptr);
            return result;
        }
        target = std::move(combined);
        if (hasTooltip) result.tooltip = std::move(tooltip);
    }
    if (request.canvasSize > 0)
    {
        context->SetTarget(target.Get());
        const RECT canvasBounds{ 0, 0, result.width, result.height };
        const RECT placementBounds{
            result.placementX,
            result.placementY,
            result.placementX + result.placementWidth,
            result.placementY + result.placementHeight };
        const float placementScale = std::min(
            static_cast<float>(result.placementWidth) /
                result.componentWidth,
            static_cast<float>(result.placementHeight) /
                result.componentHeight);
        context->BeginDraw();
        context->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        if (!request.contentOnly)
        {
            snowdesktop::widget_preview::DrawStage(context.Get(),
                canvasBounds,
                { resolvedStyle.lightStage, false, 0.0f, 0.0f }, {},
                background.pixels.empty() ? nullptr : &background);
            if (resolvedStyle.material.glassEnabled && !bar)
            {
                const auto placementOutline = outline ?
                    engine.ResolveWidgetOutline(kPreviewWidgetId, outlineFactory.Get(),
                        D2D1::RectF(static_cast<float>(placementBounds.left),
                            static_cast<float>(placementBounds.top),
                            static_cast<float>(placementBounds.right),
                            static_cast<float>(placementBounds.bottom))).positioned : nullptr;
                snowdesktop::widget_preview::DrawStage(context.Get(),
                    placementBounds,
                    { resolvedStyle.lightStage, true,
                        resolvedStyle.material.glassBlurRadius *
                            placementScale,
                        radius * placementScale },
                    { result.width, result.height,
                        result.placementX, result.placementY },
                    background.pixels.empty() ? nullptr : &background, placementOutline.Get());
            }
        }
        context->DrawBitmap(componentTarget.Get(),
            D2D1::RectF(static_cast<float>(placementBounds.left),
                static_cast<float>(placementBounds.top),
                static_cast<float>(placementBounds.right),
                static_cast<float>(placementBounds.bottom)),
            1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
        graphicsResult = context->EndDraw();
        if (FAILED(graphicsResult))
        {
            result.stage = "graphics.composite";
            result.error = "Direct2D rejected the preview canvas composition: " +
                HresultText(graphicsResult);
            engine.Shutdown();
            context->SetTarget(nullptr);
            return result;
        }
    }

    const D2D1_BITMAP_PROPERTIES1 readProperties =
        D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_CPU_READ |
                D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            pixelFormat, 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> readback;
    graphicsResult = context->CreateBitmap(bitmapSize,
        nullptr, 0, &readProperties, &readback);
    if (SUCCEEDED(graphicsResult))
        graphicsResult = readback->CopyFromBitmap(
            nullptr, target.Get(), nullptr);
    D2D1_MAPPED_RECT mapped{};
    if (SUCCEEDED(graphicsResult))
        graphicsResult = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(graphicsResult))
    {
        result.stage = "graphics.readback";
        result.error = "cannot read the rendered preview pixels: " +
            HresultText(graphicsResult);
        engine.Shutdown();
        context->SetTarget(nullptr);
        return result;
    }
    std::vector<std::uint32_t> pixels(
        static_cast<std::size_t>(result.width) * result.height);
    for (int row = 0; row < result.height; ++row)
    {
        std::memcpy(pixels.data() +
                static_cast<std::size_t>(row) * result.width,
            mapped.bits + static_cast<std::size_t>(row) * mapped.pitch,
            static_cast<std::size_t>(result.width) *
                sizeof(std::uint32_t));
    }
    readback->Unmap();
    engine.Shutdown();
    context->SetTarget(nullptr);

    if (!preview_png::Save(request.outputPng, result.width, result.height,
            pixels, result.error, preview_png::Filter::EncoderDefault))
    {
        result.stage = "png.write";
        return result;
    }
    result.ok = true;
    result.stage = "complete";
    if (desktop || bar || withOpener)
    {
        PreviewImage image;
        image.output = request.outputPng;
        image.surface = result.surface;
        image.width = result.width;
        image.height = result.height;
        image.placementX = result.placementX;
        image.placementY = result.placementY;
        image.componentWidth = result.componentWidth;
        image.componentHeight = result.componentHeight;
        image.barThickness = result.barThickness;
        image.merged = result.merged;
        image.singleIsland = result.singleIsland;
        image.opener = result.opener;
        if (desktop)
        {
            image.ratio = ratio;
            image.cellWidth = cellWidth;
            image.cellHeight = cellHeight;
        }
        result.variants.push_back(std::move(image));
    }
    if (request.profile && !SaveProfileEvaluation(request.profile->directory / L"evaluation.json", result.ToJson()))
    {
        result.ok = false; result.stage = "performance.metadata";
        result.error = "cannot publish evaluation metadata without overwriting existing evidence";
    }
    return result;
}

int TryRunWidgetAuthorPreviewHostCommand(bool& handled)
{
    handled = false;
    int argumentCount = 0;
    wchar_t** arguments = CommandLineToArgvW(
        GetCommandLineW(), &argumentCount);
    if (!arguments) return 0;
    const auto releaseArguments = [&]() { LocalFree(arguments); };
    if (argumentCount < 2 ||
        std::wstring_view(arguments[1]) != kHostSwitch)
    {
        releaseArguments();
        return 0;
    }
    handled = true;
    PreviewRenderResult result;
    std::filesystem::path resultPath;
    if (argumentCount < 13)
    {
        result.stage = "request.arguments";
        result.error = "invalid widget preview host arguments";
        releaseArguments();
        return 2;
    }
    PreviewRenderRequest request;
    request.sourceDirectory = arguments[2];
    request.outputPng = arguments[3];
    resultPath = arguments[7];
    request.locale = PreviewUtf8(arguments[8]);
    request.theme = PreviewUtf8(arguments[9]);
    request.appearance = PreviewUtf8(arguments[10]);
    request.dataState = PreviewUtf8(arguments[11]);
    request.backgroundImage = arguments[12];
    int dpi = 0;
    if (!ParsePositiveInteger(arguments[4], 1, 8, request.columns) ||
        !ParsePositiveInteger(arguments[5], 1, 8, request.rows) ||
        !ParsePositiveInteger(arguments[6], 96, 480, dpi))
    {
        result.stage = "request.arguments";
        result.error = "columns, rows, or DPI is outside the supported range";
        result.outputPng = request.outputPng;
        WriteResultFile(resultPath, result);
        releaseArguments();
        return 2;
    }
    request.dpi = static_cast<unsigned>(dpi);
    bool compareGrids = false;
    bool compareBars = false;
    for (int index = 13; index < argumentCount; ++index)
    {
        const std::wstring_view pair(arguments[index]);
        const std::size_t equals = pair.find(L'=');
        if (equals == std::wstring_view::npos || equals == 0)
        {
            result.stage = "request.storage";
            result.error = "preview storage must use key=value arguments";
            result.outputPng = request.outputPng;
            WriteResultFile(resultPath, result);
            releaseArguments();
            return 2;
        }
        if (pair.substr(0, equals).starts_with(L"@profile."))
        {
            if (!request.profile) request.profile.emplace();
            const auto key = pair.substr(0, equals), value = pair.substr(equals + 1);
            int number = 0;
            if (key == L"@profile.directory") request.profile->directory = value;
            else if (key == L"@profile.seconds" && ParsePositiveInteger(value, 1, 60, number)) request.profile->seconds = static_cast<unsigned>(number);
            else if (key == L"@profile.warmup" && ParsePositiveInteger(value, 0, 30, number)) request.profile->warmupSeconds = static_cast<unsigned>(number);
            else if (key == L"@profile.interval" && ParsePositiveInteger(value, 8, 1000, number)) request.profile->intervalMs = static_cast<unsigned>(number);
            else if (key == L"@profile.input-sample-every" && ParsePositiveInteger(value, 1, 1000, number)) request.profile->inputSampleEvery = static_cast<unsigned>(number);
            else if (key == L"@profile.modules")
            {
                std::size_t begin = 0;
                do
                {
                    const auto end = value.find(L',', begin);
                    request.profile->modules.push_back(PreviewUtf8(value.substr(begin, end == value.npos ? value.npos : end - begin)));
                    if (end == value.npos) break;
                    begin = end + 1;
                } while (begin <= value.size());
            }
            else if (key == L"@profile.workload" && (value == L"idle" || value == L"redraw")) request.profile->redraw = value == L"redraw";
            else if (key == L"@profile.cpu" && value == L"1") request.profile->threadCpu = true;
            else if (key == L"@profile.offline" && value == L"1") request.profile->offline = true;
            else
            {
                result.stage = "performance.arguments"; result.error = "invalid performance evaluation option";
                WriteResultFile(resultPath, result); releaseArguments(); return 2;
            }
            continue;
        }
        if (pair == L"@preview.dockLayout=multi-island" || pair == L"@preview.dockLayout=single-island")
        {
            request.singleIsland = pair == L"@preview.dockLayout=single-island";
            continue;
        }
        if (pair == L"@preview.panelOnly=1")
        {
            request.panelOnly = true;
            continue;
        }
        if (pair == L"@preview.compareBars=1")
        {
            compareBars = true;
            continue;
        }
        if (pair == L"@preview.merged=1")
        {
            request.merged = true;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.cellRatio")
        {
            const auto value = pair.substr(equals + 1);
            if (value == L"compare") compareGrids = true;
            else if (auto ratio = ParsePreviewCellRatio(value)) request.cellRatio = ratio;
            else
            {
                result.stage = "request.cellRatio";
                result.error = "invalid preview cell ratio";
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            continue;
        }
        if (pair == L"@preview.pressed=1")
        {
            request.pressed = true;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.history")
        {
            request.historyJson = PreviewUtf8(pair.substr(equals + 1));
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.barChoice")
        {
            request.barChoice = PreviewUtf8(pair.substr(equals + 1));
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.variant")
        {
            request.variant = PreviewUtf8(pair.substr(equals + 1));
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.scroll")
        {
            const auto value = pair.substr(equals + 1);
            const auto split = value.rfind(L'=');
            const auto amount = split == value.npos ? std::wstring_view{} : value.substr(split + 1);
            if (!request.scrollKey.empty() || !split || split == value.npos ||
                (amount != L"end" && !ParsePositiveInteger(amount, 0, 1000000, request.scrollOffset)))
            {
                result.stage = "request.scroll";
                result.error = "scroll requires a key followed by =end or =0..1000000";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.scrollKey = PreviewUtf8(value.substr(0, split));
            if (amount == L"end") request.scrollOffset = 1000000;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.hoverX" ||
            pair.substr(0, equals) == L"@preview.hoverY")
        {
            int& coordinate = pair.substr(0, equals) == L"@preview.hoverX"
                ? request.hoverX : request.hoverY;
            if (!ParsePositiveInteger(pair.substr(equals + 1), 0, 8192, coordinate))
            {
                result.stage = "request.hover";
                result.error = "preview hover coordinate is outside the supported range";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.panelWidth" ||
            pair.substr(0, equals) == L"@preview.panelHeight")
        {
            const bool width = pair.substr(0, equals) == L"@preview.panelWidth";
            if (!ParsePositiveInteger(pair.substr(equals + 1), 1, 8192,
                    width ? request.panelWidth : request.panelHeight))
            {
                result.stage = "request.panel";
                result.error = "preview panel dimension must be from 1 to 8192 pixels";
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.elapsedMs")
        {
            int elapsed = 0;
            if (request.elapsedMs || !ParsePositiveInteger(pair.substr(equals + 1), 0, 3600000, elapsed))
            {
                result.stage = "request.elapsed";
                result.error = "supply one preview elapsed time from 0 to 3600000 milliseconds";
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.elapsedMs = elapsed;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.timeMs")
        {
            const std::wstring value(pair.substr(equals + 1));
            if (value.empty() || value.find_first_not_of(L"0123456789") != value.npos ||
                value.size() > 15 || std::wcstoll(value.c_str(), nullptr, 10) > 253402300799999LL)
            {
                result.stage = "request.time";
                result.error = "preview time must be Unix milliseconds between 1970 and 9999 UTC";
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.timeMs = std::wcstoll(value.c_str(), nullptr, 10);
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.canvasSize")
        {
            if (!ParsePositiveInteger(pair.substr(equals + 1),
                    64, 8192, request.canvasSize))
            {
                result.stage = "request.canvas";
                result.error = "preview canvas size is outside the supported range";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.padding")
        {
            int padding = 0;
            if (!ParsePositiveInteger(pair.substr(equals + 1),
                    0, 4096, padding))
            {
                result.stage = "request.canvas";
                result.error = "preview padding is outside the supported range";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.padding = padding;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.contentOnly")
        {
            if (pair.substr(equals + 1) != L"1")
            {
                result.stage = "request.contentOnly";
                result.error = "preview content-only flag is invalid";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.contentOnly = true;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.cornerRadius")
        {
            int radius = 0;
            if (!ParsePositiveInteger(pair.substr(equals + 1), 0, widget_api::kMaxPanelCornerRadius, radius))
            {
                result.stage = "request.surface";
                result.error = "invalid panel corner radius";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            request.panelCornerRadius = radius;
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.floatingId")
        {
            request.floatingId = PreviewUtf8(pair.substr(equals + 1));
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.surface")
        {
            request.surface = PreviewUtf8(pair.substr(equals + 1));
            continue;
        }
        if (pair.substr(0, equals) == L"@preview.barThickness")
        {
            if (!ParsePositiveInteger(pair.substr(equals + 1), 16, 192, request.barThickness))
            {
                result.stage = "request.surface";
                result.error = "preview bar thickness must be between 16 and 192";
                result.outputPng = request.outputPng;
                WriteResultFile(resultPath, result);
                releaseArguments();
                return 2;
            }
            continue;
        }
        request.storage[PreviewUtf8(pair.substr(0, equals))] =
            PreviewUtf8(pair.substr(equals + 1));
    }
    if ((request.hoverX >= 0) != (request.hoverY >= 0))
    {
        result.stage = "request.hover";
        result.error = "preview hover requires both coordinates";
        result.outputPng = request.outputPng;
        WriteResultFile(resultPath, result);
        releaseArguments();
        return 2;
    }
    const bool bar = request.surface == "status-bar" || request.surface == "dock-horizontal" ||
        request.surface == "dock-vertical" || request.surface == "dock-panel" ||
        request.surface == "dock-panel-vertical" || request.surface == "status-panel";
    if (((compareGrids || request.cellRatio) && request.surface != "desktop") ||
        (compareBars && (!bar || request.panelOnly)) || (compareGrids && request.cellRatio) ||
        ((compareGrids || compareBars) &&
            (request.profile || request.canvasSize || request.contentOnly || request.elapsedMs ||
                request.hoverX >= 0 || !request.scrollKey.empty())))
    {
        result.stage = "request.cellRatio";
        result.error = "incompatible grid and preview options";
        WriteResultFile(resultPath, result);
        releaseArguments();
        return 2;
    }
    result = compareGrids || compareBars ? RenderComparison(request) : RenderWidgetPreview(request);
    WriteResultFile(resultPath, result);
    releaseArguments();
    return result.ok ? 0 : 1;
}

bool CheckWidgetArchiveInstallation(const std::filesystem::path& archive,
    std::string& error)
{
    const auto host = std::filesystem::path(GetExecutableDirectoryPath()) / process_image::WidgetInstall;
    const auto resultPath = archive.parent_path() / L"install-check.json";
    using snowdesktop::auto_start_launch::QuoteArgument;
    std::wstring command = QuoteArgument(host.wstring()) +
        L" --widget-author-preview --install-check " + QuoteArgument(archive.wstring()) +
        L" " + QuoteArgument(resultPath.wstring());
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr,
            FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
    {
        error = "cannot launch SnowDesktop installation check";
        return false;
    }
    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, 60000);
    DWORD code = 2;
    if (waited == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &code);
    else
    {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hProcess);

    std::ifstream result(resultPath, std::ios::binary);
    const std::string json((std::istreambuf_iterator<char>(result)), {});
    result.close();
    std::error_code ignored;
    std::filesystem::remove(resultPath, ignored);
    JsonValue response;
    const bool parsed = ParseJson(json, response);
    const auto* ok = parsed ? response.Find("ok") : nullptr;
    if (code == 0 && ok && ok->IsBoolean() && ok->boolean) return true;
    const auto* detail = parsed ? response.Find("error") : nullptr;
    error = detail && detail->IsString() ? detail->string :
        "SnowDesktop did not return an installation check result";
    return false;
}

std::optional<int> TryRunWidgetAuthorInstallCommand()
{
    int argumentCount = 0;
    const auto freeArguments = [](wchar_t** value) { LocalFree(value); };
    const std::unique_ptr<wchar_t*[], decltype(freeArguments)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &argumentCount), freeArguments);
    if (!arguments || argumentCount < 3 ||
        std::wstring_view(arguments[1]) != kHostSwitch ||
        std::wstring_view(arguments[2]) != L"--install-check")
        return std::nullopt;
    if (argumentCount != 5 && argumentCount != 6) return 2;

    const auto report = [&](int code, std::string_view stage, std::string_view error) {
        std::ofstream output(std::filesystem::path(arguments[4]), std::ios::binary);
        output << "{\"ok\":" << (code == 0 ? "true" : "false")
            << ",\"stage\":" << JsonString(stage)
            << ",\"error\":" << JsonString(error) << "}\n";
        output.close();
        return output ? code : 2;
    };
    const auto run = [&]() {
        std::error_code ec;
        const auto temp = std::filesystem::temp_directory_path(ec);
        if (ec) return report(2, "isolation", ec.message());
        const auto id = snowdesktop::widget::WidgetPackageManager::GenerateUuid();
        if (id.empty()) return report(2, "isolation", "cannot allocate an installation check ID");
        const auto root = temp / ("SnowDesktop-install-check-" + id);
        if (!std::filesystem::create_directory(root, ec))
            return report(2, "isolation", "cannot create a fresh installation data directory");
        struct TemporaryData
        {
            std::filesystem::path path;
            ~TemporaryData()
            {
                std::error_code ignored;
                std::filesystem::remove_all(path, ignored);
            }
        } data{root};
        const auto isolatedRoot = std::filesystem::canonical(root, ec);
        if (ec) return report(2, "isolation", ec.message());
        snowdesktop::data_paths::SetIsolatedAuthoringDataRoot(isolatedRoot.wstring());

        const ScopedComInitialization com;
        if (!com.Ready()) return report(2, "graphics", "cannot initialize COM");
        ComPtr<ID2D1Device> device;
        ComPtr<ID2D1DeviceContext> context;
        ComPtr<IDWriteFactory> dwrite;
        std::string graphicsError;
        if (!InitializeGraphics(device, context, dwrite, graphicsError))
            return report(2, "graphics", graphicsError);
        const auto languages = std::filesystem::path(GetExecutableDirectoryPath()) / L"lang";
        Locale::Instance().Init(languages.c_str());

        WidgetEngine engine;
        if (!engine.InitPreview(context.Get(), dwrite.Get()))
            return report(2, "engine", "cannot initialize isolated widget engine");
        engine.RenderAll(context.Get());
        engine.SetInitializationExperimentStoragePath(
            GetDataFilePath(L"SnowDesktop.storage.json"));

        const std::filesystem::path archive(arguments[3]);
        if (archive.extension() != L".snowwidget")
            return report(2, "arguments", "candidate must be a .snowwidget archive");
        std::wstring error;
        const bool upgrade = argumentCount == 6;
        // The disposable profile can verify both versions with isolated grants.
        const snowdesktop::widget_runtime::DryLoadScope dryLoadScope(upgrade);
        if (upgrade)
        {
            const std::filesystem::path baseline(arguments[5]);
            if (baseline.extension() != L".snowwidget")
                return report(2, "arguments", "previous release must be a .snowwidget archive");
            snowdesktop::widget::WidgetPackageManager validator(engine.GetWidgetPackagePaths());
            snowdesktop::widget::PackageManifest candidateManifest;
            const auto validation = validator.ValidateArchive(archive, &candidateManifest);
            if (!validation.Ok()) return report(1, "upgrade", FirstValidationError(validation));
            if (!engine.InstallAndVerifyWidgetPackage(baseline.wstring(), error))
                return report(2, "baseline.install", PreviewUtf8(error));
            const std::wstring packageId(candidateManifest.id.begin(), candidateManifest.id.end());
            const auto installed = engine.GetWidgetPackage(packageId);
            if (!installed || installed->builtin || installed->development)
                return report(2, "baseline.load", "previous release does not match the candidate package ID");
            const wchar_t* instanceId = L"__snowwidget_install_check_baseline__";
            if (!engine.EnsureWidgetLoaded(instanceId, packageId))
            {
                const auto failure = engine.GetWidgetRuntimeFailure(instanceId);
                return report(2, "baseline.load", failure ? failure->detail : "previous release could not be loaded");
            }
        }
        if (!engine.InstallAndVerifyWidgetPackage(
                archive.wstring(), error, false, upgrade))
            return report(1, upgrade ? "upgrade" : "install", PreviewUtf8(error));
        return report(0, upgrade ? "upgrade" : "install", {});
    };
    try
    {
        return run();
    }
    catch (const std::exception& error)
    {
        return report(2, "host", error.what());
    }
}

} // namespace snowdesktop::widget_authoring
