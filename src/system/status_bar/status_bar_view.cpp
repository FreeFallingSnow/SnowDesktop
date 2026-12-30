#include "ui/render/app_font.h"
#include "ui/render/d2d_color_text.h"
#include "ui/render/bar_widget_placement_frame.h"
#include "ui/render/d2d_drawing.h"
#include "ui/render/game_mode_mask.h"
#include "ui/render/icon_backdrop_clip.h"
#include "ui/render/tray_icon_sampling.h"
#include "status_bar_view.h"
#include "dock/dock_widget_regions.h"
#include "diagnostics/performance_trace.h"
#include "status_bar_glyphs.h"
#include "status_bar_battery.h"
#include "status_bar_layout.h"
#include "status_bar_tooltip.h"
#include "status_bar_presentation.h"
#include "widget/preview/widget_preview_stage.h"
#include "system/tray/tray_presentation.h"
#include "common/l10n.h"
#include "common/utils.h"
#include <dwrite_1.h>
#include <dcomp.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <utility>

namespace snowdesktop
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr float kTextInset = 4.f;
constexpr std::wstring_view kReadoutDigits = L"0123456789";
bool IsReadoutDigit(wchar_t c)
{
    return c >= L'0' && c <= L'9';
}

bool SameReadoutFields(const StatusBarItem& a, const StatusBarItem& b)
{
    return std::equal(a.readings.begin(), a.readings.end(), b.readings.begin(), b.readings.end(),
        [](const auto& left, const auto& right) { return left.label == right.label; });
}

bool SameReadoutWidths(const StatusBarItem& a, const StatusBarItem& b)
{
    return std::equal(a.readings.begin(), a.readings.end(), b.readings.begin(), b.readings.end(),
        [](const auto& left, const auto& right) {
            return left.label == right.label &&
                std::equal(left.value.begin(), left.value.end(), right.value.begin(), right.value.end(),
                    [](wchar_t x, wchar_t y) { return x == y || (IsReadoutDigit(x) && IsReadoutDigit(y)); });
        });
}

bool HasBalancedReadoutUnits(const StatusBarItem& item)
{
    return (item.action == StatusBarAction::Cpu || item.action == StatusBarAction::Gpu ||
        (item.widget && (item.widget->systemReadout == "cpu" || item.widget->systemReadout == "gpu"))) &&
        item.readoutMode != StatusBarReadoutMode::SingleLine && item.readings.size() == 2 &&
        item.readings.front().value.ends_with(L"%") && item.readings.back().value.ends_with(L" °C");
}

float MeasureReadoutDigitAdvance(IDWriteFactory* factory, IDWriteTextFormat* format)
{
    constexpr std::wstring_view sample = L"0 1 2 3 4 5 6 7 8 9";
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(sample.data(), static_cast<UINT32>(sample.size()),
            format, 2000.f, 200.f, &layout))) return 0.f;
    std::array<DWRITE_CLUSTER_METRICS, sample.size()> clusters{};
    UINT32 count = 0;
    if (FAILED(layout->GetClusterMetrics(clusters.data(), static_cast<UINT32>(clusters.size()), &count))) return 0.f;
    float advance = 0.f;
    std::size_t position = 0;
    for (UINT32 i = 0; i < count && position < sample.size(); ++i)
    {
        if (IsReadoutDigit(sample[position])) advance = std::max(advance, clusters[i].width);
        position += clusters[i].length;
    }
    return advance;
}

bool StatusBarAlternatesReadings(const StatusBarItem& item, UINT height, float scale)
{
    return item.readoutMode == StatusBarReadoutMode::Alternating ||
        (item.readoutMode == StatusBarReadoutMode::Adaptive &&
            item.action != StatusBarAction::Traffic && item.action != StatusBarAction::DiskIo &&
            (!item.widget || (item.widget->systemReadout != "traffic" && item.widget->systemReadout != "diskIo")) &&
            !StatusBarMetricUsesTwoLines(item, height, scale));
}

std::span<const StatusBarReading> VisibleReadouts(const StatusBarItem& item, UINT height, float scale)
{
    const auto readings = std::span<const StatusBarReading>(item.readings);
    if (readings.size() <= 1 || StatusBarMetricUsesTwoLines(item, height, scale)) return readings;
    const auto available = [](const StatusBarReading& reading) {
        return !reading.value.empty() && reading.value != L"—";
    };
    const bool first = available(readings.front());
    const bool second = available(readings[1]);
    if (first && second)
        return StatusBarAlternatesReadings(item, height, scale)
            ? readings.subspan(item.alternateReadingIndex, 1) : readings;
    if (first) return readings.first(1);
    if (second) return readings.subspan(1, 1);
    return readings.first(0);
}

// Microsoft Fluent System Icons: Alert 24 Filled, MIT.
// Copyright (c) Microsoft Corporation. All rights reserved.
// Unmodified contours from microsoft/fluentui-system-icons@
// 21d5d02f724be2aaf586564775fff73a18a76eb6:
// assets/Alert/SVG/ic_fluent_alert_24_filled.svg
// License: third_party/fluentui-system-icons/LICENSE.
ComPtr<ID2D1PathGeometry> CreateNotificationBellGeometry(ID2D1Factory* factory)
{
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return {};
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    sink->BeginFigure(D2D1::Point2F(9.04173f, 19.003f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(14.9583f, 19.003f));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(14.7196f, 20.4211f), D2D1::Point2F(13.486f, 21.5015f), D2D1::Point2F(12.f, 21.5015f)));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(10.514f, 21.5015f), D2D1::Point2F(9.28037f, 20.4211f), D2D1::Point2F(9.04173f, 19.003f)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->BeginFigure(D2D1::Point2F(12.f, 2.00391f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(16.1421f, 2.00391f), D2D1::Point2F(19.5f, 5.36177f), D2D1::Point2F(19.5f, 9.50391f)));
    sink->AddLine(D2D1::Point2F(19.5f, 13.5024f));
    sink->AddLine(D2D1::Point2F(20.9183f, 16.6625f));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(20.9732f, 16.7848f), D2D1::Point2F(21.0016f, 16.9174f), D2D1::Point2F(21.0016f, 17.0515f)));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(21.0016f, 17.5762f), D2D1::Point2F(20.5763f, 18.0015f), D2D1::Point2F(20.0516f, 18.0015f)));
    sink->AddLine(D2D1::Point2F(3.95219f, 18.0015f));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(3.8184f, 18.0015f), D2D1::Point2F(3.68613f, 17.9733f), D2D1::Point2F(3.56402f, 17.9186f)));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(3.08515f, 17.7042f), D2D1::Point2F(2.87073f, 17.1422f), D2D1::Point2F(3.08511f, 16.6633f)));
    sink->AddLine(D2D1::Point2F(4.50001f, 13.5028f));
    sink->AddLine(D2D1::Point2F(4.50011f, 9.49099f));
    sink->AddLine(D2D1::Point2F(4.50453f, 9.24107f));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(4.6436f, 5.21035f), D2D1::Point2F(7.95588f, 2.00391f), D2D1::Point2F(12.f, 2.00391f)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return {};
    return geometry;
}
bool DrawNotificationBell(ID2D1RenderTarget* context, ID2D1SolidColorBrush* brush, D2D1_RECT_F bounds)
{
    ComPtr<ID2D1Factory> factory;
    context->GetFactory(&factory);
    const auto bell = CreateNotificationBellGeometry(factory.Get());
    if (!bell) return false;
    D2D1_MATRIX_3X2_F originalTransform{};
    context->GetTransform(&originalTransform);
    D2D1_RECT_F ink{};
    if (FAILED(bell->GetBounds(nullptr, &ink))) return false;
    const float sx = (bounds.right - bounds.left) / 24.f;
    const float sy = (bounds.bottom - bounds.top) / 24.f;
    context->SetTransform(D2D1::Matrix3x2F::Scale(sx,
        sy) * D2D1::Matrix3x2F::Translation(
            (bounds.left + bounds.right - (ink.left + ink.right) * sx) / 2,
            (bounds.top + bounds.bottom - (ink.top + ink.bottom) * sy) / 2) * originalTransform);
    context->FillGeometry(bell.Get(), brush);
    context->SetTransform(originalTransform);
    return true;
}

struct ReadoutSpacing
{
    float digits = 0.f, percentGap = 0.f, percentTail = 0.f, celsiusGap = 0.f;
};

HRESULT ApplyReadoutSpacing(IDWriteTextLayout* layout, std::wstring_view text, ReadoutSpacing spacing)
{
    auto result = ApplyStatusBarReadoutDigitSpacing(layout, text, spacing.digits);
    if (FAILED(result) || (spacing.percentGap <= 0.f && spacing.percentTail <= 0.f && spacing.celsiusGap <= 0.f)) return result;
    ComPtr<IDWriteTextLayout1> fitted;
    result = layout->QueryInterface(IID_PPV_ARGS(&fitted));
    if (FAILED(result)) return result;
    const auto pad = [&](std::wstring_view unit, float before, float after) {
        if (before <= 0.f && after <= 0.f) return;
        for (auto start = text.find(unit); start != std::wstring_view::npos && SUCCEEDED(result);
            start = text.find(unit, start + unit.size()))
        {
            if (start == 0 || !IsReadoutDigit(text[start - 1])) continue;
            result = fitted->SetCharacterSpacing(before, after, 0.f, {static_cast<UINT32>(start), 1});
        }
    };
    pad(L"%", spacing.percentGap, spacing.percentTail);
    pad(L" °C", spacing.celsiusGap, 0.f);
    return result;
}

void DrawBarText(ID2D1RenderTarget* context, IDWriteFactory* factory, IDWriteTextFormat* format,
    std::wstring_view value, D2D1_RECT_F bounds, ID2D1SolidColorBrush* brush, bool fixedInformationBaseline = false,
    DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_CENTER,
    bool* frameReusable = nullptr, bool trim = false, ReadoutSpacing spacing = {})
{
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), format,
            bounds.right - bounds.left, bounds.bottom - bounds.top, &layout)))
    { if (frameReusable) *frameReusable = false; return; }
    if (trim)
    {
        ComPtr<IDWriteInlineObject> ellipsis;
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(factory->CreateEllipsisTrimmingSign(format, &ellipsis)))
            layout->SetTrimming(&trimming, ellipsis.Get());
    }
    if (FAILED(ApplyReadoutSpacing(layout.Get(), value, spacing)) && frameReusable)
        *frameReusable = false;
    if (alignment != DWRITE_TEXT_ALIGNMENT_CENTER) layout->SetTextAlignment(alignment);
    auto origin = D2D1::Point2F(bounds.left, bounds.top);
    if (fixedInformationBaseline)
    {
        // One line box and baseline for every readout, independent of the
        // current digits. Keep labels and values together on that baseline.
        const float size = format->GetFontSize();
        if (FAILED(layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * 4.f / 3.f, size)))
        { if (frameReusable) *frameReusable = false; return; }
    }
    else
    {
        DWRITE_OVERHANG_METRICS ink{};
        if (SUCCEEDED(layout->GetOverhangMetrics(&ink)))
        {
            origin.x += (ink.left - ink.right) / 2;
            origin.y += (ink.top - ink.bottom) / 2;
        }
        else if (frameReusable) *frameReusable = false;
    }
    context->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    snowdesktop::DrawColorTextLayout(context, origin, layout.Get(), brush);
    context->PopAxisAlignedClip();
}

float MeasureBarTextWidth(IDWriteFactory* factory, IDWriteTextFormat* format, std::wstring_view reading,
    float height, ReadoutSpacing spacing, bool* frameReusable)
{
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(factory->CreateTextLayout(reading.data(), static_cast<UINT32>(reading.size()),
        format, 2000.f, height, &layout)))
    {
        const auto spaced = ApplyReadoutSpacing(layout.Get(), reading, spacing);
        if ((FAILED(layout->GetMetrics(&metrics)) || FAILED(spaced)) && frameReusable) *frameReusable = false;
    }
    else if (frameReusable) *frameReusable = false;
    return metrics.widthIncludingTrailingWhitespace;
}

ReadoutSpacing MeasureReadoutSpacing(IDWriteFactory* factory, IDWriteTextFormat* format,
    const StatusBarItem& item, float digits, bool* frameReusable)
{
    if (!HasBalancedReadoutUnits(item)) return {digits};
    const auto& usage = item.readings.front().value;
    const auto& temperature = item.readings.back().value;
    const float percent = MeasureBarTextWidth(factory, format, usage, 200.f, {digits}, frameReusable);
    const float celsius = MeasureBarTextWidth(factory, format, temperature, 200.f, {digits}, frameReusable);
    const auto digitDifference = std::count_if(temperature.begin(), temperature.end(), IsReadoutDigit) -
        std::count_if(usage.begin(), usage.end(), IsReadoutDigit);
    // Reserve one digit before % at equal digit counts. Extra digits consume
    // that space, and any remaining width goes after % to keep the gap bounded.
    const float preferred = percent + (1.f + static_cast<float>(digitDifference)) * digits;
    const float width = std::max({percent, celsius, preferred});
    const float percentPadding = width - percent;
    const float percentGap = std::min(digits, percentPadding);
    return {digits, percentGap, percentPadding - percentGap, width - celsius};
}

void DrawStatusBarReadoutRows(ID2D1RenderTarget* context, IDWriteFactory* text, IDWriteTextFormat* format,
    ID2D1SolidColorBrush* brush, ReadoutSpacing spacing, const StatusBarItem& item,
    D2D1_RECT_F bounds, float scale, bool* frameReusable)
{
    // Trailing alignment places spare width before the value and aligns the units.
    spacing.percentTail = 0.f;
    const float lineHeight = format->GetFontSize() * 4.f / 3.f;
    const float middle = (bounds.top + bounds.bottom) / 2.f;
    float top = middle - lineHeight;
    for (const auto& reading : item.readings)
    {
        const auto row = D2D1::RectF(bounds.left, top, bounds.right, top + lineHeight);
        DrawBarText(context, text, format, reading.label, row, brush, true,
            DWRITE_TEXT_ALIGNMENT_LEADING, frameReusable);
        auto value = row;
        value.left += MeasureBarTextWidth(text, format, reading.label, lineHeight, {}, frameReusable) + kTextInset * scale;
        if (value.left < value.right)
            DrawBarText(context, text, format, reading.value, value, brush, true,
                DWRITE_TEXT_ALIGNMENT_TRAILING, frameReusable, false, spacing);
        top += lineHeight;
    }
}

