#pragma once

#include "common/types.h"
#include "system/status_bar/status_bar_settings_types.h"

#include <algorithm>
#include <optional>
#include <span>
#include <vector>

namespace snowdesktop::system_readouts
{
inline constexpr wchar_t kPackage[] = L"b83c5779-ecd2-4945-a7f8-fa10eae8e2cc";

enum class Upgrade { None, RetireOldSwitches, Convert };

// The layout marker survives an empty backup. If only the first of the two
// files was committed, finishing the settings write cannot resurrect items.
constexpr Upgrade PendingUpgrade(bool legacySwitches, bool layoutOwnsReadouts)
{
    if (!legacySwitches) return Upgrade::None;
    return layoutOwnsReadouts ? Upgrade::RetireOldSwitches : Upgrade::Convert;
}

constexpr bool NeedsPlacement(bool enabled, bool present, bool converting, bool explicitlyToggled)
{
    return enabled && !present && (converting || explicitlyToggled);
}

inline bool IsPlacement(const DesktopWidget& entry)
{
    return entry.packageId == kPackage && entry.barPlacement.position == WidgetBarPosition::StatusMixed;
}

// After conversion only actual placements paint. Stale settings must not leave
// a native counter behind when a widget is dragged off the status bar.
inline void SuppressMapped(StatusBarSettings& settings, std::span<const DesktopWidget> widgets)
{
    if (!settings.pendingReadoutMigration)
    {
        for (const auto& metric : kStatusBarMetricFields) settings.*(metric.enabled) = false;
        return;
    }
    for (const auto& entry : widgets)
        if (IsPlacement(entry))
            if (const auto* metric = StatusBarMetricForKey(entry.barPlacement.choice))
                settings.*(metric->enabled) = false;
}

// Rebind existing entries only. An empty upgraded layout is authoritative.
inline void RebindOrder(StatusBarSettings& bar, std::string_view key, const std::string& id)
{
    const auto replacement = std::string(kStatusBarMetricWidgetPrefix) + id;
    if (std::ranges::find(bar.metricOrder, replacement) == bar.metricOrder.end())
    {
        auto at = std::ranges::find(bar.metricOrder, key);
        if (at == bar.metricOrder.end()) bar.metricOrder.push_back(replacement);
        else *at = replacement;
    }
    if (bar.foregroundAppNameBefore == key) bar.foregroundAppNameBefore = replacement;
    if (bar.foregroundAppNameAfter == key) bar.foregroundAppNameAfter = replacement;
}

inline bool ReflectPlacements(StatusBarSettings& settings, std::span<const DesktopWidget> widgets)
{
    bool changed = false;
    for (const auto& metric : kStatusBarMetricFields)
    {
        int visibility = 0;
        bool active = false;
        for (const auto& entry : widgets)
            if (IsPlacement(entry) && entry.barPlacement.choice == metric.key)
            {
                active = true;
                visibility |= entry.barPlacement.visibility;
            }
        if (settings.*(metric.enabled) != active)
        {
            settings.*(metric.enabled) = active;
            changed = true;
        }
        if (!active) continue;
        for (const auto& field : kStatusBarItemMonitorVisibilityFields)
            if (std::string_view(field.key) == metric.key && settings.itemMonitorVisibility.*(field.member) != visibility)
            {
                settings.itemMonitorVisibility.*(field.member) = visibility;
                changed = true;
            }
    }
    return changed;
}

struct PlacementScope
{
    std::size_t index;
    int visibility;
};

// A single placement can move freely. Separate placements retain their roles.
// Work on a copy so both validation and commit see the same disjoint assignment.
constexpr bool AssignScopes(std::span<PlacementScope> placements, int requested)
{
    if (placements.empty()) return true;
    if (placements.size() == 1)
    {
        placements.front().visibility = requested;
        return requested != 0;
    }
    int remaining = requested;
    for (auto& placement : placements)
    {
        placement.visibility &= remaining;
        if (!placement.visibility) return false;
        remaining &= ~placement.visibility;
    }
    placements.front().visibility |= remaining;
    return true;
}

inline std::optional<std::vector<PlacementScope>> PlanScopes(
    std::span<const DesktopWidget> widgets, std::string_view key, int requested)
{
    std::vector<PlacementScope> scopes;
    for (std::size_t i = 0; i < widgets.size(); ++i)
        if (IsPlacement(widgets[i]) && widgets[i].barPlacement.choice == key)
            scopes.push_back({i, widgets[i].barPlacement.visibility});
    if (!AssignScopes(scopes, requested)) return std::nullopt;
    return scopes;
}

struct PlacementChanges
{
    unsigned toggles = 0;
    unsigned scopes = 0;
    explicit operator bool() const { return toggles || scopes; }
};

inline PlacementChanges Changes(const StatusBarSettings& previous, const StatusBarSettings& requested,
    std::span<const DesktopWidget> widgets)
{
    PlacementChanges changes;
    auto actual = requested;
    ReflectPlacements(actual, widgets);
    unsigned bit = 1;
    for (const auto& metric : kStatusBarMetricFields)
    {
        if (previous.*metric.enabled != requested.*metric.enabled &&
            requested.*metric.enabled != actual.*metric.enabled) changes.toggles |= bit;
        if (requested.*metric.enabled)
            for (const auto& field : kStatusBarItemMonitorVisibilityFields)
                if (std::string_view(field.key) == metric.key &&
                    previous.itemMonitorVisibility.*field.member != requested.itemMonitorVisibility.*field.member &&
                    actual.itemMonitorVisibility.*field.member != requested.itemMonitorVisibility.*field.member)
                    changes.scopes |= bit;
        bit <<= 1;
    }
    return changes;
}
}
