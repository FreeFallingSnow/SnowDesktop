#pragma once

#include "calendar_feishu_extra_types.h"
#include "common/json_value.h"

#include <functional>
#include <optional>
#include <string_view>

namespace snowdesktop::calendar
{
using FeishuRequest = std::function<std::optional<JsonValue>(
    const std::string&, const wchar_t*, const std::string&)>;

enum class FeishuExtraResult { Completed, InvalidInput, Failed };
FeishuExtraResult ApplyFeishuExtra(const FeishuExtraCommand& command,
    FeishuExtras& state, const FeishuRequest& request);
}