bool DrawCenteredBarGlyph(ID2D1RenderTarget* context, IDWriteFontFace* face, std::wstring_view value,
    float size, D2D1_RECT_F bounds, ID2D1Brush* brush, std::wstring_view reference = {}, bool* frameReusable = nullptr)
{
    if (!face || value.empty()) return false;
    UINT32 code = static_cast<UINT32>(value.front());
    if (value.size() == 2 && code >= 0xd800 && code <= 0xdbff && value[1] >= 0xdc00 && value[1] <= 0xdfff)
        code = 0x10000 + ((code - 0xd800) << 10) + (static_cast<UINT32>(value[1]) - 0xdc00);
    else if (value.size() != 1) return false;
    UINT16 glyph = 0;
    const auto indexed = face->GetGlyphIndices(&code, 1, &glyph);
    if (FAILED(indexed)) { if (frameReusable) *frameReusable = false; return false; }
    if (!glyph) return false;
    ComPtr<ID2D1Factory> factory; context->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink)) ||
        FAILED(face->GetGlyphRunOutline(size, &glyph, nullptr, nullptr, 1, FALSE, FALSE, sink.Get())) ||
        FAILED(sink->Close())) { if (frameReusable) *frameReusable = false; return false; }
    D2D1_RECT_F ink{};
    if (FAILED(geometry->GetBounds(nullptr, &ink))) { if (frameReusable) *frameReusable = false; return false; }
    if (ink.right <= ink.left || ink.bottom <= ink.top) return false;
    if (reference.size() == 1 && reference != value)
    {
        // All volume states retain the full-volume icon's origin. Centering
        // a quieter state's shorter waves pushes the speaker body right.
        const UINT32 referenceCode = static_cast<UINT32>(reference.front());
        UINT16 referenceGlyph = 0;
        ComPtr<ID2D1PathGeometry> referenceGeometry;
        ComPtr<ID2D1GeometrySink> referenceSink;
        D2D1_RECT_F referenceInk{};
        if (SUCCEEDED(face->GetGlyphIndices(&referenceCode, 1, &referenceGlyph)) && referenceGlyph &&
            SUCCEEDED(factory->CreatePathGeometry(&referenceGeometry)) &&
            SUCCEEDED(referenceGeometry->Open(&referenceSink)) &&
            SUCCEEDED(face->GetGlyphRunOutline(size, &referenceGlyph, nullptr, nullptr, 1, FALSE, FALSE, referenceSink.Get())) &&
            SUCCEEDED(referenceSink->Close()) && SUCCEEDED(referenceGeometry->GetBounds(nullptr, &referenceInk)) &&
            referenceInk.right > referenceInk.left && referenceInk.bottom > referenceInk.top)
            ink = referenceInk;
        else if (frameReusable) *frameReusable = false;
    }
    // The icon font's conservative glyph metrics can differ from its actual
    // paths. Draw those unchanged paths at their measured center, just like
    // the SVG bell and battery, with no font-baseline or hinting displacement.
    D2D1_MATRIX_3X2_F original{}; context->GetTransform(&original);
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        (bounds.left + bounds.right - ink.left - ink.right) / 2,
        (bounds.top + bounds.bottom - ink.top - ink.bottom) / 2) * original);
    context->FillGeometry(geometry.Get(), brush);
    context->SetTransform(original);
    return true;
}

std::wstring Percent(double value)
{
    return std::isfinite(value) && value >= 0 && value <= 100 ?
        std::to_wstring(static_cast<int>(std::lround(value))) + L"%" : L"—";
}
std::pair<std::wstring, std::wstring> NetworkVisual(const StatusBarSnapshot& snapshot)
{
    using namespace status_bar_glyphs;
    const auto& network = snapshot.network;
    if (!network || !network->available)
        return {kUnknown, _LW("statusBar.networkUnknown")};
    const bool connected = network->connectivity == "internet" || network->connectivity == "local";
    if (connected && network->transport == "ethernet")
        return {kEthernet, std::wstring(_LW("statusBar.ethernet")) + L"  " + _LW("controlCenter.connected")};
    const auto* interfaces = snapshot.wifi && snapshot.wifi->available ? snapshot.wifi->value.Find("interfaces") : nullptr;
    bool allRadiosOff = interfaces && interfaces->IsArray() && !interfaces->array.empty();
    std::optional<double> signal;
    unsigned connectedNetworks = 0;
    if (interfaces && interfaces->IsArray()) for (const auto& adapter : interfaces->array)
    {
        const auto* available = adapter.Find("available");
        const auto* enabled = adapter.Find("enabled");
        const auto* hardware = adapter.Find("hardwareEnabled");
        const bool known = available && available->IsBoolean() && available->boolean &&
            enabled && enabled->IsBoolean() && hardware && hardware->IsBoolean();
        allRadiosOff = allRadiosOff && known && (!enabled->boolean || !hardware->boolean);
        const auto* networks = adapter.Find("networks");
        if (!known || !enabled->boolean || !hardware->boolean ||
            !system_control::json::Flag(adapter, "connected") || !networks || !networks->IsArray()) continue;
        for (const auto& item : networks->array) if (system_control::json::Flag(item, "connected"))
        {
            ++connectedNetworks;
            const auto* quality = item.Find("signal");
            if (quality && quality->IsNumber() && std::isfinite(quality->number) && quality->number >= 0 && quality->number <= 100)
                signal = quality->number;
        }
    }
    if (connected && network->transport == "wifi")
    {
        // The status snapshot has no adapter ID. Multiple connected adapters
        // cannot be assigned a primary signal without guessing.
        if (connectedNetworks != 1 || !signal) return {kUnknown, _LW("statusBar.wifiSignalUnknown")};
        return {*signal < 25 ? kWifiLow : *signal < 50 ? kWifiMedium : *signal < 75 ? kWifiGood : kWifi,
            L"Wi-Fi  " + Percent(*signal)};
    }
    if (connected) return {kNetwork, std::wstring(_LW("statusBar.network")) + L"  " + _LW("controlCenter.connected")};
    if (network->connectivity == "none")
        return allRadiosOff ? std::pair<std::wstring, std::wstring>{kWifiOff, _LW("statusBar.wifiOff")} :
            std::pair<std::wstring, std::wstring>{kOffline, _LW("statusBar.networkOffline")};
    return {kUnknown, _LW("statusBar.networkUnknown")};
}
}
static void AppendSystemReadouts(std::vector<StatusBarItem>& items, const StatusBarSettings& s,
    const StatusBarSnapshot& snapshot, const StatusBarMonitorLayout& presentation)
{
    const auto metricStart = items.size();
    const auto addMetric = [&](const char* key, StatusBarAction action, StatusBarReadoutMode mode,
        StatusBarReading first, StatusBarReading second) {
        const auto text = [](const StatusBarReading& reading) { return reading.label + L" " + reading.value; };
        const bool showFirst = mode != StatusBarReadoutMode::SecondOnly;
        const bool showSecond = mode != StatusBarReadoutMode::FirstOnly;
        auto label = showFirst ? text(first) : text(second);
        if (showFirst && showSecond) label += L"  " + text(second);
        items.push_back(StatusBarItem{std::move(label), action, {}, {}, key, L"", {}, true});
        auto& item = items.back();
        item.readoutMode = mode;
        item.readings.reserve(showFirst && showSecond ? 2 : 1);
        if (showFirst) item.readings.push_back(std::move(first));
        if (showSecond) item.readings.push_back(std::move(second));
        item.tip = item.text;
    };
    const auto* primary = snapshot.gpu ? StatusBarPreferredGpu(snapshot.gpu->adapters, s) : nullptr;
    const bool gpuReady = snapshot.gpu && !snapshot.gpu->warmingUp && primary;
    if (s.cpu)
    {
        const auto& value = snapshot.cpu;
        const auto usage = value && value->available && !value->warmingUp ? Percent(value->usagePercent) : L"—";
        const auto temperature = snapshot.cpuTelemetry ? snapshot.cpuTelemetry->metrics.temperatureCelsius : std::nullopt;
        addMetric("cpu", StatusBarAction::Cpu, presentation.cpuReadoutMode,
            {L"CPU", usage}, {L"CPU", StatusBarHardwareQuantity(temperature, L"°C", 0)});
    }
    if (s.gpu)
    {
        const auto usage = gpuReady && primary->usageAvailable ? Percent(primary->usagePercent) : L"—";
        const auto temperature = gpuReady ? primary->temperatureCelsius : std::nullopt;
        addMetric("gpu", StatusBarAction::Gpu, presentation.gpuReadoutMode,
            {L"GPU", usage}, {L"GPU", StatusBarHardwareQuantity(temperature, L"°C", 0)});
    }
    if (s.memory)
    {
        const auto& value = snapshot.memory;
        const auto ram = value && value->available && value->totalBytes
            ? Percent(100. * value->usedBytes / value->totalBytes) : L"—";
        const auto vram = gpuReady && primary->dedicatedUsageAvailable && primary->dedicatedMemoryBytes
            ? Percent(100. * primary->dedicatedUsedBytes / primary->dedicatedMemoryBytes) : L"—";
        addMetric("memory", StatusBarAction::Memory, presentation.memoryReadoutMode,
            {L"RAM", ram}, {L"VRAM", vram});
    }
    if (s.processorPower)
    {
        const auto cpu = snapshot.cpuTelemetry ? snapshot.cpuTelemetry->metrics.packagePowerWatts : std::nullopt;
        std::optional<double> gpu;
        if (gpuReady && snapshot.gpuTelemetry)
        {
            const auto& samples = snapshot.gpuTelemetry->adapters;
            const auto found = std::find_if(samples.begin(), samples.end(), [&](const auto& sample) {
                return sample.id == primary->id;
            });
            if (found != samples.end()) gpu = found->powerWatts;
        }
        addMetric("processorPower", StatusBarAction::ProcessorPower, presentation.processorPowerReadoutMode,
            {L"CPU", StatusBarHardwareQuantity(cpu, L"W", 1)},
            {L"GPU", StatusBarHardwareQuantity(gpu, L"W", 1)});
    }
    if (s.traffic)
    {
        const auto& value = snapshot.traffic;
        const bool ready = value && value->available && !value->warmingUp;
        addMetric("traffic", StatusBarAction::Traffic, presentation.trafficReadoutMode,
            {L"↓", ready ? StatusBarRate(value->downloadBytesPerSecond) : L"—"},
            {L"↑", ready ? StatusBarRate(value->uploadBytesPerSecond) : L"—"});
    }
    if (s.diskIo)
    {
        const auto& value = snapshot.diskIo;
        const bool ready = value && value->available && !value->warmingUp;
        addMetric("diskIo", StatusBarAction::DiskIo, presentation.diskIoReadoutMode,
            {_LW("resourcePanel.diskRead"), ready ? StatusBarRate(value->readBytesPerSecond) : L"—"},
            {_LW("resourcePanel.diskWrite"), ready ? StatusBarRate(value->writeBytesPerSecond) : L"—"});
    }
    const auto firstMetric = items.begin() + static_cast<std::ptrdiff_t>(metricStart);
    for (auto item = firstMetric; item != items.end(); ++item)
        if (item->readings.size() > 1)
            item->alternateReadingIndex = snapshot.readoutPhase % item->readings.size();
}

void ApplyWidgetReadouts(std::vector<StatusBarItem>& items, const StatusBarSettings& settings,
    const StatusBarSnapshot& snapshot, const StatusBarMonitorLayout& presentation)
{
    if (std::none_of(items.begin(), items.end(), [](const auto& item) {
        return item.widget && !item.widget->systemReadout.empty();
    })) return;
    StatusBarSettings requested;
    requested.gpuAdapterId = settings.gpuAdapterId;
    std::vector<StatusBarItem> readings;
    for (auto& item : items)
    {
        if (!item.widget || item.widget->systemReadout.empty()) continue;
        const auto* metric = StatusBarMetricForKey(item.widget->systemReadout);
        if (!metric) continue;
        auto layout = presentation;
        const int mode = item.widget->systemReadoutMode;
        if (mode >= 0 && mode < metric->readout->ChoiceCount())
            layout.*(metric->readout->layoutMember) = static_cast<StatusBarReadoutMode>(mode);
        requested.*(metric->enabled) = true;
        readings.clear();
        AppendSystemReadouts(readings, requested, snapshot, layout);
        requested.*(metric->enabled) = false;
        if (readings.empty()) continue;
        const auto* value = &readings.front();
        item.text = value->text;
        item.tip = value->tip;
        item.readings = value->readings;
        item.readoutMode = value->readoutMode;
        item.alternateReadingIndex = value->alternateReadingIndex;
        item.widget->render = {};
        item.widget->tooltip = {};
    }
}

