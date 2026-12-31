#pragma once

#include "system/status_bar/status_bar_settings_types.h"
#include "widget/storage/widget_monitor_settings.h"

#include <string>

namespace snowdesktop::bar_readouts
{
inline const char* Role(BarMonitorRole role)
{
    return role == BarMonitorRole::Last ? "last" : role == BarMonitorRole::Other ? "other" : "first";
}

inline std::string DockKey(const StatusBarReadoutField& field)
{
    return std::string("dock_") + field.key;
}
}
