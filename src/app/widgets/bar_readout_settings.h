#pragma once

#include "system/status_bar/status_bar_settings_types.h"
#include "widget/runtime/widget_engine.h"
#include "widget/storage/widget_monitor_settings.h"

namespace snowdesktop::bar_readouts
{
inline const char* Role(BarMonitorRole role)
{
    return role == BarMonitorRole::Last ? "last" : role == BarMonitorRole::Other ? "other" : "first";
}

inline std::wstring Owner(const WidgetEngine& engine, const std::wstring& id)
{
    auto shared = engine.ModSettingsTarget(id);
    return shared.empty() ? id : shared;
}

// The accelerated bar renderer consumes an ordinary select field. Its
// effective value belongs to the widget, independent of native bar overrides.
inline StatusBarReadoutMode Mode(const WidgetEngine& engine, const std::wstring& id,
    const StatusBarReadoutField& field, BarMonitorRole role, bool* following = nullptr)
{
    const auto owner = Owner(engine, id);
    auto value = engine.RuntimeGetStorageValue(owner, widget_runtime::MonitorStorageKey(field.key, Role(role)));
    const bool inherited = role != BarMonitorRole::First && (value.empty() || value == "follow");
    if (following) *following = inherited;
    if (inherited) value = engine.RuntimeGetStorageValue(owner, field.key);
    return value.size() == 1 && value[0] >= '0' && value[0] - '0' < field.ChoiceCount()
        ? static_cast<StatusBarReadoutMode>(value[0] - '0') : StatusBarReadoutMode::Adaptive;
}

inline StatusBarMonitorLayout Presentation(const WidgetEngine& engine, const std::wstring& id,
    const std::string& choice, BarMonitorRole role)
{
    StatusBarMonitorLayout layout{};
    if (const auto* metric = StatusBarMetricForKey(choice))
        layout.*(metric->readout->layoutMember) = Mode(engine, id, *metric->readout, role);
    return layout;
}
}