std::vector<StatusBarItem> BuildStatusBarItems(const StatusBarSettings& s, const StatusBarSnapshot& snapshot,
    std::span<const std::string> previewMetricOrder, const StatusBarMonitorLayout* monitorLayout,
    std::span<const std::string> previewLeftOrder)
{
    const auto presentation = monitorLayout ? *monitorLayout : s.MonitorLayout(BarMonitorRole::First);
    std::vector<StatusBarItem> items;
    using namespace status_bar_glyphs;
    const auto add = [&](const char* key, std::wstring text, StatusBarAction action,
        const wchar_t* glyph = L"", bool left = false) {
        StatusBarItem item{std::move(text), action, {}, {}, key, glyph, {}, left};
        item.tip = _LW((std::string("statusBar.") + key).c_str());
        if (!item.text.empty()) item.tip += L"  " + item.text;
        items.push_back(std::move(item));
    };
    if (s.menu) add("menu", L"", StatusBarAction::SystemMenu, kMenu, true);
    if (s.quickSearch) add("quickSearch", L"", StatusBarAction::QuickSearch, kSearch, true);
    if (s.taskView) add("taskView", L"", StatusBarAction::TaskView, kTaskView, true);
    const auto leftOrder = previewLeftOrder.empty() ? std::span<const std::string>(s.leftOrder) : previewLeftOrder;
    if (items.size() > 1 && !leftOrder.empty())
    {
        const auto buttonRank = [&](const auto& item) { return std::find(leftOrder.begin(), leftOrder.end(), item.key); };
        std::stable_sort(items.begin(), items.end(), [&](const auto& left, const auto& right) {
            return buttonRank(left) < buttonRank(right);
        });
    }
    if (s.foregroundAppName && !snapshot.foregroundAppName.empty())
        items.push_back({snapshot.foregroundAppName,
            StatusBarAction::MenuForegroundAppName, {}, {}, "foregroundAppName", {}, {}, !s.foregroundAppNameCentered});
    if (s.clock)
    {
        add("clock", snapshot.clock, StatusBarAction::Calendar);
    }
    if (s.notifications)
    {
        const auto& notifications = snapshot.notifications;
        const auto* notificationGlyph = kNotifications;
        const auto* notificationTip = "statusBar.notifications";
        if (notifications.quiet.value_or(false))
        { notificationGlyph = kNotificationsQuiet; notificationTip = "statusBar.notificationsQuiet"; }
        else if (notifications.unreadCount && *notifications.unreadCount > 0)
        { notificationGlyph = kNotificationsPending; notificationTip = "statusBar.notificationsPending"; }
        else if (notifications.totalCount && *notifications.totalCount > 0)
        { notificationGlyph = kNotificationsPresent; notificationTip = "statusBar.notificationsPresent"; }
        else if (!notifications.unreadCount && !notifications.totalCount)
        { notificationGlyph = kUnknown; notificationTip = "statusBar.notificationsUnknown"; }
        add("notifications", L"", StatusBarAction::Notifications, notificationGlyph);
        items.back().tip = _LW(notificationTip);
    }
    const auto metricStart = items.size();
    AppendSystemReadouts(items, s, snapshot, presentation);
    const auto firstMetric = items.begin() + static_cast<std::ptrdiff_t>(metricStart);
    const auto metricOrder = previewMetricOrder.empty() ? std::span<const std::string>(s.metricOrder) : previewMetricOrder;
    const auto metricRank = [&](const StatusBarItem& item) {
        return std::find(metricOrder.begin(), metricOrder.end(), item.key) - metricOrder.begin();
    };
    std::stable_sort(firstMetric, items.end(), [&](const auto& a, const auto& b) { return metricRank(a) < metricRank(b); });
    {
        if (!snapshot.tray.empty())
        {
            std::vector<const tray::Icon*> icons;
            for (const auto& icon : snapshot.tray)
                if (!(icon.state & NIS_HIDDEN) && !tray::DuplicatesControlCenter(icon) && !icon.persistentKey.empty() &&
                    std::find(s.pinnedTrayItems.begin(), s.pinnedTrayItems.end(), icon.persistentKey) != s.pinnedTrayItems.end())
                    icons.push_back(&icon);
            const auto rank = [&](const tray::Icon& icon) {
                return std::find(s.trayOrder.begin(), s.trayOrder.end(), icon.persistentKey) - s.trayOrder.begin();
            };
            std::stable_sort(icons.begin(), icons.end(), [&](const auto* left, const auto* right) { return rank(*left) < rank(*right); });
            for (const auto* icon : icons)
                items.push_back({icon->tip, StatusBarAction::Tray, {}, *icon, "tray", {}, {}, false});
        }
        add("tray", L"", StatusBarAction::Tray, kTray);
        // The closed chevron points into the desktop. Once open it points
        // back to its bar, independently for every monitor.
        items.back().flipGlyph = (s.position == DockPosition::Bottom) != snapshot.trayExpanded;
    }
    if (s.inputMethod && (!snapshot.inputMethod.label.empty() || !snapshot.inputMethod.layoutLabel.empty()))
    {
        const auto& input = snapshot.inputMethod;
        const auto& layoutLabel = input.layoutLabel.empty() ? input.label : input.layoutLabel;
        if (!input.label.empty() && input.label != layoutLabel)
        {
            add("inputMethod", input.label, StatusBarAction::InputMethod);
            items.back().tip = std::wstring(_LW("statusBar.inputMethod"));
            if (!input.description.empty()) items.back().tip += L"  " + input.description;
            items.back().tip += L"\n" + std::wstring(_LW("statusBar.inputMethod.switch"));
        }
        add("inputMethodLayout", L"", StatusBarAction::InputMethodPanel, L"\uF4B8"); // keyboard
        items.back().tip = std::wstring(_LW("statusBar.inputMethodPanel"));
        if (!input.description.empty()) items.back().tip += L"  " + input.description;
    }
    if (s.controlCenter && presentation.controlCenterSingleIcon)
        add("controlCenter", L"", StatusBarAction::ControlCenter, kControls);
    else if (s.controlCenter)
    {
        const auto audio = snapshot.audio;
        const auto power = snapshot.power;
        const auto [networkGlyph, networkTip] = NetworkVisual(snapshot);
        add("controlCenter", L"", StatusBarAction::ControlCenter);
        auto& control = items.back();
        const auto battery = power && power->available ? ResolveStatusBarBatteryVisual(
            power->batteryPercent, power->charging, power->acPower, power->saver) : StatusBarBatteryVisual{};
        const bool hasBattery = power && power->available && std::isfinite(power->batteryPercent) &&
            power->batteryPercent >= 0 && power->batteryPercent <= 100;
        control.controlGlyphs = {networkGlyph,
            audio && audio->available && audio->muted ? kMuted : !audio || !audio->available || audio->volume <= 0 ? kSpeakerZero :
                audio->volume < .5 ? kSpeakerLow : kSpeaker,
            hasBattery ? battery.glyph : L""};
        control.batteryTone = battery.tone;
        control.batteryPluggedIn = battery.pluggedIn;
        control.batteryLevel = power && power->available ? StatusBarBatteryLevel(power->batteryPercent) : -1;
        control.controlTips[0] = snapshot.network && snapshot.network->available ?
            StatusBarNetworkTooltip(snapshot.network->connections, networkTip) : networkTip;
        control.controlTips[1] = StatusBarVolumeTooltip(snapshot.audioDevice, audio);
        if (hasBattery)
        {
            control.controlTips[2] = StatusBarBatteryTooltip(*power, battery.label, Percent(power->batteryPercent));
            if (s.batteryPercentage) control.batteryPercentageText = Percent(power->batteryPercent);
        }
    }
    if (s.showDesktop)
    {
        add("showDesktop", L"", StatusBarAction::ShowDesktop);
        items.back().tip = _LW("statusBar.showDesktopTip");
    }
    return items;
}

void ApplyStatusBarAppNameOrder(std::vector<StatusBarItem>& items, std::string_view before, std::string_view after,
    bool hideDuplicateQuickSearch)
{
    const auto appName = std::find_if(items.begin(), items.end(), [](const auto& item) {
        return item.left && item.action == StatusBarAction::MenuForegroundAppName;
    });
    if (appName == items.end()) return;
    const auto findAnchor = [&](std::string_view key) {
        if (key.empty()) return items.end();
        return std::find_if(items.begin(), items.end(), [&](const auto& item) {
            return item.key == key && IsStatusBarAppNameOrderAnchor(item) &&
                (!hideDuplicateQuickSearch || item.action != StatusBarAction::QuickSearch);
        });
    };
    auto target = findAnchor(before);
    if (target == items.end())
    {
        const auto previous = findAnchor(after);
        if (previous != items.end()) target = std::next(previous);
        else
        {
            const auto button = std::find_if(items.rbegin(), items.rend(), [&](const auto& item) {
                return IsStatusBarLeadingButton(item) &&
                    (!hideDuplicateQuickSearch || item.action != StatusBarAction::QuickSearch);
            });
            target = button == items.rend() ? items.begin() : button.base();
        }
    }
    if (target < appName) std::rotate(target, appName, std::next(appName));
    else if (target > appName) std::rotate(appName, std::next(appName), target);
}

void AppendStatusBarWidgetItems(std::vector<StatusBarItem>& items,
    std::vector<StatusBarWidgetItem> widgets, bool merged, std::span<const std::string> metricOrder,
    std::span<const std::string> leftOrder)
{
    if (widgets.empty()) return;
    const auto right = std::find_if(items.begin(), items.end(), [](const auto& item) {
        return item.key == "inputMethod" || item.key == "inputMethodLayout" ||
            item.key == "controlCenter" || item.action == StatusBarAction::ShowDesktop;
    });
    const auto tray = std::find_if(items.begin(), right, [](const auto& item) { return item.key == "tray"; });
    const auto metrics = std::find_if(items.begin(), tray, [](const auto& item) {
        return IsStatusBarMetric(item.action);
    });
    const auto afterMetrics = std::find_if_not(metrics, tray, [](const auto& item) {
        return IsStatusBarMetric(item.action);
    });
    std::vector<StatusBarItem> arranged;
    arranged.reserve(items.size() + widgets.size());
    const auto append = [&](WidgetBarPosition position) {
        for (auto& widget : widgets)
        {
            if (widget.position != position) continue;
            StatusBarItem item{};
            const auto prefix = position == WidgetBarPosition::StatusMixed
                ? kStatusBarMetricWidgetPrefix : kStatusBarLeadingWidgetPrefix;
            item.key = std::string(prefix) + WideToUtf8(widget.id);
            item.action = StatusBarAction::Widget;
            item.left = !IsTrailingWidgetPosition(position);
            item.glyph = widget.glyph;
            item.tip = widget.title;
            item.widget = std::move(widget);
            arranged.push_back(std::move(item));
        }
    };
    for (auto at = items.begin();; ++at)
    {
        if (at == metrics)
        {
            append(WidgetBarPosition::StatusLeading);
            const auto firstReadout = arranged.size();
            for (; at != afterMetrics; ++at)
                arranged.push_back(std::move(*at));
            append(WidgetBarPosition::StatusMixed);

            const auto rank = [&](const auto& item) {
                return std::find(metricOrder.begin(), metricOrder.end(), item.key);
            };
            std::stable_sort(arranged.begin() + static_cast<std::ptrdiff_t>(firstReadout),
                arranged.end(), [&](const auto& left, const auto& right) { return rank(left) < rank(right); });
        }
        if (merged && at == tray)
        {
            append(WidgetBarPosition::DockLeading);
            append(WidgetBarPosition::DockTrailing);
        }
        if (at == right) append(WidgetBarPosition::StatusTrailing);
        if (at == items.end()) break;
        arranged.push_back(std::move(*at));
    }
    if (!leftOrder.empty())
    {
        std::vector<StatusBarItem*> destinations;
        std::vector<StatusBarItem> leading;
        for (auto& item : arranged)
            if (IsStatusBarLeadingOrderItem(item))
            {
                destinations.push_back(&item);
                leading.push_back(std::move(item));
            }
        const auto rank = [&](const auto& item) { return std::find(leftOrder.begin(), leftOrder.end(), item.key); };
        std::stable_sort(leading.begin(), leading.end(), [&](const auto& left, const auto& right) {
            return rank(left) < rank(right);
        });
        for (std::size_t index = 0; index < leading.size(); ++index)
            *destinations[index] = std::move(leading[index]);
    }
    items = std::move(arranged);
}

bool StatusBarAppNameBordersOrderLane(std::span<const StatusBarItem> items,
    std::size_t appName, bool buttons)
{
    const auto at = items.begin() + static_cast<std::ptrdiff_t>(appName);
    const auto next = std::find_if(std::next(at), items.end(), IsStatusBarAppNameOrderAnchor);
    const auto previous = std::find_if(std::make_reverse_iterator(at), items.rend(), IsStatusBarAppNameOrderAnchor);
    const auto inLane = buttons ? IsStatusBarLeadingOrderItem : IsStatusBarMetricOrderItem;
    if (previous == items.rend() && next == items.end()) return true;
    return (previous != items.rend() && inLane(*previous)) || (next != items.end() && inLane(*next));
}

std::optional<BarWidgetDropTarget> ResolveStatusBarWidgetDropTarget(std::span<const StatusBarItem> items,
    POINT point, const StatusBarContentLayout& layout, WidgetBarPosition dropPosition)
{
    using Position = WidgetBarPosition;
    std::optional<BarWidgetDropTarget> target;
    LONG nearest = 0;
    std::size_t count = 0;

    // Keep real neighbors to preserve stored order even when other cells are clipped.
    for (const auto& item : items)
    {
        const auto position = item.widget ? item.widget->position :
            IsStatusBarLeadingButton(item) ? Position::StatusLeading :
            IsStatusBarMetric(item.action) ? Position::StatusMixed : Position::Desktop;
        if (position != dropPosition) continue;
        const auto index = count++;
        if (IsRectEmpty(&item.bounds)) continue;

        const LONG distance = std::max({0L, item.bounds.left - point.x, point.x - item.bounds.right + 1L});
        if (target && nearest <= distance) continue;

        const auto& bounds = IsRectEmpty(&item.contentBounds) ? item.bounds : item.contentBounds;
        const bool after = point.x >= bounds.left + (bounds.right - bounds.left) / 2;
        const LONG edge = std::clamp(after ? bounds.right : bounds.left, item.bounds.left, item.bounds.right);
        BarWidgetDropTarget next{position, index + (after ? 1 : 0), {edge, 0, edge, 0},
            item.widget ? item.widget->id : std::wstring{}, after,
            position == Position::StatusMixed ? item.key : std::string{}};
        if (position == Position::StatusLeading) next.leftNeighbor = item.key;
        if (IsDockWidgetPosition(position) && item.widget && !item.widget->id.empty() &&
            IsDockWidgetStackPoint(item.bounds, point, false))
        {
            next.stackTarget = item.widget->id;
            next.stackFrame = item.bounds;
        }
        nearest = distance;
        target = std::move(next);
    }

    if (!target)
    {
        LONG boundary = layout.left.viewport.right;
        switch (dropPosition)
        {
        case Position::StatusLeading:
        case Position::StatusMixed:
            for (const auto& item : items)
                if (!IsRectEmpty(&item.bounds) &&
                    ((item.widget && item.widget->position == Position::DockLeading) ||
                     (dropPosition == Position::StatusLeading && IsStatusBarMetricOrderItem(item))))
                    boundary = std::min(boundary, item.bounds.left);
            break;
        case Position::StatusTrailing: boundary = layout.statusRight.viewport.left; break;
        case Position::DockTrailing: boundary = layout.dockRight.viewport.left; break;
        case Position::DockLeading: break;
        default: return {};
        }
        target = BarWidgetDropTarget{dropPosition, count, {boundary, 0, boundary, 0}};
    }
    if (target && (target->position == Position::StatusLeading || target->position == Position::StatusMixed))
    {
        const auto name = std::ranges::find_if(items, IsStatusBarLeadingAppName);
        if (name != items.end() && !IsRectEmpty(&name->bounds) && StatusBarAppNameBordersOrderLane(
                items, static_cast<std::size_t>(name - items.begin()), target->position == Position::StatusLeading))
        {
            const auto visibleAnchor = [](const auto& item) {
                return IsStatusBarAppNameOrderAnchor(item) && !IsRectEmpty(&item.bounds);
            };
            const auto next = std::find_if(std::next(name), items.end(), visibleAnchor);
            const auto previous = std::find_if(std::make_reverse_iterator(name), items.rend(), visibleAnchor);
            const auto midpoint = [](const auto& item) {
                const auto& bounds = IsRectEmpty(&item.contentBounds) ? item.bounds : item.contentBounds;
                return bounds.left + (bounds.right - bounds.left) / 2;
            };
            if ((previous == items.rend() || point.x >= midpoint(*previous)) &&
                (next == items.end() || point.x < midpoint(*next)))
            {
                const bool after = point.x >= midpoint(*name);
                target->afterAppName = after;
                target->marker.left = target->marker.right = after ? name->bounds.right : name->bounds.left;
            }
        }
    }
    return target;
}

