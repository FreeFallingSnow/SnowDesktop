#pragma once

#include <cstddef>
#include <optional>

inline constexpr bool kDefaultDockEnabled = false;
inline constexpr float kDockMinimumScale = 0.50f;
inline constexpr float kDockMaximumScale = 2.00f;
inline constexpr float kDockMinimumEdgeDistanceScale = 0.10f;
inline constexpr float kDockMaximumEdgeDistanceScale = 5.00f;
inline constexpr int kMergedCenterDefaultWidthScalePercent = 100;
inline constexpr int kMergedCenterMinimumWidthScalePercent = 50;
inline constexpr int kMergedCenterMaximumWidthScalePercent = 150;

float ClampDockEdgeDistanceScale(float scale);

int ScaleDockEdgeDistance(int baseMargin, float scale);

float ClampMergedDockIconScale(float scale);

float ClampDockScale(float scale);

enum class DockPosition
{
    Bottom = 0,
    Top = 1,
    Left = 2,
    Right = 3
};

enum class DockMonitorScope
{
    First = 0,
    Last = 1,
    All = 2
};

enum class BarMonitorRole { First, Last, Other };

inline constexpr const char* kBarMonitorRoleLabels[]{
    "settings.bars.monitorScope.first",
    "settings.bars.monitorScope.last",
    "settings.bars.monitorScope.other",
};
inline constexpr int kDefaultBarMonitorVisibility = -1;
inline constexpr int kAllBarMonitorRoles = 7;

constexpr int BarMonitorRoleBit(BarMonitorRole role) noexcept
{
    return 1 << static_cast<int>(role);
}

constexpr int BarMonitorVisibility(DockMonitorScope scope, int mask) noexcept
{
    if (mask >= 0) return mask;
    switch (scope)
    {
    case DockMonitorScope::First: return BarMonitorRoleBit(BarMonitorRole::First);
    case DockMonitorScope::Last: return BarMonitorRoleBit(BarMonitorRole::Last);
    default: return kAllBarMonitorRoles;
    }
}

constexpr bool BarMonitorVisible(DockMonitorScope scope, int mask, BarMonitorRole role,
    std::size_t monitorCount) noexcept
{
    const int roles = monitorCount == 1
        ? BarMonitorRoleBit(BarMonitorRole::First) | BarMonitorRoleBit(BarMonitorRole::Last)
        : BarMonitorRoleBit(role);
    return (BarMonitorVisibility(scope, mask) & roles) != 0;
}

constexpr BarMonitorRole GetBarMonitorRole(std::size_t index, std::size_t count) noexcept
{
    if (index == 0) return BarMonitorRole::First;
    return index + 1 == count ? BarMonitorRole::Last : BarMonitorRole::Other;
}

// The layout-owned part of Dock settings. Appearance, animation, invocation
// shortcuts and Windows taskbar preferences remain independent of layouts.
struct DockLayoutSettings
{
    bool operator==(const DockLayoutSettings&) const = default;

    DockPosition position = DockPosition::Bottom;
    bool edgeAttached = false;
    bool edgeCentered = false;
    bool singleIsland = false;
    // Island-only multiplier; 100% preserves the desktop component margin.
    float edgeDistanceScale = 1.0f;
    DockMonitorScope monitorScope = DockMonitorScope::First;
    bool showWindowsButton = true;
    bool showQuickSearchButton = true;
    bool showFrequentItems = false;
    bool keepWhenDesktopHidden = false;
    bool allowDesktopContentOverlap = false;
    bool reserveScreenSpace = false;
    bool lastMonitorUseHomeSize = true;
    // Independent of page density, Dock icon scale and standalone status scale.
    int mergedBarHeight = 48;
    int mergedCenterWidthScalePercent = kMergedCenterDefaultWidthScalePercent;
    bool showOnlyWhenSummoned = false;
    int frequentItemCount = 3;
    float thicknessScale = 1.0f;
    float mergedIconScale = 1.0f;
    // Only monitor overrides can disable the running area.
    bool showRunningArea = true;
};

struct DockMonitorOverride
{
    bool operator==(const DockMonitorOverride&) const = default;
    std::optional<DockPosition> position;
    std::optional<bool> edgeAttached, edgeCentered, singleIsland;
    std::optional<float> thicknessScale;
    std::optional<bool> showOnlyWhenSummoned, allowDesktopContentOverlap, reserveScreenSpace;
    std::optional<bool> showFrequentItems, keepWhenDesktopHidden, showRunningArea;
    std::optional<int> hoverEffect, launchEffect, windowEffect;
    std::optional<float> hoverScale;

    template <typename Self, typename Visitor>
    static void Visit(Self& value, Visitor&& visit)
    {
        visit("position", value.position);
        visit("edgeAttached", value.edgeAttached);
        visit("edgeCentered", value.edgeCentered);
        visit("singleIsland", value.singleIsland);
        visit("thicknessScale", value.thicknessScale);
        visit("showOnlyWhenSummoned", value.showOnlyWhenSummoned);
        visit("allowDesktopContentOverlap", value.allowDesktopContentOverlap);
        visit("reserveScreenSpace", value.reserveScreenSpace);
        visit("showFrequentItems", value.showFrequentItems);
        visit("keepWhenDesktopHidden", value.keepWhenDesktopHidden);
        visit("showRunningArea", value.showRunningArea);
        visit("hoverEffect", value.hoverEffect);
        visit("hoverScale", value.hoverScale);
        visit("launchEffect", value.launchEffect);
        visit("windowEffect", value.windowEffect);
    }
};

struct DockMonitorLayout : DockLayoutSettings
{
    int hoverEffect = 2;
    float hoverScale = 1.28f;
    int launchEffect = 1;
    int windowEffect = 1;
};

DockLayoutSettings ApplyDockMonitorOverride(DockLayoutSettings base, const DockMonitorOverride& value);

float ResolveDockScale(const DockLayoutSettings& settings, bool merged);
