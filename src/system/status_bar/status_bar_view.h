#pragma once
#include "status_bar.h"
#include "status_bar_layout.h"
#include "status_bar_widgets.h"
#include "system/tray/tray_service.h"
#include "widget/data/widget_system_data_provider.h"
#include "status_bar_battery.h"
#include "status_bar_notification.h"
#include "status_bar_input_method.h"
#include <d2d1_1.h>
#include <optional>
#include <array>
#include <span>
#include <string_view>
#include <memory>
#include <dwrite.h>
#include <wrl/client.h>

struct IDCompositionSurface;

namespace snowdesktop
{
struct StatusBarReading
{
    std::wstring label;
    std::wstring value;
};

struct StatusBarItem
{
    std::wstring text;
    StatusBarAction action;
    RECT bounds{};
    std::optional<tray::Icon> icon;
    std::string key;
    std::wstring glyph, tip;
    bool left = false;
    std::array<std::wstring, 3> controlTips;
    std::array<std::wstring, 3> controlGlyphs;
    StatusBarBatteryTone batteryTone = StatusBarBatteryTone::Normal;
    int batteryLevel = -1;
    bool flipGlyph = false;
    bool batteryPluggedIn = false;
    std::optional<status_bar_input_method::ProfileIcon> inputIcon;
    RECT contentBounds{}; // Full cell of a scrollable item; bounds is the visible hit target.
    std::wstring batteryPercentageText;
    StatusBarReadoutMode readoutMode = StatusBarReadoutMode::Adaptive;
    std::vector<StatusBarReading> readings;
    std::size_t alternateReadingIndex = 0;
    std::optional<StatusBarWidgetItem> widget;
    bool gameModeMasked = false;
};

inline constexpr wchar_t kStatusBarDesktopAppName[] = L"SnowDesktop";

// Data boundary only: no HWND, sampling, Explorer or device operations.
struct StatusBarSnapshot
{
    std::wstring clock;
    std::optional<widget_runtime::WidgetCpuDataSnapshot> cpu;
    std::optional<widget_runtime::WidgetMemoryDataSnapshot> memory;
    std::optional<widget_runtime::WidgetGpuDataSnapshot> gpu;
    std::optional<widget_runtime::WidgetNetworkTrafficDataSnapshot> traffic;
    std::optional<widget_runtime::WidgetStorageIoDataSnapshot> diskIo;
    std::optional<widget_runtime::WidgetNetworkStatusDataSnapshot> network;
    std::optional<system_control::Snapshot> wifi;
    status_bar_notification::Snapshot notifications;
    std::optional<widget_runtime::WidgetAudioOutputVolumeDataSnapshot> audio;
    std::optional<widget_runtime::WidgetAudioOutputDefaultDataSnapshot> audioDevice;
    std::optional<widget_runtime::WidgetPowerDataSnapshot> power;
    std::vector<tray::Icon> tray;
    bool trayExpanded = false;
    status_bar_input_method::Snapshot inputMethod;
    std::wstring foregroundAppName = kStatusBarDesktopAppName;
    std::optional<widget_runtime::WidgetCpuTelemetryDataSnapshot> cpuTelemetry;
    std::optional<widget_runtime::WidgetGpuTelemetryDataSnapshot> gpuTelemetry;
    std::uint64_t readoutPhase = 0;
};
struct StatusBarPalette
{
    bool highContrast = false;
    D2D1_COLOR_F background{}, foreground{}, highlight{}, highlightText{};
};
// A horizontal Dock uses the same readout layout, labels and text metrics as the wide strip.
int DockReadout(IDWriteFactory*, widget_runtime::WidgetSystemDataProvider*, const std::string&,
    const StatusBarSettings&, const StatusBarMonitorLayout&, UINT dpi, int height,
    ID2D1DeviceContext* = nullptr, RECT bounds = {}, D2D1_COLOR_F color = {}, bool vertical = false);
void ApplyWidgetReadouts(std::vector<StatusBarItem>&, const StatusBarSettings&,
    const StatusBarSnapshot&, const StatusBarMonitorLayout&);
std::vector<StatusBarItem> BuildStatusBarItems(const StatusBarSettings&, const StatusBarSnapshot&,
    std::span<const std::string> previewMetricOrder = {}, const StatusBarMonitorLayout* monitorLayout = nullptr,
    std::span<const std::string> previewLeftOrder = {});
void ApplyStatusBarAppNameOrder(std::vector<StatusBarItem>&, std::string_view before, std::string_view after,
    bool hideDuplicateQuickSearch);
void AppendStatusBarWidgetItems(std::vector<StatusBarItem>&, std::vector<StatusBarWidgetItem>,
    bool merged, std::span<const std::string> metricOrder = {}, std::span<const std::string> leftOrder = {});
inline constexpr std::string_view kStatusBarWidgetDropPreviewKey = "widget-drop-preview";
std::optional<BarWidgetDropTarget> ResolveStatusBarWidgetDropTarget(
    std::span<const StatusBarItem>, POINT, const StatusBarContentLayout&, WidgetBarPosition);
std::size_t InsertStatusBarWidgetDropPreview(std::vector<StatusBarItem>&,
    const BarWidgetDropTarget&, std::wstring_view sourceId);
bool SameStatusBarContent(const std::vector<StatusBarItem>&, const std::vector<StatusBarItem>&,
    UINT height = 0, float scale = 1.f);
bool SameStatusBarPalette(const StatusBarPalette&, const StatusBarPalette&);
// Reuse only a complete, reliable layout with identical extent inputs. A
// rejection does not change any geometry; variable reservations arrange again.
bool RestoreStatusBarContentLayout(std::vector<StatusBarItem>&,
    const std::vector<StatusBarItem>& previous, bool mergedDock, bool frameReusable);
// Compare two arranged frames. A different previous tray viewport is needed
// only when reflow moved its clipping edge. Paint bounds include the ink fringe.
std::vector<RECT> StatusBarContentDamage(const std::vector<StatusBarItem>&,
    const std::vector<StatusBarItem>& previous, UINT width, UINT height, float scale,
    const StatusBarTrayScroll&, RECT additional = {}, std::optional<RECT> previousTrayViewport = {});
inline std::size_t StatusBarControlPart(float localDip, bool hasBattery = true)
{ return localDip < 28 ? 0 : (localDip < 56 || !hasBattery) ? 1 : 2; }
inline std::optional<std::size_t> HitTestStatusBarItems(const std::vector<StatusBarItem>& items, POINT point)
{
    for (std::size_t index = 0; index < items.size(); ++index)
        if (!items[index].gameModeMasked && (!items[index].widget || !items[index].widget->id.empty()) &&
            PtInRect(&items[index].bounds, point)) return index;
    return {};
}
// Owned by one status-bar window, on its drawing thread. A null resources
// argument below retains the complete uncached reference/fallback path.
struct StatusBarDrawResources
{
    struct Bitmap
    {
        Microsoft::WRL::ComPtr<ID2D1Bitmap> image;
        RECT ink{};
    };
    struct Entry
    {
        std::string key;
        std::optional<tray::Identity> identity;
        DWORD width = 0, height = 0;
        std::vector<std::uint32_t> pixels;
        Bitmap bitmap;
    };
    static constexpr std::size_t MaximumBitmaps = 128;
    Microsoft::WRL::ComPtr<IDWriteFactory> factory;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format, iconFormat, batteryFormat;
    Microsoft::WRL::ComPtr<IDWriteFontFace> iconFace;
    std::shared_ptr<const void> fontSelection;
    std::uint64_t fontRevision = 0;
    float scale = 0, dpiX = 0, dpiY = 0;
    float readoutDigitAdvance = 0.f;
    Microsoft::WRL::ComPtr<ID2D1Device> device;
    std::vector<Entry> bitmaps;
    // Cumulative resource operations, also observable by offscreen regression.
    std::uint64_t fontBuilds = 0, faceLookups = 0, bitmapBuilds = 0, inkScans = 0;
    ~StatusBarDrawResources() { Reset(); }
    bool TextMatches(IDWriteFactory*, float) const;
    // A hover can recover a missing face without changing the external key.
    // Partial content must still match the last complete frame's resources.
    bool FrameTextMatches(IDWriteFactory*, float, std::uint64_t generation) const;
    void RetainIcons(const std::vector<StatusBarItem>&);
    // Prepare one frame's font snapshot without opening a surface draw.
    HRESULT PrepareText(IDWriteFactory*, float);
    // Prepare the complete item set before reading images, including on a
    // partial draw; resource ownership follows items rather than dirty bounds.
    HRESULT Prepare(ID2D1DeviceContext*, IDWriteFactory*, float, const std::vector<StatusBarItem>&, bool keepPreparedText = false);
    Bitmap BitmapFor(ID2D1DeviceContext*, const StatusBarItem&);
    void Reset();
};

inline bool IsStatusBarMetric(StatusBarAction action)
{
    using Action = StatusBarAction;
    return action == Action::Cpu || action == Action::Memory || action == Action::Gpu ||
        action == Action::Traffic || action == Action::ProcessorPower || action == Action::DiskIo;
}

inline bool IsStatusBarMetricOrderItem(const StatusBarItem& item)
{
    return IsStatusBarMetric(item.action) ||
        (item.widget && item.widget->position == WidgetBarPosition::StatusMixed && !item.widget->id.empty());
}

inline bool IsStatusBarLeadingButton(const StatusBarItem& item)
{
    using Action = StatusBarAction;
    return item.action == Action::SystemMenu || item.action == Action::QuickSearch ||
        item.action == Action::TaskView;
}

inline bool IsStatusBarLeadingOrderItem(const StatusBarItem& item)
{
    return IsStatusBarLeadingButton(item) ||
        (item.widget && item.widget->position == WidgetBarPosition::StatusLeading && !item.widget->id.empty());
}

inline bool IsStatusBarAppNameOrderAnchor(const StatusBarItem& item)
{
    if (!item.left) return false;
    if (item.widget && item.action == StatusBarAction::None)
        return IsStatusBarLeadingWidgetKey(item.key) || IsStatusBarMetricWidgetKey(item.key);
    return IsStatusBarLeadingOrderItem(item) || IsStatusBarMetricOrderItem(item);
}

inline bool IsStatusBarLeadingAppName(const StatusBarItem& item)
{
    return item.left && item.action == StatusBarAction::MenuForegroundAppName;
}

bool StatusBarAppNameBordersOrderLane(std::span<const StatusBarItem> items,
    std::size_t appName, bool buttons);

HRESULT ApplyStatusBarReadoutDigitSpacing(IDWriteTextLayout*, std::wstring_view, float digitAdvance);
bool StatusBarMetricUsesTwoLines(const StatusBarItem&, UINT height, float scale);
std::wstring StatusBarDisplayText(const StatusBarItem&, UINT height, float scale, bool mergedDock);

// Arrange without starting a surface draw, so geometry and drop previews are
// final before any window begins drawing. format is the prepared body format.
// frameReusable is false after recoverable measurement/drawing fallbacks;
// their existing pixels and success result remain unchanged.
HRESULT ArrangeStatusBarContent(IDWriteFactory*, IDWriteTextFormat*, float readoutDigitAdvance, std::vector<StatusBarItem>&,
    UINT width, UINT height, float scale, bool mergedDock, bool timeNotificationRightAligned,
    StatusBarContentLayout&, bool dockQuickSearch, bool* frameReusable = nullptr);
// A successful retained-layout check updates only tray cells. Rejection leaves
// every item untouched and requires complete arrangement.
bool UpdateStatusBarTrayScrollLayout(std::vector<StatusBarItem>&, LONG previousOffset, const StatusBarTrayScroll&, bool frameReusable);
RECT StatusBarTrayScrollDamage(const std::vector<StatusBarItem>&, std::optional<std::size_t> previousHover,
    RECT viewport, const std::optional<RECT>& before, const std::optional<RECT>& after, UINT width, UINT height);
enum class StatusBarDropIndicatorStyle
{
    Tray,
    Widget,
    WidgetMember,
    WidgetStack,
    Metric,
};
void DrawStatusBarDropIndicator(ID2D1DeviceContext*, const std::optional<RECT>&,
    const PersonalizationSettings&, const StatusBarPalette&, UINT dpi, StatusBarDropIndicatorStyle indicatorStyle = StatusBarDropIndicatorStyle::Tray);
std::vector<RECT> StatusBarGameModeMaskBounds(std::span<const StatusBarItem> items, bool mergedDock);
HRESULT DrawStatusBarContentRegion(ID2D1DeviceContext*, POINT, IDWriteFactory*, std::vector<StatusBarItem>&,
    const RECT&, UINT width, UINT height, float scale, const PersonalizationSettings&, const StatusBarPalette&,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused, bool mergedDock,
    StatusBarContentLayout&, const std::optional<RECT>& indicator, UINT dpi, StatusBarDrawResources*,
    bool* frameReusable, bool keepPreparedText, StatusBarDropIndicatorStyle indicatorStyle = StatusBarDropIndicatorStyle::Tray,
    std::string_view placementKey = {});
HRESULT DrawStatusBarContentUpdate(IDCompositionSurface*, IDWriteFactory*, std::vector<StatusBarItem>&,
    RECT damage, UINT width, UINT height, float scale, const PersonalizationSettings&, const StatusBarPalette&,
    std::optional<std::size_t> hovered, bool keyboardFocusVisible, std::size_t focused, bool mergedDock,
    StatusBarContentLayout&, const std::optional<RECT>& indicator, UINT dpi, StatusBarDrawResources* resources = nullptr,
    bool* frameReusable = nullptr, bool keepPreparedText = false);
// Cached draws reuse one prepared text snapshot for the entire damage set.
HRESULT DrawStatusBarContentUpdates(IDCompositionSurface*, IDWriteFactory*, std::vector<StatusBarItem>&,
    std::span<const RECT> damage, UINT width, UINT height, float scale,
    const PersonalizationSettings&, const StatusBarPalette&, std::optional<std::size_t> hovered,
    bool keyboardFocusVisible, std::size_t focused, bool mergedDock, StatusBarContentLayout&,
    const std::optional<RECT>& indicator, UINT dpi, StatusBarDrawResources* resources = nullptr,
    bool* frameReusable = nullptr);

// updateBounds limits drawing to intersecting items and retains their existing
// geometry. Only use it with the layout from a successful full draw.
HRESULT DrawStatusBarContent(ID2D1DeviceContext*, IDWriteFactory*, std::vector<StatusBarItem>&,
    UINT width, UINT height, float scale, const PersonalizationSettings&, const StatusBarPalette&,
    std::optional<std::size_t> hovered = {}, bool keyboardFocusVisible = false, std::size_t focused = 0,
    bool mergedDock = false, bool timeNotificationRightAligned = false, StatusBarContentLayout* contentLayout = nullptr,
    bool dockQuickSearch = true, const RECT* updateBounds = nullptr, StatusBarDrawResources* resources = nullptr,
    bool keepPreparedText = false, bool* frameReusable = nullptr, std::string_view placementKey = {});
// A hover-only update reuses the last successful full layout.
// Empty/noninteractive targets (including Show Desktop) have no painted hover.
std::array<RECT, 2> StatusBarHoverDamage(const std::vector<StatusBarItem>&,
    std::optional<std::size_t> before, std::optional<std::size_t> after, UINT width, UINT height);
// The surface must already have a complete frame. Updates are closed with
// EndDraw but committed by the caller, together with its other visual changes.
HRESULT DrawStatusBarHoverUpdate(IDCompositionSurface*, IDWriteFactory*, std::vector<StatusBarItem>&,
    const std::array<RECT, 2>& damage, UINT width, UINT height, float scale,
    const PersonalizationSettings&, const StatusBarPalette&, std::optional<std::size_t> hovered,
    bool keyboardFocusVisible, std::size_t focused, bool mergedDock, StatusBarContentLayout&,
    StatusBarDrawResources* resources = nullptr, bool* frameReusable = nullptr);
PersonalizationSettings StatusBarFillAppearance(const PersonalizationSettings&);
// The desktop-facing halo occupies space within the existing AppBar allocation.
void DrawStatusBarEdge(ID2D1DeviceContext*, RECT, const PersonalizationSettings&, float scale, DockPosition,
    RECT adjacentDock = {}, bool softenGlassEdge = false, RECT dockLighting = {});
}
