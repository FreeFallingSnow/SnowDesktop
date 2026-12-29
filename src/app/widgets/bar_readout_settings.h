#pragma once

#include "system/status_bar/status_bar_settings_types.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "widget/storage/widget_monitor_settings.h"

#include <algorithm>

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

inline std::string DockKey(const StatusBarReadoutField& field)
{
    return std::string("dock_") + field.key;
}

// A package opts in per metric. Existing packages keep their shared mode.
inline std::string ModeKey(const WidgetEngine& engine, const std::wstring& id,
    const StatusBarReadoutField& field, bool dock)
{
    if (dock)
    {
        if (const auto* manifest = widget_runtime::LoadedManifest(&engine, id))
        {
            const auto& keys = manifest->instanceSettings;
            auto key = DockKey(field);
            if (std::find(keys.begin(), keys.end(), key) != keys.end()) return key;
        }
    }
    return field.key;
}

inline StatusBarReadoutMode ReadMode(const WidgetEngine& engine, const std::wstring& owner,
    const StatusBarReadoutField& field, const std::string& key, BarMonitorRole role, bool* following = nullptr)
{
    auto value = engine.RuntimeGetStorageValue(owner, widget_runtime::MonitorStorageKey(key, Role(role)));
    const bool inherited = role != BarMonitorRole::First && (value.empty() || value == "follow");
    if (following) *following = inherited;
    if (inherited) value = engine.RuntimeGetStorageValue(owner, key);
    return value.size() == 1 && value[0] >= '0' && value[0] - '0' < field.ChoiceCount()
        ? static_cast<StatusBarReadoutMode>(value[0] - '0') : StatusBarReadoutMode::Adaptive;
}

inline StatusBarReadoutMode Mode(const WidgetEngine& engine, const std::wstring& id,
    const StatusBarReadoutField& field, BarMonitorRole role, bool dock, bool* following = nullptr)
{
    return ReadMode(engine, Owner(engine, id), field, ModeKey(engine, id, field, dock), role, following);
}

inline StatusBarMonitorLayout Presentation(const WidgetEngine& engine, const std::wstring& id,
    const std::string& choice, BarMonitorRole role, bool dock)
{
    StatusBarMonitorLayout layout{};
    if (const auto* metric = StatusBarMetricForKey(choice))
        layout.*(metric->readout->layoutMember) = Mode(engine, id, *metric->readout, role, dock);
    return layout;
}
}
