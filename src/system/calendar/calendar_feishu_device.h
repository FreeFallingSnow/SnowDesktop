#pragma once

#include "calendar_feishu_types.h"

#include <functional>
#include <optional>
#include <stop_token>
#include <string_view>

namespace snowdesktop::calendar
{
struct FeishuDeviceApp
{
    std::string id, secret;
};

struct FeishuDeviceToken
{
    std::string access, refresh, scopes;
    int expiresIn = 0;
};

using FeishuDevicePrompt = std::function<void(FeishuDeviceStep, std::wstring)>;

std::string_view FeishuApiHost(FeishuRegion region);
FeishuResult RegisterFeishuDeviceApp(FeishuRegion region, bool tasks,
    FeishuDeviceApp& app, const FeishuDevicePrompt& prompt, std::stop_token stop);
FeishuResult AuthorizeFeishuDeviceApp(FeishuRegion region, bool tasks, const FeishuDeviceApp& app,
    FeishuDeviceToken& token, const FeishuDevicePrompt& prompt, std::stop_token stop);
std::optional<FeishuDeviceToken> RefreshFeishuDeviceToken(FeishuRegion region, const FeishuDeviceApp& app,
    const std::string& refresh, std::stop_token stop);
}
