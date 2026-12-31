#pragma once

#include "calendar_feishu_extra_types.h"
#include "calendar_series_rule.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::calendar
{
enum class FeishuRegion : std::uint8_t { Feishu, Lark };
enum class FeishuDeviceStep : std::uint8_t { None, Preparing, Register, Authorize };

enum class FeishuAction : std::uint8_t
{
    Disconnect, SelectCalendars, Refresh, Create, Update, Remove, Extra,
    BeginDevice, CancelDevice, LoadMonth, LinkLocal
};

enum class FeishuResult : std::uint8_t
{
    Ready, Busy, InvalidInput, Unavailable, Unauthorized, Failed, SaveFailed,
    LocalRetained, DeviceFailed, DeviceDenied, DeviceExpired, DeviceCancelled, Partial, Conflict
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
    int reminderMinutes = -1;
    std::string recurringEventId;
    bool linkable = false;
    bool operator==(const FeishuEvent&) const = default;
};

// Recurring masters end in _0. Instance IDs retain the same UID and
// the original occurrence timestamp even after a move.
inline bool IsFeishuInstanceOf(std::string_view master, std::string_view id)
{
    if (master.size() <= 2 || !master.ends_with("_0") || id.size() > 512) return false;
    const auto prefix = master.substr(0, master.size() - 1);
    return id.starts_with(prefix) && id.size() > prefix.size() && id[prefix.size()] != '0' &&
        id.find_first_not_of("0123456789", prefix.size()) == id.npos;
}

struct FeishuBinding
{
    std::string account;
    std::string calendarId;
    std::string calendarName;
    FeishuRegion region = FeishuRegion::Feishu;
    // An empty date identifies a single event or the recurring master.
    std::map<std::string, std::string> eventIds;
    // A master stays the only whole-series target. Individual overrides
    // retain the instance resolved before moving, keyed by original date.
    std::map<std::string, std::string> occurrenceIds{};
};

struct FeishuCommand
{
    FeishuAction action = FeishuAction::Refresh;
    std::string date, requestId;
    std::string localId;
    int localRevision = 0;
    bool newTenant = false;
    FeishuRegion region = FeishuRegion::Feishu;
    std::vector<std::string> selected;
    FeishuEvent event;
    FeishuExtraCommand extra;
    std::vector<std::string> dates;
    std::string recurrence;
    std::optional<int> reminderMinutes;
    bool bindLocal = false;
    bool wholeSeries = false;
    std::optional<CalendarSeriesRule> rule;
    std::vector<std::string> boundTargets;
    // Filled only by CalendarService after checking the local revision. Keys
    // are original occurrence dates, even when the event was rescheduled.
    // A missing value represents a cancellation. Never supplied over IPC.
    std::map<std::string, std::optional<FeishuEvent>> uploadExceptions;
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
    std::vector<std::string> loadedMonths;
    std::vector<FeishuCalendarInfo> failedCalendars;
    FeishuExtras extra;
};
}