std::size_t InsertStatusBarWidgetDropPreview(std::vector<StatusBarItem>& items,
    const BarWidgetDropTarget& target, std::wstring_view sourceId)
{
    using Position = WidgetBarPosition;
    const auto position = target.position;
    const auto inLane = [position](const StatusBarItem& item) {
        if (position == Position::StatusLeading) return IsStatusBarLeadingOrderItem(item);
        return item.widget ? item.widget->position == position :
            position == Position::StatusMixed && IsStatusBarMetric(item.action);
    };
    const auto neighbor = std::find_if(items.begin(), items.end(), [&](const auto& item) {
        if (!inLane(item)) return false;
        if (!target.leftNeighbor.empty()) return item.key == target.leftNeighbor;
        if (!target.mixedNeighbor.empty()) return item.key == target.mixedNeighbor;
        return !target.neighbor.empty() && item.widget && item.widget->id == target.neighbor;
    });
    auto insertion = items.end();
    if (neighbor != items.end())
        insertion = neighbor + (target.afterNeighbor ? 1 : 0);
    else
    {
        std::size_t rank = 0;
        for (auto item = items.begin(); item != items.end(); ++item)
        {
            if (!inLane(*item)) continue;
            if (rank++ == target.index) { insertion = item; break; }
            insertion = item + 1;
        }
        if (rank == 0 && (position == Position::StatusLeading || position == Position::StatusMixed))
            insertion = std::find_if(items.begin(), items.end(), [&](const auto& item) {
                return (position == Position::StatusLeading && IsStatusBarMetricOrderItem(item)) ||
                    (item.widget && item.widget->position == Position::DockLeading);
            });
    }

    auto index = static_cast<std::size_t>(insertion - items.begin());
    if (!sourceId.empty())
    {
        const auto source = std::find_if(items.begin(), items.end(), [&](const auto& item) {
            return item.widget && item.widget->id == sourceId;
        });
        if (source != items.end())
        {
            if (static_cast<std::size_t>(source - items.begin()) < index) --index;
            items.erase(source);
        }
    }
    StatusBarItem gap{};
    gap.key = kStatusBarWidgetDropPreviewKey;
    if (!sourceId.empty() && (position == Position::StatusLeading || position == Position::StatusMixed))
    {
        const auto prefix = position == Position::StatusLeading ? kStatusBarLeadingWidgetPrefix : kStatusBarMetricWidgetPrefix;
        gap.key = std::string(prefix) + WideToUtf8(std::wstring(sourceId));
    }
    gap.action = StatusBarAction::None;
    gap.left = !IsTrailingWidgetPosition(position);
    gap.widget.emplace();
    gap.widget->position = position;
    gap.widget->length = static_cast<int>(target.requestedExtent);
    items.insert(items.begin() + static_cast<std::ptrdiff_t>(index), std::move(gap));
    return index;
}

HRESULT ApplyStatusBarReadoutDigitSpacing(IDWriteTextLayout* layout, std::wstring_view reading, float digitAdvance)
{
    auto start = reading.find_first_of(kReadoutDigits);
    if (digitAdvance <= 0.f || start == std::wstring_view::npos) return S_OK;
    ComPtr<IDWriteTextLayout1> spacing;
    auto result = layout->QueryInterface(IID_PPV_ARGS(&spacing));
    if (FAILED(result)) return result;
    result = spacing->SetPairKerning(FALSE, {0, static_cast<UINT32>(reading.size())});
    for (; start != std::wstring_view::npos && SUCCEEDED(result);)
    {
        const auto end = std::min(reading.size(), reading.find_first_not_of(kReadoutDigits, start));
        result = spacing->SetCharacterSpacing(0.f, 0.f, digitAdvance,
            {static_cast<UINT32>(start), static_cast<UINT32>(end - start)});
        start = reading.find_first_of(kReadoutDigits, end);
    }
    return result;
}

bool StatusBarMetricUsesTwoLines(const StatusBarItem& item, UINT height, float scale)
{
    return item.readoutMode == StatusBarReadoutMode::Adaptive && item.readings.size() == 2 &&
        height >= std::ceil(40.f * scale);
}

std::wstring StatusBarDisplayText(const StatusBarItem& item, UINT height, float scale, bool mergedDock)
{
    if (item.key == "clock") return StatusBarClockDisplay(item.text, StatusBarUsesTwoLineClock(mergedDock));
    if (item.readings.empty()) return item.text;
    const auto visible = VisibleReadouts(item, height, scale);
    std::wstring displayed;
    for (const auto& reading : visible)
    {
        if (!displayed.empty()) displayed += StatusBarMetricUsesTwoLines(item, height, scale) ? L"\n" : L"  ";
        displayed += reading.label + L" " + reading.value;
    }
    return displayed;
}

namespace
{
bool SameStatusBarItemPixels(const StatusBarItem& a, const StatusBarItem& b, UINT height, float scale)
{
    if (a.key != b.key || a.left != b.left || a.action != b.action || a.icon.has_value() != b.icon.has_value()) return false;
    if (a.gameModeMasked != b.gameModeMasked) return false;
    if (a.gameModeMasked) return true;
    if (a.readings.empty() != b.readings.empty()) return false;
    if (a.readings.empty() && (a.widget || b.widget))
        return a.widget && b.widget && a.widget->position == b.widget->position &&
            a.widget->length == b.widget->length && a.glyph == b.glyph &&
            a.widget->contentRevision == b.widget->contentRevision &&
            (a.widget->contentRevision || (!a.widget->render && !b.widget->render));
    // Pinned tray items paint only their pixels; text is tooltip metadata.
    // Keep refreshing that metadata without invalidating the DComp surface.
    if (a.icon) return a.icon->key == b.icon->key && a.icon->width == b.icon->width &&
        a.icon->height == b.icon->height &&
        (&a.icon->Pixels() == &b.icon->Pixels() || a.icon->Pixels() == b.icon->Pixels());
    if ((HasBalancedReadoutUnits(a) || HasBalancedReadoutUnits(b)) && !SameReadoutWidths(a, b)) return false;
    const auto visibleA = VisibleReadouts(a, height, scale);
    const auto visibleB = VisibleReadouts(b, height, scale);
    const bool sameText = a.readings.empty() && b.readings.empty() ? a.text == b.text :
        std::equal(visibleA.begin(), visibleA.end(), visibleB.begin(), visibleB.end(),
            [](const auto& left, const auto& right) { return left.label == right.label && left.value == right.value; });
    return sameText && a.glyph == b.glyph && a.controlGlyphs == b.controlGlyphs &&
        a.batteryTone == b.batteryTone && a.batteryLevel == b.batteryLevel && a.batteryPluggedIn == b.batteryPluggedIn &&
        a.flipGlyph == b.flipGlyph && a.inputIcon == b.inputIcon &&
        a.batteryPercentageText == b.batteryPercentageText &&
        a.readoutMode == b.readoutMode && SameReadoutFields(a, b);
}
std::wstring StatusBarMeasureText(const StatusBarItem& item, bool mergedDock)
{
    auto reserved = StatusBarDisplayText(item, 0, 1.f, mergedDock);
    if (item.key == "clock")
        std::replace_if(reserved.begin(), reserved.end(), IsReadoutDigit, L'8');
    return reserved;
}
bool SameStatusBarExtentInput(const StatusBarItem& a, const StatusBarItem& b, bool mergedDock)
{
    if (a.readings.empty() != b.readings.empty()) return false;
    if (a.readings.empty() && (a.widget || b.widget))
        return a.widget && b.widget && a.widget->position == b.widget->position &&
            a.widget->length == b.widget->length;
    if (a.action == StatusBarAction::ShowDesktop) return true;
    if (a.key == "controlCenter")
        return a.glyph.empty() == b.glyph.empty() &&
            a.controlGlyphs[2].empty() == b.controlGlyphs[2].empty() &&
            a.batteryPercentageText.empty() == b.batteryPercentageText.empty();
    if (StatusBarFixedWidth(a.key) > 0) return true;
    const bool shortA = a.icon || a.inputIcon || a.text.empty();
    const bool shortB = b.icon || b.inputIcon || b.text.empty();
    if (shortA || shortB) return shortA == shortB;
    if (!a.readings.empty() || !b.readings.empty())
        return a.readoutMode == b.readoutMode && a.alternateReadingIndex == b.alternateReadingIndex && SameReadoutWidths(a, b);
    return a.glyph.empty() == b.glyph.empty() &&
        StatusBarMeasureText(a, mergedDock) == StatusBarMeasureText(b, mergedDock);
}
RECT StatusBarItemPaintBounds(const StatusBarItem& item, float scale, RECT trayViewport)
{
    RECT result = item.bounds;
    if (IsRectEmpty(&result) || item.action == StatusBarAction::ShowDesktop ||
        (item.widget && item.widget->id.empty())) return {};
    if (item.icon)
    {
        // Keep a conservative margin for low-alpha tails outside the
        // ink-centered image, including pixel snapping and filtering.
        InflateRect(&result, static_cast<LONG>(std::ceil(4.f * scale)) + 1, 0);
        IntersectRect(&result, &result, &trayViewport);
    }
    return result;
}
void AddStatusBarDamage(std::vector<RECT>& regions, RECT region)
{
    if (IsRectEmpty(&region)) return;
    for (std::size_t i = 0; i < regions.size();)
    {
        const auto& other = regions[i];
        if (region.left <= other.right && other.left <= region.right &&
            region.top <= other.bottom && other.top <= region.bottom)
        {
            UnionRect(&region, &region, &other);
            regions.erase(regions.begin() + static_cast<std::ptrdiff_t>(i));
            i = 0;
        }
        else ++i;
    }
    regions.push_back(region);
}
}
bool SameStatusBarContent(const std::vector<StatusBarItem>& left, const std::vector<StatusBarItem>& right,
    UINT height, float scale)
{
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [&](const auto& a, const auto& b) {
        return SameStatusBarItemPixels(a, b, height, scale);
    });
}
bool SameStatusBarPalette(const StatusBarPalette& a, const StatusBarPalette& b)
{
    const auto color = [](const auto& x, const auto& y) { return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a; };
    return a.highContrast == b.highContrast && color(a.background, b.background) && color(a.foreground, b.foreground) &&
        color(a.highlight, b.highlight) && color(a.highlightText, b.highlightText);
}
bool RestoreStatusBarContentLayout(std::vector<StatusBarItem>& items,
    const std::vector<StatusBarItem>& previous, bool mergedDock, bool frameReusable)
{
    if (!frameReusable || items.size() != previous.size()) return false;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        const auto& a = items[i]; const auto& b = previous[i];
        if (a.key != b.key || a.action != b.action || a.left != b.left || a.icon.has_value() != b.icon.has_value() ||
            a.batteryPercentageText.empty() != b.batteryPercentageText.empty() ||
            (a.icon && (a.icon->key != b.icon->key ||
                a.icon->identity.guid != b.icon->identity.guid || a.icon->identity.window != b.icon->identity.window ||
                a.icon->identity.id != b.icon->identity.id || a.icon->identity.process != b.icon->identity.process ||
                a.icon->width != b.icon->width || a.icon->height != b.icon->height)) ||
            !SameStatusBarExtentInput(a, b, mergedDock)) return false;
    }
    for (std::size_t i = 0; i < items.size(); ++i)
    { items[i].bounds = previous[i].bounds; items[i].contentBounds = previous[i].contentBounds; }
    return true;
}
std::vector<RECT> StatusBarContentDamage(const std::vector<StatusBarItem>& items,
    const std::vector<StatusBarItem>& previous, UINT width, UINT height, float scale,
    const StatusBarTrayScroll& scroll, RECT additional, std::optional<RECT> previousTrayViewport)
{
    std::vector<RECT> result;
    const RECT client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    const RECT oldViewport = previousTrayViewport.value_or(scroll.viewport);
    const bool viewportChanged = !EqualRect(&oldViewport, &scroll.viewport);
    const auto add = [&](RECT bounds) { RECT clipped{}; IntersectRect(&clipped, &bounds, &client); AddStatusBarDamage(result, clipped); };
    const auto common = std::min(items.size(), previous.size());
    for (std::size_t i = 0; i < common; ++i)
    {
        const auto& before = previous[i];
        const auto& after = items[i];
        if (SameStatusBarItemPixels(after, before, height, scale) &&
            (!previousTrayViewport || (EqualRect(&after.bounds, &before.bounds) &&
                EqualRect(&after.contentBounds, &before.contentBounds) && !(viewportChanged && after.icon))))
            continue;
        add(StatusBarItemPaintBounds(before, scale, oldViewport));
        add(StatusBarItemPaintBounds(after, scale, scroll.viewport));
    }
    for (std::size_t i = common; i < previous.size(); ++i)
        add(StatusBarItemPaintBounds(previous[i], scale, oldViewport));
    for (std::size_t i = common; i < items.size(); ++i)
        add(StatusBarItemPaintBounds(items[i], scale, scroll.viewport));
    add(additional);
    return result;
}
namespace
{
bool SameResourceIcon(const StatusBarDrawResources::Entry& entry, const StatusBarItem& item)
{
    if (entry.key != (item.icon ? item.icon->key : item.key) || entry.identity.has_value() != item.icon.has_value()) return false;
    if (item.icon)
    {
        const auto& a = *entry.identity;
        const auto& b = item.icon->identity;
        // Compare the registration owner as well as the Shell GUID: a GUID
        // can survive process replacement and must not retain an old resource.
        if (a.guid != b.guid || a.window != b.window || a.id != b.id || a.process != b.process) return false;
    }
    if (!item.icon && !item.inputIcon) return false;
    const auto width = item.icon ? item.icon->width : item.inputIcon->width;
    const auto height = item.icon ? item.icon->height : item.inputIcon->height;
    const auto& pixels = item.icon ? item.icon->Pixels() : item.inputIcon->pixels;
    // Snapshots have no independent pixel revision. Exact equality avoids
    // stale images from pointer reuse, hash collisions or metadata-only edits.
    return entry.width == width && entry.height == height && entry.pixels == pixels;
}
}
bool StatusBarDrawResources::TextMatches(IDWriteFactory* text, float value) const
{
    return format && iconFormat && batteryFormat && factory.Get() == text && scale == value &&
        fontRevision == app_fonts::revision.load() && fontSelection == app_fonts::current.load();
}
bool StatusBarDrawResources::FrameTextMatches(IDWriteFactory* text, float value, std::uint64_t generation) const
{
    return fontBuilds == generation && iconFace && TextMatches(text, value);
}
void StatusBarDrawResources::Reset()
{
    factory.Reset(); format.Reset(); iconFormat.Reset(); batteryFormat.Reset(); iconFace.Reset();
    fontSelection.reset(); device.Reset(); bitmaps.clear();
    scale = dpiX = dpiY = 0;
    readoutDigitAdvance = 0.f;
}
void StatusBarDrawResources::RetainIcons(const std::vector<StatusBarItem>& items)
{
    std::erase_if(bitmaps, [&](const Entry& entry) {
        return std::none_of(items.begin(), items.end(), [&](const auto& item) { return SameResourceIcon(entry, item); });
    });
}
HRESULT StatusBarDrawResources::Prepare(ID2D1DeviceContext* context, IDWriteFactory* text,
    float value, const std::vector<StatusBarItem>& items, bool keepPreparedText)
{
    ComPtr<ID2D1Device> nextDevice;
    context->GetDevice(&nextDevice);
    float nextDpiX = 0, nextDpiY = 0;
    context->GetDpi(&nextDpiX, &nextDpiY);
    if (device != nextDevice || scale != value || dpiX != nextDpiX || dpiY != nextDpiY)
        bitmaps.clear();
    device = nextDevice; dpiX = nextDpiX; dpiY = nextDpiY;
    RetainIcons(items);
    if (keepPreparedText)
    {
        // Arrangement and drawing share one text snapshot, including a failed
        // Fluent lookup. Retry that lookup on the next frame, as before.
        if (!format || !iconFormat || !batteryFormat || factory.Get() != text || scale != value) return E_INVALIDARG;
        return S_OK;
    }
    return PrepareText(text, value);
}
HRESULT StatusBarDrawResources::PrepareText(IDWriteFactory* text, float value)
{
    if (!text || !std::isfinite(value) || value <= 0) return E_INVALIDARG;
    if (scale != value) bitmaps.clear();
    if (!TextMatches(text, value) || !iconFace)
    {
        // Capture before creation. If the selection changes concurrently,
        // the next draw detects it instead of blessing an older format.
        const auto nextRevision = app_fonts::revision.load();
        const auto nextSelection = app_fonts::current.load();
        ComPtr<IDWriteTextFormat> nextFormat, nextIconFormat, nextBatteryFormat;
        app_fonts::CreateTextFormat(text, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.f * value, L"", &nextFormat);
        nextIconFormat.Attach(CreateFluentTextFormat(text, 18.f * value));
        nextBatteryFormat.Attach(CreateFluentTextFormat(text, 20.f * value));
        if (!nextFormat || !nextIconFormat || !nextBatteryFormat) return E_FAIL;
        nextFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        nextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        nextFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format = nextFormat; iconFormat = nextIconFormat; batteryFormat = nextBatteryFormat;
        readoutDigitAdvance = MeasureReadoutDigitAdvance(text, nextFormat.Get());
        iconFace.Reset(); factory = text; scale = value;
        fontRevision = nextRevision; fontSelection = nextSelection;
        ++fontBuilds;
    }
    // A missing face also refreshes formats above: the shared Fluent
    // collection may have recovered since the previous fallback format.
    // Preserve fallback drawing and retry on the next requested draw.
    if (!iconFace)
    {
        ++faceLookups;
        ComPtr<IDWriteFontCollection> fonts;
        UINT32 index = 0; BOOL exists = FALSE;
        if (SUCCEEDED(iconFormat->GetFontCollection(&fonts)) && fonts &&
            SUCCEEDED(fonts->FindFamilyName(L"FluentSystemIcons-Regular", &index, &exists)) && exists)
        {
            ComPtr<IDWriteFontFamily> family; ComPtr<IDWriteFont> font;
            if (SUCCEEDED(fonts->GetFontFamily(index, &family)) &&
                SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    DWRITE_FONT_STYLE_NORMAL, &font))) font->CreateFontFace(&iconFace);
        }
    }
    return S_OK;
}
StatusBarDrawResources::Bitmap StatusBarDrawResources::BitmapFor(ID2D1DeviceContext* context, const StatusBarItem& item)
{
    const auto found = std::find_if(bitmaps.begin(), bitmaps.end(),
        [&](const Entry& entry) { return SameResourceIcon(entry, item); });
    if (found != bitmaps.end()) return found->bitmap;
    const auto width = item.icon ? item.icon->width : item.inputIcon->width;
    const auto height = item.icon ? item.icon->height : item.inputIcon->height;
    const auto& pixels = item.icon ? item.icon->Pixels() : item.inputIcon->pixels;
    Bitmap result;
    if (!width || !height || width > 64 || height > 64 || pixels.size() != static_cast<std::size_t>(width) * height)
        return result;
    if (FAILED(context->CreateBitmap(D2D1::SizeU(width, height), pixels.data(), width * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &result.image)))
        return result; // Retry failures; never retain a blank result.
    ++bitmapBuilds; ++inkScans;
    result.ink = {static_cast<LONG>(width), static_cast<LONG>(height), 0, 0};
    for (DWORD y = 0; y < height; ++y)
        for (DWORD x = 0; x < width; ++x)
            if ((pixels[static_cast<std::size_t>(y) * width + x] >> 24) >= 16)
            {
                result.ink.left = std::min(result.ink.left, static_cast<LONG>(x));
                result.ink.top = std::min(result.ink.top, static_cast<LONG>(y));
                result.ink.right = std::max(result.ink.right, static_cast<LONG>(x + 1));
                result.ink.bottom = std::max(result.ink.bottom, static_cast<LONG>(y + 1));
            }
    if (IsRectEmpty(&result.ink)) result.ink = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    if (bitmaps.size() == MaximumBitmaps) bitmaps.erase(bitmaps.begin());
    bitmaps.push_back({item.icon ? item.icon->key : item.key, item.icon ? std::optional(item.icon->identity) : std::nullopt,
        width, height, pixels, result});
    return result;
}

