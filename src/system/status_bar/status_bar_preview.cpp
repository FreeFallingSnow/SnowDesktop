#include "ui/render/app_font.h"
#include "status_bar_preview.h"
#include "status_bar_presentation.h"
#include "status_bar_layout.h"
#include "status_bar_glyphs.h"
#include "status_bar_interaction.h"
#include "system/tray/tray_order.h"
#include "ui/preview/preview_png_writer.h"
#include "widget/preview/widget_preview_stage.h"
#include "common/l10n.h"
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <limits>

namespace snowdesktop
{
namespace
{
using Microsoft::WRL::ComPtr;
void Require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}
void Require(HRESULT result)
{
    if (FAILED(result)) throw std::runtime_error("native status bar rendering failed: " + std::to_string(result));
}
system_control::Snapshot WifiFixture(bool enabled, std::optional<double> signal)
{
    using namespace system_control;
    auto adapter = json::Object();
    adapter.object["available"] = json::Boolean(true);
    adapter.object["enabled"] = json::Boolean(enabled);
    adapter.object["hardwareEnabled"] = json::Boolean(true);
    adapter.object["connected"] = json::Boolean(signal.has_value());
    auto networks = json::Array();
    if (signal)
    {
        auto network = json::Object();
        network.object["connected"] = json::Boolean(true);
        network.object["signal"] = json::Number(*signal);
        networks.array.push_back(std::move(network));
    }
    adapter.object["networks"] = std::move(networks);
    Snapshot result; result.available = true; result.value = json::Object();
    auto interfaces = json::Array(); interfaces.array.push_back(std::move(adapter));
    result.value.object["interfaces"] = std::move(interfaces);
    return result;
}
StatusBarSnapshot Fixture()
{
    StatusBarSnapshot data;
    data.clock = L"2026/09/26   09:09";
    data.inputMethod.label = L"中"; // l10n-allow: fixed Chinese IME preview sample
    data.inputMethod.layoutLabel = L"拼"; // l10n-allow: fixed Pinyin profile preview sample
    data.inputMethod.description = L"中文"; // l10n-allow: fixed native language-name preview data
    data.cpu.emplace(); data.cpu->available = true; data.cpu->warmingUp = false; data.cpu->usagePercent = 9;
    data.memory.emplace(); data.memory->available = true; data.memory->totalBytes = 32ull << 30; data.memory->usedBytes = 12ull << 30;
    data.gpu.emplace(); data.gpu->available = true; data.gpu->warmingUp = false;
    widget_runtime::WidgetGpuAdapterDataSnapshot adapter; adapter.usagePercent = 8; adapter.usageAvailable = true;
    adapter.id = "adapter-1";
    adapter.persistentId = "physical-preview";
    adapter.temperatureCelsius = 61.0;
    adapter.dedicatedUsageAvailable = true;
    adapter.dedicatedMemoryBytes = 8ull << 30;
    adapter.dedicatedUsedBytes = 2ull << 30;
    data.cpuTelemetry = widget_runtime::WidgetCpuTelemetryDataSnapshot{{72.0, 2300.0, 51.7}, 0};
    data.gpuTelemetry = widget_runtime::WidgetGpuTelemetryDataSnapshot{{{"adapter-1", 40.7, 2170.0}}, 0};
    data.gpu->adapters.push_back(adapter);
    data.traffic.emplace(); data.traffic->available = true; data.traffic->warmingUp = false;
    data.traffic->downloadBytesPerSecond = 2500; data.traffic->uploadBytesPerSecond = 800;
    data.diskIo.emplace(); data.diskIo->available = true; data.diskIo->warmingUp = false;
    data.diskIo->readBytesPerSecond = 4ull << 20; data.diskIo->writeBytesPerSecond = 2ull << 20;
    data.network.emplace(); data.network->available = true; data.network->connectivity = "internet"; data.network->transport = "wifi";
    data.wifi = WifiFixture(true, 86);
    data.notifications.quiet = false; data.notifications.unreadCount = 0;
    data.audio.emplace(); data.audio->available = true; data.audio->volume = 1;
    data.power.emplace(); data.power->available = true; data.power->batteryPercent = 58;
    // Explicit fixture icons: never enumerate applications or connect a Hook.
    const SHSTOCKICONID icons[]{SIID_SHIELD, SIID_WORLD};
    for (unsigned i = 0; i < std::size(icons); ++i)
    {
        SHSTOCKICONINFO info{sizeof(info)};
        Require(SHGetStockIconInfo(icons[i], SHGSI_ICON | SHGSI_SMALLICON, &info));
        struct Pixels
        {
            HICON icon = nullptr; HDC dc = nullptr; HBITMAP bitmap = nullptr; HGDIOBJ old = nullptr;
            ~Pixels() { if (old) SelectObject(dc, old); if (bitmap) DeleteObject(bitmap); if (dc) DeleteDC(dc); if (icon) DestroyIcon(icon); }
        } bitmap;
        bitmap.icon = info.hIcon; bitmap.dc = CreateCompatibleDC(nullptr);
        BITMAPINFO format{}; format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        format.bmiHeader.biWidth = 32; format.bmiHeader.biHeight = -32;
        format.bmiHeader.biPlanes = 1; format.bmiHeader.biBitCount = 32; format.bmiHeader.biCompression = BI_RGB;
        void* bytes = nullptr; bitmap.bitmap = CreateDIBSection(bitmap.dc, &format, DIB_RGB_COLORS, &bytes, nullptr, 0);
        Require(bitmap.dc && bitmap.bitmap && bytes, "cannot construct stock-icon fixture pixels");
        bitmap.old = SelectObject(bitmap.dc, bitmap.bitmap); std::memset(bytes, 0, 32 * 32 * 4);
        Require(DrawIconEx(bitmap.dc, 0, 0, bitmap.icon, 32, 32, 0, nullptr, DI_NORMAL) != FALSE, "cannot draw stock-icon fixture");
        GdiFlush();
        tray::Icon icon; icon.key = icon.persistentKey = "bar-preview-" + std::to_string(i);
        icon.tip = i ? L"Example sync" : L"Example security"; icon.width = icon.height = 32;
        icon.pixels.assign(static_cast<const std::uint32_t*>(bytes), static_cast<const std::uint32_t*>(bytes) + 1024);
        data.tray.push_back(std::move(icon));
    }
    return data;
}
const StatusBarItem& Item(const std::vector<StatusBarItem>& items, std::string_view key)
{
    const auto found = std::find_if(items.begin(), items.end(), [&](const auto& item) { return item.key == key && !item.icon; });
    Require(found != items.end(), "a required status bar item is missing");
    return *found;
}
void CheckLayout(IDWriteFactory* text, const std::vector<StatusBarItem>& items, const StatusBarContentLayout& contentLayout,
    int width, int height, float scale, bool merged,
    bool expectNotification = true, bool rightAligned = false, bool dockQuickSearch = true) try
{
    const auto clock = std::find_if(items.begin(), items.end(), [](const auto& item) { return item.key == "clock"; });
    const bool dateVisible = clock != items.end() && !IsRectEmpty(&clock->bounds);
    const auto& notification = Item(items, "notifications").bounds;
    LONG launchEnd = 0;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        const auto& item = items[i];
        if (item.key == "menu" || item.key == "quickSearch" || item.key == "taskView")
            launchEnd = std::max(launchEnd, item.bounds.right);
        if (merged && dockQuickSearch && item.key == "quickSearch")
            Require(IsRectEmpty(&item.bounds) && !ResolveStatusBarInvocation(items, i, false),
                "merged status bar must not expose a duplicate Dock search action");
    }
    if (clock != items.end() && width >= (merged ? 1600 : 640) * scale)
        Require(dateVisible, "date disappeared despite sufficient status bar width");
    if (dateVisible)
    {
        if (!merged && !rightAligned) Require(std::abs(clock->bounds.left + clock->bounds.right - width) <= 1,
            "date itself is not centered on the complete bar");
        Require(notification.left == clock->bounds.right,
            "notification button must immediately follow the date without shifting it");
    }
    else if (!merged && !rightAligned) Require(std::abs(notification.left + notification.right - width) <= 1,
        "notification button must remain centered when the date is absent");
    const auto& controls = Item(items, "controlCenter").bounds;
    if (IsRectEmpty(&controls) || (!IsRectEmpty(&notification) != expectNotification))
        throw std::runtime_error("narrow status bar removed essential controls: control=[" +
            std::to_string(controls.left) + "," + std::to_string(controls.right) + "] notification=[" +
            std::to_string(notification.left) + "," + std::to_string(notification.right) + "]");
    if (expectNotification) Require(notification.right - notification.left == static_cast<LONG>(std::ceil(28.f * scale)),
        "notification button must remain a complete independent hit target");
    if ((merged || rightAligned) && expectNotification)
    {
        Require(notification.right >= width - static_cast<LONG>(12.f * scale) && notification.right <= width,
            "merged notifications must be anchored to the complete bar's right edge");
        for (const auto& item : items)
            if (item.key != "clock" && item.key != "notifications" &&
                item.action != StatusBarAction::ShowDesktop && !IsRectEmpty(&item.bounds))
                Require(item.bounds.right <= (dateVisible ? clock->bounds.left : notification.left),
                    "a tray or system item was placed after the merged date and notifications");
    }
    const auto& control = Item(items, "controlCenter");
    const bool hasBattery = !control.controlGlyphs[2].empty();
    std::vector<RECT> rectangles;
    StatusBarDrawResources textResources;
    Require(textResources.PrepareText(text, scale));
    const auto& font = textResources.format;
    float controlsWidth = (hasBattery ? 84.f : 56.f) * scale;
    if (!control.batteryPercentageText.empty())
    {
        Require(hasBattery, "a percentage must never reserve a slot without a valid battery");
        ComPtr<IDWriteTextLayout> reserved, displayed;
        DWRITE_TEXT_METRICS reservedMetrics{}, displayedMetrics{};
        Require(text->CreateTextLayout(L"100%", 4, font.Get(), 2000, 400, &reserved));
        Require(reserved->GetMetrics(&reservedMetrics));
        Require(text->CreateTextLayout(control.batteryPercentageText.c_str(),
            static_cast<UINT32>(control.batteryPercentageText.size()), font.Get(), 2000, 400, &displayed));
        Require(displayed->GetMetrics(&displayedMetrics));
        controlsWidth += reservedMetrics.widthIncludingTrailingWhitespace + 4.f * scale;
        Require(displayedMetrics.widthIncludingTrailingWhitespace <= reservedMetrics.widthIncludingTrailingWhitespace + .01f &&
                displayedMetrics.height <= controls.bottom - controls.top,
            "visible battery percentages must fit their stable font/DPI-measured slot");
        const POINT percentagePoint{controls.right - 2, (controls.top + controls.bottom) / 2};
        const auto hit = HitTestStatusBarItems(items, percentagePoint);
        Require(hit && items[*hit].key == "controlCenter" &&
                StatusBarControlPart((percentagePoint.x - controls.left) / scale, hasBattery) == 2,
            "the trailing percentage must share the battery hit/tooltip target, never the volume wheel target");
        Require(ResolveStatusBarInvocation(items, *hit, false).has_value(),
            "the battery percentage must retain the control-center invocation");
    }
    Require(controls.right - controls.left == static_cast<LONG>(std::ceil(controlsWidth)),
        "system controls must reserve exactly their visible icons and optional battery percentage");
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        const auto& item = items[i]; const auto& r = item.bounds;
        if (IsRectEmpty(&r)) continue;
        const bool showDesktop = item.action == StatusBarAction::ShowDesktop;
        if (showDesktop)
        {
            Require(r.left == width - static_cast<LONG>(std::ceil(8.f * scale)) && r.right == width &&
                r.top == 0 && r.bottom == height && item.text.empty() && item.glyph.empty() && !item.tip.empty(),
                "show desktop must have an invisible full-height right-edge target with a tooltip");
            const auto invocation = ResolveStatusBarInvocation(items, i, false);
            Require(invocation && invocation->action == StatusBarAction::ShowDesktop,
                "the rendered right edge must resolve to the show-desktop action");
        }
        if (merged)
        {
            RECT overlap{};
            Require(!IntersectRect(&overlap, &r, &contentLayout.dockCenter), "merged bar controls cover the Dock center");
        }
        if (IsStatusBarMetric(item.action))
        {
            Require(item.left && r.right <= contentLayout.left.viewport.right && r.left >= launchEnd,
                "system information must follow the launch buttons on the left");
        }
        Require(r.left >= 0 && r.top >= 0 && r.right <= width && r.bottom <= height, "status bar item escaped its viewport");
        const bool twoLineMetric = StatusBarMetricUsesTwoLines(item, static_cast<UINT>(height), scale);
        if (merged && !showDesktop)
        {
            Require(r.bottom - r.top <= std::ceil((item.key == "clock" || twoLineMetric ? 40.f : 32.f) * scale) &&
                std::abs(r.top + r.bottom - height) <= 1,
                "merged hover and hit targets must remain compact and vertically centered");
            if (r.top > 0) Require(!HitTestStatusBarItems(items, {(r.left + r.right) / 2, r.top - 1}),
                "empty merged strip above a button must not invoke it");
        }
        Require(HitTestStatusBarItems(items, {(r.left + r.right) / 2, height / 2}) == i,
            "status bar hit target does not match its rendered item");
        for (const auto& previous : rectangles)
        { RECT overlap{}; Require(!IntersectRect(&overlap, &r, &previous), "status bar zones overlap"); }
        rectangles.push_back(r);
        if (item.text.empty() || item.icon || item.key == "foregroundAppName") continue;
        ComPtr<IDWriteTextLayout> layout;
        const bool twoLineClock = StatusBarUsesTwoLineClock(merged);
        const auto displayed = StatusBarDisplayText(item, static_cast<UINT>(height), scale, merged);
        Require(text->CreateTextLayout(displayed.c_str(), static_cast<UINT32>(displayed.size()), font.Get(), 4000, 400, &layout));
        if (IsStatusBarMetric(item.action))
            Require(ApplyStatusBarReadoutDigitSpacing(layout.Get(), displayed, textResources.readoutDigitAdvance));
        DWRITE_TEXT_METRICS metrics{}; Require(layout->GetMetrics(&metrics));
        if (merged && item.key == "clock")
            Require(metrics.lineCount == (twoLineClock ? 2u : 1u) && metrics.height <= r.bottom - r.top + 1,
                "merged date and time must fit the bar's available height");
        if (twoLineMetric)
            Require(metrics.lineCount == 2 && metrics.height <= r.bottom - r.top + 1,
                "the monitoring rows must fit the available height");
        const float textWidth = metrics.widthIncludingTrailingWhitespace;
        const float reserved = item.key == "controlCenter" ? 84.f * scale : 0.f;
        const auto& cell = item.left && !IsRectEmpty(&item.contentBounds) ? item.contentBounds : r;
        Require(textWidth <= cell.right - cell.left - reserved + 1,
            "status bar item clips visible text");
    }
    Require(!HitTestStatusBarItems(items, {0, height / 2}), "blank bar padding must route to dismissal");
}
catch (const std::exception& error)
{
    throw std::runtime_error(std::string(error.what()) + " [width=" + std::to_string(width) +
        " height=" + std::to_string(height) + " scale=" + std::to_string(scale) +
        " merged=" + (merged ? "true" : "false") +
        " expectNotification=" + (expectNotification ? "true" : "false") + "]");
}
}

