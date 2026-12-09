#pragma once

#include "calendar_feishu_extra_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace snowdesktop::calendar
{
enum class FeishuRegion : std::uint8_t { Feishu, Lark };
enum class FeishuDeviceStep : std::uint8_t { None, Preparing, Register, Authorize };

enum class FeishuAction : std::uint8_t
{
    Authorize, Connect, Disconnect, SelectCalendars, Refresh, Create, Update, Remove, Extra,
    BeginDevice, CancelDevice
};

enum class FeishuResult : std::uint8_t
{
    Ready, Busy, InvalidInput, InvalidCallback, Unavailable, Unauthorized, Failed, SaveFailed,
    LocalRetained, DeviceFailed, DeviceDenied, DeviceExpired, DeviceCancelled
};

struct FeishuCalendarInfo
{
    std::string id;
    std::string name;
    bool writable = false;
    bool operator==(const FeishuCalendarInfo&) const = default;
};

struct FeishuEvent
{
    std::string calendarId, id, title, notes, startDate, endDate;
    std::string rowKey;
    int revision = 0;
    int startMinutes = 0;
    int endMinutes = 0;
    bool allDay = false;
    bool writable = false;
    bool operator==(const FeishuEvent&) const = default;
};

struct FeishuCommand
{
    FeishuAction action = FeishuAction::Refresh;
    std::string appId, appSecret, redirectUri, callback, date, requestId;
    std::string localId;
    int localRevision = 0;
    bool authorizeTasks = false;
    FeishuRegion region = FeishuRegion::Feishu;
    std::vector<std::string> selected;
    FeishuEvent event;
    FeishuExtraCommand extra;
};

struct FeishuSnapshot
{
    std::uint64_t revision = 0;
    bool connected = false;
    bool busy = false;
    FeishuRegion region = FeishuRegion::Feishu;
    FeishuDeviceStep deviceStep = FeishuDeviceStep::None;
    FeishuResult result = FeishuResult::Ready;
    int errorCode = 0;
    std::wstring authorizationUrl;
    std::string date;
    std::string completedRequest;
    FeishuResult completedResult = FeishuResult::Ready;
    std::string completedEventId;
    int completedEventRevision = 0;
    std::vector<FeishuCalendarInfo> calendars;
    std::vector<std::string> selected;
    std::vector<FeishuEvent> events;
    FeishuExtras extra;
};
}