static float MeasureMetricWidth(IDWriteFactory* text, IDWriteTextFormat* format, float readoutDigitAdvance,
    const StatusBarItem& item, UINT h, float scale, bool mergedDock, bool* frameReusable)
{
    const auto measure = [&](std::wstring_view value, ReadoutSpacing spacing) {
        return MeasureBarTextWidth(text, format, value, static_cast<float>(h), spacing, frameReusable);
    };
    const float gap = kTextInset * scale;
    const auto spacing = MeasureReadoutSpacing(text, format, item, readoutDigitAdvance, frameReusable);
    float width = 0.f;
    if (StatusBarMetricUsesTwoLines(item, h, scale))
    {
        for (const auto& reading : item.readings)
            width = std::max(width, measure(reading.label, {}) + gap + measure(reading.value, spacing));
    }
    else
    {
        const auto displayed = StatusBarDisplayText(item, h, scale, mergedDock);
        if (displayed.empty()) return 0.f;
        width = measure(displayed, spacing);
    }
    return width + 2.f * gap + scale;
}

static void DrawMetric(ID2D1DeviceContext* context, IDWriteFactory* text, IDWriteTextFormat* format,
    ID2D1SolidColorBrush* brush, float readoutDigitAdvance, const StatusBarItem& item, D2D1_RECT_F bounds,
    UINT h, float scale, bool* frameReusable)
{
    const auto spacing = MeasureReadoutSpacing(text, format, item, readoutDigitAdvance, frameReusable);
    if (StatusBarMetricUsesTwoLines(item, h, scale))
        DrawStatusBarReadoutRows(context, text, format, brush, spacing, item, bounds, scale, frameReusable);
    else
        DrawBarText(context, text, format, StatusBarDisplayText(item, h, scale, false),
            bounds, brush, true, DWRITE_TEXT_ALIGNMENT_LEADING, frameReusable, false, spacing);
}

int DockReadout(IDWriteFactory* text, widget_runtime::WidgetSystemDataProvider* data, const std::string& key,
    const StatusBarSettings& settings, const StatusBarMonitorLayout& layout, UINT dpi, int height,
    ID2D1DeviceContext* context, RECT bounds, D2D1_COLOR_F color, bool vertical)
{
    if (!text || !data || height <= 0 || key.empty()) return 0;
    const float scale = static_cast<float>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI;
    thread_local StatusBarDrawResources resources;
    if (FAILED(resources.PrepareText(text, scale))) return 0;
    StatusBarSnapshot snapshot;
    snapshot.readoutPhase = GetTickCount64() / 3000;
    if (key == "cpu") snapshot.cpu = data->Cpu();
    if (key == "cpu" || key == "processorPower") snapshot.cpuTelemetry = data->CpuTelemetry();
    if (key == "gpu" || key == "memory" || key == "processorPower") snapshot.gpu = data->Gpu(true);
    if (key == "memory") snapshot.memory = data->Memory();
    if (key == "processorPower") snapshot.gpuTelemetry = data->GpuTelemetry();
    if (key == "diskIo") snapshot.diskIo = data->StorageIo();
    if (key == "traffic") snapshot.traffic = data->NetworkTraffic();
    std::vector<StatusBarItem> items(1);
    auto& item = items.front();
    item.widget.emplace().systemReadout = key;
    ApplyWidgetReadouts(items, settings, snapshot, layout);
    if (item.readings.empty()) return 0;
    const auto h = static_cast<UINT>(height);
    auto* format = resources.format.Get();
    const auto digits = resources.readoutDigitAdvance;
    if (vertical)
    {
        // Keep the selected readings, stacking each label over its value on a narrow edge.
        const auto rows = VisibleReadouts(item, static_cast<UINT>(std::ceil(64 * scale)), scale);
        const auto extent = static_cast<int>(std::ceil((rows.size() > 1 ? 72.f : 40.f) * scale));
        if (!context || rows.empty()) return extent;
        ComPtr<ID2D1SolidColorBrush> verticalBrush;
        if (FAILED(context->CreateSolidColorBrush(color, &verticalBrush))) return 0;
        const float width = static_cast<float>(bounds.right - bounds.left);
        const float line = static_cast<float>(bounds.bottom - bounds.top) / (2.f * static_cast<float>(rows.size()));
        float top = static_cast<float>(bounds.top);
        for (const auto& row : rows)
            for (const auto* part : {&row.label, &row.value})
            {
                const auto measured = MeasureBarTextWidth(text, format, *part, line, {}, nullptr);
                const float fit = std::min(1.f, (width - 2.f) / std::max(1.f, measured));
                if (fit <= 0.f) continue;
                D2D1_MATRIX_3X2_F previous{};
                context->GetTransform(&previous);
                const auto center = D2D1::Point2F(bounds.left + width / 2.f, top + line / 2.f);
                context->SetTransform(D2D1::Matrix3x2F::Scale(fit, fit, center) * previous);
                const auto box = D2D1::RectF(center.x - width / (2.f * fit), top, center.x + width / (2.f * fit), top + line);
                DrawBarText(context, text, format, *part, box, verticalBrush.Get(), true, DWRITE_TEXT_ALIGNMENT_CENTER);
                context->SetTransform(previous);
                top += line;
            }
        return extent;
    }
    if (!context)
        return static_cast<int>(std::ceil(MeasureMetricWidth(text, format, digits, item, h, scale, false, nullptr)));
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(context->CreateSolidColorBrush(color, &brush))) return 0;
    const auto rect = D2D1::RectF(bounds.left + kTextInset * scale, static_cast<float>(bounds.top),
        bounds.right - kTextInset * scale, static_cast<float>(bounds.bottom));
    DrawMetric(context, text, format, brush.Get(), digits, item, rect, h, scale, nullptr);
    return bounds.right - bounds.left;
}

