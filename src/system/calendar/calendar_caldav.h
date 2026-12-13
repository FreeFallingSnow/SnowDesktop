#pragma once

#include "calendar_service.h"

#include <stop_token>

namespace snowdesktop::calendar
{
bool NormalizeCalDavUrl(std::wstring& url);
bool IsCalDavCredentials(const std::wstring& username, const std::wstring& password);
std::optional<std::string> DownloadCalDav(const std::wstring& url,
    const std::wstring& username, const std::wstring& password, const std::string& today,
    std::size_t limit, std::stop_token token);
std::optional<std::vector<CalendarEvent>> ParseCalDavCache(const std::string& body,
    const std::string& source, const std::string& today, std::stop_token token);
}
