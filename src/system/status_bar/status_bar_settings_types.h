#pragma once
#include "dock/dock_layout_settings.h"
#include "status_bar_monitor_visibility.h"
#include "theme/bar_monitor_themes.h"
#include "theme/surface_theme_types.h"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop
{
inline constexpr std::string_view kStatusBarLeadingWidgetPrefix = "widget:";
inline constexpr std::string_view kStatusBarMetricWidgetPrefix = "bar-widget:";
inline constexpr std::size_t kMaxStatusBarOrderEntries = 512;

constexpr bool IsStatusBarWidgetOrderKey(std::string_view key, std::string_view prefix) noexcept
{
    if (!key.starts_with(prefix) || key.size() <= prefix.size() || key.size() > 4096) return false;
    for (const unsigned char ch : key.substr(prefix.size()))
        if (ch < 0x20 || ch == 0x7f) return false;
    return true;
}

constexpr bool IsStatusBarLeadingWidgetKey(std::string_view key) noexcept
{
    return IsStatusBarWidgetOrderKey(key, kStatusBarLeadingWidgetPrefix);
}

constexpr bool IsStatusBarMetricWidgetKey(std::string_view key) noexcept
{
    return IsStatusBarWidgetOrderKey(key, kStatusBarMetricWidgetPrefix);
}

struct StatusBarAppearanceRule
{
    bool enabled = false;
    SurfaceTheme theme = [] {
        SurfaceTheme value;
        // Panel appearance persistence stores material fields, not a preset ID.
        value.appearance.backgroundPreset = kAppearancePresetCustom;
        return value;
    }();
    friend bool operator==(const StatusBarAppearanceRule&, const StatusBarAppearanceRule&) = default;
};

enum class StatusBarReadoutMode { Adaptive = 0, SingleLine = 1, Alternating = 2, FirstOnly = 3, SecondOnly = 4 };
inline constexpr const char* kStatusBarReadoutModeLabels[]{
    "statusBar.readoutAdaptive", "statusBar.readoutSingleLine", "statusBar.readoutAlternating"};

struct StatusBarMonitorOverride
{
    bool operator==(const StatusBarMonitorOverride&) const = default;
    std::optional<DockPosition> position;
    std::optional<float> scale;
    std::optional<bool> showOnlyWhenSummoned;
    std::optional<bool> reserveScreenSpace;
    std::optional<int> edgeRevealGesture;
    std::optional<bool> controlCenterSingleIcon;
    std::optional<StatusBarReadoutMode> cpuReadoutMode, memoryReadoutMode, gpuReadoutMode;
    std::optional<StatusBarReadoutMode> trafficReadoutMode, processorPowerReadoutMode, diskIoReadoutMode;

    template <typename Self, typename Visitor>
    static void Visit(Self& value, Visitor&& visit)
    {
        visit("position", value.position);
        visit("scale", value.scale);
        visit("showOnlyWhenSummoned", value.showOnlyWhenSummoned);
        visit("reserveScreenSpace", value.reserveScreenSpace);
        visit("edgeRevealGesture", value.edgeRevealGesture);
        visit("controlCenterSingleIcon", value.controlCenterSingleIcon);
        visit("cpuReadoutMode", value.cpuReadoutMode);
        visit("memoryReadoutMode", value.memoryReadoutMode);
        visit("gpuReadoutMode", value.gpuReadoutMode);
        visit("trafficReadoutMode", value.trafficReadoutMode);
        visit("processorPowerReadoutMode", value.processorPowerReadoutMode);
        visit("diskIoReadoutMode", value.diskIoReadoutMode);
    }
};

struct StatusBarMonitorLayout
{
    DockPosition position = DockPosition::Top;
    float scale = 1.f;
    bool showOnlyWhenSummoned = false;
    bool reserveScreenSpace = true;
    int edgeRevealGesture = 1;
    bool controlCenterSingleIcon = false;
    StatusBarReadoutMode cpuReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode memoryReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode gpuReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode trafficReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode processorPowerReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode diskIoReadoutMode = StatusBarReadoutMode::Adaptive;
    bool operator==(const StatusBarMonitorLayout&) const = default;
};

inline constexpr int kMaxTrayPanelId = 512;
inline constexpr std::size_t kMaxGroupedTrayItems = 512;

struct TrayPanelSettings
{
    int id = 0;
    bool horizontalScroll = false;
    std::vector<std::string> items;
    friend bool operator==(const TrayPanelSettings&, const TrayPanelSettings&) = default;
};

struct StatusBarSettings
{
    static constexpr std::size_t MaxApplications = 128;
    bool enabled = false;
    DockPosition position = DockPosition::Top;
    DockMonitorScope monitorScope = DockMonitorScope::First;
    bool showOnlyWhenSummoned = false;
    bool reserveScreenSpace = true;
    std::vector<std::wstring> summonOnlyWhenMaximizedApps;
    int edgeRevealGesture = 1; // 0=swipe, 1=hover; independent bars default to hover.
    float scale = 1.0f;
    StatusBarMonitorOverride lastMonitorOverride, otherMonitorOverride;
    BarMonitorThemes lastMonitorThemes, otherMonitorThemes;
    int monitorVisibility = kDefaultBarMonitorVisibility;
    SurfaceTheme theme;
    StatusBarAppearanceRule appWindow, maximizedWindow;
    // Retired scenes round-trip under their original JSON keys.
    StatusBarAppearanceRule noWindow;
    StatusBarAppearanceRule legacyShellUi, legacyVisibleWindow;
    bool menu = true, quickSearch = true, taskView = true;
    bool foregroundAppName = false;
    bool foregroundAppNameCentered = false;
    std::string foregroundAppNameBefore;
    std::string foregroundAppNameAfter;
    bool showDesktop = true;
    bool clockSystemPanel = false, controlCenterSystemPanel = false;
    bool clockShowSeconds = false;
    bool timeNotificationRightAligned = false;
    bool clock = true, tray = true, network = true, volume = true, battery = true;
    bool controlCenter = true;
    bool controlCenterSingleIcon = false;
    bool notifications = true;
    bool batteryPercentage = false;
    bool inputMethod = true;
    bool inputMethodSystemPanel = false;
    // Internal file metadata only. Excluded from the settings IPC and control catalog.
    bool pendingReadoutMigration = false;
    bool pendingReadoutModes = false;
    bool cpu = false, memory = false, gpu = false, traffic = false, processorPower = false, diskIo = false;
    StatusBarReadoutMode cpuReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode memoryReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode gpuReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode trafficReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode processorPowerReadoutMode = StatusBarReadoutMode::Adaptive;
    StatusBarReadoutMode diskIoReadoutMode = StatusBarReadoutMode::Adaptive;
    bool cpuTemperature = false, cpuPower = false, cpuFrequency = false;
    bool gpuTemperature = false, gpuPower = false, gpuFrequency = false;
    std::string gpuAdapterId;
    bool audioControls = true, brightnessControls = true, wifiControls = true;
    bool bluetoothControls = true, mediaControls = true, powerControls = true;
    std::vector<std::string> pinnedTrayItems;
    std::vector<std::string> trayOrder;
    bool trayHorizontalScroll = false;
    std::vector<TrayPanelSettings> trayPanels;
    // Only the controls the user has opted into. Controls missing from this
    // list stay hidden; the control-center visibility editor appends them.
    std::vector<std::string> quickControlOrder = {"projection", "hotspot", "airplane", "microphone", "awake", "power"};
    std::vector<std::string> hiddenQuickControls;
    std::vector<std::string> leftOrder = {"menu", "quickSearch", "taskView"};
    std::vector<std::string> rightOrder = {"tray", "cpu", "memory", "gpu", "traffic", "network", "volume", "battery", "controlCenter"};
    std::vector<std::string> metricOrder = {"cpu", "gpu", "memory", "processorPower", "traffic", "diskIo"};
    StatusBarItemMonitorVisibility itemMonitorVisibility;
    friend bool operator==(const StatusBarSettings&, const StatusBarSettings&) = default;

    bool ShowsCpuDetails() const { return cpu || processorPower; }
    bool ShowsGpuDetails() const { return gpu || memory || processorPower; }

    StatusBarMonitorLayout MonitorLayout(BarMonitorRole role) const
    {
        const StatusBarMonitorLayout base{position, scale, showOnlyWhenSummoned, reserveScreenSpace, edgeRevealGesture,
            controlCenterSingleIcon, cpuReadoutMode, memoryReadoutMode, gpuReadoutMode,
            trafficReadoutMode, processorPowerReadoutMode, diskIoReadoutMode};
        if (role == BarMonitorRole::First) return base;
        const auto& value = role == BarMonitorRole::Last ? lastMonitorOverride : otherMonitorOverride;
        return {value.position.value_or(position), value.scale.value_or(scale),
            value.showOnlyWhenSummoned.value_or(showOnlyWhenSummoned),
            value.reserveScreenSpace.value_or(reserveScreenSpace),
            value.edgeRevealGesture.value_or(edgeRevealGesture),
            value.controlCenterSingleIcon.value_or(controlCenterSingleIcon),
            value.cpuReadoutMode.value_or(cpuReadoutMode),
            value.memoryReadoutMode.value_or(memoryReadoutMode),
            value.gpuReadoutMode.value_or(gpuReadoutMode),
            value.trafficReadoutMode.value_or(trafficReadoutMode),
            value.processorPowerReadoutMode.value_or(processorPowerReadoutMode),
            value.diskIoReadoutMode.value_or(diskIoReadoutMode)};
    }
};

struct StatusBarReadoutField
{
    const char* key;
    const char* label;
    StatusBarReadoutMode StatusBarSettings::* member;
    std::optional<StatusBarReadoutMode> StatusBarMonitorOverride::* overrideMember;
    StatusBarReadoutMode StatusBarMonitorLayout::* layoutMember;
    const char* firstOnlyLabel = nullptr;
    const char* secondOnlyLabel = nullptr;

    constexpr int ChoiceCount() const { return firstOnlyLabel ? 5 : 3; }
    constexpr const char* ChoiceLabel(int index) const
    {
        if (index == static_cast<int>(StatusBarReadoutMode::FirstOnly)) return firstOnlyLabel;
        if (index == static_cast<int>(StatusBarReadoutMode::SecondOnly)) return secondOnlyLabel;
        return kStatusBarReadoutModeLabels[index];
    }
};

inline constexpr StatusBarReadoutField kStatusBarCpuReadout{
    "cpuReadoutMode", "statusBar.cpuReadoutMode", &StatusBarSettings::cpuReadoutMode,
    &StatusBarMonitorOverride::cpuReadoutMode, &StatusBarMonitorLayout::cpuReadoutMode,
    "statusBar.readoutUsageOnly", "statusBar.readoutTemperatureOnly"};
inline constexpr StatusBarReadoutField kStatusBarMemoryReadout{
    "memoryReadoutMode", "statusBar.memoryReadoutMode", &StatusBarSettings::memoryReadoutMode,
    &StatusBarMonitorOverride::memoryReadoutMode, &StatusBarMonitorLayout::memoryReadoutMode,
    "statusBar.readoutRamOnly", "statusBar.readoutVramOnly"};
inline constexpr StatusBarReadoutField kStatusBarGpuReadout{
    "gpuReadoutMode", "statusBar.gpuReadoutMode", &StatusBarSettings::gpuReadoutMode,
    &StatusBarMonitorOverride::gpuReadoutMode, &StatusBarMonitorLayout::gpuReadoutMode,
    "statusBar.readoutUsageOnly", "statusBar.readoutTemperatureOnly"};
inline constexpr StatusBarReadoutField kStatusBarTrafficReadout{
    "trafficReadoutMode", "statusBar.trafficReadoutMode", &StatusBarSettings::trafficReadoutMode,
    &StatusBarMonitorOverride::trafficReadoutMode, &StatusBarMonitorLayout::trafficReadoutMode};
inline constexpr StatusBarReadoutField kStatusBarPowerReadout{
    "processorPowerReadoutMode", "statusBar.processorPowerReadoutMode", &StatusBarSettings::processorPowerReadoutMode,
    &StatusBarMonitorOverride::processorPowerReadoutMode, &StatusBarMonitorLayout::processorPowerReadoutMode,
    "statusBar.readoutCpuPowerOnly", "statusBar.readoutGpuPowerOnly"};
inline constexpr StatusBarReadoutField kStatusBarDiskIoReadout{
    "diskIoReadoutMode", "statusBar.diskIoReadoutMode", &StatusBarSettings::diskIoReadoutMode,
    &StatusBarMonitorOverride::diskIoReadoutMode, &StatusBarMonitorLayout::diskIoReadoutMode};

struct StatusBarMetricField
{
    const char* key;
    bool StatusBarSettings::* enabled;
    const StatusBarReadoutField* readout;
    const wchar_t* glyph;
};

inline constexpr StatusBarMetricField kStatusBarMetricFields[] = {
    {"cpu", &StatusBarSettings::cpu, &kStatusBarCpuReadout, L"\uE4AC"},
    {"gpu", &StatusBarSettings::gpu, &kStatusBarGpuReadout, L"\uE4A2"},
    {"memory", &StatusBarSettings::memory, &kStatusBarMemoryReadout, L"\uE9F3"},
    {"processorPower", &StatusBarSettings::processorPower, &kStatusBarPowerReadout, L"\uE4AD"},
    {"traffic", &StatusBarSettings::traffic, &kStatusBarTrafficReadout, L"\uE45F"},
    {"diskIo", &StatusBarSettings::diskIo, &kStatusBarDiskIoReadout, L"\uE6E3"}};

inline constexpr const StatusBarMetricField* StatusBarMetricForKey(std::string_view key)
{
    for (const auto& field : kStatusBarMetricFields)
        if (field.key == key) return &field;
    return nullptr;
}

inline constexpr const StatusBarReadoutField* kStatusBarReadoutFields[]{
    &kStatusBarCpuReadout, &kStatusBarMemoryReadout, &kStatusBarGpuReadout, &kStatusBarTrafficReadout,
    &kStatusBarPowerReadout, &kStatusBarDiskIoReadout};

}