HRESULT ArrangeStatusBarContent(IDWriteFactory* text, IDWriteTextFormat* format, float readoutDigitAdvance,
    std::vector<StatusBarItem>& items, UINT w, UINT h, float scale, bool mergedDock,
    bool timeNotificationRightAligned, StatusBarContentLayout& contentLayout, bool dockQuickSearch, bool* frameReusable)
{
    if (frameReusable) *frameReusable = false;
    if (!text || !format || !w || !h || !std::isfinite(scale) || scale <= 0) return E_INVALIDARG;
    if (frameReusable) *frameReusable = true;
    const bool twoLineClock = StatusBarUsesTwoLineClock(mergedDock);
    const float padding = 12.f * scale;
    // Keep the whole control group stable while the percentage changes.
    // Measure with the actual font and DPI instead of reserving a digit count.
    float percentageWidth = 0;
    if (std::any_of(items.begin(), items.end(), [](const auto& item) { return !item.batteryPercentageText.empty(); }))
    {
        ComPtr<IDWriteTextLayout> percentageLayout;
        DWRITE_TEXT_METRICS percentageMetrics{};
        if (FAILED(text->CreateTextLayout(L"100%", 4, format, 2000.f,
                static_cast<float>(h), &percentageLayout)) ||
            FAILED(percentageLayout->GetMetrics(&percentageMetrics)))
        { if (frameReusable) *frameReusable = false; return E_FAIL; }
        percentageWidth = percentageMetrics.widthIncludingTrailingWhitespace + 4.f * scale;
    }
    const auto isWidgetIcon = [](const StatusBarItem& item) {
        return item.widget && (item.widget->position == WidgetBarPosition::StatusLeading ||
            item.widget->position == WidgetBarPosition::StatusTrailing);
    };
    const auto extentOf = [&](const StatusBarItem& item) {
        if (isWidgetIcon(item)) return 28.f * scale;
        if (item.widget && item.readings.empty()) return item.widget->length > 0
            ? static_cast<float>(item.widget->length) : 28.f * scale;
        if (item.key == "controlCenter")
            return item.glyph.empty() ? (item.controlGlyphs[2].empty() ? 56.f : 84.f) * scale +
                (item.batteryPercentageText.empty() ? 0.f : percentageWidth) : 28.f * scale;
        if (const float fixed = StatusBarFixedWidth(item.key); fixed > 0) return fixed * scale;
        if (item.icon || item.inputIcon || item.text.empty()) return 28.f * scale;
        if (!item.readings.empty())
        {
            return MeasureMetricWidth(text, format, readoutDigitAdvance, item, h, scale, mergedDock, frameReusable);
        }
        const float width = MeasureBarTextWidth(text, format, StatusBarMeasureText(item, mergedDock),
            static_cast<float>(h), {}, frameReusable);
        const float paddingDip = item.key == "clock" && !mergedDock ? 0.f : item.glyph.empty() ? 2.f * kTextInset : 28.f;
        const bool leadingText = item.left || (mergedDock && item.key == "foregroundAppName");
        const float minimum = leadingText ? paddingDip : 28.f;
        return std::clamp(width + paddingDip * scale, minimum * scale, 260.f * scale);
    };
    std::optional<std::size_t> clockIndex, notificationIndex, controlRightIndex, showDesktopIndex, appNameIndex, trayButton;
    std::vector<std::size_t> leftIndices, rightIndices, trayIndices;
    std::array<std::vector<std::size_t>, 2> widgetRightIndices;
    std::array<LONG, 2> widgetRightWidths{};
    std::vector<LONG> widths(items.size()), rightWidths;
    LONG clockWidth = 0, notificationWidth = 0, controlWidth = 0, trayWidth = 0;
    LONG leftWidth = 0, shortcutWidth = 0;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        auto& item = items[i]; item.bounds = {}; item.contentBounds = {};
        if (item.action == StatusBarAction::ShowDesktop) { showDesktopIndex = i; continue; }
        // Keep the stored standalone preference. Suppress only the duplicate
        // merged entry, including its spacing, pointer and keyboard target.
        if (mergedDock && dockQuickSearch && item.key == "quickSearch") continue;
        widths[i] = static_cast<LONG>(std::ceil(extentOf(item)));
        if (!widths[i] && IsStatusBarMetric(item.action)) continue;
        if (item.key == "foregroundAppName")
        {
            appNameIndex = i;
            shortcutWidth = leftWidth;
            if (mergedDock || item.left) leftIndices.push_back(i);
        }
        else if (item.action == StatusBarAction::Calendar) { clockIndex = i; clockWidth = widths[i]; }
        else if (item.action == StatusBarAction::Notifications) { notificationIndex = i; notificationWidth = widths[i]; }
        else if (item.left) { leftIndices.push_back(i); leftWidth += widths[i]; }
        else if (item.icon) { trayIndices.push_back(i); trayWidth += widths[i]; }
        else if (item.widget)
        {
            const std::size_t band = item.widget->position == WidgetBarPosition::StatusTrailing ? 0 : 1;
            widgetRightIndices[band].push_back(i);
            widgetRightWidths[band] += widths[i];
        }
        else
        {
            if (item.key == "tray") trayButton = i;
            if (item.key == "controlCenter")
            { controlWidth = widths[i]; controlRightIndex = rightWidths.size(); }
            rightIndices.push_back(i); rightWidths.push_back(widths[i]);
        }
    }
    const LONG viewportWidth = static_cast<LONG>(w), viewportHeight = static_cast<LONG>(h);
    const RECT showDesktopBounds = showDesktopIndex ? StatusBarShowDesktopTarget(viewportWidth, viewportHeight, scale) : RECT{};
    const LONG trailingInset = showDesktopBounds.right - showDesktopBounds.left;
    const LONG edgePadding = static_cast<LONG>(padding);
    const LONG dockGap = static_cast<LONG>(std::ceil(6.f * scale));
    const LONG minAppNameWidth = static_cast<LONG>(std::ceil(28.f * scale));
    const bool centeredAppName = appNameIndex && !mergedDock && !items[*appNameIndex].left;
    timeNotificationRightAligned |= centeredAppName;
    LONG appNameCenterWidth = 0;
    if (centeredAppName)
    {
        const LONG rightWidth = clockWidth + notificationWidth + controlWidth + std::max(edgePadding, trailingInset);
        const LONG sideWidth = std::max(leftWidth + edgePadding, rightWidth) + edgePadding;
        const LONG available = viewportWidth - 2 * sideWidth;
        if (available >= std::min(widths[*appNameIndex], minAppNameWidth))
            appNameCenterWidth = std::min(widths[*appNameIndex], available);
    }
    // Keep the date itself centered. The symmetric reservation protects
    // its trailing notification button without shifting the date left.
    if (!mergedDock && !timeNotificationRightAligned &&
        clockWidth + 2 * notificationWidth + 2 * (edgePadding + controlWidth) > viewportWidth)
        clockWidth = 0;
    LONG leftLimit = 0, trayMinimum = edgePadding;
    contentLayout.dockCenter = {};
    if (mergedDock || timeNotificationRightAligned)
    {
        const auto layout = LayoutRightStatusBar(viewportWidth, viewportHeight, scale,
            edgePadding, clockWidth, notificationWidth, rightWidths, controlRightIndex, mergedDock, trailingInset,
            appNameCenterWidth, contentLayout.dockContent, contentLayout.mergedCenterWidthScalePercent);
        if (mergedDock) contentLayout.dockCenter = layout.center;
        if (clockIndex) items[*clockIndex].bounds = layout.clock;
        if (notificationIndex) items[*notificationIndex].bounds = layout.notifications;
        for (std::size_t i = 0; i < rightIndices.size(); ++i)
            items[rightIndices[i]].bounds = layout.right[i];
        if (mergedDock) leftLimit = layout.center.left - dockGap;
        else
        {
            leftLimit = viewportWidth - edgePadding;
            const auto reserve = [&](RECT bounds) {
                if (!IsRectEmpty(&bounds)) leftLimit = std::min(leftLimit, bounds.left - edgePadding);
            };
            reserve(layout.clock); reserve(layout.notifications);
            for (const auto& bounds : layout.right) reserve(bounds);
            if (centeredAppName && !IsRectEmpty(&layout.center))
            {
                items[*appNameIndex].bounds = layout.center;
                reserve(layout.center);
                trayMinimum = layout.center.right + edgePadding;
            }
        }
        if (mergedDock) trayMinimum = layout.center.right + dockGap;
    }
    else
    {
        const LONG centerWidth = clockWidth ? clockWidth + 2 * notificationWidth : notificationWidth;
        const auto bounds = StatusBarHorizontalLayout(viewportWidth, viewportHeight,
            edgePadding, std::span<const LONG>{}, centerWidth, rightWidths, trailingInset);
        RECT dateAndNotification = bounds[0];
        if (!IsRectEmpty(&dateAndNotification))
        {
            if (clockWidth && clockIndex)
            {
                const LONG dateLeft = dateAndNotification.left + notificationWidth;
                items[*clockIndex].bounds = {dateLeft, 0, dateLeft + clockWidth, viewportHeight};
                dateAndNotification.left = dateLeft + clockWidth;
            }
            if (notificationIndex) items[*notificationIndex].bounds = dateAndNotification;
        }
        leftLimit = IsRectEmpty(&bounds[0]) ? viewportWidth - edgePadding :
            (clockWidth && clockIndex ? items[*clockIndex].bounds.left : bounds[0].left) - edgePadding;
        trayMinimum = IsRectEmpty(&bounds[0]) ? edgePadding : bounds[0].right + edgePadding;
        for (std::size_t i = 0; i < rightIndices.size(); ++i)
        {
            items[rightIndices[i]].bounds = bounds[i + 1];
            if (!IsRectEmpty(&bounds[i + 1])) leftLimit = std::min(leftLimit, bounds[i + 1].left - edgePadding);
        }
    }
    if (!mergedDock && timeNotificationRightAligned && !appNameCenterWidth && trayWidth > 0)
        leftLimit -= std::min(trayWidth, static_cast<LONG>(std::ceil(56 * scale))) + edgePadding;
    if (!mergedDock && !appNameCenterWidth &&
        (timeNotificationRightAligned || (!clockWidth && !notificationWidth)) && widgetRightWidths[0] > 0)
        leftLimit -= std::min(widgetRightWidths[0], static_cast<LONG>(std::ceil(28.f * scale))) + edgePadding;
    if (appNameIndex && !centeredAppName)
    {
        auto& nameWidth = widths[*appNameIndex];
        const LONG minimum = std::min(nameWidth, minAppNameWidth);
        LONG available = leftLimit - leftWidth - edgePadding;
        // Leave a readable minimum for the name when the leading row needs to scroll.
        if (available < minimum) available = leftLimit - shortcutWidth - edgePadding;
        nameWidth = available >= minimum ? std::min(nameWidth, available) : minimum;
    }
    LONG leftContentWidth = 0;
    for (const auto i : leftIndices) leftContentWidth += widths[i];
    const RECT leftViewport{edgePadding, 0,
        edgePadding + std::clamp(leftLimit - edgePadding, 0L, leftContentWidth), viewportHeight};
    const auto arrangeScroll = [&](StatusBarHorizontalScroll& scroll, RECT viewport, LONG contentWidth,
        const std::vector<std::size_t>& indices) {
        std::vector<ScrollAnchor<std::string>::Item> anchors;
        if (!contentLayout.previewingOrder && !IsRectEmpty(&viewport) && contentWidth > viewport.right - viewport.left)
        {
            anchors.reserve(indices.size());
            int start = 0;
            for (const auto i : indices)
            {
                const int end = start + static_cast<int>(widths[i]);
                if (end > start)
                    anchors.push_back({items[i].icon ? items[i].icon->key : items[i].key, start, end});
                start = end;
            }
        }
        scroll.Arrange(viewport, contentWidth, std::move(anchors), !contentLayout.previewingOrder);
    };
    arrangeScroll(contentLayout.left, leftViewport, leftContentWidth, leftIndices);
    LONG leftCursor = leftViewport.left - contentLayout.left.offset;
    for (const auto i : leftIndices)
    {
        auto& item = items[i];
        if (!IsRectEmpty(&leftViewport))
        {
            item.contentBounds = {leftCursor, 0, leftCursor + widths[i], viewportHeight};
            if (mergedDock && (!item.widget || !item.readings.empty() || isWidgetIcon(item)))
                item.contentBounds = StatusBarCompactTarget(item.contentBounds, scale, StatusBarMetricUsesTwoLines(item, h, scale));
            IntersectRect(&item.bounds, &item.contentBounds, &leftViewport);
        }
        leftCursor += widths[i];
    }
    // When there is no central barrier, reserve the visible left viewport
    // before allowing the pinned tray to borrow the remaining space.
    if (!mergedDock && (timeNotificationRightAligned || (!clockWidth && !notificationWidth)))
        trayMinimum = std::max(trayMinimum, leftViewport.right + edgePadding);
    LONG trayEnd = viewportWidth - edgePadding;
    for (const auto i : rightIndices)
        if (!IsRectEmpty(&items[i].bounds)) trayEnd = std::min(trayEnd, items[i].bounds.left);
    if (mergedDock || timeNotificationRightAligned)
    {
        if (clockIndex && !IsRectEmpty(&items[*clockIndex].bounds)) trayEnd = std::min(trayEnd, items[*clockIndex].bounds.left);
        if (notificationIndex && !IsRectEmpty(&items[*notificationIndex].bounds)) trayEnd = std::min(trayEnd, items[*notificationIndex].bounds.left);
    }
    const auto bands = AllocateStatusBarRightBands(trayEnd - trayMinimum,
        static_cast<LONG>(std::ceil(28.f * scale)), trayWidth, widgetRightWidths[0], widgetRightWidths[1]);
    LONG statusEnd = trayEnd;
    if (trayButton && !IsRectEmpty(&items[*trayButton].bounds))
    {
        auto& button = items[*trayButton].bounds;
        statusEnd = button.right;
        if (bands.status) OffsetRect(&button, -bands.status, 0);
    }
    trayEnd -= bands.status;
    RECT trayViewport{trayEnd - bands.tray, 0, trayEnd, viewportHeight};
    if (mergedDock) trayViewport = StatusBarCompactTarget(trayViewport, scale, false);
    arrangeScroll(contentLayout.tray, trayViewport, trayWidth, trayIndices);
    LONG trayCursor = trayViewport.left - contentLayout.tray.offset;
    for (const auto i : trayIndices)
    {
        auto& item = items[i];
        if (!IsRectEmpty(&trayViewport))
        {
            item.contentBounds = {trayCursor, trayViewport.top, trayCursor + widths[i], trayViewport.bottom};
            IntersectRect(&item.bounds, &item.contentBounds, &trayViewport);
        }
        trayCursor += widths[i];
    }
    const auto arrangeWidgets = [&](std::size_t band, RECT viewport, StatusBarHorizontalScroll& scrolling) {
        arrangeScroll(scrolling, viewport, widgetRightWidths[band], widgetRightIndices[band]);
        LONG cursor = viewport.left - scrolling.offset;
        for (const auto i : widgetRightIndices[band])
        {
            auto& item = items[i];
            item.contentBounds = {cursor, 0, cursor + widths[i], viewportHeight};
            if (mergedDock && (isWidgetIcon(item) || !item.readings.empty()))
                item.contentBounds = StatusBarCompactTarget(item.contentBounds, scale, StatusBarMetricUsesTwoLines(item, h, scale));
            IntersectRect(&item.bounds, &item.contentBounds, &viewport);
            cursor += widths[i];
        }
    };
    arrangeWidgets(0, {statusEnd - bands.status, 0, statusEnd, viewportHeight}, contentLayout.statusRight);
    arrangeWidgets(1, {trayViewport.left - bands.dock, 0, trayViewport.left, viewportHeight}, contentLayout.dockRight);
    if (mergedDock)
        for (auto& item : items)
            if (!item.widget)
                item.bounds = StatusBarCompactTarget(item.bounds, scale,
                    (item.key == "clock" && twoLineClock) || StatusBarMetricUsesTwoLines(item, h, scale));
    // Keep the edge target full-height, including a tall merged Dock strip.
    if (showDesktopIndex) items[*showDesktopIndex].bounds = showDesktopBounds;
    return S_OK;
}
std::vector<RECT> StatusBarGameModeMaskBounds(std::span<const StatusBarItem> items, bool mergedDock)
{
    if (std::ranges::none_of(items, &StatusBarItem::gameModeMasked)) return {};
    std::vector<const StatusBarItem*> positioned;
    positioned.reserve(items.size());
    for (const auto& item : items)
        if (!IsRectEmpty(&item.bounds)) positioned.push_back(&item);
    std::ranges::sort(positioned, {}, [](const auto* item) { return item->bounds.left; });

    std::vector<RECT> masks;
    const StatusBarItem* previous = nullptr;
    const auto isDockWidget = [](const auto& item) {
        return item.widget && IsDockWidgetPosition(item.widget->position);
    };
    for (const auto* item : positioned)
    {
        if (item->gameModeMasked)
        {
            const bool continuesMask = previous && previous->gameModeMasked && previous->left == item->left;
            if (continuesMask && ((mergedDock && item->left) ||
                (isDockWidget(*previous) == isDockWidget(*item) &&
                    item->bounds.left - masks.back().right <= item->bounds.bottom - item->bounds.top)))
                UnionRect(&masks.back(), &masks.back(), &item->bounds);
            else
                masks.push_back(item->bounds);
        }
        previous = item;
    }
    return masks;
}

