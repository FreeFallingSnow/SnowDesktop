#include "calendar_service.h"
#include "calendar_subscriptions.h"
#include "calendar_feishu.h"

#include "common/json_value.h"
#include "common/utils.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace snowdesktop::calendar
{
namespace
{
constexpr int kSchemaVersion = 1;
constexpr std::size_t kMaximumEvents = 2000;
constexpr std::size_t kMaximumSeries = 2000;
constexpr std::size_t kMaximumExceptions = 2000;
constexpr std::size_t kMaximumFileBytes =
    32u * 1024u * 1024u;
constexpr std::size_t kMaximumTitleBytes = 512;
constexpr std::size_t kMaximumNotesBytes = 8192;

bool MatchesTemplate(const CalendarEvent& event, const CalendarEvent& base, const std::string& origin)
{
    return event.date == origin && event.title == base.title && event.notes == base.notes &&
        event.allDay == base.allDay && event.startMinutes == base.startMinutes &&
        event.endMinutes == base.endMinutes && event.reminderMinutes == base.reminderMinutes;
}

bool ExceptionLimitReached(const std::vector<CalendarSeries>& series)
{
    std::size_t count = 0;
    for (const auto& item : series)
    {
        count += item.exceptions.size();
        if (count >= kMaximumExceptions) return true;
    }
    return false;
}

std::filesystem::path SeriesPath(const std::filesystem::path& legacy)
{
    return legacy.parent_path() /
        (legacy.stem().wstring() + L"-series.json");
}

long long DaysFromCivil(int year, unsigned month, unsigned day)
{
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(
        year - era * 400);
    const unsigned doy =
        (153 * (month + (month > 2 ? -3 : 9)) + 2) /
            5 +
        day - 1;
    const unsigned doe =
        yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<long long>(era) * 146097 +
        static_cast<long long>(doe) - 719468;
}

DateInfo CivilFromDays(long long days)
{
    days += 719468;
    const long long era =
        (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(
        days - era * 146097);
    const unsigned yoe =
        (doe - doe / 1460 + doe / 36524 -
            doe / 146096) /
        365;
    int year = static_cast<int>(yoe) +
        static_cast<int>(era) * 400;
    const unsigned doy =
        doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned day =
        doy - (153 * mp + 2) / 5 + 1;
    const int month =
        static_cast<int>(mp) + (mp < 10 ? 3 : -9);
    year += month <= 2;
    DateInfo result;
    result.year = year;
    result.month = month;
    result.day = static_cast<int>(day);
    return result;
}

int DaysInMonth(int year, int month)
{
    static constexpr std::array<int, 12> days = {
        31, 28, 31, 30, 31, 30,
        31, 31, 30, 31, 30, 31,
    };
    if (month < 1 || month > 12)
        return 0;
    if (month != 2)
        return days[static_cast<std::size_t>(month - 1)];
    const bool leap =
        year % 4 == 0 &&
        (year % 100 != 0 || year % 400 == 0);
    return leap ? 29 : 28;
}

bool ParseDate(
    const std::string& value, DateInfo& output)
{
    if (value.size() != 10 ||
        value[4] != '-' || value[7] != '-')
        return false;
    for (std::size_t index = 0;
        index < value.size(); ++index)
    {
        if (index == 4 || index == 7)
            continue;
        if (!std::isdigit(
                static_cast<unsigned char>(value[index])))
            return false;
    }
    const int year = std::stoi(value.substr(0, 4));
    const int month = std::stoi(value.substr(5, 2));
    const int day = std::stoi(value.substr(8, 2));
    const int monthDays = DaysInMonth(year, month);
    if (year < 1 || year > 9999 ||
        monthDays == 0 || day < 1 || day > monthDays)
        return false;
    output.year = year;
    output.month = month;
    output.day = day;
    output.daysInMonth = monthDays;
    const long long serial = DaysFromCivil(
        year,
        static_cast<unsigned>(month),
        static_cast<unsigned>(day));
    int weekday = static_cast<int>((serial + 4) % 7);
    if (weekday < 0)
        weekday += 7;
    output.weekday = weekday + 1;
    return true;
}

std::string FormatDate(
    int year, int month, int day)
{
    std::ostringstream output;
    output << std::setfill('0')
        << std::setw(4) << year << '-'
        << std::setw(2) << month << '-'
        << std::setw(2) << day;
    return output.str();
}

std::string FormatDate(const DateInfo& date)
{
    return FormatDate(date.year, date.month, date.day);
}

std::string EscapeJson(std::string_view value)
{
    std::string result;
    result.reserve(value.size() + 8);
    static constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char ch : value)
    {
        switch (ch)
        {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (ch < 0x20)
            {
                result += "\\u00";
                result.push_back(hex[(ch >> 4) & 0x0f]);
                result.push_back(hex[ch & 0x0f]);
            }
            else
            {
                result.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return result;
}

std::string Trim(std::string value)
{
    while (!value.empty() &&
        std::isspace(
            static_cast<unsigned char>(value.front())))
        value.erase(value.begin());
    while (!value.empty() &&
        std::isspace(
            static_cast<unsigned char>(value.back())))
        value.pop_back();
    return value;
}

const JsonValue* Field(
    const JsonValue& object, std::string_view key,
    JsonValue::Type type)
{
    const JsonValue* value = object.Find(key);
    return value && value->type == type ? value : nullptr;
}

bool ReadFeishuBinding(const JsonValue& object, CalendarEvent& event)
{
    const auto* value = object.Find("feishuBinding");
    if (!value) return true;
    const auto safe = [](std::string_view id) {
        return !id.empty() && id.size() <= 512 &&
            std::ranges::none_of(id, [](unsigned char c) { return c <= ' ' || c == 127; });
    };
    const auto* account = Field(*value, "account", JsonValue::Type::String);
    const auto* calendar = Field(*value, "calendarId", JsonValue::Type::String);
    const auto* name = Field(*value, "calendarName", JsonValue::Type::String);
    const auto* region = Field(*value, "region", JsonValue::Type::String);
    const auto* events = Field(*value, "eventIds", JsonValue::Type::Object);
    if (!account || !safe(account->string) || !calendar || !safe(calendar->string) || !name ||
        !region || (region->string != "feishu" && region->string != "lark") ||
        !events || events->object.empty() || events->object.size() > 366)
        return false;
    FeishuBinding binding{account->string, calendar->string, name->string,
        region->string == "lark" ? FeishuRegion::Lark : FeishuRegion::Feishu, {}};
    for (const auto& [date, id] : events->object)
    {
        if ((!date.empty() && !CalendarService::GetDateInfo(date)) ||
            (date.empty() && events->object.size() != 1) || !id.IsString() || !safe(id.string))
            return false;
        binding.eventIds.emplace(date, id.string);
    }
    if (const auto* instances = value->Find("occurrenceIds"))
    {
        const auto master = binding.eventIds.find("");
        if (master == binding.eventIds.end() || !master->second.ends_with("_0") ||
            master->second.size() <= 2 || !instances->IsObject() ||
            instances->object.size() > kMaximumExceptions) return false;
        std::set<std::string> seen;
        for (const auto& [origin, id] : instances->object)
        {
            if (!CalendarService::GetDateInfo(origin) || !id.IsString() || !safe(id.string) ||
                !IsFeishuInstanceOf(master->second, id.string) ||
                !seen.insert(id.string).second || !binding.occurrenceIds.emplace(origin, id.string).second)
                return false;
        }
    }
    event.feishuBinding = std::move(binding);
    return true;
}

void WriteFeishuBinding(std::ostream& output, const CalendarEvent& event)
{
    if (!event.feishuBinding) return;
    const auto& binding = *event.feishuBinding;
    output << ",\"feishuBinding\":{\"account\":\"" << EscapeJson(binding.account) <<
        "\",\"calendarId\":\"" << EscapeJson(binding.calendarId) <<
        "\",\"calendarName\":\"" << EscapeJson(binding.calendarName) <<
        "\",\"region\":\"" << (binding.region == FeishuRegion::Lark ? "lark" : "feishu") << "\",\"eventIds\":{";
    bool first = true;
    for (const auto& [date, id] : binding.eventIds)
    {
        if (!first) output << ',';
        first = false;
        output << '"' << EscapeJson(date) << "\":\"" << EscapeJson(id) << '"';
    }
    if (!binding.occurrenceIds.empty())
    {
        output << "},\"occurrenceIds\":{";
        first = true;
        for (const auto& [date, id] : binding.occurrenceIds)
        {
            if (!first) output << ',';
            first = false;
            output << '"' << EscapeJson(date) << "\":\"" << EscapeJson(id) << '"';
        }
    }
    output << "}}";
}

bool IsAllowedReminder(int minutes)
{
    static constexpr std::array<int, 7> values = {
        -1, 0, 5, 15, 30, 60, 1440,
    };
    return std::find(values.begin(), values.end(), minutes) !=
        values.end();
}

void ApplyFeishuFields(CalendarEvent& event, const FeishuEvent& cloud)
{
    event.title = cloud.title;
    event.date = cloud.startDate;
    event.notes = cloud.notes;
    event.allDay = cloud.allDay;
    event.startMinutes = cloud.startMinutes;
    event.endMinutes = cloud.endMinutes;
    if (IsAllowedReminder(cloud.reminderMinutes)) event.reminderMinutes = cloud.reminderMinutes;
}

bool EventLess(
    const CalendarEvent& left,
    const CalendarEvent& right)
{
    if (left.date != right.date)
        return left.date < right.date;
    if (left.allDay != right.allDay)
        return left.allDay;
    if (left.startMinutes != right.startMinutes)
        return left.startMinutes < right.startMinutes;
    if (left.title != right.title)
        return left.title < right.title;
    return left.id < right.id;
}

long long AbsoluteMinute(
    const std::string& date, int minutes)
{
    DateInfo info;
    if (!ParseDate(date, info))
        return std::numeric_limits<long long>::min();
    return DaysFromCivil(
               info.year,
               static_cast<unsigned>(info.month),
               static_cast<unsigned>(info.day)) *
            1440 +
        minutes;
}

std::string TriggerKey(long long absoluteMinute)
{
    long long day = absoluteMinute / 1440;
    int minutes = static_cast<int>(absoluteMinute % 1440);
    if (minutes < 0)
    {
        minutes += 1440;
        --day;
    }
    const DateInfo date = CivilFromDays(day);
    return FormatDate(date) + "@" +
        std::to_string(minutes);
}
}

CalendarService::CalendarService(
    std::filesystem::path path, Clock clock)
    : path_(std::move(path)),
      subscriptions_(std::make_unique<CalendarSubscriptions>(path_.parent_path() / L"calendar-subscriptions")),
      feishu_(std::make_unique<FeishuCalendar>(path_.parent_path() / L"calendar-feishu.dat")),
      clock_(clock ? std::move(clock) : CurrentLocalNow)
{
}

CalendarService::~CalendarService() = default;

CalendarNow CalendarService::CurrentLocalNow()
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return {
        FormatDate(now.wYear, now.wMonth, now.wDay),
        static_cast<int>(now.wHour) * 60 +
            static_cast<int>(now.wMinute),
    };
}

std::optional<DateInfo> CalendarService::GetDateInfo(
    const std::string& date)
{
    DateInfo result;
    if (!ParseDate(date, result))
        return std::nullopt;
    return result;
}

std::optional<std::string> CalendarService::AddDays(
    const std::string& date, int offset)
{
    DateInfo parsed;
    if (!ParseDate(date, parsed))
        return std::nullopt;
    const long long serial = DaysFromCivil(
        parsed.year,
        static_cast<unsigned>(parsed.month),
        static_cast<unsigned>(parsed.day));
    const DateInfo shifted =
        CivilFromDays(serial + offset);
    if (shifted.year < 1 || shifted.year > 9999)
        return std::nullopt;
    return FormatDate(shifted);
}

bool CalendarService::Load()
{
    subscriptions_->Load();
    feishu_->Load();
    events_.clear();
    series_.clear();
    selectedDate_ = clock_().date;
    if (!GetDateInfo(selectedDate_))
        selectedDate_ = CurrentLocalNow().date;
    startupCheckPending_ = true;
    selectedTracksToday_ = true;
    lastCheckAbsoluteMinute_ = 0;
    nextReminderCheck_ = {};

    std::error_code error;
    if (!std::filesystem::is_regular_file(path_, error))
        return LoadSeries();
    const std::uintmax_t size =
        std::filesystem::file_size(path_, error);
    if (error || size > kMaximumFileBytes)
    {
        QuarantineCorruptFile();
        (void)LoadSeries();
        return false;
    }
    std::ifstream file(path_, std::ios::binary);
    if (!file)
    {
        (void)LoadSeries();
        return false;
    }
    std::ostringstream input;
    input << file.rdbuf();
    file.close();
    if (LoadText(input.str()))
        return LoadSeries();
    QuarantineCorruptFile();
    events_.clear();
    (void)LoadSeries();
    return false;
}

bool CalendarService::LoadText(const std::string& text)
{
    JsonValue root;
    if (!ParseJson(text, root) || !root.IsObject())
        return false;
    const JsonValue* schema =
        Field(root, "schemaVersion", JsonValue::Type::Number);
    const JsonValue* events =
        Field(root, "events", JsonValue::Type::Array);
    if (!schema || !std::isfinite(schema->number) ||
        schema->number != kSchemaVersion ||
        !events ||
        events->array.size() > kMaximumEvents)
        return false;

    std::unordered_set<std::string> ids;
    std::vector<CalendarEvent> loaded;
    loaded.reserve(events->array.size());
    for (const JsonValue& value : events->array)
    {
        if (!value.IsObject())
            return false;
        const JsonValue* id =
            Field(value, "id", JsonValue::Type::String);
        const JsonValue* revision =
            Field(value, "revision", JsonValue::Type::Number);
        const JsonValue* title =
            Field(value, "title", JsonValue::Type::String);
        const JsonValue* date =
            Field(value, "date", JsonValue::Type::String);
        const JsonValue* allDay =
            Field(value, "allDay", JsonValue::Type::Boolean);
        const JsonValue* startMinutes =
            Field(value, "startMinutes", JsonValue::Type::Number);
        const JsonValue* endMinutes =
            Field(value, "endMinutes", JsonValue::Type::Number);
        const JsonValue* notes =
            Field(value, "notes", JsonValue::Type::String);
        const JsonValue* reminderMinutes =
            Field(value, "reminderMinutes", JsonValue::Type::Number);
        const JsonValue* notifiedTrigger =
            Field(value, "notifiedTrigger", JsonValue::Type::String);
        if (!id || !revision || !title || !date || !allDay ||
            !startMinutes || !endMinutes || !notes ||
            !reminderMinutes || !notifiedTrigger ||
            id->string.empty() || ids.contains(id->string))
            return false;
        auto exactInt = [](const JsonValue* value,
            int minimum, int maximum,
            int& output) {
            if (!value || !std::isfinite(value->number) ||
                std::trunc(value->number) != value->number ||
                value->number < minimum ||
                value->number > maximum)
            {
                return false;
            }
            output = static_cast<int>(value->number);
            return true;
        };
        CalendarEvent event;
        event.id = id->string;
        event.title = title->string;
        event.date = date->string;
        event.allDay = allDay->boolean;
        event.notes = notes->string;
        event.notifiedTrigger =
            notifiedTrigger->string;
        if (!exactInt(
                revision, 1,
                std::numeric_limits<int>::max(),
                event.revision) ||
            !exactInt(
                startMinutes, 0, 1439,
                event.startMinutes) ||
            !exactInt(
                endMinutes, 0, 1439,
                event.endMinutes) ||
            !exactInt(
                reminderMinutes, -1, 1440,
                event.reminderMinutes))
        {
            return false;
        }
        std::string validationError;
        if (!ValidateAndNormalize(event, validationError) || !ReadFeishuBinding(value, event))
            return false;
        ids.insert(event.id);
        loaded.push_back(std::move(event));
    }
    events_ = std::move(loaded);
    return true;
}

bool CalendarService::Save() const
{
    std::vector<CalendarEvent> sorted = events_;
    std::sort(sorted.begin(), sorted.end(), EventLess);
    std::ostringstream output;
    output << "{\n  \"schemaVersion\": "
        << kSchemaVersion << ",\n  \"events\": [";
    for (std::size_t index = 0;
        index < sorted.size(); ++index)
    {
        const CalendarEvent& event = sorted[index];
        output << (index == 0 ? "\n" : ",\n")
            << "    {"
            << "\"id\":\"" << EscapeJson(event.id) << "\","
            << "\"revision\":" << event.revision << ','
            << "\"title\":\"" << EscapeJson(event.title) << "\","
            << "\"date\":\"" << EscapeJson(event.date) << "\","
            << "\"allDay\":" << (event.allDay ? "true" : "false") << ','
            << "\"startMinutes\":" << event.startMinutes << ','
            << "\"endMinutes\":" << event.endMinutes << ','
            << "\"notes\":\"" << EscapeJson(event.notes) << "\","
            << "\"reminderMinutes\":" << event.reminderMinutes << ','
            << "\"notifiedTrigger\":\""
            << EscapeJson(event.notifiedTrigger) << '"';
        WriteFeishuBinding(output, event);
        output << '}';
    }
    if (!sorted.empty())
        output << '\n';
    output << "  ]\n}\n";

    std::error_code error;
    std::filesystem::create_directories(
        path_.parent_path(), error);
    const std::filesystem::path temporary =
        path_.wstring() + L".tmp";
    std::ofstream file(
        temporary,
        std::ios::binary | std::ios::trunc);
    if (!file)
        return false;
    const std::string text = output.str();
    file.write(
        text.data(),
        static_cast<std::streamsize>(text.size()));
    file.flush();
    if (!file)
        return false;
    file.close();
    return MoveFileExW(
               temporary.c_str(), path_.c_str(),
               MOVEFILE_REPLACE_EXISTING |
                   MOVEFILE_WRITE_THROUGH) != FALSE;
}

void CalendarService::QuarantineCorruptFile() const
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t suffix[64]{};
    swprintf_s(
        suffix,
        L".corrupt-%04u%02u%02u-%02u%02u%02u.json",
        now.wYear, now.wMonth, now.wDay,
        now.wHour, now.wMinute, now.wSecond);
    const std::filesystem::path quarantine =
        path_.wstring() + suffix;
    MoveFileExW(
        path_.c_str(), quarantine.c_str(),
        MOVEFILE_REPLACE_EXISTING |
            MOVEFILE_WRITE_THROUGH);
}

bool CalendarService::ValidateAndNormalize(
    CalendarEvent& event, std::string& error) const
{
    event.title = Trim(std::move(event.title));
    if (event.title.empty())
    {
        error = "title_required";
        return false;
    }
    if (event.title.size() > kMaximumTitleBytes ||
        event.notes.size() > kMaximumNotesBytes)
    {
        error = "text_too_long";
        return false;
    }
    if (!GetDateInfo(event.date))
    {
        error = "invalid_date";
        return false;
    }
    if (!IsAllowedReminder(event.reminderMinutes))
    {
        error = "invalid_reminder";
        return false;
    }
    if (event.allDay)
    {
        event.startMinutes = 0;
        event.endMinutes = 1439;
        return true;
    }
    if (event.startMinutes < 0 ||
        event.startMinutes > 1439 ||
        event.endMinutes < event.startMinutes ||
        event.endMinutes > 1439)
    {
        error = "invalid_time";
        return false;
    }
    return true;
}

std::optional<CalendarEvent> CalendarService::EventById(const std::string& id, bool includeSubscriptions) const
{
    if (includeSubscriptions && id.starts_with(FeishuEventPrefix))
        return feishu_->EventById(id);
    if (includeSubscriptions && id.starts_with(SubscriptionEventIdPrefix))
        return subscriptions_->EventById(id);
    for (const auto& event : events_)
        if (event.id == id) return event;
    const auto separator = id.find('/');
    if (separator != std::string::npos)
        for (const auto& series : series_)
            if (series.id == id.substr(0, separator))
                return Occurrence(series, id.substr(separator + 1));
    return std::nullopt;
}

std::vector<CalendarEvent> CalendarService::Events(
    const std::string& fromDate,
    const std::string& toDate, bool includeSubscriptions) const
{
    if (!GetDateInfo(fromDate) ||
        !GetDateInfo(toDate) ||
        fromDate > toDate)
        return {};
    std::vector<CalendarEvent> result;
    for (const CalendarEvent& event : events_)
    {
        if (event.date >= fromDate &&
            event.date <= toDate)
            result.push_back(event);
    }
    const auto from = GetDateInfo(fromDate);
    const auto to = GetDateInfo(toDate);
    if (from && to &&
        DaysFromCivil(to->year, to->month, to->day) -
            DaysFromCivil(from->year, from->month, from->day) < 366)
    {
        for (const auto& series : series_)
        {
            for (std::string date = fromDate; date <= toDate;)
            {
                if (auto event = Occurrence(series, date);
                    event && event->date >= fromDate && event->date <= toDate)
                    result.push_back(std::move(*event));
                const auto next = AddDays(date, 1);
                if (!next) break;
                date = *next;
            }
            for (const auto& [origin, exception] : series.exceptions)
            {
                if (origin >= fromDate && origin <= toDate || exception.canceled ||
                    exception.event.date < fromDate || exception.event.date > toDate)
                    continue;
                if (auto event = Occurrence(series, origin))
                    result.push_back(std::move(*event));
            }
        }
    }
    if (includeSubscriptions)
    {
        subscriptions_->AppendEvents(result, fromDate, toDate);
        feishu_->RequestEvents(fromDate, toDate);
        feishu_->AppendEvents(result, fromDate, toDate, BoundFeishuIds(feishu_->AccountKey()));
    }
    std::sort(result.begin(), result.end(), EventLess);
    return result;
}

std::vector<SubscriptionInfo> CalendarService::Subscriptions() const
{
    return subscriptions_->List();
}

std::optional<SubscriptionDetails> CalendarService::SubscriptionDetailsById(const std::string& id) const
{
    return subscriptions_->Details(id);
}

SubscriptionResult CalendarService::ApplySubscription(SubscriptionCommand command)
{
    const auto action = command.action;
    const auto result = subscriptions_->Apply(std::move(command));
    if ((action == SubscriptionAction::Edit || action == SubscriptionAction::Remove) &&
        result == SubscriptionResult::Applied && changedCallback_)
        changedCallback_("events");
    return result;
}

std::optional<FeishuSnapshot> CalendarService::FeishuState(std::uint64_t previous) const
{
    return feishu_->Snapshot(previous);
}

void CalendarService::SetFeishuWakeCallback(std::function<void()> wake)
{
    feishu_->SetWakeCallback(std::move(wake));
}

bool CalendarService::FeishuWakePending() const
{
    return feishu_->WakePending();
}

FeishuResult CalendarService::ApplyFeishu(FeishuCommand command)
{
    if (command.action == FeishuAction::LinkLocal)
        return LinkFeishuEvent(command.localId, command.localRevision).ok ?
            FeishuResult::Ready : FeishuResult::Failed;
    command.boundTargets.clear();
    command.uploadExceptions.clear();
    if (command.bindLocal || !command.localId.empty())
        return StartFeishuLocalMutation(std::move(command));
    return feishu_->Apply(std::move(command));
}

FeishuResult CalendarService::StartFeishuLocalMutation(FeishuCommand command)
{
    const bool creating = command.action == FeishuAction::Create;
    const bool removing = command.action == FeishuAction::Remove;
    if (feishuMutation_) return FeishuResult::Busy;
    if (command.requestId.empty() || (!creating && command.localId.empty()) ||
        (command.wholeSeries && command.localId.empty()) ||
        (!command.localId.empty() && !removing && command.wholeSeries != command.rule.has_value()) ||
        (!creating && !removing && command.action != FeishuAction::Update))
        return FeishuResult::InvalidInput;
    command.dates.clear();
    command.recurrence.clear();
    command.bindLocal = true;
    FeishuLocalMutation pending{command.action, command.requestId, command.localId,
        command.localRevision, command.wholeSeries, {}, {}};
    std::optional<CalendarEvent> original;
    std::optional<CalendarSeries> originalSeries;
    if (!command.localId.empty())
    {
        if (command.wholeSeries)
        {
            originalSeries = SeriesById(command.localId);
            if (originalSeries)
            {
                original = originalSeries->event;
                original->revision = originalSeries->revision;
            }
        }
        else original = EventById(command.localId);
        if (!original || original->revision != command.localRevision)
            return FeishuResult::Conflict;
        if (creating && (original->feishuBinding || !original->seriesId.empty()))
            return FeishuResult::InvalidInput;
    }
    if (creating && !original &&
        (command.rule ? series_.size() >= kMaximumSeries : events_.size() >= kMaximumEvents))
        return FeishuResult::InvalidInput;

    std::string error;
    if (!removing)
    {
        auto& event = pending.event;
        event.title = command.event.title;
        event.date = command.event.startDate;
        event.allDay = command.event.allDay;
        event.startMinutes = command.event.startMinutes;
        event.endMinutes = command.event.endMinutes;
        event.notes = command.event.notes;
        event.reminderMinutes = command.reminderMinutes.value_or(original ? original->reminderMinutes : -1);
        if (original) event.feishuBinding = original->feishuBinding;
        if (command.rule)
        {
            CalendarSeries series;
            series.rule = *command.rule;
            series.event = event;
            if (!ValidateSeries(series, error) || !SetFeishuSeries(command, series))
                return FeishuResult::InvalidInput;
            if (creating && originalSeries)
            {
                for (const auto& [origin, exception] : originalSeries->exceptions)
                {
                    if (!Matches(series.rule, origin)) continue;
                    auto& target = command.uploadExceptions[origin];
                    if (exception.canceled) continue;
                    const auto& local = exception.event;
                    auto& remote = target.emplace();
                    remote.title = local.title;
                    remote.notes = local.notes;
                    remote.startDate = remote.endDate = local.date;
                    remote.allDay = local.allDay;
                    remote.startMinutes = local.startMinutes;
                    remote.endMinutes = local.endMinutes;
                    remote.reminderMinutes = local.reminderMinutes;
                }
            }
            pending.series = std::move(series);
            event = pending.series->event;
        }
        else
        {
            if (!ValidateAndNormalize(event, error) ||
                (!event.allDay && event.endMinutes <= event.startMinutes))
                return FeishuResult::InvalidInput;
            command.event.endDate = command.event.startDate = event.date;
        }
        command.event.title = event.title;
        command.event.startMinutes = event.startMinutes;
        command.event.endMinutes = event.endMinutes;
        if (creating || event.reminderMinutes != original->reminderMinutes)
            command.reminderMinutes = event.reminderMinutes;
        else command.reminderMinutes.reset();
    }

    if (!creating)
    {
        if (!original->feishuBinding || original->feishuBinding->account != feishu_->AccountKey())
            return FeishuResult::Unauthorized;
        const auto& binding = *original->feishuBinding;
        command.event.calendarId = binding.calendarId;
        if (command.wholeSeries)
        {
            if (!removing && (!pending.series ||
                (originalSeries->rule.kind == "dates" && pending.series->rule != originalSeries->rule) ||
                (originalSeries->rule.kind != "dates" && pending.series->rule.kind == "dates")))
                return FeishuResult::InvalidInput;
            if (!removing && originalSeries->rule.kind == "dates")
            {
                command.dates.clear();
                for (const auto& [date, id] : binding.eventIds)
                {
                    if (originalSeries->exceptions.contains(date)) continue;
                    command.dates.push_back(date);
                    command.boundTargets.push_back(id);
                }
            }
            else
            {
                // Feishu can retain edited occurrences after the master is deleted.
                // Delete linked overrides first so a partial failure leaves the master for retry.
                if (removing)
                    for (const auto& target : binding.occurrenceIds)
                        command.boundTargets.push_back(target.second);
                for (const auto& target : binding.eventIds) command.boundTargets.push_back(target.second);
            }
        }
        else if (original->seriesId.empty())
            command.boundTargets.push_back(binding.eventIds.begin()->second);
        else
        {
            const auto& origin = original->occurrenceDate;
            const auto known = binding.occurrenceIds.find(origin);
            // Explicit lists use their original date. Older master-only
            // bindings can still resolve an unambiguous cached instance.
            const auto target = known != binding.occurrenceIds.end()
                ? std::optional{known->second}
                : feishu_->BoundOccurrence(binding, binding.eventIds.contains("") ? original->date : origin);
            if (!target) return FeishuResult::Unavailable;
            command.boundTargets.push_back(*target);
            if (!removing && binding.eventIds.contains(""))
            {
                const auto& master = binding.eventIds.at("");
                if (IsFeishuInstanceOf(master, *target))
                    pending.event.feishuBinding->occurrenceIds[origin] = *target;
            }
        }
        if (command.boundTargets.empty()) return FeishuResult::InvalidInput;
    }
    const auto result = feishu_->Apply(std::move(command));
    if (result == FeishuResult::Ready) feishuMutation_ = std::move(pending);
    return result;
}

void CalendarService::FinishFeishuLocalMutation()
{
    if (!feishuMutation_) return;
    const auto state = feishu_->Snapshot(0);
    if (!state || state->completedRequest != feishuMutation_->request) return;
    auto pending = std::move(*feishuMutation_);
    feishuMutation_.reset();
    auto binding = feishu_->TakeCreatedBinding();
    if (state->completedResult != FeishuResult::Ready) return;

    MutationResult result;
    applyingFeishuMutation_ = true;
    if (pending.action == FeishuAction::Create)
    {
        if (binding)
        {
            pending.event.feishuBinding = binding;
            if (pending.series) pending.series->event.feishuBinding = std::move(binding);
            if (pending.series)
                result = pending.localId.empty() ? CreateSeries(std::move(*pending.series)) :
                    UpdateSeries(pending.localId, pending.revision, std::move(*pending.series));
            else
                result = pending.localId.empty() ? Create(std::move(pending.event)) :
                    Update(pending.localId, pending.revision, std::move(pending.event));
        }
    }
    else if (pending.action == FeishuAction::Remove)
        result = pending.wholeSeries ? RemoveSeries(pending.localId, pending.revision) :
            Remove(pending.localId, pending.revision);
    else
        result = pending.series ? UpdateSeries(pending.localId, pending.revision, std::move(*pending.series)) :
            Update(pending.localId, pending.revision, std::move(pending.event));
    applyingFeishuMutation_ = false;
    feishu_->CompleteLocalMutation(result.id, result.revision, result.ok);
}

bool CalendarService::FeishuOwns(const std::string& id) const
{
    if (applyingFeishuMutation_) return false;
    const auto separator = id.find('/');
    const auto rootId = id.substr(0, separator);
    if (feishuMutation_ && !feishuMutation_->localId.empty() &&
        feishuMutation_->localId.substr(0, feishuMutation_->localId.find('/')) == rootId)
        return true;
    const auto single = std::ranges::find(events_, id, &CalendarEvent::id);
    if (single != events_.end()) return single->feishuBinding.has_value();
    const auto series = std::ranges::find(series_, rootId, &CalendarSeries::id);
    return series != series_.end() && series->event.feishuBinding.has_value();
}

std::map<std::string, std::set<std::string>> CalendarService::BoundFeishuIds(std::string_view account) const
{
    std::map<std::string, std::set<std::string>> ids;
    if (account.empty()) return ids;
    const auto add = [&](const CalendarEvent& event) {
        if (!event.feishuBinding || event.feishuBinding->account != account) return;
        const auto& binding = *event.feishuBinding;
        for (const auto& target : binding.eventIds)
            ids[binding.calendarId].insert(target.second);
    };
    for (const auto& event : events_) add(event);
    for (const auto& series : series_) add(series.event);
    return ids;
}

MutationResult CalendarService::LinkFeishuEvent(const std::string& id, int expectedRevision)
{
    const auto row = feishu_->EventById(id);
    if (!row || !row->remoteLinkable) return {false, id, 0, "readOnly"};
    if (row->revision != expectedRevision) return {false, id, row->revision, "conflict"};
    const auto account = feishu_->AccountKey();
    const auto state = feishu_->Snapshot(0);
    if (account.empty() || !state || !state->connected)
        return {false, id, 0, "remoteUnavailable"};
    const auto cloud = std::ranges::find_if(state->events, [&](const FeishuEvent& event) {
        return event.calendarId == row->remoteCalendarId && event.id == row->remoteEventId;
    });
    if (cloud == state->events.end()) return {false, id, 0, "notFound"};
    for (const auto& event : events_)
    {
        if (!event.feishuBinding || event.feishuBinding->account != account ||
            event.feishuBinding->calendarId != cloud->calendarId)
            continue;
        const auto bound = event.feishuBinding->eventIds.find("");
        if (bound != event.feishuBinding->eventIds.end() && bound->second == cloud->id)
            return {true, event.id, event.revision, {}};
    }
    std::vector<CalendarEvent> unbound;
    feishu_->AppendEvents(unbound, row->date, row->date, BoundFeishuIds(account));
    if (std::ranges::find(unbound, id, &CalendarEvent::id) == unbound.end())
        return {false, id, 0, "alreadyBound"};

    CalendarEvent event;
    ApplyFeishuFields(event, *cloud);
    event.feishuBinding = FeishuBinding{account, cloud->calendarId, WideToUtf8(row->subscriptionName),
        state->region, {{"", cloud->id}}};
    return Create(std::move(event));
}

void CalendarService::SyncFeishuSingleEvents()
{
    const auto account = feishu_->AccountKey();
    const auto state = feishu_->Snapshot(0);
    if (account.empty() || !state || !state->connected ||
        (state->result != FeishuResult::Ready &&
            (state->result != FeishuResult::Partial || state->failedCalendars.empty())))
        return;

    std::map<std::pair<std::string_view, std::string_view>, const FeishuEvent*> known;
    for (const auto& event : state->events)
        if (event.startDate == event.endDate &&
            std::ranges::find(state->failedCalendars, event.calendarId, &FeishuCalendarInfo::id) ==
                state->failedCalendars.end())
            known.try_emplace(std::pair{std::string_view(event.calendarId), std::string_view(event.id)}, &event);
    std::vector<std::pair<std::size_t, CalendarEvent>> previous;
    for (std::size_t index = 0; index < events_.size(); ++index)
    {
        auto& event = events_[index];
        if (!event.feishuBinding || event.feishuBinding->account != account) continue;
        const auto target = event.feishuBinding->eventIds.find("");
        if (target == event.feishuBinding->eventIds.end()) continue;
        const auto remote = known.find({event.feishuBinding->calendarId, target->second});
        if (remote == known.end()) continue;
        auto updated = event;
        ApplyFeishuFields(updated, *remote->second);
        std::string error;
        if (!ValidateAndNormalize(updated, error)) continue;
        const auto timing = [](const CalendarEvent& item) {
            return std::tie(item.date, item.allDay, item.startMinutes, item.endMinutes, item.reminderMinutes);
        };
        const bool scheduleChanged = timing(event) != timing(updated);
        if (!scheduleChanged && event.title == updated.title && event.notes == updated.notes) continue;
        if (event.revision == (std::numeric_limits<int>::max)()) continue;
        if (scheduleChanged) updated.notifiedTrigger.clear();
        ++updated.revision;
        previous.emplace_back(index, std::move(event));
        event = std::move(updated);
    }
    if (!previous.empty() && !Save())
        for (auto& [index, event] : previous) events_[index] = std::move(event);
}

std::vector<CalendarEvent> CalendarService::SingleEvents() const
{
    auto result = events_;
    std::sort(result.begin(), result.end(), EventLess);
    return result;
}

bool CalendarService::MatchesRule(const CalendarSeriesRule& rule,
    const std::string& date)
{
    return Matches(rule, date);
}

bool CalendarService::SetSelectedDate(
    const std::string& date)
{
    if (!GetDateInfo(date))
        return false;
    if (selectedDate_ == date)
    {
        selectedTracksToday_ =
            date == clock_().date;
        return true;
    }
    selectedDate_ = date;
    selectedTracksToday_ =
        date == clock_().date;
    if (changedCallback_)
        changedCallback_("selection");
    return true;
}

MutationResult CalendarService::Create(
    CalendarEvent event)
{
    if (events_.size() >= kMaximumEvents)
        return { false, {}, 0, "event_limit" };
    std::string error;
    if (!ValidateAndNormalize(event, error))
        return { false, {}, 0, error };
    event.id = GenerateId();
    if (event.id.empty())
        return { false, {}, 0, "id_failed" };
    event.revision = 1;
    event.notifiedTrigger.clear();
    events_.push_back(event);
    if (!Save())
    {
        events_.pop_back();
        return { false, {}, 0, "save_failed" };
    }
    if (changedCallback_)
        changedCallback_("events");
    return { true, event.id, event.revision, {} };
}

MutationResult CalendarService::Update(
    const std::string& id,
    int expectedRevision,
    CalendarEvent event)
{
    if (id.starts_with(SubscriptionEventIdPrefix))
        return { false, id, 0, "read_only" };
    if (FeishuOwns(id)) return {false, id, 0, "remote_required"};
    if (const auto separator = id.find('/'); separator != std::string::npos)
    {
        for (auto& series : series_)
        {
            if (series.id != id.substr(0, separator)) continue;
            const std::string origin = id.substr(separator + 1);
            const auto current = Occurrence(series, origin);
            if (!current) return {false, id, 0, "not_found"};
            if (series.revision != expectedRevision)
                return {false, id, series.revision, "conflict"};
            std::string error;
            if (!ValidateAndNormalize(event, error))
                return {false, id, series.revision, error};
            // Bound instances can still have a separate identity on the server.
            const bool useTemplate = !series.event.feishuBinding && MatchesTemplate(event, series.event, origin);
            if (useTemplate && !series.exceptions.contains(origin))
                return {true, id, series.revision, {}};
            if (!useTemplate && !series.exceptions.contains(origin) && ExceptionLimitReached(series_))
                return {false, id, series.revision, "event_limit"};
            const bool scheduleChanged =
                event.date != current->date ||
                event.allDay != current->allDay ||
                event.startMinutes != current->startMinutes ||
                event.endMinutes != current->endMinutes ||
                event.reminderMinutes != current->reminderMinutes;
            auto previous = series;
            event.id = id;
            event.seriesId = series.id;
            event.occurrenceDate = origin;
            event.occurrenceOverride = true;
            event.revision = ++series.revision;
            event.notifiedTrigger.clear();
            if (applyingFeishuMutation_ && series.event.feishuBinding && event.feishuBinding)
                series.event.feishuBinding->occurrenceIds = std::move(event.feishuBinding->occurrenceIds);
            // The series owns the binding. Never duplicate all IDs in each override.
            event.feishuBinding.reset();
            if (useTemplate) series.exceptions.erase(origin);
            else series.exceptions[origin] = {false, std::move(event)};
            if (scheduleChanged) series.notifiedTriggers.erase(origin);
            if (!SaveSeries()) { series = std::move(previous); return {false, id, 0, "save_failed"}; }
            if (changedCallback_) changedCallback_("events");
            return {true, id, series.revision, {}};
        }
        return {false, id, 0, "not_found"};
    }
    const auto found = std::find_if(
        events_.begin(), events_.end(),
        [&](const CalendarEvent& current) {
            return current.id == id;
        });
    if (found == events_.end())
        return { false, id, 0, "not_found" };
    if (found->revision != expectedRevision)
        return {
            false, id, found->revision, "conflict"
        };
    std::string error;
    if (!ValidateAndNormalize(event, error))
        return { false, id, found->revision, error };
    event.id = found->id;
    event.revision = found->revision + 1;
    const bool scheduleChanged =
        event.date != found->date ||
        event.allDay != found->allDay ||
        event.startMinutes != found->startMinutes ||
        event.endMinutes != found->endMinutes ||
        event.reminderMinutes != found->reminderMinutes;
    event.notifiedTrigger = scheduleChanged
        ? std::string()
        : found->notifiedTrigger;
    CalendarEvent previous = *found;
    *found = event;
    if (!Save())
    {
        *found = std::move(previous);
        return {
            false, id, found->revision, "save_failed"
        };
    }
    if (changedCallback_)
        changedCallback_("events");
    return { true, id, event.revision, {} };
}

MutationResult CalendarService::Remove(
    const std::string& id, int expectedRevision)
{
    if (id.starts_with(SubscriptionEventIdPrefix))
        return { false, id, 0, "read_only" };
    if (FeishuOwns(id)) return {false, id, 0, "remote_required"};
    if (const auto separator = id.find('/'); separator != std::string::npos)
    {
        for (auto& series : series_)
        {
            if (series.id != id.substr(0, separator)) continue;
            const std::string origin = id.substr(separator + 1);
            if (!Occurrence(series, origin)) return {false, id, 0, "not_found"};
            if (expectedRevision && expectedRevision != series.revision)
                return {false, id, series.revision, "conflict"};
            if (!series.exceptions.contains(origin) && ExceptionLimitReached(series_))
                return {false, id, series.revision, "event_limit"};
            auto previous = series;
            ++series.revision;
            series.exceptions[origin] = {true, {}};
            if (series.event.feishuBinding) series.event.feishuBinding->occurrenceIds.erase(origin);
            series.notifiedTriggers.erase(origin);
            if (!SaveSeries()) { series = std::move(previous); return {false, id, 0, "save_failed"}; }
            if (changedCallback_) changedCallback_("events");
            return {true, id, 0, {}};
        }
        return {false, id, 0, "not_found"};
    }
    const auto found = std::find_if(
        events_.begin(), events_.end(),
        [&](const CalendarEvent& event) {
            return event.id == id;
        });
    if (found == events_.end())
        return { false, id, 0, "not_found" };
    const std::size_t index =
        static_cast<std::size_t>(found - events_.begin());
    CalendarEvent previous = *found;
    events_.erase(found);
    if (!Save())
    {
        events_.insert(
            events_.begin() +
                static_cast<std::ptrdiff_t>(index),
            std::move(previous));
        return { false, id, 0, "save_failed" };
    }
    if (changedCallback_)
        changedCallback_("events");
    return { true, id, 0, {} };
}

std::string CalendarService::OccurrenceId(const std::string& seriesId,
    const std::string& date)
{
    return seriesId + "/" + date;
}

bool CalendarService::Matches(const CalendarSeriesRule& rule,
    const std::string& date)
{
    if (!GetDateInfo(date)) return false;
    if (rule.kind == "dates")
        return std::binary_search(rule.dates.begin(), rule.dates.end(), date);
    if (date < rule.startDate || (!rule.endDate.empty() && date > rule.endDate))
        return false;
    const auto current = *GetDateInfo(date);
    const auto start = *GetDateInfo(rule.startDate);
    if (rule.kind == "weekly")
    {
        const long long currentDay = DaysFromCivil(current.year, current.month, current.day);
        const long long startDay = DaysFromCivil(start.year, start.month, start.day);
        const long long anchor = startDay - (start.weekday + 5) % 7;
        return ((currentDay - anchor) / 7) % rule.interval == 0 &&
            std::find(rule.weekdays.begin(), rule.weekdays.end(), current.weekday) !=
                rule.weekdays.end();
    }
    if (rule.kind == "monthly")
    {
        const int months = (current.year - start.year) * 12 + current.month - start.month;
        return months % rule.interval == 0 &&
            current.day == (rule.monthDay == 0 ? current.daysInMonth : rule.monthDay);
    }
    return false;
}

std::optional<CalendarEvent> CalendarService::Occurrence(
    const CalendarSeries& series, const std::string& date) const
{
    if (!Matches(series.rule, date)) return std::nullopt;
    const auto found = series.exceptions.find(date);
    if (found != series.exceptions.end() && found->second.canceled)
        return std::nullopt;
    CalendarEvent event = found != series.exceptions.end()
        ? found->second.event : series.event;
    event.feishuBinding = series.event.feishuBinding;
    event.id = OccurrenceId(series.id, date);
    event.revision = series.revision;
    event.seriesId = series.id;
    event.occurrenceDate = date;
    event.occurrenceOverride = found != series.exceptions.end();
    if (!event.occurrenceOverride) event.date = date;
    return event;
}

std::optional<CalendarSeries> CalendarService::SeriesById(const std::string& id) const
{
    for (const auto& series : series_)
        if (series.id == id) return series;
    return std::nullopt;
}

bool CalendarService::ValidateSeries(CalendarSeries& series, std::string& error) const
{
    auto& rule = series.rule;
    if (rule.kind == "dates")
    {
        if (rule.dates.empty() || rule.dates.size() > 366)
        { error = "invalid_rule"; return false; }
        std::sort(rule.dates.begin(), rule.dates.end());
        if (std::adjacent_find(rule.dates.begin(), rule.dates.end()) != rule.dates.end() ||
            std::any_of(rule.dates.begin(), rule.dates.end(),
                [](const auto& date) { return !GetDateInfo(date); }))
        { error = "invalid_rule"; return false; }
        rule.startDate = rule.dates.front();
        rule.endDate = rule.dates.back();
        rule.interval = 1;
        rule.weekdays.clear();
        rule.monthDay = 0;
    }
    else if (rule.kind == "weekly" || rule.kind == "monthly")
    {
        if (!GetDateInfo(rule.startDate) ||
            (!rule.endDate.empty() &&
                (!GetDateInfo(rule.endDate) || rule.endDate < rule.startDate)) ||
            rule.interval < 1 || rule.interval > 99 || !rule.dates.empty())
        { error = "invalid_rule"; return false; }
        if (rule.kind == "weekly")
        {
            std::sort(rule.weekdays.begin(), rule.weekdays.end());
            if (rule.weekdays.empty() || rule.weekdays.size() > 7 || rule.monthDay != 0 ||
                rule.weekdays.front() < 1 || rule.weekdays.back() > 7 ||
                std::adjacent_find(rule.weekdays.begin(), rule.weekdays.end()) != rule.weekdays.end())
            { error = "invalid_rule"; return false; }
        }
        else if (!rule.weekdays.empty() || rule.monthDay < 0 || rule.monthDay > 31)
        { error = "invalid_rule"; return false; }
    }
    else { error = "invalid_rule"; return false; }
    series.event.date = rule.startDate;
    return ValidateAndNormalize(series.event, error);
}

MutationResult CalendarService::CreateSeries(CalendarSeries series)
{
    if (series_.size() >= kMaximumSeries)
        return {false, {}, 0, "event_limit"};
    std::string error;
    if (!ValidateSeries(series, error)) return {false, {}, 0, error};
    series.id = GenerateId();
    if (series.id.empty()) return {false, {}, 0, "id_failed"};
    series.revision = 1;
    series.exceptions.clear();
    series.notifiedTriggers.clear();
    series_.push_back(std::move(series));
    if (!SaveSeries()) { series_.pop_back(); return {false, {}, 0, "save_failed"}; }
    if (changedCallback_) changedCallback_("events");
    return {true, series_.back().id, 1, {}};
}

MutationResult CalendarService::UpdateSeries(const std::string& id,
    int expectedRevision, CalendarSeries series)
{
    if (FeishuOwns(id)) return {false, id, 0, "remote_required"};
    const auto found = std::find_if(series_.begin(), series_.end(),
        [&](const auto& current) { return current.id == id; });
    if (found == series_.end()) return {false, id, 0, "not_found"};
    if (found->revision != expectedRevision)
        return {false, id, found->revision, "conflict"};
    std::string error;
    if (!ValidateSeries(series, error)) return {false, id, found->revision, error};
    CalendarSeries previous = *found;
    series.id = id;
    series.revision = found->revision + 1;
    series.exceptions.clear();
    series.notifiedTriggers.clear();
    for (const auto& [date, exception] : found->exceptions)
        if (Matches(series.rule, date)) series.exceptions.emplace(date, exception);
    if (series.event.feishuBinding)
        std::erase_if(series.event.feishuBinding->occurrenceIds, [&](const auto& item) {
            return !series.exceptions.contains(item.first);
        });
    const bool scheduleChanged = series.rule.kind != found->rule.kind ||
        series.rule.dates != found->rule.dates ||
        series.rule.startDate != found->rule.startDate ||
        series.rule.endDate != found->rule.endDate ||
        series.rule.interval != found->rule.interval ||
        series.rule.weekdays != found->rule.weekdays ||
        series.rule.monthDay != found->rule.monthDay ||
        series.event.allDay != found->event.allDay ||
        series.event.startMinutes != found->event.startMinutes ||
        series.event.endMinutes != found->event.endMinutes ||
        series.event.reminderMinutes != found->event.reminderMinutes;
    if (!scheduleChanged) series.notifiedTriggers = found->notifiedTriggers;
    *found = std::move(series);
    if (!SaveSeries()) { *found = std::move(previous); return {false, id, 0, "save_failed"}; }
    if (changedCallback_) changedCallback_("events");
    return {true, id, found->revision, {}};
}

MutationResult CalendarService::RemoveSeries(const std::string& id,
    int expectedRevision)
{
    if (FeishuOwns(id)) return {false, id, 0, "remote_required"};
    const auto found = std::find_if(series_.begin(), series_.end(),
        [&](const auto& current) { return current.id == id; });
    if (found == series_.end()) return {false, id, 0, "not_found"};
    if (found->revision != expectedRevision)
        return {false, id, found->revision, "conflict"};
    const auto index = static_cast<std::size_t>(found - series_.begin());
    CalendarSeries previous = *found;
    series_.erase(found);
    if (!SaveSeries())
    { series_.insert(series_.begin() + static_cast<std::ptrdiff_t>(index), std::move(previous));
      return {false, id, 0, "save_failed"}; }
    if (changedCallback_) changedCallback_("events");
    return {true, id, 0, {}};
}

bool CalendarService::LoadSeries()
{
    series_.clear();
    const auto path = SeriesPath(path_);
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return true;
    const auto size = std::filesystem::file_size(path, error);
    bool valid = !error && size <= kMaximumFileBytes;
    std::ifstream file(path, std::ios::binary);
    std::ostringstream input;
    if (valid && file) input << file.rdbuf();
    else valid = false;
    file.close();
    JsonValue root;
    valid = valid && ParseJson(input.str(), root) && root.IsObject();
    const auto* schema = valid ? Field(root, "schemaVersion", JsonValue::Type::Number) : nullptr;
    const auto* items = valid ? Field(root, "series", JsonValue::Type::Array) : nullptr;
    valid = schema && schema->number == 1 && items && items->array.size() <= kMaximumSeries;
    auto readInt = [](const JsonValue& object, const char* key, int low, int high,
        int& target) {
        const auto* field = Field(object, key, JsonValue::Type::Number);
        if (!field || !std::isfinite(field->number) ||
            std::trunc(field->number) != field->number ||
            field->number < low || field->number > high) return false;
        target = static_cast<int>(field->number);
        return true;
    };
    const auto readEvent = [&](const JsonValue& object, CalendarEvent& event) {
        const auto* title = Field(object, "title", JsonValue::Type::String);
        const auto* date = Field(object, "date", JsonValue::Type::String);
        const auto* notes = Field(object, "notes", JsonValue::Type::String);
        const auto* allDay = Field(object, "allDay", JsonValue::Type::Boolean);
        if (!title || !date || !notes || !allDay ||
            !readInt(object, "startMinutes", 0, 1439, event.startMinutes) ||
            !readInt(object, "endMinutes", 0, 1439, event.endMinutes) ||
            !readInt(object, "reminderMinutes", -1, 1440, event.reminderMinutes))
            return false;
        event.title = title->string; event.date = date->string;
        event.notes = notes->string; event.allDay = allDay->boolean;
        std::string failure;
        return ValidateAndNormalize(event, failure) && ReadFeishuBinding(object, event);
    };
    std::unordered_set<std::string> ids;
    std::size_t exceptionCount = 0;
    if (valid) for (const auto& item : items->array)
    {
        if (!item.IsObject()) { valid = false; break; }
        const auto* id = Field(item, "id", JsonValue::Type::String);
        const auto* base = Field(item, "event", JsonValue::Type::Object);
        const auto* rule = Field(item, "rule", JsonValue::Type::Object);
        const auto* exceptions = Field(item, "exceptions", JsonValue::Type::Array);
        const auto* notified = Field(item, "notified", JsonValue::Type::Array);
        CalendarSeries series;
        if (!id || id->string.empty() || id->string.find('/') != std::string::npos ||
            !ids.insert(id->string).second || !base || !rule || !exceptions || !notified ||
            !readInt(item, "revision", 1, (std::numeric_limits<int>::max)(), series.revision) ||
            !readEvent(*base, series.event)) { valid = false; break; }
        series.id = id->string;
        const auto* kind = Field(*rule, "kind", JsonValue::Type::String);
        const auto* start = Field(*rule, "startDate", JsonValue::Type::String);
        const auto* end = Field(*rule, "endDate", JsonValue::Type::String);
        const auto* dates = Field(*rule, "dates", JsonValue::Type::Array);
        const auto* weekdays = Field(*rule, "weekdays", JsonValue::Type::Array);
        if (!kind || !start || !end || !dates || !weekdays ||
            !readInt(*rule, "interval", 1, 99, series.rule.interval) ||
            !readInt(*rule, "monthDay", 0, 31, series.rule.monthDay))
        { valid = false; break; }
        series.rule.kind = kind->string;
        series.rule.startDate = start->string;
        series.rule.endDate = end->string;
        for (const auto& value : dates->array)
        { if (!value.IsString()) { valid = false; break; } series.rule.dates.push_back(value.string); }
        for (const auto& value : weekdays->array)
        { if (!value.IsNumber() || value.number < 1 || value.number > 7 ||
              std::trunc(value.number) != value.number) { valid = false; break; }
          series.rule.weekdays.push_back(static_cast<int>(value.number)); }
        std::string failure;
        if (!valid || !ValidateSeries(series, failure) ||
            exceptions->array.size() + exceptionCount > kMaximumExceptions)
        { valid = false; break; }
        exceptionCount += exceptions->array.size();
        for (const auto& exception : exceptions->array)
        {
            const auto* date = Field(exception, "date", JsonValue::Type::String);
            const auto* canceled = Field(exception, "canceled", JsonValue::Type::Boolean);
            if (!date || !canceled || !Matches(series.rule, date->string) ||
                series.exceptions.contains(date->string)) { valid = false; break; }
            CalendarSeriesException entry;
            entry.canceled = canceled->boolean;
            if (!entry.canceled)
            {
                const auto* value = Field(exception, "event", JsonValue::Type::Object);
                if (!value || !readEvent(*value, entry.event)) { valid = false; break; }
            }
            series.exceptions.emplace(date->string, std::move(entry));
        }
        if (!valid) break;
        // Earlier versions recorded an override even on an unchanged save.
        // Normalize after checking duplicate dates, without rewriting on load.
        if (!series.event.feishuBinding)
            std::erase_if(series.exceptions, [&](const auto& item) {
                return !item.second.canceled && MatchesTemplate(item.second.event, series.event, item.first);
            });
        for (const auto& entry : notified->array)
        {
            const auto* date = Field(entry, "date", JsonValue::Type::String);
            const auto* trigger = Field(entry, "trigger", JsonValue::Type::String);
            if (!date || !trigger || !Matches(series.rule, date->string) ||
                trigger->string.size() > 64 ||
                !series.notifiedTriggers.emplace(date->string, trigger->string).second)
            { valid = false; break; }
        }
        if (!valid) break;
        series_.push_back(std::move(series));
    }
    if (valid) return true;
    series_.clear();
    SYSTEMTIME now{}; GetLocalTime(&now);
    wchar_t suffix[64]{};
    swprintf_s(suffix, L".corrupt-%04u%02u%02u-%02u%02u%02u.json",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    MoveFileExW(path.c_str(), (path.wstring() + suffix).c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    return false;
}

bool CalendarService::SaveSeries() const
{
    const auto path = SeriesPath(path_);
    std::ostringstream output;
    const auto quote = [&](std::string_view value) {
        output << '"' << EscapeJson(value) << '"';
    };
    const auto writeEvent = [&](const CalendarEvent& event) {
        output << "{\"title\":"; quote(event.title);
        output << ",\"date\":"; quote(event.date);
        output << ",\"allDay\":" << (event.allDay ? "true" : "false")
            << ",\"startMinutes\":" << event.startMinutes
            << ",\"endMinutes\":" << event.endMinutes
            << ",\"notes\":"; quote(event.notes);
        output << ",\"reminderMinutes\":" << event.reminderMinutes;
        WriteFeishuBinding(output, event);
        output << '}';
    };
    output << "{\"schemaVersion\":1,\"series\":[";
    bool firstSeries = true;
    for (const auto& series : series_)
    {
        if (!firstSeries) output << ',';
        firstSeries = false;
        output << "{\"id\":"; quote(series.id);
        output << ",\"revision\":" << series.revision << ",\"event\":";
        writeEvent(series.event);
        const auto& rule = series.rule;
        output << ",\"rule\":{\"kind\":"; quote(rule.kind);
        output << ",\"startDate\":"; quote(rule.startDate);
        output << ",\"endDate\":"; quote(rule.endDate);
        output << ",\"interval\":" << rule.interval
            << ",\"monthDay\":" << rule.monthDay << ",\"dates\":[";
        for (std::size_t i = 0; i < rule.dates.size(); ++i)
        { if (i) output << ','; quote(rule.dates[i]); }
        output << "],\"weekdays\":[";
        for (std::size_t i = 0; i < rule.weekdays.size(); ++i)
        { if (i) output << ','; output << rule.weekdays[i]; }
        output << "]},\"exceptions\":[";
        bool first = true;
        for (const auto& [date, exception] : series.exceptions)
        {
            if (!first) output << ',';
            first = false;
            output << "{\"date\":"; quote(date);
            output << ",\"canceled\":" << (exception.canceled ? "true" : "false");
            if (!exception.canceled) { output << ",\"event\":"; writeEvent(exception.event); }
            output << '}';
        }
        output << "],\"notified\":[";
        first = true;
        for (const auto& [date, trigger] : series.notifiedTriggers)
        {
            if (!first) output << ',';
            first = false;
            output << "{\"date\":"; quote(date);
            output << ",\"trigger\":"; quote(trigger);
            output << '}';
        }
        output << "]}";
    }
    output << "]}\n";
    const auto text = output.str();
    if (text.size() > kMaximumFileBytes) return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const auto temporary = std::filesystem::path(path.wstring() + L".tmp");
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.flush();
    if (!file) return false;
    file.close();
    return MoveFileExW(temporary.c_str(), path.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

std::string CalendarService::GenerateId()
{
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid)))
        return {};
    wchar_t value[40]{};
    if (StringFromGUID2(
            guid, value,
            static_cast<int>(std::size(value))) <= 0)
        return {};
    std::wstring wide(value);
    if (!wide.empty() && wide.front() == L'{')
        wide.erase(wide.begin());
    if (!wide.empty() && wide.back() == L'}')
        wide.pop_back();
    std::string result;
    result.reserve(wide.size());
    for (const wchar_t ch : wide)
        result.push_back(static_cast<char>(
            ch >= L'A' && ch <= L'Z'
                ? ch - L'A' + L'a'
                : ch));
    return result;
}

void CalendarService::Tick()
{
    const bool subscriptionsChanged = subscriptions_->Tick();
    const bool feishuChanged = feishu_->Tick();
    FinishFeishuLocalMutation();
    if (feishuChanged && !feishuMutation_) SyncFeishuSingleEvents();
    if ((subscriptionsChanged || feishuChanged) && changedCallback_)
        changedCallback_("events");
    const auto steadyNow =
        std::chrono::steady_clock::now();
    if (nextReminderCheck_.time_since_epoch().count() != 0 &&
        steadyNow < nextReminderCheck_)
        return;
    nextReminderCheck_ =
        steadyNow + std::chrono::seconds(30);
    const CalendarNow now = clock_();
    if (selectedTracksToday_ &&
        SelectedDate() != now.date &&
        GetDateInfo(now.date))
    {
        selectedDate_ = now.date;
        if (changedCallback_)
            changedCallback_("selection");
    }
    CheckReminders(now, startupCheckPending_);
    startupCheckPending_ = false;
}

void CalendarService::CheckReminders(
    const CalendarNow& now, bool startupCatchUp)
{
    if (!GetDateInfo(now.date) ||
        now.minutes < 0 || now.minutes > 1439)
        return;
    const long long absoluteNow =
        AbsoluteMinute(now.date, now.minutes);
    const long long todayStart =
        AbsoluteMinute(now.date, 0);
    if (lastCheckAbsoluteMinute_ == 0)
        lastCheckAbsoluteMinute_ = startupCatchUp ? todayStart - 1 : absoluteNow - 1;
    const long long previousCheck = lastCheckAbsoluteMinute_;
    bool saveFailed = false;

    std::vector<std::size_t> due;
    std::vector<CalendarEvent> previous = events_;
    for (std::size_t index = 0;
        index < events_.size(); ++index)
    {
        CalendarEvent& event = events_[index];
        if (event.reminderMinutes < 0)
            continue;
        const int baseMinutes =
            event.allDay ? 9 * 60 : event.startMinutes;
        const long long eventStart =
            AbsoluteMinute(event.date, baseMinutes);
        const long long eventEnd =
            AbsoluteMinute(
                event.date,
                event.allDay ? 1439 : event.endMinutes);
        const long long trigger =
            eventStart - event.reminderMinutes;
        const std::string triggerKey =
            TriggerKey(trigger);
        if (event.notifiedTrigger == triggerKey ||
            eventEnd < absoluteNow)
            continue;
        bool shouldNotify = false;
        if (startupCatchUp)
        {
            shouldNotify =
                trigger >= todayStart &&
                trigger <= absoluteNow;
        }
        else
        {
            shouldNotify =
                trigger > lastCheckAbsoluteMinute_ &&
                trigger <= absoluteNow;
        }
        if (!shouldNotify)
            continue;
        event.notifiedTrigger = triggerKey;
        due.push_back(index);
    }
    if (!due.empty() && !Save())
    {
        saveFailed = true;
        events_ = std::move(previous);
        due.clear();
    }
    if (notificationCallback_)
    {
        for (const std::size_t index : due)
            notificationCallback_(events_[index]);
    }
    if (series_.empty())
    {
        if (!saveFailed) lastCheckAbsoluteMinute_ = absoluteNow;
        return;
    }
    const auto tomorrow = AddDays(now.date, 1);
    if (!tomorrow)
    {
        if (!saveFailed) lastCheckAbsoluteMinute_ = absoluteNow;
        return;
    }
    const auto candidates = Events(now.date, *tomorrow);
    std::vector<CalendarEvent> seriesDue;
    const auto previousSeries = series_;
    bool changed = false;
    const auto yesterday = AddDays(now.date, -1).value_or(now.date);
    for (auto& series : series_)
        for (auto it = series.notifiedTriggers.begin(); it != series.notifiedTriggers.end();)
            if (it->second.substr(0, 10) < yesterday)
            { it = series.notifiedTriggers.erase(it); changed = true; }
            else ++it;
    for (const auto& event : candidates)
    {
        if (event.seriesId.empty() || event.reminderMinutes < 0) continue;
        const int baseMinutes = event.allDay ? 9 * 60 : event.startMinutes;
        const long long start = AbsoluteMinute(event.date, baseMinutes);
        const long long end = AbsoluteMinute(event.date,
            event.allDay ? 1439 : event.endMinutes);
        const long long trigger = start - event.reminderMinutes;
        if (end < absoluteNow || trigger > absoluteNow ||
            (startupCatchUp ? trigger < todayStart : trigger <= previousCheck))
            continue;
        const auto found = std::find_if(series_.begin(), series_.end(),
            [&](const auto& series) { return series.id == event.seriesId; });
        if (found == series_.end()) continue;
        const auto key = TriggerKey(trigger);
        if (found->notifiedTriggers[event.occurrenceDate] == key) continue;
        found->notifiedTriggers[event.occurrenceDate] = key;
        changed = true;
        seriesDue.push_back(event);
    }
    if (changed && !SaveSeries())
    { saveFailed = true; series_ = previousSeries; seriesDue.clear(); }
    if (notificationCallback_)
        for (const auto& event : seriesDue) notificationCallback_(event);
    // Successful stores already persist per-event deduplication. Keeping the
    // shared watermark on either failure retries only the uncommitted side.
    if (!saveFailed) lastCheckAbsoluteMinute_ = absoluteNow;
}

} // namespace snowdesktop::calendar
