#pragma once

#include <string>
#include <string_view>

namespace snowdesktop::widget_runtime
{
// Public monitor keys also work as declarative field names. The first
// monitor owns the shared setting, other roles can independently follow it.
inline std::string MonitorStorageKey(std::string_view key, std::string_view role)
{
    std::string result(key);
    if (role == "last" || role == "other") result.append("_").append(role);
    else if (role != "first") return {};
    return result;
}
}