HRESULT DrawStatusBarContent(ID2D1DeviceContext* context, IDWriteFactory* text, std::vector<StatusBarItem>& items,
    UINT w, UINT h, float scale, const PersonalizationSettings& a, const StatusBarPalette& palette,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused, bool mergedDock,
    bool timeNotificationRightAligned, StatusBarContentLayout* contentLayout, bool dockQuickSearch, const RECT* updateBounds,
    StatusBarDrawResources* resources, bool keepPreparedText, bool* frameReusable, std::string_view placementKey)
{
    if (!context || !text || !w || !h || !std::isfinite(scale) || scale <= 0) return E_INVALIDARG;
    if (updateBounds && !contentLayout) return E_INVALIDARG;
    if (resources)
    {
        const auto prepared = resources->Prepare(context, text, scale, items, keepPreparedText);
        if (FAILED(prepared)) return prepared;
    }
    const bool hc = palette.highContrast;
    ComPtr<ID2D1SolidColorBrush> brush;
    context->CreateSolidColorBrush(hc ? palette.foreground :
        D2D1::ColorF(a.contentTheme == 1 ? 0x202020 : 0xf4f4f4), &brush);
    if (!brush) return E_FAIL;
    ComPtr<IDWriteTextFormat> format, iconFormat, batteryFormat;
    ComPtr<IDWriteFontFace> iconFace;
    if (resources)
    {
        format = resources->format; iconFormat = resources->iconFormat;
        batteryFormat = resources->batteryFormat; iconFace = resources->iconFace;
    }
    else
    {
        snowdesktop::app_fonts::CreateTextFormat(text, L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.f * scale, L"", &format);
        iconFormat.Attach(CreateFluentTextFormat(text, 18.f * scale));
        batteryFormat.Attach(CreateFluentTextFormat(text, 20.f * scale));
        if (!format || !iconFormat || !batteryFormat) return E_FAIL;
        ComPtr<IDWriteFontCollection> iconFonts;
        UINT32 familyIndex = 0; BOOL familyExists = FALSE;
        if (SUCCEEDED(iconFormat->GetFontCollection(&iconFonts)) && iconFonts &&
            SUCCEEDED(iconFonts->FindFamilyName(L"FluentSystemIcons-Regular", &familyIndex, &familyExists)) && familyExists)
        {
            ComPtr<IDWriteFontFamily> family; ComPtr<IDWriteFont> font;
            if (SUCCEEDED(iconFonts->GetFontFamily(familyIndex, &family)) &&
                SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    DWRITE_FONT_STYLE_NORMAL, &font))) font->CreateFontFace(&iconFace);
        }
    }
    const auto drawGlyph = [&](std::wstring_view glyph, IDWriteTextFormat* glyphFormat, D2D1_RECT_F bounds,
        std::wstring_view reference = {}) {
        if (!DrawCenteredBarGlyph(context, iconFace.Get(), glyph, glyphFormat->GetFontSize(), bounds, brush.Get(), reference, frameReusable))
        {
            DrawBarText(context, text, glyphFormat, glyph, bounds, brush.Get(), false, DWRITE_TEXT_ALIGNMENT_CENTER, frameReusable);
        }
    };
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    const auto readoutDigitAdvance = resources ? resources->readoutDigitAdvance : MeasureReadoutDigitAdvance(text, format.Get());
    if (format && brush)
    {
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        StatusBarContentLayout localLayout;
        auto& layout = contentLayout ? *contentLayout : localLayout;
        if (!updateBounds)
        {
            const auto arranged = ArrangeStatusBarContent(text, format.Get(), readoutDigitAdvance, items, w, h, scale,
                mergedDock, timeNotificationRightAligned, layout, dockQuickSearch, frameReusable);
            if (FAILED(arranged)) return arranged;
        }
        const RECT trayViewport = layout.tray.viewport;
        ComPtr<ID2D1SolidColorBrush> hoverBrush;
        context->CreateSolidColorBrush(hc ? palette.highlight :
            D2D1::ColorF(a.contentTheme == 1 ? 0x000000 : 0xffffff, .08f), &hoverBrush);
        if (!hoverBrush && frameReusable) *frameReusable = false;
        // Scroll masks affect the section's content inside the same scene,
        // leaving the continuous glass and background untouched.
        const auto createScrollMask = [&](const StatusBarHorizontalScroll& scrolling, bool rightSide,
            ComPtr<ID2D1LinearGradientBrush>& mask) -> HRESULT {
            const LONG visibleWidth = scrolling.viewport.right - scrolling.viewport.left;
            if (hc || visibleWidth <= 0 || !scrolling.Maximum()) return S_OK;
            const float outerFade = std::min(12.f * scale, visibleWidth * .25f);
            const float innerFade = mergedDock ? std::min(8.f * scale, outerFade) : outerFade;
            const float leading = std::min(rightSide ? innerFade : outerFade, static_cast<float>(scrolling.offset));
            const float trailing = std::min(rightSide ? outerFade : innerFade, static_cast<float>(scrolling.Maximum() - scrolling.offset));
            const D2D1_GRADIENT_STOP stops[]{
                {0, D2D1::ColorF(1, 1, 1, leading > 0 ? 0.f : 1.f)},
                {leading / visibleWidth, D2D1::ColorF(1, 1, 1, 1)},
                {1 - trailing / visibleWidth, D2D1::ColorF(1, 1, 1, 1)},
                {1, D2D1::ColorF(1, 1, 1, trailing > 0 ? 0.f : 1.f)}};
            ComPtr<ID2D1GradientStopCollection> collection;
            const auto hr = context->CreateGradientStopCollection(stops, 4, D2D1_GAMMA_1_0,
                D2D1_EXTEND_MODE_CLAMP, &collection);
            if (FAILED(hr)) return hr;
            return context->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                D2D1::Point2F(static_cast<float>(scrolling.viewport.left), 0),
                D2D1::Point2F(static_cast<float>(scrolling.viewport.right), 0)), collection.Get(), &mask);
        };
        ComPtr<ID2D1LinearGradientBrush> trayMask, leftMask, statusRightMask, dockRightMask;
        auto maskResult = createScrollMask(layout.tray, true, trayMask);
        if (SUCCEEDED(maskResult)) maskResult = createScrollMask(layout.left, false, leftMask);
        if (SUCCEEDED(maskResult)) maskResult = createScrollMask(layout.statusRight, true, statusRightMask);
        if (SUCCEEDED(maskResult)) maskResult = createScrollMask(layout.dockRight, true, dockRightMask);
        if (FAILED(maskResult)) return maskResult;
        const StatusBarHorizontalScroll* activeScroll = nullptr;
        for (auto& item : items)
        {
            const auto* itemScroll = item.icon ? &layout.tray :
                !IsRectEmpty(&item.contentBounds) ? &layout.left : nullptr;
            if (item.widget && !item.left)
                itemScroll = item.widget->position == WidgetBarPosition::StatusTrailing ? &layout.statusRight : &layout.dockRight;
            if (activeScroll && activeScroll != itemScroll) { context->PopLayer(); activeScroll = nullptr; }
            // No glyph, separator, hover fill or focus outline for this target.
            if (item.action == StatusBarAction::ShowDesktop || IsRectEmpty(&item.bounds) ||
                item.gameModeMasked || (item.widget && item.widget->id.empty()) ||
                (!placementKey.empty() && item.key == placementKey))
            {

                continue;
            }
            RECT intersection{};
            if (updateBounds)
            {
                const auto painted = StatusBarItemPaintBounds(item, scale, trayViewport);
                if (!IntersectRect(&intersection, &painted, updateBounds)) continue;
            }
            if (itemScroll && !activeScroll && (item.icon || itemScroll->Maximum()))
            {
                const auto viewport = itemScroll->viewport;
                const auto clip = D2D1::RectF(static_cast<float>(viewport.left), static_cast<float>(viewport.top),
                    static_cast<float>(viewport.right), static_cast<float>(viewport.bottom));
                auto* mask = itemScroll == &layout.tray ? trayMask.Get() :
                    itemScroll == &layout.statusRight ? statusRightMask.Get() :
                    itemScroll == &layout.dockRight ? dockRightMask.Get() : leftMask.Get();
                context->PushLayer(D2D1::LayerParameters1(clip, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::Matrix3x2F::Identity(), 1.f, mask), nullptr);
                activeScroll = itemScroll;
            }
            const auto bounds = itemScroll ? item.contentBounds : item.bounds;
            const auto rect = D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
                static_cast<float>(bounds.right), static_cast<float>(bounds.bottom));
            const auto inset = D2D1::RoundedRect(D2D1::RectF(rect.left + 2 * scale, rect.top + 3 * scale,
                rect.right - 2 * scale, rect.bottom - 3 * scale), 4 * scale, 4 * scale);
            const bool hover = item.action != StatusBarAction::None && hovered &&
                *hovered == static_cast<std::size_t>(&item - items.data());
            if (hover && hoverBrush) context->FillRoundedRectangle(inset, hoverBrush.Get());
            brush->SetColor(hc && hover ? palette.highlightText : hc ? palette.foreground :
                D2D1::ColorF(a.contentTheme == 1 ? 0x202020 : 0xf4f4f4));
            if (item.widget && item.widget->render)
                item.widget->render(context, bounds);
            else if (item.icon || item.inputIcon)
            {
                bool bitmapDrawn = false;
                const auto width = item.icon ? item.icon->width : item.inputIcon->width;
                const auto height = item.icon ? item.icon->height : item.inputIcon->height;
                const auto& pixels = item.icon ? item.icon->Pixels() : item.inputIcon->pixels;
                const auto drawBitmap = [&](ID2D1Bitmap* image, const RECT& ink) {
                    const bool trayIcon = !item.inputIcon;
                    const float side = trayIcon ? tray_icon_sampling::SidePixels(scale) : 14.f * scale;
                    const float ratio = side / static_cast<float>(std::max(width, height));
                    const auto snap = [trayIcon](float value) { return trayIcon ? std::round(value) : value; };
                    const float drawWidth = snap(static_cast<float>(width) * ratio);
                    const float drawHeight = snap(static_cast<float>(height) * ratio);
                    const float sx = trayIcon ? drawWidth / static_cast<float>(width) : ratio;
                    const float sy = trayIcon ? drawHeight / static_cast<float>(height) : ratio;
                    const float x = snap((rect.left + rect.right - static_cast<float>(ink.left + ink.right) * sx) / 2);
                    const float y = snap((rect.top + rect.bottom - static_cast<float>(ink.top + ink.bottom) * sy) / 2);
                    const auto destination = D2D1::RectF(x, y, x + drawWidth, y + drawHeight);
                    const auto mode = trayIcon ? tray_icon_sampling::Mode(width, height, drawWidth, drawHeight)
                                               : D2D1_INTERPOLATION_MODE_LINEAR;
                    context->DrawBitmap(image, &destination, 1.f, mode, nullptr, nullptr);
                };
                if (resources)
                {
                    const auto cached = resources->BitmapFor(context, item);
                    if (cached.image)
                    {
                        bitmapDrawn = true;
                        drawBitmap(cached.image.Get(), cached.ink);
                    }
                }
                else
                {
                    ComPtr<ID2D1Bitmap> bitmap;
                    if (width > 0 && height > 0 && width <= 64 && height <= 64 && pixels.size() == static_cast<std::size_t>(width) * height && SUCCEEDED(context->CreateBitmap(D2D1::SizeU(width, height),
                            pixels.data(), width * 4,
                            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bitmap)))
                    {
                        bitmapDrawn = true;
                        LONG inkLeft = static_cast<LONG>(width), inkTop = static_cast<LONG>(height), inkRight = 0, inkBottom = 0;
                        for (DWORD y = 0; y < height; ++y)
                            for (DWORD x = 0; x < width; ++x)
                                if ((pixels[static_cast<std::size_t>(y) * width + x] >> 24) >= 16)
                                {
                                    inkLeft = std::min(inkLeft, static_cast<LONG>(x)); inkTop = std::min(inkTop, static_cast<LONG>(y));
                                    inkRight = std::max(inkRight, static_cast<LONG>(x + 1)); inkBottom = std::max(inkBottom, static_cast<LONG>(y + 1));
                                }
                        if (inkRight <= inkLeft || inkBottom <= inkTop)
                        { inkLeft = inkTop = 0; inkRight = static_cast<LONG>(width); inkBottom = static_cast<LONG>(height); }
                        drawBitmap(bitmap.Get(), {inkLeft, inkTop, inkRight, inkBottom});
                    }
                }

                if (!bitmapDrawn && frameReusable) *frameReusable = false;
            }
            else
            {
                auto textRect = rect;
                if (item.key == "controlCenter" && item.glyph.empty() && iconFormat)
                {
                    for (std::size_t part = 0; part < item.controlGlyphs.size(); ++part)
                    {
                        if (item.controlGlyphs[part].empty()) continue;
                        const float left = rect.left + 28.f * static_cast<float>(part) * scale;
                        const auto color = brush->GetColor();
                        if (part == 2 && !hc)
                        {
                            if (item.batteryPluggedIn || item.batteryTone == StatusBarBatteryTone::Charging || item.batteryTone == StatusBarBatteryTone::FullyCharged)
                                brush->SetColor(D2D1::ColorF(a.contentTheme == 1 ? 0x107c10 : 0x6ccb5f));
                            else if (item.batteryTone == StatusBarBatteryTone::Low)
                                brush->SetColor(D2D1::ColorF(a.contentTheme == 1 ? 0xc42b1c : 0xff8585));
                            else if (item.batteryTone == StatusBarBatteryTone::Saver)
                                brush->SetColor(D2D1::ColorF(a.contentTheme == 1 ? 0x9d5d00 : 0xffcf66));
                        }
                        if (part == 2 && item.batteryLevel >= 0)
                        {
                            // Keep the neutral outline legible on both themes;
                            // charging/full/low colors belong to the fill only.
                            const float top = (rect.top + rect.bottom - 20 * scale) / 2;
                            DrawStatusBarBattery(context, brush.Get(),
                                D2D1::RectF(left + 4 * scale, top, left + 24 * scale, top + 20 * scale),
                                item.batteryLevel * 10., item.batteryTone == StatusBarBatteryTone::Charging, item.batteryPluggedIn,
                                color, brush->GetColor());
                        }
                        else
                        {
                            const auto& glyph = item.controlGlyphs[part];
                            drawGlyph(glyph, part == 2 ? batteryFormat.Get() : iconFormat.Get(),
                                D2D1::RectF(left, rect.top, left + 28 * scale, rect.bottom),
                                part == 1 ? std::wstring_view(status_bar_glyphs::kSpeaker) : std::wstring_view{});
                        }
                        brush->SetColor(color);
                    }
                    if (!item.batteryPercentageText.empty())
                        DrawBarText(context, text, format.Get(), item.batteryPercentageText,
                            D2D1::RectF(rect.left + 84.f * scale, rect.top, rect.right - 4.f * scale, rect.bottom),
                            brush.Get(), true, DWRITE_TEXT_ALIGNMENT_CENTER, frameReusable);
                }
                else if (!item.glyph.empty() && iconFormat)
                {
                    auto iconRect = rect;
                    if (!item.text.empty()) { iconRect.right = iconRect.left + 28.f * scale; textRect.left += 22.f * scale; }
                    D2D1_MATRIX_3X2_F originalTransform{};
                    if (item.flipGlyph)
                    {
                        context->GetTransform(&originalTransform);
                        context->SetTransform(D2D1::Matrix3x2F::Rotation(180.f,
                            D2D1::Point2F((iconRect.left + iconRect.right) / 2,
                                (iconRect.top + iconRect.bottom) / 2)) * originalTransform);
                    }
                    const float iconSize = iconFormat->GetFontSize();
                    const float iconLeft = (iconRect.left + iconRect.right - iconSize) / 2;
                    const float iconTop = (iconRect.top + iconRect.bottom - iconSize) / 2;
                    const bool bellDrawn = item.action == StatusBarAction::Notifications &&
                        item.glyph == status_bar_glyphs::kNotificationsPending &&
                        DrawNotificationBell(context, brush.Get(),
                            D2D1::RectF(iconLeft, iconTop, iconLeft + iconSize, iconTop + iconSize));
                    if (!bellDrawn)
                    {
                        if (item.action == StatusBarAction::Notifications &&
                            item.glyph == status_bar_glyphs::kNotificationsPending && frameReusable) *frameReusable = false;
                        drawGlyph(item.glyph, iconFormat.Get(), iconRect);
                    }
                    if (item.flipGlyph) context->SetTransform(originalTransform);
                }
                if (!item.text.empty())
                {
                    const bool mergedClock = mergedDock && item.key == "clock";
                    const bool appName = item.key == "foregroundAppName";
                    if (mergedClock || appName || ((item.left || !item.readings.empty()) && item.glyph.empty()))
                    {
                        textRect.left += kTextInset * scale;
                        textRect.right -= kTextInset * scale;
                    }
                    if (!item.readings.empty())
                        DrawMetric(context, text, format.Get(), brush.Get(), readoutDigitAdvance,
                            item, textRect, h, scale, frameReusable);
                    else
                        DrawBarText(context, text, format.Get(), StatusBarDisplayText(item, h, scale, mergedDock),
                            textRect, brush.Get(), appName || item.key == "clock",
                            mergedClock ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER,
                            frameReusable, appName);
                }
            }
            if (keyboardFocusVisible && &item == &items[std::min(focused, items.size() - 1)])
                context->DrawRoundedRectangle(inset, brush.Get(), 1.f);
        }
        if (activeScroll) context->PopLayer();
        for (const auto& mask : StatusBarGameModeMaskBounds(items, mergedDock))
        {
            RECT dirty{};
            if (!updateBounds || IntersectRect(&dirty, &mask, updateBounds))
                DrawGameModeBarMask(context, text, mask, 0.f, scale, a.contentTheme == 1, hc);
        }
    }
    return S_OK;
}
std::array<RECT, 2> StatusBarHoverDamage(const std::vector<StatusBarItem>& items,
    std::optional<std::size_t> before, std::optional<std::size_t> after, UINT width, UINT height)
{
    std::array<RECT, 2> damage{};
    if (before == after) return damage;
    const RECT client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    const auto bounds = [&](std::optional<std::size_t> index) {
        RECT result{};
        if (index && *index < items.size() && items[*index].action != StatusBarAction::None &&
            items[*index].action != StatusBarAction::ShowDesktop)
            IntersectRect(&result, &items[*index].bounds, &client);
        return result;
    };
    damage = {bounds(before), bounds(after)};
    RECT intersection{};
    if (IntersectRect(&intersection, &damage[0], &damage[1]))
    { UnionRect(&damage[0], &damage[0], &damage[1]); damage[1] = {}; }
    return damage;
}
bool UpdateStatusBarTrayScrollLayout(std::vector<StatusBarItem>& items, LONG previousOffset,
    const StatusBarTrayScroll& scroll, bool frameReusable)
{
    if (!frameReusable || IsRectEmpty(&scroll.viewport) || previousOffset < 0 || previousOffset > scroll.Maximum() ||
        scroll.offset < 0 || scroll.offset > scroll.Maximum()) return false;
    LONG cursor = scroll.viewport.left - previousOffset;
    LONG contentWidth = 0;
    bool any = false;
    // Validate the entire retained tray before mutating any geometry. A stale
    // structure or viewport always returns to complete layout/initialization.
    for (const auto& item : items) if (item.icon)
    {
        const auto& bounds = item.contentBounds;
        if (bounds.left != cursor || bounds.top != scroll.viewport.top || bounds.bottom != scroll.viewport.bottom ||
            bounds.right <= bounds.left) return false;
        RECT visible{}; IntersectRect(&visible, &bounds, &scroll.viewport);
        if (!EqualRect(&visible, &item.bounds)) return false;
        const LONG extent = bounds.right - bounds.left;
        cursor += extent; contentWidth += extent; any = true;
    }
    if (!any || contentWidth != scroll.contentWidth) return false;
    for (auto& item : items) if (item.icon)
    {
        OffsetRect(&item.contentBounds, previousOffset - scroll.offset, 0);
        IntersectRect(&item.bounds, &item.contentBounds, &scroll.viewport);
    }
    return true;
}

