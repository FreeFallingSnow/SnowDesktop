#pragma once

#include "widget/runtime/widget_host_state.h"

#include <string>

namespace snowdesktop::winui
{

/** Runtime state for an existing layout instance, available without Lua settings. */
struct WidgetSettingsRuntimeStatus
{
    std::wstring name;
    widget_runtime::WidgetHostStateKind kind = widget_runtime::WidgetHostStateKind::Ready;
    widget_runtime::PackageImageQuota imageQuota = widget_runtime::PackageImageQuota::None;
};

} // namespace snowdesktop::winui