native_component_preview::Result ExportStatusBarPreview(const native_component_preview::Request& request,
    ID2D1Device* device, IDWriteFactory* text, const PersonalizationSettings& appearance,
    const StatusBarPreviewBackground& background)
{
    native_component_preview::Result result; result.request = request; result.stage = "status-bar.render";
    try
    {
        Require(request.appearance == "light" || request.appearance == "dark",
            "native status bar offline previews support light and dark; live compositor blur is not captured");
        Require(device && text && background, "status bar preview requires initialized native graphics");
        const auto source = Fixture();
        const float dpiScale = request.dpi / 96.f;
        const int fullWidth = request.canvasWidth - 2 * request.padding;
        Require(fullWidth >= static_cast<int>(640 * dpiScale), "status bar preview canvas is too narrow");
        std::vector<StatusBarItem> infoItems;
        std::vector<std::uint32_t> normalPixels;
        std::optional<RECT> fullSpeakerInk;
        widget_preview::Wallpaper stage;
        if (!request.backgroundImage.empty())
        {
            const auto image = widget_preview::LoadWallpaperImage(request.backgroundImage);
            Require(!image.pixels.empty(), "cannot decode status bar preview background");
            stage = widget_preview::GenerateWallpaper(image, request.canvasWidth, request.canvasHeight);
        }
        else if (!request.transparent && !request.contentOnly)
            stage = widget_preview::GenerateWallpaper(request.canvasWidth, request.canvasHeight, request.appearance == "light");
        if (request.transparent || request.contentOnly)
        { stage.width = request.canvasWidth; stage.height = request.canvasHeight; stage.pixels.resize(static_cast<std::size_t>(stage.width) * stage.height); }
        Require(!stage.pixels.empty(), "cannot create status bar preview background");
        for (const std::string preset : {"normal", "information", "updated", "hover", "full", "charging", "charging-low", "low-battery", "wifi-off", "offline", "unavailable", "bottom", "narrow", "scaled", "high-contrast", "repeat", "merged", "input-icon", "volume-low", "volume-zero", "volume-muted",
            "percentage", "percentage-zero", "percentage-full", "percentage-charging", "percentage-unknown", "percentage-unavailable", "percentage-narrow", "percentage-scaled", "percentage-merged",
            "missing-readouts", "merged-missing-readouts"})
        {
            auto data = source; StatusBarSettings settings;
            settings.foregroundAppName = preset == "information" || preset == "updated" || preset == "scaled" || preset == "merged";
            if (settings.foregroundAppName) data.foregroundAppName = L"SnowDesktop Preview";
            settings.batteryPercentage = preset.starts_with("percentage");
            const bool missingReadouts = preset.ends_with("missing-readouts");
            const bool merged = preset == "merged" || preset == "percentage-merged" || preset == "merged-missing-readouts";
            settings.foregroundAppNameCentered = merged || preset == "scaled";
            const bool narrow = preset == "narrow" || preset == "percentage-narrow";
            if (preset == "volume-low") data.audio->volume = .45;
            if (preset == "volume-zero") data.audio->volume = 0;
            if (preset == "volume-muted") data.audio->muted = true;
            settings.cpu = settings.memory = settings.gpu = settings.traffic =
                preset == "information" || preset == "updated" || narrow || merged || missingReadouts;
            settings.processorPower = settings.diskIo = preset == "information" || preset == "updated" || preset == "merged" || missingReadouts;
            if (settings.gpu)
                settings.gpuAdapterId = "physical-preview";
            if (preset == "percentage-merged")
            {
                settings.cpuReadoutMode = StatusBarReadoutMode::Alternating;
                settings.memoryReadoutMode = StatusBarReadoutMode::SingleLine;
                settings.trafficReadoutMode = StatusBarReadoutMode::Alternating;
                data.readoutPhase = 1;
                data.cpu->usagePercent = 26;
            }
            if (missingReadouts)
            {
                data.gpu->adapters.front().dedicatedMemoryBytes = 0;
                data.gpu->adapters.front().temperatureCelsius.reset();
                data.cpuTelemetry->metrics.temperatureCelsius.reset();
                data.traffic->available = data.diskIo->available = false;
                data.readoutPhase = 1;
                if (!merged)
                {
                    settings.gpuReadoutMode = StatusBarReadoutMode::Alternating;
                    settings.memoryReadoutMode = StatusBarReadoutMode::SingleLine;
                }
            }
            settings.pinnedTrayItems = {"bar-preview-0", "bar-preview-1"};
            if (preset == "scaled" || preset == "percentage-scaled") settings.scale = 1.5f;
            if (preset == "percentage-zero") data.power->batteryPercent = 0;
            if (preset == "percentage-full") { data.power->batteryPercent = 100; data.power->acPower = true; }
            if (preset == "percentage-charging") { data.power->charging = true; data.power->acPower = true; }
            if (preset == "percentage-unknown") data.power->batteryPercent = std::numeric_limits<double>::quiet_NaN();
            if (preset == "percentage-unavailable") data.power->available = false;
            if (preset == "input-icon")
            {
                auto& icon = data.tray.front();
                data.inputMethod.layoutIcon = status_bar_input_method::ProfileIcon{icon.width, icon.height, icon.pixels};
                // An off-center shape on a non-square transparent canvas:
                // centering its image rectangle must fail the pixel check.
                icon.width = 24; icon.height = 32; icon.pixels.assign(24 * 32, 0);
                for (unsigned y = 3; y < 13; ++y)
                    for (unsigned x = 2; x < 13; ++x) icon.pixels[y * 24 + x] = 0xff0055ff;
            }
            if (preset == "bottom") settings.position = DockPosition::Bottom;
            if (preset == "information" || preset == "updated")
            {
                data.cpuTelemetry->metrics.packagePowerWatts = 106.3;
                data.traffic->downloadBytesPerSecond = 176 * 1024 + 819;
                data.traffic->uploadBytesPerSecond = 157 * 1024 + 922;
            }
            if (preset == "updated")
            {
                data.trayExpanded = true;
                data.cpu->usagePercent = 6; data.memory->usedBytes = data.memory->totalBytes / 2;
                data.gpu->adapters[0].usagePercent = 5;
                data.cpuTelemetry->metrics.temperatureCelsius = 78.0;
                data.cpuTelemetry->metrics.packagePowerWatts = 109.8;
                data.traffic->downloadBytesPerSecond = 193 * 1024 + 102;
                data.traffic->uploadBytesPerSecond = 171 * 1024 + 410;
                data.clock = L"2026/09/26   11:59";
            }
            if (preset == "full")
            {
                data.power->batteryPercent = 100; data.power->acPower = true; data.network->transport = "ethernet";
                data.notifications.unreadCount = 2;
            }
            if (merged) data.notifications.totalCount = 2;
            if (preset == "charging" || preset == "charging-low") { data.power->charging = true; data.power->acPower = true; }
            if (preset == "charging-low" || preset == "low-battery") data.power->batteryPercent = 10;
            if (preset == "low-battery") data.wifi = WifiFixture(true, 14);
            if (preset == "wifi-off" || preset == "offline")
            { data.network->connectivity = "none"; data.wifi = WifiFixture(preset == "offline", {}); }
            if (preset == "high-contrast") data.notifications.quiet = true;
            if (preset == "unavailable")
            { data.power->available = false; data.network->available = false; data.audio->available = false; data.notifications = {}; }
            const float scale = dpiScale * settings.scale;
            const int width = narrow ? static_cast<int>(640 * dpiScale) : fullWidth;
            const int height = static_cast<int>(std::lround((merged ? 64 : 32) * scale));
            Require(height + 2 * request.padding <= request.canvasHeight, "status bar preview canvas is too short");
            const int left = (request.canvasWidth - width) / 2, top = (request.canvasHeight - height) / 2;
            auto items = BuildStatusBarItems(settings, data);
            if (missingReadouts)
            {
                const auto display = [&](const char* key) {
                    return StatusBarDisplayText(Item(items, key), height, scale, merged);
                };
                if (merged)
                    Require(display("memory") == L"RAM 38%\nVRAM —" && display("cpu") == L"CPU 9%\nCPU —",
                        "two-row readouts must identify unavailable channels");
                else
                {
                    Require(display("memory") == L"RAM 38%" && display("cpu") == L"CPU 9%" && display("gpu") == L"GPU 8%" &&
                        display("traffic").empty() && display("diskIo").empty(),
                        "compact and alternating readouts must omit unavailable channels and empty items");
                    auto otherPhase = data;
                    otherPhase.readoutPhase = 0;
                    settings.processorPower = false;
                    Require(SameStatusBarContent(BuildStatusBarItems(settings, data), BuildStatusBarItems(settings, otherPhase),
                        height, scale), "alternating a missing channel must leave the surviving reading in place");
                    settings.processorPower = true;
                }
            }
            if (preset == "merged")
            {
                struct ReadoutSample { const char* key; const wchar_t* rows; const wchar_t* first; const wchar_t* second; };
                const ReadoutSample readouts[]{
                    {"cpu", L"CPU 9%\nCPU 72 °C", L"CPU 9%", L"CPU 72 °C"},
                    {"gpu", L"GPU 8%\nGPU 61 °C", L"GPU 8%", L"GPU 61 °C"},
                    {"memory", L"RAM 38%\nVRAM 25%", L"RAM 38%", L"VRAM 25%"}};
                for (const auto& [key, rows, first, second] : readouts)
                {
                    const auto& item = Item(items, key);
                    const auto compactHeight = static_cast<UINT>(std::ceil(40.f * scale)) - 1;
                    Require(StatusBarDisplayText(item, height, scale, merged) == rows &&
                        StatusBarDisplayText(item, compactHeight, scale, merged) == first,
                        "adaptive processor and memory readouts must pair each value with its label");
                    auto following = item;
                    following.alternateReadingIndex = 1;
                    Require(StatusBarDisplayText(following, compactHeight, scale, merged) == second &&
                        SameStatusBarContent({item}, {following}, height, scale) &&
                        !SameStatusBarContent({item}, {following}, compactHeight, scale),
                        "adaptive processor readouts must rotate only at compact heights");
                }
            }
            if (preset == "information")
            {
                const auto& power = Item(items, "processorPower").readings;
                Require(power[0].value == L"106.3 W" && power[1].value == L"40.7 W",
                    "the power readout must show CPU package and selected GPU power");
                const auto& disk = Item(items, "diskIo");
                Require(disk.readings[0].value == StatusBarRate(4ull << 20) &&
                    disk.readings[1].value == StatusBarRate(2ull << 20) &&
                    StatusBarDisplayText(disk, height, scale, merged).ends_with(disk.readings[1].value),
                    "a compact adaptive disk readout must show both rates on one line");
                const auto traffic = StatusBarDisplayText(Item(items, "traffic"), height, scale, merged);
                Require(traffic == L"↓ 176.8 KiB/s  ↑ 157.9 KiB/s",
                    "a compact adaptive network readout must show both rates on the same line");
            }
            if (preset == "percentage-merged")
            {
                Require(StatusBarDisplayText(Item(items, "gpu"), height, scale, merged) == L"GPU 8%\nGPU 61 °C",
                    "the GPU readout must stack usage and temperature");
            }
            auto disabledEdge = settings; disabledEdge.showDesktop = false;
            const auto disabledItems = BuildStatusBarItems(disabledEdge, data);
            Require(std::none_of(disabledItems.begin(), disabledItems.end(), [](const auto& item) {
                return item.action == StatusBarAction::ShowDesktop;
            }) && !SameStatusBarContent(items, disabledItems),
                "disabling show desktop must remove its target and refresh hit geometry");
            if (settings.batteryPercentage)
            {
                const auto& control = Item(items, "controlCenter");
                const bool validBattery = data.power && data.power->available &&
                    std::isfinite(data.power->batteryPercent) && data.power->batteryPercent >= 0 && data.power->batteryPercent <= 100;
                const auto expected = validBattery ? std::to_wstring(static_cast<int>(std::lround(data.power->batteryPercent))) + L"%" : L"";
                Require(control.batteryPercentageText == expected,
                    "percentage text must reflect valid power data including zero, full and charging states");
            }
            {
                const auto overflow = std::find_if(items.begin(), items.end(), [](const auto& item) {
                    return item.key == "tray" && !item.icon;
                });
                Require(overflow != items.end() && std::distance(overflow, items.end()) >= 4 &&
                    (overflow + 1)->key == "inputMethod" && (overflow + 1)->action == StatusBarAction::InputMethod &&
                    (overflow + 2)->key == "inputMethodLayout" && (overflow + 2)->action == StatusBarAction::InputMethodPanel &&
                    (overflow + 3)->key == "controlCenter",
                    "distinct input-mode and layout-picker buttons must sit between tray expansion and control center");
                auto hiddenInput = settings; hiddenInput.inputMethod = false;
                const auto hiddenItems = BuildStatusBarItems(hiddenInput, data);
                Require(std::none_of(hiddenItems.begin(), hiddenItems.end(), [](const auto& item) {
                    return item.action == StatusBarAction::InputMethod || item.action == StatusBarAction::InputMethodPanel;
                }), "hidden input indicators must have no rendered or accessible click target");
                auto switchedInput = data; switchedInput.inputMethod.label = L"英"; // l10n-allow: fixed Chinese IME mode-transition sample
                Require(!SameStatusBarContent(items, BuildStatusBarItems(settings, switchedInput)),
                    "IME mode changes must refresh the indicator without a layout change");
                auto iconInput = data;
                iconInput.inputMethod.layoutIcon = status_bar_input_method::ProfileIcon{1, 1, {0xff00cc00}};
                const auto iconItems = BuildStatusBarItems(settings, iconInput);
                const auto& iconButton = Item(iconItems, "inputMethodLayout");
                auto invocationItems = iconItems;
                const auto index = static_cast<std::size_t>(&iconButton - iconItems.data());
                invocationItems[index].bounds = {0, 0, 28, 32};
                const auto invocation = ResolveStatusBarInvocation(invocationItems, index, false);
                Require(!iconButton.inputIcon && !iconButton.icon && !iconButton.glyph.empty() &&
                    invocation && !invocation->isTray && invocation->action == StatusBarAction::InputMethodPanel &&
                    SameStatusBarContent(items, iconItems),
                    "profile bitmap changes must retain the fixed keyboard glyph and layout-picker action");
            }
            auto identical = data; if (identical.cpu) ++identical.cpu->revision;
            Require(SameStatusBarContent(items, BuildStatusBarItems(settings, identical)), "unchanged samples would repaint status bar content");
            if (preset == "normal")
            {
                identical.audio->volume = .9;
                Require(SameStatusBarContent(items, BuildStatusBarItems(settings, identical)), "tooltip-only changes would repaint the bar");
                StatusBarTooltipState tooltip;
                Require(tooltip.Enter("controlCenter/1", Item(items, "controlCenter").controlTips[1], {}, 100, 400), "tooltip did not enter its target");
                const auto currentTip = Item(BuildStatusBarItems(settings, identical), "controlCenter").controlTips[1];
                Require(!tooltip.Enter("controlCenter/1", currentTip, {}, 800, 400) &&
                    tooltip.text == currentTip && tooltip.readyAt == 500,
                    "stationary tooltip must update volume without resetting its hover delay");
                auto changedTray = data;
                changedTray.trayExpanded = true;
                const auto expanded = BuildStatusBarItems(settings, changedTray);
                Require(!SameStatusBarContent(items, expanded) &&
                    !Item(items, "tray").flipGlyph && Item(expanded, "tray").flipGlyph,
                    "top tray chevron must point down when closed and up when expanded");
                auto bottomSettings = settings;
                bottomSettings.position = DockPosition::Bottom;
                Require(Item(BuildStatusBarItems(bottomSettings, data), "tray").flipGlyph &&
                    !Item(BuildStatusBarItems(bottomSettings, changedTray), "tray").flipGlyph,
                    "bottom tray chevron must point up when closed and down when expanded");
                changedTray.trayExpanded = false;
                changedTray.tray.front().tip = L"New tray tooltip";
                changedTray.tray.front().application = L"New application label";
                Require(SameStatusBarContent(items, BuildStatusBarItems(settings, changedTray)),
                    "tray tooltip metadata would repaint the bar");
                changedTray.tray.front().pixels.front() ^= 0x0000ffff;
                Require(!SameStatusBarContent(items, BuildStatusBarItems(settings, changedTray)),
                    "a changed tray bitmap would be skipped");
                changedTray = data;
                changedTray.tray.front().identity = {GUID{}, 42, 7, 99};
                changedTray.tray.front().key = tray::Key(changedTray.tray.front().identity);
                const auto originalTray = changedTray.tray.front();
                const auto brightItems = BuildStatusBarItems(settings, changedTray);
                tray::Event off;
                off.operation = NIM_MODIFY; off.identity = originalTray.identity;
                off.flags = NIF_ICON | tray::kClearIcon;
                Require(tray::Apply(changedTray.tray, off), "blink-off event did not reach the tray model");
                const auto offItems = BuildStatusBarItems(settings, changedTray);
                Require(offItems.size() == brightItems.size() && !SameStatusBarContent(brightItems, offItems) &&
                    std::any_of(offItems.begin(), offItems.end(), [&](const auto& item) {
                        return item.icon && item.icon->key == originalTray.key && item.icon->pixels == std::vector<std::uint32_t>{0};
                    }), "blank tray frame must repaint while retaining the same pinned click target");
                changedTray = data;
                changedTray.tray.front().state |= NIS_HIDDEN;
                Require(!SameStatusBarContent(items, BuildStatusBarItems(settings, changedTray)),
                    "hiding a pinned tray icon would leave its pixels visible");
                const auto& control = Item(items, "controlCenter");
                Require(control.text.empty() && control.batteryPercentageText.empty() && control.controlTips[2].find(L"58%") != std::wstring::npos,
                    "battery percentage stays in the tooltip until explicitly enabled");
                auto percentageSettings = settings; percentageSettings.batteryPercentage = true;
                const auto percentageItems = BuildStatusBarItems(percentageSettings, data);
                Require(Item(percentageItems, "controlCenter").batteryPercentageText == L"58%" &&
                    !SameStatusBarContent(items, percentageItems), "enabling percentage must refresh the control group");
                auto changedBattery = data; changedBattery.power->batteryPercent = 59;
                Require(!SameStatusBarContent(percentageItems, BuildStatusBarItems(percentageSettings, changedBattery)),
                    "a visible percentage change within the same battery level must repaint");
                Require(SameStatusBarContent(items, BuildStatusBarItems(settings, changedBattery)),
                    "a percentage within the same battery level should update the tooltip without repainting");
                for (const double invalidPercent : {-1., 101., 255., std::numeric_limits<double>::quiet_NaN(),
                        std::numeric_limits<double>::infinity()})
                {
                    auto invalidBattery = data; invalidBattery.power->batteryPercent = invalidPercent;
                    const auto invalidControl = Item(BuildStatusBarItems(percentageSettings, invalidBattery), "controlCenter");
                    Require(invalidControl.controlGlyphs[2].empty() && invalidControl.batteryPercentageText.empty(),
                        "unknown or out-of-range battery values cannot leave an icon or percentage slot");
                }
                auto absentBattery = data; absentBattery.power.reset();
                Require(Item(BuildStatusBarItems(percentageSettings, absentBattery), "controlCenter").batteryPercentageText.empty(),
                    "missing power data cannot display a stale percentage");
                changedBattery.power->batteryPercent = 10;
                const auto low = Item(BuildStatusBarItems(settings, changedBattery), "controlCenter");
                Require(low.controlGlyphs[2] != control.controlGlyphs[2] && low.batteryTone == StatusBarBatteryTone::Low,
                    "low battery must change both the fill level and warning color");
                changedBattery.power->batteryPercent = std::numeric_limits<double>::quiet_NaN();
                Require(Item(BuildStatusBarItems(settings, changedBattery), "controlCenter").controlGlyphs[2].empty(),
                    "unknown battery level must not be drawn as an empty or full battery");
                changedBattery.power->batteryPercent = 100; changedBattery.power->acPower = true;
                const auto charged = Item(BuildStatusBarItems(settings, changedBattery), "controlCenter");
                Require(charged.batteryTone == StatusBarBatteryTone::FullyCharged && charged.batteryPluggedIn &&
                    charged.controlGlyphs[2] == status_bar_glyphs::kBatteryFull &&
                    charged.controlTips[2].find(_LW("statusBar.fullyCharged")) != std::wstring::npos,
                    "AC at 100 percent without charging must show a full battery and a fully charged tooltip");
                changedBattery.power->charging = true;
                const auto chargingFull = Item(BuildStatusBarItems(settings, changedBattery), "controlCenter");
                Require(chargingFull.batteryTone == StatusBarBatteryTone::Charging &&
                    chargingFull.controlGlyphs[2] != charged.controlGlyphs[2] &&
                    chargingFull.controlTips[2].find(_LW("statusBar.charging")) != std::wstring::npos &&
                    !SameStatusBarContent(BuildStatusBarItems(settings, changedBattery),
                        [&] { auto finished = changedBattery; finished.power->charging = false; return BuildStatusBarItems(settings, finished); }()),
                    "finishing a charge at the same percentage must refresh its full status without dropping AC");
                changedBattery.power->charging = false; changedBattery.power->batteryPercent = 80;
                const auto limited = Item(BuildStatusBarItems(settings, changedBattery), "controlCenter");
                Require(limited.batteryTone == StatusBarBatteryTone::Normal && limited.batteryPluggedIn && limited.controlGlyphs[2] != charged.controlGlyphs[2] &&
                    limited.controlTips[2].find(_LW("statusBar.pluggedIn")) != std::wstring::npos,
                    "charge-limited AC state must retain its real fill without claiming charging or full");
                auto unplugged = changedBattery; unplugged.power->acPower = false;
                Require(!Item(BuildStatusBarItems(settings, unplugged), "controlCenter").batteryPluggedIn &&
                    !SameStatusBarContent(BuildStatusBarItems(settings, changedBattery), BuildStatusBarItems(settings, unplugged)),
                    "AC removal at the same percentage must repaint the compact power mark");
                changedBattery.power->batteryPercent = 99.9;
                Require(Item(BuildStatusBarItems(settings, changedBattery), "controlCenter").controlGlyphs[2] != charged.controlGlyphs[2],
                    "rounding the percentage must not claim the full battery level");
                changedBattery.power->batteryPercent = 100; changedBattery.power->acPower = false;
                Require(Item(BuildStatusBarItems(settings, changedBattery), "controlCenter").batteryTone == StatusBarBatteryTone::Normal,
                    "a full battery without confirmed AC must not claim fully charged on AC");
                changedBattery.power->available = false; changedBattery.power->charging = true;
                Require(Item(BuildStatusBarItems(settings, changedBattery), "controlCenter").controlGlyphs[2].empty(),
                    "unavailable sampling must not retain a stale full charging icon");
                auto gpuSettings = settings; gpuSettings.gpu = true;
                auto gpuData = data; gpuData.gpu->available = false;
                Require(Item(BuildStatusBarItems(gpuSettings, gpuData), "gpu").readings.front().value == L"8%",
                    "a missing memory channel must not hide valid GPU utilization");
                gpuData.gpu->adapters.front().usageAvailable = false;
                Require(Item(BuildStatusBarItems(gpuSettings, gpuData), "gpu").readings.front().value == L"—",
                    "missing GPU utilization must not manufacture zero percent");
                gpuData.gpu->adapters.front().usageAvailable = true; gpuData.gpu->adapters.front().usagePercent = 0;
                Require(Item(BuildStatusBarItems(gpuSettings, gpuData), "gpu").readings.front().value == L"0%",
                    "a measured idle GPU must remain distinguishable from a missing sample");
                gpuData.gpu->adapters.front().usagePercent = std::numeric_limits<double>::quiet_NaN();
                Require(Item(BuildStatusBarItems(gpuSettings, gpuData), "gpu").readings.front().value == L"—",
                    "a nonfinite GPU sample must not be promoted to a valid zero");
                auto changedNetwork = data; changedNetwork.wifi.reset();
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kUnknown,
                    "missing Wi-Fi signal must not be replaced by a fabricated signal level");
                changedNetwork.wifi = data.wifi;
                auto& adapters = changedNetwork.wifi->value.object["interfaces"].array;
                const auto secondAdapter = adapters.front(); adapters.push_back(secondAdapter);
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kUnknown,
                    "multiple connected Wi-Fi adapters cannot invent a primary adapter signal");
                changedNetwork.network->transport = "ethernet";
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kEthernet,
                    "a wired connection must not depend on Wi-Fi availability");
                changedNetwork.network->transport = "cellular";
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kNetwork,
                    "other connected transports must not impersonate Wi-Fi");
                changedNetwork.network->connectivity = "none";
                changedNetwork.wifi = WifiFixture(false, {});
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kWifiOff,
                    "confirmed radio-off state has a separate icon from a disconnected network");
                changedNetwork.wifi->value.object["interfaces"].array[0].object.erase("enabled");
                Require(Item(BuildStatusBarItems(settings, changedNetwork), "controlCenter").controlGlyphs[0] == status_bar_glyphs::kOffline,
                    "unknown radio state must not claim that Wi-Fi is switched off");
                auto notification = data; notification.notifications.unreadCount = 2;
                const auto pending = Item(BuildStatusBarItems(settings, notification), "notifications");
                notification.notifications.unreadCount.reset(); notification.notifications.totalCount = 2;
                const auto present = Item(BuildStatusBarItems(settings, notification), "notifications");
                Require(pending.tip != present.tip,
                    "total notifications must not be reported as unread notifications");
                notification.notifications.quiet = true;
                Require(Item(BuildStatusBarItems(settings, notification), "notifications").glyph == status_bar_glyphs::kNotificationsQuiet,
                    "Do not disturb must override the notification count indicator");
                notification.notifications = {};
                Require(Item(BuildStatusBarItems(settings, notification), "notifications").glyph != Item(items, "notifications").glyph,
                    "an unknown notification count must not appear as a confirmed empty notification center");
                Require(control.controlTips[0] != control.controlTips[1] && control.controlTips[1] != control.controlTips[2],
                    "control center glyphs must expose separate network, volume and battery tips");
                identical.audio->volume = .45;
                Require(!SameStatusBarContent(items, BuildStatusBarItems(settings, identical)), "volume level must change its speaker glyph");
            }
            std::optional<std::size_t> hover;
            if (preset == "hover" || preset == "high-contrast" || merged)
                hover = static_cast<std::size_t>(&Item(items, "controlCenter") - items.data());
            StatusBarPalette palette{preset == "high-contrast", D2D1::ColorF(0x000000), D2D1::ColorF(0xffffff),
                D2D1::ColorF(0xffff00), D2D1::ColorF(0x000000)};
            ComPtr<ID2D1DeviceContext> context; Require(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context));
            const auto size = D2D1::SizeU(static_cast<UINT>(request.canvasWidth), static_cast<UINT>(request.canvasHeight));
            const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            ComPtr<ID2D1Bitmap1> target;
            const auto targetProperties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
            Require(context->CreateBitmap(size, nullptr, 0, targetProperties, &target));
            context->SetTarget(target.Get()); context->SetDpi(96, 96);
            context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            context->BeginDraw(); context->Clear(D2D1::ColorF(0, 0.f));
            if (!request.transparent && !request.contentOnly)
            {
                ComPtr<ID2D1Bitmap> wallpaper;
                Require(context->CreateBitmap(size, stage.pixels.data(), static_cast<UINT>(stage.width * 4), D2D1::BitmapProperties(format), &wallpaper));
                context->DrawBitmap(wallpaper.Get());
            }
            context->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(left), static_cast<float>(top)));
            if (palette.highContrast)
            {
                ComPtr<ID2D1SolidColorBrush> brush; Require(context->CreateSolidColorBrush(palette.background, &brush));
                context->FillRectangle(D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height)), brush.Get());
            }
            else if (!request.contentOnly) background(context.Get(), {0, 0, width, height}, appearance, scale, settings.position);
            StatusBarContentLayout contentLayout;
            if (preset == "merged")
            {
                // The native bar preview has no Dock window. Supply the
                // same input as a short centered Dock for this composition.
                const LONG halfDock = static_cast<LONG>(std::lround(144.f * scale));
                contentLayout.dockContent = {width / 2 - halfDock, 0, width / 2 + halfDock, height};
            }
            const auto contentResult = DrawStatusBarContent(context.Get(), text, items, static_cast<UINT>(width), static_cast<UINT>(height),
                scale, appearance, palette, hover, false, 0, merged, settings.foregroundAppNameCentered, &contentLayout);
            const auto drawResult = context->EndDraw(); context->SetTarget(nullptr); Require(contentResult); Require(drawResult);
            CheckLayout(text, items, contentLayout, width, height, scale, merged, true, settings.foregroundAppNameCentered);
            if (missingReadouts && !merged)
                Require(IsRectEmpty(&Item(items, "diskIo").bounds) && IsRectEmpty(&Item(items, "traffic").bounds),
                    "unavailable compact rates must leave no blank layout cells or hit targets");
            if (preset == "percentage-merged")
            {
                auto percentItems = items;
                const auto cpu = static_cast<std::size_t>(&Item(items, "cpu") - items.data());
                percentItems[cpu].alternateReadingIndex = 0;
                StatusBarDrawResources typography;
                Require(typography.PrepareText(text, scale));
                const auto arrange = [&](std::vector<StatusBarItem>& samples) {
                    auto comparison = contentLayout;
                    Require(ArrangeStatusBarContent(text, typography.format.Get(), typography.readoutDigitAdvance,
                        samples, static_cast<UINT>(width), static_cast<UINT>(height), scale, merged,
                        settings.foregroundAppNameCentered, comparison, true));
                    const auto bounds = samples[cpu].contentBounds;
                    return bounds.right - bounds.left;
                };
                arrange(percentItems);
                Require(EqualRect(&Item(items, "cpu").contentBounds, &Item(percentItems, "cpu").contentBounds),
                    "percentage and Celsius units must take the same space at equal digit counts");
                auto threeDigits = items;
                threeDigits[cpu].readings.front().value = L"100%";
                Require(!SameStatusBarContent(items, threeDigits, height, scale),
                    "a change in the hidden reading's width must update the shared gap");
                auto percentOnly = threeDigits, temperatureOnly = threeDigits;
                percentOnly[cpu].readings.back().value = L"—";
                temperatureOnly[cpu].readings.front().value = L"—";
                const auto minimumWidth = std::max(arrange(percentOnly), arrange(temperatureOnly));
                Require(arrange(threeDigits) == minimumWidth,
                    "a longer percentage in alternating mode must consume compensation before growing the group");
                threeDigits[cpu].alternateReadingIndex = 0;
                Require(arrange(threeDigits) == minimumWidth,
                    "the longer percentage may not move the next group when it becomes visible");
            }
            if(preset=="normal")
            {
                // The production rendered rectangles feed the same resolver
                // used by drag previews and commits. Same presentation key
                // must not turn an icon-to-icon reorder into an unpin.
                const auto pinned=std::find_if(items.begin(),items.end(),[](const auto& item){return item.icon&&!IsRectEmpty(&item.bounds);});
                Require(pinned!=items.end(),"tray reorder fixture has no visible pinned icon");
                const auto insertion=ResolveStatusBarTrayDrop(items,{pinned->bounds.left+1,height/2},5,2);
                Require(insertion&&insertion->pinned&&insertion->before==pinned->icon->key,"dropping on a pinned icon must reorder instead of unpinning");
                auto dropped=settings;tray::Snapshot snapshot;snapshot.icons=data.tray;
                const auto key=data.tray.back().key;
                Require(tray::PlaceIcon(dropped,snapshot,key,insertion->pinned,insertion->before)&&
                    dropped.trayOrder.front()==data.tray.back().persistentKey&&dropped.pinnedTrayItems.size()==2,
                    "tray reorder must preserve both pins and persist the requested order");
                const auto saved=dropped;
                snapshot.icons.erase(snapshot.icons.begin());
                Require(!tray::PlaceIcon(dropped,snapshot,key,true,insertion->before)&&dropped==saved,
                    "a removed insertion target must cancel without changing tray order or pins");
                snapshot.icons=data.tray;
                const auto& overflow=Item(items,"tray");
                const auto folded=ResolveStatusBarTrayDrop(items,{overflow.bounds.left+1,height/2},5,2);
                Require(folded&&!folded->pinned&&tray::PlaceIcon(dropped,snapshot,key,folded->pinned,folded->before)&&
                    dropped.pinnedTrayItems.size()==1,"only the overflow button must unpin the dragged icon");
                // Exercise the real renderer's fallback paths without adding
                // CLI presets or altering the exported normal frame.
                const auto compactLayout = [&](bool date, bool merged, int logicalWidth, float testScale,
                    bool search = true, bool taskView = true, int mergedHeight = 64,
                    bool rightAligned = false, bool seconds = false, bool dockQuickSearch = true,
                    bool percentage = false, bool showDesktop = true) {
                    auto compactSettings = settings; compactSettings.clock = date;
                    compactSettings.showDesktop = showDesktop;
                    compactSettings.batteryPercentage = percentage;
                    compactSettings.timeNotificationRightAligned = rightAligned;
                    compactSettings.clockShowSeconds = seconds;
                    compactSettings.quickSearch = search; compactSettings.taskView = taskView;
                    compactSettings.cpu = compactSettings.memory = compactSettings.gpu = compactSettings.traffic = true;
                    auto compactData = data;
                    if (seconds) compactData.clock = L"2026/09/26   09:09:59";
                    auto compact = BuildStatusBarItems(compactSettings, compactData);
                    Require(std::any_of(compact.begin(), compact.end(), [](const auto& item) { return item.key == "clock"; }) == date,
                        "the existing date visibility flag must be respected");
                    Require(std::any_of(compact.begin(), compact.end(), [](const auto& item) { return item.key == "quickSearch"; }) == search,
                        "merged presentation must not rewrite the stored standalone search choice");
                    Require(std::any_of(compact.begin(), compact.end(), [](const auto& item) { return item.key == "taskView"; }) == taskView,
                        "Task View must respect its visibility setting in both bar layouts");
                    const UINT testWidth = static_cast<UINT>(std::lround(logicalWidth * testScale));
                    const UINT testHeight = static_cast<UINT>(std::lround((merged ? mergedHeight : 32) * testScale));
                    ComPtr<ID2D1Bitmap1> scratch;
                    Require(context->CreateBitmap(D2D1::SizeU(testWidth, testHeight), nullptr, 0, targetProperties, &scratch));
                    context->SetTarget(scratch.Get()); context->SetTransform(D2D1::Matrix3x2F::Identity());
                    context->BeginDraw(); context->Clear(D2D1::ColorF(0, 0.f));
                    std::optional<std::size_t> desktopIndex;
                    for (std::size_t i = 0; i < compact.size(); ++i)
                        if (compact[i].action == StatusBarAction::ShowDesktop) desktopIndex = i;
                    Require(desktopIndex.has_value() == showDesktop, "show-desktop target must respect the setting");
                    StatusBarContentLayout compactPlacement;
                    const auto content = DrawStatusBarContent(context.Get(), text, compact, testWidth, testHeight,
                        testScale, appearance, palette, desktopIndex, desktopIndex.has_value(), desktopIndex.value_or(0),
                        merged, compactSettings.timeNotificationRightAligned,
                        &compactPlacement, dockQuickSearch);
                    const auto end = context->EndDraw(); context->SetTarget(nullptr); Require(content); Require(end);
                    const auto dockCenter = compactPlacement.dockCenter;
                    const auto& controls = Item(compact, "controlCenter").bounds;
                    const bool notificationFits = !merged || static_cast<LONG>(testWidth) - dockCenter.right >=
                        static_cast<LONG>(std::ceil(28.f * testScale)) + controls.right - controls.left;
                    CheckLayout(text, compact, compactPlacement, static_cast<int>(testWidth), static_cast<int>(testHeight), testScale, merged,
                        notificationFits, rightAligned, dockQuickSearch);
                    if (desktopIndex)
                    {
                        // Inspect the actual content surface, including hover and
                        // keyboard focus, rather than relying on empty glyph text.
                        ComPtr<ID2D1Bitmap1> edgeReadback;
                        const auto read = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ |
                            D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format, 96, 96);
                        Require(context->CreateBitmap(D2D1::SizeU(testWidth, testHeight), nullptr, 0, read, &edgeReadback));
                        Require(edgeReadback->CopyFromBitmap(nullptr, scratch.Get(), nullptr));
                        D2D1_MAPPED_RECT edgeMapped{}; Require(edgeReadback->Map(D2D1_MAP_OPTIONS_READ, &edgeMapped));
                        bool invisible = true;
                        const auto& bounds = compact[*desktopIndex].bounds;
                        for (LONG y = bounds.top; y < bounds.bottom; ++y)
                        {
                            const auto* row = reinterpret_cast<const std::uint32_t*>(
                                edgeMapped.bits + static_cast<std::size_t>(y) * edgeMapped.pitch);
                            for (LONG x = bounds.left; x < bounds.right; ++x)
                                invisible = invisible && (row[x] >> 24) == 0;
                        }
                        edgeReadback->Unmap();
                        Require(invisible, "show desktop must not paint a button, strip, hover fill or focus outline");
                    }
                    else Require(!HitTestStatusBarItems(compact,
                        {static_cast<LONG>(testWidth) - 1, static_cast<LONG>(testHeight) / 2}),
                        "disabled show-desktop edge must return to blank-area behavior");
                    if (search && (!merged || !dockQuickSearch) && logicalWidth >= 640)
                    {
                        const auto& entry = Item(compact, "quickSearch");
                        const auto invocation = ResolveStatusBarInvocation(compact,
                            static_cast<std::size_t>(&entry - compact.data()), false);
                        Require(!IsRectEmpty(&entry.bounds) && invocation &&
                            invocation->action == StatusBarAction::QuickSearch,
                            "status bar must retain its search target when Dock does not provide one");
                    }
                    if (taskView && logicalWidth >= 640)
                    {
                        const auto& entry = Item(compact, "taskView");
                        const auto invocation = ResolveStatusBarInvocation(compact,
                            static_cast<std::size_t>(&entry - compact.data()), false);
                        Require(entry.bounds.right - entry.bounds.left == static_cast<LONG>(std::ceil(28.f * testScale)) &&
                            invocation && invocation->action == StatusBarAction::TaskView,
                            "Task View must retain a complete independent hit target and keyboard action");
                    }
                    if (date && ((!rightAligned && logicalWidth <= 280) || (merged && logicalWidth <= 320)))
                        Require(IsRectEmpty(&Item(compact, "clock").bounds),
                            "crowded date must yield as a whole while its notification target remains available");
                };
                for (const float rightScale : {.75f, 1.f, 1.5f, 2.f, 3.f})
                {
                    compactLayout(true, false, 1920, rightScale, true, true, 64, true, true);
                    compactLayout(true, false, 640, rightScale, true, true, 64, true, true);
                    compactLayout(true, false, 320, rightScale, true, true, 64, true, true);
                    compactLayout(false, false, 640, rightScale, true, true, 64, true);
                    compactLayout(true, true, 1920, rightScale, true, true, 64, false, true);
                    compactLayout(true, true, 1920, rightScale, true, true, 64, true, true);
                    compactLayout(true, true, 1920, rightScale, true, true, 64, false, true, false);
                    compactLayout(true, true, 1920, rightScale, false, true, 64, false, true, false);
                }
                compactLayout(false, false, 640, scale);
                compactLayout(true, false, 1920, scale, true, true, 64, false, false, true, false, false);
                compactLayout(true, true, 1920, scale, true, true, 64, false, false, true, false, false);
                compactLayout(false, false, 640, scale, false);
                compactLayout(false, true, 640, scale);
                compactLayout(false, true, 640, scale, false);
                compactLayout(false, false, 640, scale, true, false);
                compactLayout(false, true, 640, scale, true, false);
                compactLayout(true, true, 640, scale);
                compactLayout(true, true, 480, 1.5f * scale);
                compactLayout(true, true, 1920, 1.25f * scale);
                compactLayout(true, true, 1920, 3.f);
                // Use the real renderer at compact/tall merged heights and
                // fractional DPI: line height, measured width and hit targets
                // must fit the compact bar rather than merely changing text.
                for (const float testScale : {1.f, 1.25f, 1.5f, 3.f})
                    for (const int mergedHeight : {32, 39, 40, 48})
                        compactLayout(true, true, 1920, testScale, true, true, mergedHeight);
                compactLayout(true, true, 320, 3.f);
                compactLayout(true, true, 240, 3.f);
                compactLayout(true, false, 320, scale);
                compactLayout(true, false, 280, scale);
                for (const float percentageScale : {.75f, 1.f, 1.25f, 1.5f, 2.f, 3.f})
                    for (const int logicalWidth : {320, 640, 1920})
                    {
                        compactLayout(true, false, logicalWidth, percentageScale, true, true, 64, false, false, true, true);
                        compactLayout(true, false, logicalWidth, percentageScale, true, true, 64, true, false, true, true);
                        compactLayout(true, true, logicalWidth, percentageScale, true, true, 40, false, false, true, true);
                    }
            }
            if (preset == "information" && width >= 1800 * scale)
                for (const auto* key : {"cpu", "memory", "gpu", "traffic", "processorPower", "diskIo"})
                    Require(!IsRectEmpty(&Item(items, key).bounds), "information disappeared despite sufficient status bar width");
            if (settings.memory)
                Require(Item(items, "memory").text.starts_with(L"RAM "),
                    "the compact memory readout must use RAM in every locale");
            if (preset == "information") infoItems = items;
            if (preset == "updated")
            {
                Require(infoItems.size() == items.size(), "sample changed status bar item count");
                auto restored = BuildStatusBarItems(settings, data);
                Require(RestoreStatusBarContentLayout(restored, infoItems, merged, true),
                    "equal digit counts and units must retain measured positions");
                auto differentWidth = data;
                differentWidth.cpu->usagePercent = 100;
                auto reflow = BuildStatusBarItems(settings, differentWidth);
                Require(!RestoreStatusBarContentLayout(reflow, infoItems, merged, true),
                    "a changed digit count must remeasure the metric");
                for (std::size_t i = 0; i < items.size(); ++i)
                {
                    const auto& item = items[i];
                    const auto& before = infoItems[i].bounds;
                    if (!item.left)
                        Require(EqualRect(&before, &item.bounds) != FALSE, "left readout changes shifted a center or right item");
                    else if (IsStatusBarMetric(item.action))
                        Require(EqualRect(&before, &item.bounds), "equal-width monitoring digits shifted a readout");
                }
            }
            ComPtr<ID2D1Bitmap1> readback;
            const auto readProperties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format, 96, 96);
            Require(context->CreateBitmap(size, nullptr, 0, readProperties, &readback));
            Require(readback->CopyFromBitmap(nullptr, target.Get(), nullptr));
            D2D1_MAPPED_RECT mapped{}; Require(readback->Map(D2D1_MAP_OPTIONS_READ, &mapped));
            std::vector<std::uint32_t> pixels(static_cast<std::size_t>(request.canvasWidth) * request.canvasHeight);
            for (int y = 0; y < request.canvasHeight; ++y)
                std::memcpy(pixels.data() + static_cast<std::size_t>(y) * request.canvasWidth,
                    mapped.bits + static_cast<std::size_t>(y) * mapped.pitch, static_cast<std::size_t>(request.canvasWidth) * 4);
            readback->Unmap();
            if (!Item(items, "controlCenter").batteryPercentageText.empty())
            {
                const auto& controls = Item(items, "controlCenter").bounds;
                const int textLeft = left + controls.left + static_cast<int>(std::ceil(84.f * scale));
                int textInk = 0;
                for (int py = top + controls.top + 1; py < top + controls.bottom - 1; ++py)
                    for (int px = textLeft; px < left + controls.right - static_cast<int>(std::floor(4.f * scale)); ++px)
                    {
                        const auto pixel = pixels[static_cast<std::size_t>(py) * request.canvasWidth + px];
                        const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
                        if ((pixel >> 24) > 128 && std::abs(r - g) < 20 && std::abs(g - b) < 20 &&
                            (appearance.contentTheme == 1 ? r < 150 : r > 140)) ++textInk;
                    }
                Require(textInk > 0, "enabled battery percentage must produce visible text to the right of its icon");
            }
            if (preset == "input-icon")
            {
                const auto& trayIcon = *std::find_if(items.begin(), items.end(), [](const auto& item) { return item.icon.has_value(); });
                const auto& bounds = trayIcon.bounds;
                int minX = request.canvasWidth, minY = request.canvasHeight, maxX = -1, maxY = -1;
                for (int py = top + bounds.top; py < top + bounds.bottom; ++py)
                    for (int px = left + bounds.left; px < left + bounds.right; ++px)
                    {
                        const auto pixel = pixels[static_cast<std::size_t>(py) * request.canvasWidth + px];
                        const int r = (pixel >> 16) & 255, b = pixel & 255;
                        if ((pixel >> 24) > 128 && b > r + 40)
                        { minX = std::min(minX, px); minY = std::min(minY, py); maxX = std::max(maxX, px); maxY = std::max(maxY, py); }
                    }
                Require(maxX >= minX && maxY >= minY &&
                    std::abs(minX + maxX + 1 - 2 * left - bounds.left - bounds.right) <= 2 &&
                    std::abs(minY + maxY + 1 - 2 * top - bounds.top - bounds.bottom) <= 2,
                    "transparent padding must not displace a tray bitmap's visible shape from its button center");
            }
            if (preset == "normal" || preset == "information" || preset == "scaled" || preset == "merged")
            {
                // Icons retain geometric centering with a small optical
                // descent for the bell. Text follows a fixed font baseline;
                // its changing glyph extents must not be recentered.
                const auto centeredInk = [&](RECT bounds, std::string_view name, bool opticalDescent = false,
                    bool fixedBaselineText = false) {
                    if (IsRectEmpty(&bounds)) return;
                    int minX = request.canvasWidth, minY = request.canvasHeight, maxX = -1, maxY = -1;
                    for (int py = top + bounds.top + 2; py < top + bounds.bottom - 2; ++py)
                        for (int px = left + bounds.left + 1; px < left + bounds.right - 1; ++px)
                        {
                            const auto pixel = pixels[static_cast<std::size_t>(py) * request.canvasWidth + px];
                            const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
                            if ((pixel >> 24) > 128 && std::abs(r - g) < 20 && std::abs(g - b) < 20 &&
                                (appearance.contentTheme == 1 ? r < 150 : r > 140))
                            { minX = std::min(minX, px); minY = std::min(minY, py); maxX = std::max(maxX, px); maxY = std::max(maxY, py); }
                        }
                    Require(maxX >= minX && maxY >= minY, "status bar alignment fixture has no visible ink");
                    if (fixedBaselineText) return;
                    const float dx = static_cast<float>(minX + maxX + 1 - 2 * left - bounds.left - bounds.right) / 2.f;
                    const float dy = static_cast<float>(minY + maxY + 1 - 2 * top - bounds.top - bounds.bottom) / 2.f;
                    const float expectedY = opticalDescent ? scale : 0;
                    if (std::abs(dx) > 1.f || std::abs(dy - expectedY) > 1.f)
                        throw std::runtime_error("status bar visible ink is not centered: " + std::string(name) +
                            " dx=" + std::to_string(dx) + " dy=" + std::to_string(dy));
                };
                for (const auto& item : items)
                {
                    if (item.icon || item.key == "controlCenter" || item.action == StatusBarAction::ShowDesktop) continue;
                    centeredInk(item.bounds, item.key,
                        item.key == "notifications" && item.glyph != status_bar_glyphs::kUnknown,
                        item.key == "foregroundAppName" || item.key == "clock" || IsStatusBarMetric(item.action));
                }
                const auto& controls = Item(items, "controlCenter");
                for (int part = 0; part < 3; ++part)
                {
                    if (controls.controlGlyphs[static_cast<std::size_t>(part)].empty()) continue;
                    auto bounds = controls.bounds;
                    bounds.left += static_cast<LONG>(std::lround(28.f * static_cast<float>(part) * scale));
                    bounds.right = bounds.left + static_cast<LONG>(std::lround(28.f * scale));
                    centeredInk(bounds, part == 0 ? "network" : part == 1 ? "speaker" : "battery");
                }
            }
            if (preset == "normal" || preset == "volume-low" || preset == "volume-zero" || preset == "volume-muted")
            {
                const auto& control = Item(items, "controlCenter").bounds;
                const int speakerLeft = left + control.left + static_cast<int>(std::lround(28.f * scale));
                RECT ink{request.canvasWidth, request.canvasHeight, -1, -1};
                for (int py = top + control.top + 2; py < top + control.bottom - 2; ++py)
                    for (int px = speakerLeft + 1; px < speakerLeft + static_cast<int>(std::lround(28.f * scale)) - 1; ++px)
                    {
                        const auto pixel = pixels[static_cast<std::size_t>(py) * request.canvasWidth + px];
                        const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
                        if ((pixel >> 24) > 128 && std::abs(r - g) < 20 && std::abs(g - b) < 20 &&
                            (appearance.contentTheme == 1 ? r < 150 : r > 140))
                        { ink.left = std::min(ink.left, static_cast<LONG>(px)); ink.top = std::min(ink.top, static_cast<LONG>(py));
                          ink.right = std::max(ink.right, static_cast<LONG>(px)); ink.bottom = std::max(ink.bottom, static_cast<LONG>(py)); }
                    }
                Require(ink.right >= ink.left && ink.bottom >= ink.top, "volume fixture has no speaker pixels");
                if (preset == "normal") fullSpeakerInk = ink;
                else Require(fullSpeakerInk && std::abs(ink.left - fullSpeakerInk->left) <= 1 &&
                    std::abs(ink.top - fullSpeakerInk->top) <= 1 && std::abs(ink.bottom - fullSpeakerInk->bottom) <= 1,
                    "the speaker body must retain its full-volume position when waves change or audio is muted");
            }
            if (preset == "full" || preset == "charging")
            {
                // User-visible contract: green is the charge inside the
                // battery, while the outline remains the neutral foreground.
                const auto& control = Item(items, "controlCenter");
                const float glyphLeft = left + control.bounds.left + 60 * scale;
                const float glyphTop = top + (height - 20 * scale) / 2;
                const int expected = appearance.contentTheme == 1 ? 0x20 : 0xf4;
                int neutralOutline = 0, greenFill = 0;
                for (int py = static_cast<int>(glyphTop + 7 * scale); py < glyphTop + 13 * scale; ++py)
                    for (int px = static_cast<int>(glyphLeft); px < glyphLeft + 17 * scale; ++px)
                    {
                        const auto pixel = pixels[static_cast<std::size_t>(py) * request.canvasWidth + px];
                        const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
                        if (px < glyphLeft + 2 * scale && (pixel >> 24) > 32 &&
                            std::abs(r - expected) < 70 && std::abs(r - g) < 12 && std::abs(g - b) < 12) ++neutralOutline;
                        if (px >= glyphLeft + 3 * scale && px < glyphLeft + 6 * scale &&
                            g > r + 25 && g > b + 15) ++greenFill;
                    }
                Require(neutralOutline > 0 && greenFill > 0,
                    "charging and full batteries need a neutral outline and a green interior");
            }
            if (preset == "normal") normalPixels = pixels;
            if (preset == "repeat") Require(pixels == normalPixels, "identical status bar input produces visible frame differences");
            const auto path = request.outputDirectory / ("status-bar-" + preset + ".png");
            Require(preview_png::Save(path, request.canvasWidth, request.canvasHeight, pixels, result.error), "cannot save status bar preview PNG");
            result.outputs.push_back({request.component, preset, path, false, false, false, false, false, false, 0, width, height, left, top});
        }
        result.ok = true; result.stage = "complete";
    }
    catch (const std::exception& error) { result.error = error.what(); }
    return result;
}
}