RECT StatusBarTrayScrollDamage(const std::vector<StatusBarItem>& items,
    std::optional<std::size_t> previousHover, RECT viewport,
    const std::optional<RECT>& before, const std::optional<RECT>& after, UINT width, UINT height)
{
    RECT damage = viewport;
    const auto hoverDamage = StatusBarHoverDamage(items, previousHover, {}, width, height);
    for (const RECT& region : hoverDamage) if (!IsRectEmpty(&region)) UnionRect(&damage, &damage, &region);
    for (const auto& indicator : {before, after}) if (indicator && !IsRectEmpty(&*indicator))
    {
        RECT expanded = *indicator;
        InflateRect(&expanded, 2, 2); // Existing 2px outline and antialias fringe.
        UnionRect(&damage, &damage, &expanded);
    }
    const RECT client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    IntersectRect(&damage, &damage, &client);
    return damage;
}

void DrawStatusBarDropIndicator(ID2D1DeviceContext* context, const std::optional<RECT>& indicator,
    const PersonalizationSettings& appearance, const StatusBarPalette& palette, UINT dpi,
    StatusBarDropIndicatorStyle indicatorStyle)
{
    if (!context || !indicator) return;
    if (indicatorStyle == StatusBarDropIndicatorStyle::WidgetStack && !palette.highContrast)
    {
        DrawBarWidgetStackPlacementFrame(context, *indicator, dpi);
        return;
    }
    if (indicatorStyle != StatusBarDropIndicatorStyle::Tray)
    {
        const bool wholeStack = indicatorStyle == StatusBarDropIndicatorStyle::WholeStack;
        const bool filled = wholeStack || indicatorStyle == StatusBarDropIndicatorStyle::Widget ||
            indicatorStyle == StatusBarDropIndicatorStyle::WidgetStack;
        DrawBarWidgetPlacementFrame(context, *indicator, dpi,
            palette.highContrast ? palette.highlight : wholeStack ? kBarWholeStackStroke : kBarWidgetPlacementStroke,
            filled ? kBarWidgetPlacementFillOpacity : 0.f);
        return;
    }
    ComPtr<ID2D1SolidColorBrush> brush;
    if (SUCCEEDED(context->CreateSolidColorBrush(palette.highContrast ? palette.highlight :
        D2D1::ColorF(appearance.contentTheme == 1 ? 0x202020 : 0xf4f4f4), &brush)))
    {
        const auto& bounds = *indicator;
        const auto rect = D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
            static_cast<float>(bounds.right), static_cast<float>(bounds.bottom));
        if (bounds.right - bounds.left <= MulDiv(3, static_cast<int>(dpi), 96)) context->FillRectangle(rect, brush.Get());
        else context->DrawRoundedRectangle(D2D1::RoundedRect(rect, 4.f, 4.f), brush.Get(), 2.f);
    }
}

HRESULT DrawStatusBarContentRegion(ID2D1DeviceContext* context, POINT offset, IDWriteFactory* text,
    std::vector<StatusBarItem>& items, const RECT& region, UINT width, UINT height, float scale,
    const PersonalizationSettings& appearance, const StatusBarPalette& palette,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused,
    bool mergedDock, StatusBarContentLayout& contentLayout, const std::optional<RECT>& indicator, UINT dpi,
    StatusBarDrawResources* resources, bool* frameReusable, bool keepPreparedText,
    StatusBarDropIndicatorStyle indicatorStyle, std::string_view placementKey)
{
    context->SetDpi(96, 96);
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(offset.x - region.left), static_cast<float>(offset.y - region.top)));
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    context->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(region.left), static_cast<float>(region.top),
        static_cast<float>(region.right), static_cast<float>(region.bottom)), D2D1_ANTIALIAS_MODE_ALIASED);
    context->Clear(D2D1::ColorF(0, 0.f));
    const auto result = DrawStatusBarContent(context, text, items, width, height, scale,
        appearance, palette, hovered, keyboardFocusVisible, focused, mergedDock, false, &contentLayout, true,
        &region, resources, keepPreparedText, frameReusable, placementKey);
    DrawStatusBarDropIndicator(context, indicator, appearance, palette, dpi, indicatorStyle);
    context->PopAxisAlignedClip();
    return result;
}

HRESULT DrawStatusBarContentUpdate(IDCompositionSurface* surface, IDWriteFactory* text,
    std::vector<StatusBarItem>& items, RECT region, UINT width, UINT height, float scale,
    const PersonalizationSettings& appearance, const StatusBarPalette& palette,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused,
    bool mergedDock, StatusBarContentLayout& contentLayout, const std::optional<RECT>& indicator, UINT dpi,
    StatusBarDrawResources* resources, bool* frameReusable, bool keepPreparedText)
{
    if (!surface) return E_INVALIDARG;
    if (IsRectEmpty(&region)) return S_OK;
    POINT offset{}; ComPtr<ID2D1DeviceContext> context;
    const auto begin = surface->BeginDraw(&region, IID_PPV_ARGS(&context), &offset);
    performance::Value("shared.status_bar", SUCCEEDED(begin)
        ? "surface.begin.success" : "surface.begin.failure", {}, 1);
    if (FAILED(begin)) return begin;
    const auto result = DrawStatusBarContentRegion(context.Get(), offset, text, items, region, width, height,
        scale, appearance, palette, hovered, keyboardFocusVisible, focused, mergedDock, contentLayout,
        indicator, dpi, resources, frameReusable, keepPreparedText);
    context.Reset();
    const auto ended = surface->EndDraw();
    performance::Value("shared.status_bar", SUCCEEDED(ended)
        ? "surface.end.success" : "surface.end.failure", {}, 1);
    return FAILED(result) ? result : ended;
}

HRESULT DrawStatusBarContentUpdates(IDCompositionSurface* surface, IDWriteFactory* text,
    std::vector<StatusBarItem>& items, std::span<const RECT> damage, UINT width, UINT height, float scale,
    const PersonalizationSettings& appearance, const StatusBarPalette& palette,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused,
    bool mergedDock, StatusBarContentLayout& contentLayout, const std::optional<RECT>& indicator, UINT dpi,
    StatusBarDrawResources* resources, bool* frameReusable)
{
    if (!surface) return E_INVALIDARG;
    for (const auto& region : damage)
    {
        const auto result = DrawStatusBarContentUpdate(surface, text, items, region, width, height, scale,
            appearance, palette, hovered, keyboardFocusVisible, focused, mergedDock, contentLayout,
            indicator, dpi, resources, frameReusable, true);
        if (FAILED(result)) return result;
    }
    return S_OK;
}
HRESULT DrawStatusBarHoverUpdate(IDCompositionSurface* surface, IDWriteFactory* text,
    std::vector<StatusBarItem>& items, const std::array<RECT, 2>& damage,
    UINT width, UINT height, float scale, const PersonalizationSettings& appearance,
    const StatusBarPalette& palette, std::optional<std::size_t> hovered,
    bool keyboardFocusVisible, std::size_t focused, bool mergedDock, StatusBarContentLayout& contentLayout,
    StatusBarDrawResources* resources, bool* frameReusable)
{
    if (!surface) return E_INVALIDARG;
    for (const RECT& region : damage)
    {
        const auto result = DrawStatusBarContentUpdate(surface, text, items, region, width, height, scale,
            appearance, palette, hovered, keyboardFocusVisible, focused, mergedDock, contentLayout, {}, 96, resources, frameReusable);
        if (FAILED(result)) return result;
    }
    return S_OK;
}
PersonalizationSettings StatusBarFillAppearance(const PersonalizationSettings& appearance)
{
    auto fill = appearance;
    fill.widgetBorderWidth = 0; fill.widgetBorderAlpha = 0;
    // The desktop-facing edge is drawn once below. A four-sided highlight
    // would reintroduce the border that status bars intentionally omit.
    fill.widgetEdgeHighlightEnabled = false;
    return fill;
}
namespace
{
void DrawStatusBarGlassEdgeTint(ID2D1DeviceContext* context, RECT frame,
    const PersonalizationSettings& appearance, float scale, widget_preview::HighlightEdge edge,
    const std::vector<RECT>& segments)
{
    if (segments.empty() || appearance.panelGradient.enabled || appearance.glassBlurRadius <= 0.f) return;

    // Fade in the existing dark tint where the neighboring window contributes
    // most strongly. Bright tints would add to the light band.
    const float tintLuminance = 0.2126f * appearance.widgetBgR + 0.7152f * appearance.widgetBgG +
        0.0722f * appearance.widgetBgB;
    const float opacity = std::min(appearance.widgetAlpha, 0.24f) *
        (1.f - std::clamp(tintLuminance, 0.f, 1.f));
    if (opacity <= 0.001f) return;

    const D2D1_RECT_F bounds = ToD2DRect(frame);
    using widget_preview::HighlightEdge;
    const bool vertical = edge == HighlightEdge::Left || edge == HighlightEdge::Right;
    const float thickness = vertical ? bounds.right - bounds.left : bounds.bottom - bounds.top;
    const float depth = std::min(14.f * scale, thickness / 2.f);
    if (depth <= 0.f) return;

    D2D1_POINT_2F start{}, end{};
    switch (edge)
    {
    case HighlightEdge::Top: start.y = bounds.top; end.y = bounds.top + depth; break;
    case HighlightEdge::Right: start.x = bounds.right; end.x = bounds.right - depth; break;
    case HighlightEdge::Left: start.x = bounds.left; end.x = bounds.left + depth; break;
    default: start.y = bounds.bottom; end.y = bounds.bottom - depth; break;
    }

    const D2D1_GRADIENT_STOP colors[]{
        {0.f, D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, opacity)},
        {1.f, D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, 0.f)}};
    ComPtr<ID2D1GradientStopCollection> stops;
    if (FAILED(context->CreateGradientStopCollection(colors, 2, &stops))) return;
    ComPtr<ID2D1LinearGradientBrush> tint;
    if (FAILED(context->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(start, end), stops.Get(), &tint))) return;
    for (const auto& segment : segments)
        context->FillRectangle(ToD2DRect(segment), tint.Get());
}
}

void DrawStatusBarEdge(ID2D1DeviceContext* context, RECT frame, const PersonalizationSettings& appearance,
    float scale, DockPosition position, RECT adjacentDock, bool softenGlassEdge, RECT dockLighting)
{
    if (!context || IsRectEmpty(&frame)) return;
    const auto segments = StatusBarEdgeSegments(frame, position, adjacentDock);
    using widget_preview::HighlightEdge;
    const auto edge = position == DockPosition::Bottom ? HighlightEdge::Top :
        position == DockPosition::Left ? HighlightEdge::Right :
        position == DockPosition::Right ? HighlightEdge::Left : HighlightEdge::Bottom;
    if (softenGlassEdge)
        DrawStatusBarGlassEdgeTint(context, frame, appearance, scale, edge, segments);
    if (appearance.widgetEdgeHighlightEnabled && appearance.widgetEdgeHighlightStrength > .0005f)
    {
        RECT lightingBounds{};
        if (StatusBarTouchesDock(frame, position, dockLighting))
            UnionRect(&lightingBounds, &frame, &dockLighting);
        const bool touches = StatusBarTouchesDock(frame, position, adjacentDock);
        const bool vertical = edge == HighlightEdge::Left || edge == HighlightEdge::Right;
        for (auto segment : segments)
        {
            if (touches)
            {
                // The perpendicular rim is drawn inside the adjoining Dock.
                // Carry this rim one physical pixel past the cut to meet it.
                if (vertical && adjacentDock.bottom - adjacentDock.top > 1)
                {
                    if (segment.top > frame.top) --segment.top;
                    if (segment.bottom < frame.bottom) ++segment.bottom;
                }
                if (!vertical && adjacentDock.right - adjacentDock.left > 1)
                {
                    if (segment.left > frame.left) --segment.left;
                    if (segment.right < frame.right) ++segment.right;
                }
            }
            const ScopedIconBackdropClip highlightClip(context, segment);
            context->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(segment.left), static_cast<float>(segment.top),
                static_cast<float>(segment.right), static_cast<float>(segment.bottom)), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            (void)widget_preview::DrawEdgeHighlight(context, frame, 0,
                D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha),
                appearance.widgetEdgeHighlightWidth * scale, appearance.widgetEdgeHighlightStrength,
                appearance.edgeLight, edge, true, &lightingBounds);
            context->PopAxisAlignedClip();
        }
    }
    if (appearance.widgetBorderWidth <= 0 || appearance.widgetBorderAlpha <= 0) return;
    ComPtr<ID2D1SolidColorBrush> border;
    context->CreateSolidColorBrush(D2D1::ColorF(appearance.widgetBorderR, appearance.widgetBorderG,
        appearance.widgetBorderB, appearance.widgetBorderAlpha), &border);
    const float width = appearance.widgetBorderWidth * scale;
    if (position == DockPosition::Left || position == DockPosition::Right)
    {
        const float x = position == DockPosition::Right ? frame.left + width / 2 : frame.right - width / 2;
        if (border) for (const auto& segment : segments)
            context->DrawLine(D2D1::Point2F(x, static_cast<float>(segment.top)),
                D2D1::Point2F(x, static_cast<float>(segment.bottom)), border.Get(), width);
        return;
    }
    const float y = position == DockPosition::Bottom ? frame.top + width / 2 : frame.bottom - width / 2;
    if (border) for (const auto& segment : segments)
        context->DrawLine(D2D1::Point2F(static_cast<float>(segment.left), y),
            D2D1::Point2F(static_cast<float>(segment.right), y), border.Get(), width);
}
}
