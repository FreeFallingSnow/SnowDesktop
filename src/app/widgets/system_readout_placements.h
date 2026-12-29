#pragma once

#include "common/types.h"
#include "system/status_bar/status_bar_settings_types.h"

#include <algorithm>
#include <span>

namespace snowdesktop::system_readouts
{
inline constexpr wchar_t kPackage[] = L"b83c5779-ecd2-4945-a7f8-fa10eae8e2cc";

inline bool IsPlacement(const DesktopWidget& entry)
{
    return entry.packageId == kPackage && entry.barPlacement.position == WidgetBarPosition::StatusMixed;
}

// The general settings switches and the layout describe the same items.
// Keep the switch for the settings UI, omit the duplicate native row only at paint time.
inline void SuppressMapped(StatusBarSettings& settings, std::span<const DesktopWidget> widgets)
{
    for (const auto& entry : widgets)
        if (IsPlacement(entry))
            if (const auto* metric = StatusBarMetricForKey(entry.barPlacement.choice))
                settings.*(metric->enabled) = false;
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
}
