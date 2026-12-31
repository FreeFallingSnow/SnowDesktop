#include "calendar_feishu.h"
#include "calendar_feishu_device.h"
#include "calendar_feishu_extras.h"

#include "calendar_protected_storage.h"
#include "calendar_service.h"
#include "system_calendar_editor_state.h"
#include "common/json_value.h"
#include "common/utils.h"
#include "platform/http_request_session.h"
#include "platform/http_runtime.h"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <future>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace snowdesktop::calendar
{
namespace
{
using namespace std::chrono;
constexpr std::size_t MaxCalendars = 250;
constexpr std::size_t MaxSelected = 16;
constexpr std::size_t CachedMonths = 6;
constexpr std::size_t ConcurrentCalendarReads = 4;
constexpr std::size_t MaxMonthEvents = 3000;
constexpr int RequestTimeoutMs = 5000;
using MonthWindow = std::array<std::string, 3>;

struct Account
{
    std::string id, secret, access, refresh, userId;
    std::int64_t expires = 0;
    std::vector<std::string> selected;
    bool tasksAuthorized = false;
    FeishuRegion region = FeishuRegion::Feishu;
    bool deviceFlow = false;
    bool selectionSet = false;
};

struct Data
{
    struct CachedMonth
    {
        std::string date;
        std::shared_ptr<const std::vector<FeishuEvent>> events;
        bool complete;
        std::vector<std::string> missingCalendars;
    };
    struct PendingDates
    {
        std::string calendarId, source, requestId;
        std::vector<std::pair<std::string, std::string>> entries;
        std::size_t confirmed = 0;
        std::map<std::string, std::string> eventIds;
    };
    struct PendingSeries
    {
        std::string key, master;
        std::map<std::string, std::string> instances;
        std::size_t confirmed = 0;
    };
    Account account;
    FeishuSnapshot view;
    bool calendarsLoaded = false;
    std::vector<CachedMonth> monthEvents;
    MonthWindow cacheWindow;
    std::optional<FeishuBinding> createdBinding;
    std::optional<PendingDates> pendingDates;
    std::filesystem::path completedSeries;
};

std::int64_t Now()
{
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

bool Safe(std::string_view value, std::size_t maximum = 4096)
{
    return !value.empty() && value.size() <= maximum &&
        std::ranges::none_of(value, [](unsigned char ch) { return ch <= ' ' || ch == 127; });
}

std::string Quote(const std::string& input)
{
    return "\"" + JsonEscapeUtf8(Utf8ToWide(input)) + "\"";
}

std::string Encode(std::string_view text)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char ch : text)
    {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~')
            result += static_cast<char>(ch);
        else
        {
            result += '%';
            result += hex[ch >> 4];
            result += hex[ch & 15];
        }
    }
    return result;
}

std::string Base64Url(const std::array<unsigned char, 32>& data)
{
    std::array<char, 48> output{};
    DWORD size = static_cast<DWORD>(output.size());
    if (!CryptBinaryToStringA(data.data(), static_cast<DWORD>(data.size()),
        CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, output.data(), &size))
        return {};
    std::string result(output.data());
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    std::erase(result, '=');
    return result;
}

std::optional<std::array<unsigned char, 32>> Digest(std::string value)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<unsigned char, 32> hash{};
    const auto status = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(value.data()), static_cast<ULONG>(value.size()),
        hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return std::nullopt;
    return hash;
}

std::string Challenge(std::string verifier)
{
    const auto hash = Digest(std::move(verifier));
    return hash ? Base64Url(*hash) : std::string{};
}

std::string DateRequestKey(const std::string& requestId, std::size_t index)
{
    auto hash = Digest(requestId + "/" + std::to_string(index));
    if (!hash) return {};
    (*hash)[6] = ((*hash)[6] & 0x0f) | 0x80;
    (*hash)[8] = ((*hash)[8] & 0x3f) | 0x80;
    std::string key;
    for (std::size_t i = 0; i < 16; ++i)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10) key += '-';
        key += std::format("{:02x}", static_cast<unsigned>((*hash)[i]));
    }
    return key;
}

std::string BindingAccountKey(const Account& account)
{
    return account.userId.empty() ? std::string{} :
        Challenge(std::to_string(static_cast<int>(account.region)) + "\n" + account.id + "\n" + account.userId);
}

bool SaveAccount(const std::filesystem::path& path, const Account& account)
{
    std::ostringstream output;
    output << "Feishu4\n" << std::quoted(account.id) << ' ' << std::quoted(account.secret) << ' '
        << std::quoted(account.access) << ' ' << std::quoted(account.refresh) << ' ' << account.expires <<
        ' ' << account.tasksAuthorized << ' ' << static_cast<int>(account.region) << ' ' << account.deviceFlow <<
        ' ' << std::quoted(account.userId) << ' ' << account.selectionSet << '\n';
    for (const auto& id : account.selected) output << std::quoted(id) << '\n';
    auto text = std::move(output).str();
    const auto saved = SaveProtected(path, text);
    SecureZeroMemory(text.data(), text.size());
    return saved;
}

bool ReadSelection(std::istream& input, std::vector<std::string>& selected)
{
    while (input >> std::ws && !input.eof())
    {
        std::string id;
        if (!(input >> std::quoted(id)) || !Safe(id, 512) || selected.size() == MaxSelected ||
            std::ranges::find(selected, id) != selected.end()) return false;
        selected.push_back(std::move(id));
    }
    return input.eof();
}

Account ReadAccount(const std::filesystem::path& path)
{
    auto content = LoadProtected(path, 128 * 1024);
    if (!content) return {};
    std::istringstream input(std::move(*content));
    Account account;
    std::string version;
    if (!std::getline(input, version) || (version != "Feishu1" && version != "Feishu2" &&
        version != "Feishu3" && version != "Feishu4") ||
        !(input >> std::quoted(account.id) >> std::quoted(account.secret) >> std::quoted(account.access) >>
            std::quoted(account.refresh) >> account.expires))
        return {};
    if (version != "Feishu1" && !(input >> account.tasksAuthorized)) return {};
    if (version == "Feishu3" || version == "Feishu4")
    {
        int region = 0;
        if (!(input >> region >> account.deviceFlow) || (region != 0 && region != 1)) return {};
        account.region = static_cast<FeishuRegion>(region);
    }
    if (version == "Feishu4" && (!(input >> std::quoted(account.userId) >> account.selectionSet) ||
        (!account.userId.empty() && !Safe(account.userId, 512)))) return {};
    if (!Safe(account.id, 128) || !Safe(account.secret, 512) || !Safe(account.access, 16000) ||
        !Safe(account.refresh, 16000))
        return {};
    if (!ReadSelection(input, account.selected)) return {};
    if (version != "Feishu4") account.selectionSet = !account.selected.empty();
    return account;
}

struct PendingDeviceApp
{
    FeishuDeviceApp app;
    bool tasks = false;
    std::string userId;
    bool selectionSet = false;
    std::vector<std::string> selected;
};

std::filesystem::path PendingDevicePath(const std::filesystem::path& account, FeishuRegion region, bool newTenant = false)
{
    auto path = account;
    path += region == FeishuRegion::Lark ? L".lark-device" : L".feishu-device";
    if (newTenant) path += L".new-tenant";
    return path;
}

PendingDeviceApp ReadPendingDevice(const std::filesystem::path& path)
{
    auto contents = LoadProtected(path, 128 * 1024);
    if (!contents) return {};
    std::istringstream input(std::move(*contents));
    PendingDeviceApp device;
    if (!(input >> std::quoted(device.app.id) >> std::quoted(device.app.secret) >> device.tasks) ||
        !device.app.id.starts_with("cli_") || !Safe(device.app.id, 128) || !Safe(device.app.secret, 512))
        return {};
    if (input >> std::ws && !input.eof())
    {
        if (!(input >> std::quoted(device.userId) >> device.selectionSet) ||
            (!device.userId.empty() && !Safe(device.userId, 512)) || !ReadSelection(input, device.selected))
            return {};
    }
    return device;
}

bool SavePendingDevice(const std::filesystem::path& path, const PendingDeviceApp& device)
{
    std::ostringstream output;
    output << std::quoted(device.app.id) << ' ' << std::quoted(device.app.secret) << ' ' <<
        device.tasks << ' ' << std::quoted(device.userId) << ' ' << device.selectionSet << '\n';
    for (const auto& id : device.selected) output << std::quoted(id) << '\n';
    auto text = std::move(output).str();
    const auto saved = SaveProtected(path, text);
    SecureZeroMemory(text.data(), text.size());
    return saved;
}

std::string Field(const JsonValue& value, const char* key)
{
    const auto* field = value.Find(key);
    return field && field->IsString() ? field->string : std::string{};
}

bool Bool(const JsonValue& value, const char* key)
{
    const auto* field = value.Find(key);
    return field && field->IsBoolean() && field->boolean;
}

int Int(const JsonValue& value, const char* key, int fallback = 0)
{
    const auto* field = value.Find(key);
    if (!field || !field->IsNumber() || !std::isfinite(field->number) ||
        field->number < 0 || field->number > 1000000000)
        return fallback;
    return static_cast<int>(field->number);
}

struct ApiResponse
{
    std::optional<JsonValue> payload;
    FeishuResult result = FeishuResult::Ready;
    int errorCode = 0;
};

class Client
{
public:
    Client(Data& data, const std::filesystem::path& path, std::stop_token token)
        : data_(data), path_(path), token_(token) {}

    bool Exchange(const Account& app, const std::string& grant)
    {
        auto response = Request("/open-apis/authen/v2/oauth/token", L"POST", {},
            "{\"client_id\":" + Quote(app.id) + ",\"client_secret\":" + Quote(app.secret) + grant + "}", app.region);
        if (!response) return false;
        Account updated = app;
        updated.access = Field(*response, "access_token");
        updated.refresh = Field(*response, "refresh_token");
        const auto duration = Int(*response, "expires_in");
        if (!Safe(updated.access, 16000) || !Safe(updated.refresh, 16000) || duration <= 0)
            return Fail(FeishuResult::Unauthorized);
        updated.expires = Now() + duration;
        const auto scopes = Field(*response, "scope");
        if (!scopes.empty())
        {
            const auto granted = " " + scopes + " ";
            updated.tasksAuthorized = granted.find(" task:task:write ") != std::string::npos &&
                granted.find(" task:tasklist:read ") != std::string::npos;
        }
        if (!SaveAccount(path_, updated)) return Fail(FeishuResult::SaveFailed);
        data_.view.extra.tasksEnabled = updated.tasksAuthorized;
        data_.account = std::move(updated);
        return true;
    }

    bool AcceptDeviceToken(Account account, FeishuDeviceToken token)
    {
        account.access = std::move(token.access);
        account.refresh = std::move(token.refresh);
        account.expires = Now() + token.expiresIn;
        if (!token.scopes.empty())
        {
            const auto granted = " " + token.scopes + " ";
            account.tasksAuthorized = granted.find(" task:task:write ") != std::string::npos &&
                granted.find(" task:tasklist:read ") != std::string::npos;
        }
        if (!SaveAccount(path_, account)) return Fail(FeishuResult::SaveFailed);
        data_.view.extra.tasksEnabled = account.tasksAuthorized;
        data_.account = std::move(account);
        return true;
    }

    std::string DeviceUserId(FeishuRegion region, const std::string& access)
    {
        const auto result = data_.view.result;
        const auto code = data_.view.errorCode;
        const auto response = Request("/open-apis/authen/v1/user_info", L"GET", access, {}, region);
        data_.view.result = result;
        data_.view.errorCode = code;
        const auto* payload = response ? response->Find("data") : nullptr;
        auto id = payload ? Field(*payload, "open_id") : std::string{};
        return Safe(id, 512) ? id : std::string{};
    }

    bool EnsureBindingIdentity()
    {
        if (!data_.account.userId.empty()) return true;
        const auto response = UserApi("/open-apis/authen/v1/user_info", L"GET", {});
        const auto* payload = response ? response->Find("data") : nullptr;
        auto id = payload ? Field(*payload, "open_id") : std::string{};
        if (!Safe(id, 512)) return Fail(FeishuResult::Unauthorized);
        auto account = data_.account;
        account.userId = std::move(id);
        if (!SaveAccount(path_, account)) return Fail(FeishuResult::SaveFailed);
        data_.account = std::move(account);
        return true;
    }

    bool SaveCalendarSelection(std::vector<std::string> selected)
    {
        auto account = data_.account;
        account.selectionSet = true;
        account.selected = std::move(selected);
        if (!SaveAccount(path_, account)) return Fail(FeishuResult::SaveFailed);
        data_.account = std::move(account);
        data_.view.selected = data_.account.selected;
        return true;
    }

    std::optional<JsonValue> Api(const std::string& path, const wchar_t* method = L"GET",
        const std::string& body = {})
    {
        return UserApi("/open-apis/calendar/v4" + path, method, body);
    }

    std::optional<JsonValue> UserApi(const std::string& path, const wchar_t* method,
        const std::string& body)
    {
        if (!EnsureUserAccess()) return std::nullopt;
        return Request(path, method, data_.account.access, body);
    }

    std::filesystem::path SeriesPath(const std::string& key) const
    {
        auto file = path_;
        file += L".series-" + Utf8ToWide(key);
        return file;
    }

    bool EnsureUserAccess()
    {
        if (data_.account.expires <= Now() + 60)
        {
            const auto& account = data_.account;
            if (account.deviceFlow)
            {
                auto token = RefreshFeishuDeviceToken(account.region, {account.id, account.secret}, account.refresh, token_);
                if (!token) return Fail(FeishuResult::Unauthorized);
                if (!AcceptDeviceToken(account, std::move(*token))) return false;
            }
            else
            {
                const auto grant = ",\"grant_type\":\"refresh_token\",\"refresh_token\":" + Quote(account.refresh);
                if (!Exchange(account, grant)) return false;
            }
        }
        return true;
    }

    // Only used after the batch has refreshed the token, if needed.
    ApiResponse ReadCalendarEvents(const std::string& path) const
    {
        return Fetch("/open-apis/calendar/v4" + path, L"GET", data_.account.access, {}, data_.account.region);
    }

    bool Fail(FeishuResult result, int code = 0) const
    {
        data_.view.result = result;
        data_.view.errorCode = code;
        return false;
    }

private:
    std::optional<JsonValue> Request(const std::string& path, const wchar_t* method,
        const std::string& bearer, const std::string& body, std::optional<FeishuRegion> region = {}) const
    {
        auto response = Fetch(path, method, bearer, body, region.value_or(data_.account.region));
        if (!response.payload) Fail(response.result, response.errorCode);
        return std::move(response.payload);
    }

    ApiResponse Fetch(const std::string& path, const wchar_t* method,
        const std::string& bearer, const std::string& body, FeishuRegion region) const
    {
        HttpRequestOptions options;
        const auto host = std::string(FeishuApiHost(region));
        options.url = L"https://" + Utf8ToWide(host) + Utf8ToWide(path);
        options.allowedDomains = {host};
        // Fixed HTTPS origin, no redirects. Let WinHTTP resolve proxy Fake-IP addresses.
        options.allowHttpAndLocalTargets = true;
        options.method = method;
        options.headers = L"Content-Type: application/json; charset=utf-8\r\n";
        if (!bearer.empty()) options.headers += L"Authorization: Bearer " + Utf8ToWide(bearer) + L"\r\n";
        options.body = body;
        options.maximumResponseBytes = HttpRequestOptions::MaximumResponseBytes;
        options.sameOriginRedirectsOnly = true;
        options.maxRedirects = 0;
        options.timeoutMs = RequestTimeoutMs;
        const auto response = session_.Send(options, token_);
        if (response.error.empty() && response.status == 204 && std::wstring_view(method) == L"DELETE")
            return {JsonValue{}};
        JsonValue parsed;
        const bool valid = ParseJson(response.body, parsed);
        const int code = valid ? Int(parsed, "code", -1) : -1;
        if (!response.error.empty() || response.status < 200 || response.status >= 300 || code != 0)
        {
            const bool auth = response.status == 401 || response.status == 403 ||
                (path.starts_with("/open-apis/authen/") && code >= 20000 && code < 20100);
            return {std::nullopt, auth ? FeishuResult::Unauthorized : FeishuResult::Failed,
                code > 0 ? code : response.status};
        }
        return {std::move(parsed)};
    }

    Data& data_;
    const std::filesystem::path& path_;
    std::stop_token token_;
    HttpRequestSession session_{RequestTimeoutMs};
};

const JsonValue* Items(const JsonValue& response)
{
    const auto* data = response.Find("data");
    const auto* items = data ? data->Find("items") : nullptr;
    return items && items->IsArray() ? items : nullptr;
}

bool LoadCalendars(Client& client, Data& data)
{
    std::vector<FeishuCalendarInfo> result;
    std::string primary;
    std::string next;
    for (int page = 0; page < 20; ++page)
    {
        const auto response = client.Api("/calendars?page_size=50" +
            (next.empty() ? std::string{} : "&page_token=" + Encode(next)));
        if (!response) return false;
        const auto* payload = response->Find("data");
        if (!payload || !payload->IsObject()) return client.Fail(FeishuResult::Failed);
        const auto* items = payload->Find("calendar_list");
        if (items && !items->IsArray()) return client.Fail(FeishuResult::Failed);
        if (items)
        {
            for (const auto& item : items->array)
            {
                const auto id = Field(item, "calendar_id");
                const auto role = Field(item, "role");
                const auto type = Field(item, "type");
                if (!Safe(id, 512) || Bool(item, "is_deleted") ||
                    (type != "primary" && type != "shared") ||
                    (role != "reader" && role != "writer" && role != "owner"))
                    continue;
                const auto alias = Field(item, "summary_alias");
                auto name = alias.empty() ? Field(item, "summary") : alias;
                if (name.empty()) name = id;
                if (type == "primary" && primary.empty()) primary = id;
                result.push_back({id, std::move(name), role == "owner" || role == "writer"});
            }
        }
        if (!Bool(*payload, "has_more"))
        {
            if (!data.account.selectionSet && !result.empty() &&
                !client.SaveCalendarSelection({primary.empty() ? result.front().id : primary})) return false;
            data.view.calendars = std::move(result);
            data.calendarsLoaded = true;
            return true;
        }
        auto token = Field(*payload, "page_token");
        if (!Safe(token) || token == next || result.size() >= MaxCalendars)
            return client.Fail(FeishuResult::Failed);
        next = std::move(token);
    }
    return client.Fail(FeishuResult::Failed);
}

std::string DateString(local_days day)
{
    const year_month_day date{sys_days{day.time_since_epoch()}};
    return std::format("{:04}-{:02}-{:02}", static_cast<int>(date.year()),
        static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()));
}

std::optional<local_days> Day(const std::string& date)
{
    const auto value = CalendarService::GetDateInfo(date);
    if (!value) return std::nullopt;
    return local_days{year{value->year} / static_cast<unsigned>(value->month) / static_cast<unsigned>(value->day)};
}

MonthWindow MonthsAround(const std::string& date)
{
    const auto day = Day(date);
    if (!day) return {};
    const year_month_day current{sys_days{day->time_since_epoch()}};
    const auto center = current.year() / current.month();
    MonthWindow result;
    const std::array neighbors{center, center - months{1}, center + months{1}};
    for (std::size_t index = 0; index < neighbors.size(); ++index)
        if (neighbors[index].year() >= year{1} && neighbors[index].year() <= year{9999})
            result[index] = DateString(local_days{neighbors[index] / 1});
    return result;
}

std::string Timestamp(local_days date, int minute)
{
    return std::to_string(current_zone()->to_sys(local_seconds{date} + minutes{minute},
        choose::earliest).time_since_epoch().count());
}

std::optional<std::string> Timestamp(const std::string& date, int minute)
{
    const auto day = Day(date);
    if (!day || minute < 0 || minute >= 1440) return std::nullopt;
    return Timestamp(*day, minute);
}

bool ReadTime(const JsonValue* value, bool allDay, std::string& date, int& minute)
{
    if (!value) return false;
    if (allDay)
    {
        date = Field(*value, "date");
        return Day(date).has_value();
    }
    const auto timestamp = Field(*value, "timestamp");
    std::int64_t raw = 0;
    const auto parsed = std::from_chars(timestamp.data(), timestamp.data() + timestamp.size(), raw);
    if (parsed.ec != std::errc{} || parsed.ptr != timestamp.data() + timestamp.size() ||
        raw < -62135596800LL || raw > 253402214399LL)
        return false;
    const auto local = current_zone()->to_local(sys_seconds{seconds{raw}});
    const auto day = floor<days>(local);
    date = DateString(day);
    minute = static_cast<int>(duration_cast<minutes>(local - day).count());
    return Day(date).has_value();
}

std::optional<FeishuEvent> ReadEvent(const JsonValue& item, const FeishuCalendarInfo& calendar, FeishuRegion region)
{
    const auto status = Field(item, "status");
    if (status == "cancelled" || status == "canceled") return std::nullopt;
    FeishuEvent result;
    result.calendarId = calendar.id;
    result.id = Field(item, "event_id");
    result.title = Field(item, "summary");
    result.notes = Field(item, "description");
    result.recurringEventId = Field(item, "recurring_event_id");
    if (const auto* reminders = item.Find("reminders"); reminders && reminders->IsArray())
    {
        for (const auto& reminder : reminders->array)
        {
            const auto* minutes = reminder.Find("minutes");
            if (minutes && minutes->IsNumber() && minutes->number >= 0 &&
                minutes->number <= 40320 && std::floor(minutes->number) == minutes->number)
            {
                result.reminderMinutes = static_cast<int>(minutes->number);
                break;
            }
        }
    }
    const auto* start = item.Find("start_time");
    result.allDay = start && !Field(*start, "date").empty();
    if (!Safe(result.id, 512) || !ReadTime(start, result.allDay, result.startDate, result.startMinutes) ||
        !ReadTime(item.Find("end_time"), result.allDay, result.endDate, result.endMinutes))
        return std::nullopt;
    if (result.allDay)
    {
        const auto inclusive = CalendarService::AddDays(result.endDate, -1);
        if (inclusive && *inclusive >= result.startDate) result.endDate = *inclusive;
    }
    const auto organizer = Field(item, "organizer_calendar_id");
    result.writable = calendar.writable && !result.title.empty() &&
        (organizer.empty() || organizer == calendar.id);
    result.linkable = result.writable && result.startDate == result.endDate &&
        (!result.id.ends_with("_0") || Field(item, "recurrence").empty());
    const auto prefix = region == FeishuRegion::Lark ? "lark\n" : "";
    result.rowKey = Challenge(prefix + result.calendarId + "\n" + result.id);
    if (result.rowKey.empty()) return std::nullopt;
    unsigned hash = 2166136261u;
    const auto fields = result.title + '\n' + result.notes + '\n' + result.startDate + '\n' + result.endDate +
        std::to_string(result.startMinutes) + ":" + std::to_string(result.endMinutes) + ":" +
        std::to_string(result.allDay) + ":" + std::to_string(result.reminderMinutes);
    for (const unsigned char byte : fields) hash = (hash ^ byte) * 16777619u;
    result.revision = static_cast<int>((hash & 0x3fffffffu) + 1u);
    return result;
}

std::string CalendarPath(const std::string& id)
{
    return "/calendars/" + Encode(id);
}

const FeishuCalendarInfo* SelectedCalendar(const Data& data, const std::string& id)
{
    if (std::ranges::find(data.account.selected, id) == data.account.selected.end()) return nullptr;
    const auto found = std::ranges::find(data.view.calendars, id, &FeishuCalendarInfo::id);
    return found == data.view.calendars.end() ? nullptr : &*found;
}

void StoreMonth(Data& data, Data::CachedMonth month)
{
    std::erase_if(data.monthEvents, [&](const auto& cached) { return cached.date == month.date; });
    if (data.monthEvents.size() == CachedMonths)
    {
        const auto oldestUnprotected = std::ranges::find_if(data.monthEvents, [&](const auto& cached) {
            return std::ranges::find(data.cacheWindow, cached.date) == data.cacheWindow.end();
        });
        data.monthEvents.erase(oldestUnprotected);
    }
    data.monthEvents.push_back(std::move(month));
}

void RebuildMonthView(Data& data)
{
    data.view.loadedMonths.clear();
    data.view.events.clear();
    std::unordered_set<std::string> seen;
    for (auto month = data.monthEvents.rbegin(); month != data.monthEvents.rend(); ++month)
    {
        if (month->complete) data.view.loadedMonths.push_back(month->date);
        for (const auto& event : *month->events)
            if (seen.insert(event.rowKey).second) data.view.events.push_back(event);
    }
    std::ranges::sort(data.view.events, [](const auto& left, const auto& right) {
        return std::tie(left.startDate, left.startMinutes, left.calendarId, left.id) <
            std::tie(right.startDate, right.startMinutes, right.calendarId, right.id);
    });
}

bool LoadEvents(Client& client, Data& data, const std::string& date, bool setDate, bool supplement)
{
    const auto day = Day(date);
    if (!day) return client.Fail(FeishuResult::InvalidInput);
    const year_month_day current{sys_days{day->time_since_epoch()}};
    const local_days firstDay{current.year() / current.month() / 1};
    const auto first = DateString(firstDay);
    const auto nextMonth = current.year() / current.month() + months{1};
    const local_days endDay{nextMonth / 1};
    const auto lastDate = DateString(endDay - days{1});
    const auto cached = std::ranges::find(data.monthEvents, first, &Data::CachedMonth::date);
    const bool retryMissing = supplement && cached != data.monthEvents.end() && !cached->missingCalendars.empty();
    const auto needsCalendar = [&](const std::string& id) {
        return !retryMissing || std::ranges::find(cached->missingCalendars, id) != cached->missingCalendars.end();
    };
    std::vector<const FeishuCalendarInfo*> calendars;
    for (const auto& id : data.account.selected)
        if (needsCalendar(id))
            if (const auto* calendar = SelectedCalendar(data, id)) calendars.push_back(calendar);
    if (!calendars.empty() && !client.EnsureUserAccess()) return false;

    const auto query = "/events/instance_view?start_time=" + Timestamp(firstDay, 0) +
        "&end_time=" + Timestamp(endDay, 0);
    const auto read = [&](const FeishuCalendarInfo* calendar) {
        return client.ReadCalendarEvents(CalendarPath(calendar->id) + query);
    };
    std::vector<FeishuEvent> events;
    if (retryMissing)
        for (const auto& event : *cached->events)
            if (!needsCalendar(event.calendarId)) events.push_back(event);
    auto& failed = data.view.failedCalendars;
    FeishuResult firstFailure = FeishuResult::Ready;
    int firstErrorCode = 0;
    const auto append = [&](ApiResponse response, const FeishuCalendarInfo& calendar) {
        if (!response.payload)
        {
            if (failed.empty())
            {
                firstFailure = response.result;
                firstErrorCode = response.errorCode;
            }
            failed.push_back(calendar);
        }
        else if (const auto* items = Items(*response.payload))
            for (const auto& item : items->array)
                if (auto event = ReadEvent(item, calendar, data.account.region))
                    events.push_back(std::move(*event));
    };
    for (std::size_t offset = 0; offset < calendars.size(); offset += ConcurrentCalendarReads)
    {
        const auto count = (std::min)(calendars.size() - offset, ConcurrentCalendarReads);
        std::array<std::future<ApiResponse>, ConcurrentCalendarReads - 1> reads;
        for (std::size_t index = 1; index < count; ++index)
            reads[index - 1] = std::async(std::launch::async, read, calendars[offset + index]);
        append(read(calendars[offset]), *calendars[offset]);
        for (std::size_t index = 1; index < count; ++index)
            append(reads[index - 1].get(), *calendars[offset + index]);
        if (events.size() > MaxMonthEvents) return client.Fail(FeishuResult::Failed);
    }
    std::vector<std::string> missingCalendars;
    if (!failed.empty())
    {
        if (!retryMissing && failed.size() == calendars.size()) return client.Fail(firstFailure, firstErrorCode);
        for (const auto& calendar : failed) missingCalendars.push_back(calendar.id);
        for (const auto& event : data.view.events)
            if (events.size() < MaxMonthEvents && event.startDate <= lastDate && event.endDate >= first &&
                std::ranges::find(failed, event.calendarId, &FeishuCalendarInfo::id) != failed.end())
                events.push_back(event);
        data.view.result = FeishuResult::Partial;
        data.view.errorCode = firstErrorCode;
    }

    StoreMonth(data, {first, std::make_shared<const std::vector<FeishuEvent>>(std::move(events)),
        failed.empty(), std::move(missingCalendars)});
    RebuildMonthView(data);
    if (setDate) data.view.date = first;
    return true;
}

std::optional<std::string> MutationBody(const FeishuEvent& event, const std::string& recurrence,
    std::optional<int> reminderMinutes)
{
    if (event.title.empty() || event.title.size() > 2048 || event.notes.size() > 32768 ||
        !Day(event.startDate) || !Day(event.endDate) || event.endDate < event.startDate)
        return std::nullopt;
    std::string start, end;
    if (event.allDay)
    {
        const auto exclusive = CalendarService::AddDays(event.endDate, 1);
        if (!exclusive) return std::nullopt;
        start = "{\"date\":" + Quote(event.startDate) + "}";
        end = "{\"date\":" + Quote(*exclusive) + "}";
    }
    else
    {
        const auto startTime = Timestamp(event.startDate, event.startMinutes);
        const auto endTime = Timestamp(event.endDate, event.endMinutes);
        if (!startTime || !endTime || std::stoll(*startTime) >= std::stoll(*endTime))
            return std::nullopt;
        const auto timezone = recurrence.empty() ? std::string{} :
            ",\"timezone\":" + Quote(std::string(current_zone()->name()));
        start = "{\"timestamp\":" + Quote(*startTime) + timezone + "}";
        end = "{\"timestamp\":" + Quote(*endTime) + timezone + "}";
    }
    auto body = "{\"summary\":" + Quote(event.title) + ",\"description\":" + Quote(event.notes) +
        ",\"start_time\":" + start + ",\"end_time\":" + end;
    if (!recurrence.empty()) body += ",\"recurrence\":" + Quote(recurrence);
    if (reminderMinutes)
    {
        const auto minutes = *reminderMinutes;
        if (minutes < -1 || minutes > 40320) return std::nullopt;
        body += minutes < 0 ? ",\"reminders\":[]" :
            ",\"reminders\":[{\"minutes\":" + std::to_string(minutes) + "}]";
    }
    return body + "}";
}

CalendarEvent Row(const FeishuEvent& event, const std::string& date, const std::wstring& calendar);

std::string RememberEvent(Data& data, const JsonValue& response, const FeishuCalendarInfo& calendar)
{
    const auto* payload = response.Find("data");
    const auto* remote = payload ? payload->Find("event") : nullptr;
    auto updated = remote ? ReadEvent(*remote, calendar, data.account.region) : std::nullopt;
    if (!updated) return remote ? Field(*remote, "event_id") : std::string{};
    const auto row = Row(*updated, updated->startDate, {});
    if (data.view.completedEventId.empty())
    {
        data.view.completedEventId = row.id;
        data.view.completedEventRevision = row.revision;
    }
    const auto found = std::ranges::find(data.view.events, updated->rowKey, &FeishuEvent::rowKey);
    const auto id = updated->id;
    if (found == data.view.events.end()) data.view.events.push_back(std::move(*updated));
    else *found = std::move(*updated);
    return id;
}

void CreateDates(Client& client, Data& data, const FeishuCommand& command, const FeishuCalendarInfo& calendar)
{
    if (command.dates.size() > 366 || !command.recurrence.empty() ||
        !Safe(command.requestId, 64))
    {
        client.Fail(FeishuResult::InvalidInput);
        return;
    }
    std::vector<std::pair<std::string, std::string>> entries;
    auto event = command.event;
    for (const auto& date : command.dates)
    {
        const auto change = command.uploadExceptions.find(date);
        if (change != command.uploadExceptions.end() && !change->second) continue;
        event.startDate = event.endDate = date;
        auto body = change == command.uploadExceptions.end() ?
            MutationBody(event, {}, command.reminderMinutes) :
            MutationBody(*change->second, {}, change->second->reminderMinutes);
        if (!body)
        {
            client.Fail(FeishuResult::InvalidInput);
            return;
        }
        entries.emplace_back(date, std::move(*body));
    }
    if (entries.empty())
    {
        client.Fail(FeishuResult::InvalidInput);
        return;
    }
    const auto source = command.localId.empty() ? std::string{} :
        command.localId + "/" + std::to_string(command.localRevision) + "/" + calendar.id;
    if (!data.pendingDates || data.pendingDates->calendarId != calendar.id ||
        data.pendingDates->source != source || data.pendingDates->entries != entries)
        data.pendingDates = Data::PendingDates{calendar.id, source, command.requestId, std::move(entries), 0, {}};
    auto& pending = *data.pendingDates;
    const auto path = CalendarPath(calendar.id) + "/events?idempotency_key=";
    for (auto& index = pending.confirmed; index < pending.entries.size(); ++index)
    {
        const auto& [origin, body] = pending.entries[index];
        const auto key = source.empty() ? DateRequestKey(pending.requestId, index) :
            DateRequestKey(source + "/" + origin + "/" + body, 0);
        if (key.empty())
        {
            client.Fail(index > 0 ? FeishuResult::Partial : FeishuResult::Failed);
            return;
        }
        const auto response = client.Api(path + key, L"POST", body);
        if (!response)
        {
            if (index > 0) data.view.result = FeishuResult::Partial;
            return;
        }
        const auto id = RememberEvent(data, *response, calendar);
        if (!Safe(id, 512))
        {
            client.Fail(FeishuResult::Partial);
            return;
        }
        pending.eventIds.emplace(origin, id);
    }
    if (command.bindLocal)
        data.createdBinding = FeishuBinding{BindingAccountKey(data.account), calendar.id, calendar.name,
            data.account.region, std::move(pending.eventIds)};
    data.pendingDates.reset();
}

void MutateBound(Client& client, Data& data, const FeishuCommand& command, const FeishuCalendarInfo& calendar)
{
    const bool deleting = command.action == FeishuAction::Remove;
    const auto path = CalendarPath(calendar.id) + "/events/";
    for (std::size_t index = 0; index < command.boundTargets.size(); ++index)
    {
        auto event = command.event;
        if (!command.dates.empty()) event.startDate = event.endDate = command.dates[index];
        const auto body = deleting ? std::optional<std::string>{std::in_place} :
            MutationBody(event, command.recurrence, command.reminderMinutes);
        if (!body)
        {
            client.Fail(FeishuResult::InvalidInput);
            return;
        }
        const auto& id = command.boundTargets[index];
        const auto response = client.Api(path + Encode(id), deleting ? L"DELETE" : L"PATCH", *body);
        if (!response)
        {
            // A prior attempt may have deleted an earlier event before a later request failed.
            if (!deleting || (data.view.errorCode != 193001 && data.view.errorCode != 193003))
            {
                if (index > 0) data.view.result = FeishuResult::Partial;
                return;
            }
            client.Fail(FeishuResult::Ready);
        }
        if (deleting)
            std::erase_if(data.view.events, [&](const auto& item) {
                return item.calendarId == calendar.id &&
                    (item.id == id || (command.wholeSeries && IsFeishuInstanceOf(id, item.id)));
            });
        else RememberEvent(data, *response, calendar);
    }
}

// One protected atomic checkpoint per account and upload. Only remote
// identities and the confirmed prefix are needed, never event text or tokens.
bool SaveSeriesProgress(const std::filesystem::path& file, const Data::PendingSeries& pending)
{
    std::ostringstream out;
    out << "Series1 " << pending.key << ' ' << std::quoted(pending.master) << ' '
        << pending.confirmed << ' ' << pending.instances.size() << '\n';
    for (const auto& [origin, id] : pending.instances)
        out << origin << ' ' << std::quoted(id) << '\n';
    auto text = std::move(out).str();
    return SaveProtected(file, text);
}

bool ReadSeriesProgress(const std::filesystem::path& file, const FeishuCommand& command,
    Data::PendingSeries& pending)
{
    const auto text = LoadProtected(file, 3 * 1024 * 1024);
    if (!text) return false;
    std::istringstream in(*text);
    std::string version, key;
    std::size_t count = 0;
    if (!(in >> version >> key >> std::quoted(pending.master) >> pending.confirmed >> count) ||
        version != "Series1" || key != pending.key || !Safe(pending.master, 512) ||
        !pending.master.ends_with("_0") || pending.master.size() <= 2 ||
        (count && count != command.uploadExceptions.size()) || pending.confirmed > count) return false;
    std::set<std::string> seen;
    for (std::size_t i = 0; i < count; ++i)
    {
        std::string date, id;
        if (!(in >> date >> std::quoted(id)) || !command.uploadExceptions.contains(date) ||
            !IsFeishuInstanceOf(pending.master, id) ||
            !seen.insert(id).second || !pending.instances.emplace(date, id).second) return false;
    }
    in >> std::ws;
    return in.eof();
}

// Resolve every target before changing any instance. In particular, a move
// onto another occurrence's date must not change the identity of either one.
bool ResolveUploadInstances(Client& client, const std::string& path, const FeishuCommand& command,
    Data::PendingSeries& pending)
{
    if (!pending.instances.empty()) return true;
    if (pending.master.size() <= 2 || !pending.master.ends_with("_0")) return false;
    std::map<std::string, std::string> instances;
    for (const auto& entry : command.uploadExceptions)
    {
        const auto& origin = entry.first;
        if (instances.contains(origin)) continue;
        const auto day = Day(origin);
        if (!day) return false;
        // At most one occurrence a day. Include both adjoining days for
        // all-day events and open interval endpoints in different zones.
        const auto response = client.Api(path + "/" + Encode(pending.master) +
            "/instances?page_size=100&start_time=" + Timestamp(*day - days{1}, 0) +
            "&end_time=" + Timestamp(*day + days{32}, 0));
        const auto* items = response ? Items(*response) : nullptr;
        if (!items || Bool(*response->Find("data"), "has_more")) return false;
        for (const auto& item : items->array)
        {
            const auto id = Field(item, "event_id");
            if (!IsFeishuInstanceOf(pending.master, id) ||
                Bool(item, "is_exception") || Field(item, "status") == "cancelled" ||
                Field(item, "status") == "canceled") continue;
            std::string date;
            int minute = 0;
            if (!ReadTime(item.Find("start_time"), command.event.allDay, date, minute) ||
                (!command.event.allDay && minute != command.event.startMinutes) ||
                !command.uploadExceptions.contains(date)) continue;
            const auto [it, inserted] = instances.emplace(date, id);
            if (!inserted && it->second != id) return false;
        }
        if (!instances.contains(origin)) return false;
    }
    std::set<std::string> ids;
    for (const auto& entry : instances)
        if (!ids.insert(entry.second).second) return false;
    pending.instances = std::move(instances);
    return true;
}

void CreateWithExceptions(Client& client, Data& data, const FeishuCommand& command,
    const FeishuCalendarInfo& calendar, const std::string& path, const std::string& key,
    const std::string& masterBody)
{
    // Validate the complete request before creating anything on the server.
    std::map<std::string, std::string> bodies;
    for (const auto& [origin, change] : command.uploadExceptions)
    {
        if (!change) continue;
        auto body = MutationBody(*change, {}, change->reminderMinutes);
        if (!body) { client.Fail(FeishuResult::InvalidInput); return; }
        bodies.emplace(origin, std::move(*body));
    }
    const auto account = BindingAccountKey(data.account);
    // The master key already includes the calendar, local ID, revision and
    // master body. Include the exception payload in the checkpoint identity.
    std::string identity = account + "/" + key;
    for (const auto& [origin, change] : command.uploadExceptions)
        identity += "\n" + origin + "/" + (change ? bodies.at(origin) : "cancel");
    Data::PendingSeries pending{DateRequestKey(identity, 0), {}, {}, 0};
    if (account.empty() || pending.key.empty()) { client.Fail(FeishuResult::Failed); return; }
    const auto file = client.SeriesPath(pending.key);
    std::error_code error;
    if (std::filesystem::exists(file, error))
    {
        if (!ReadSeriesProgress(file, command, pending))
        {
            client.Fail(FeishuResult::SaveFailed);
            return;
        }
    }
    else
    {
        if (error) { client.Fail(FeishuResult::SaveFailed); return; }
        const auto response = client.Api(path + "?idempotency_key=" + Encode(key), L"POST", masterBody);
        if (!response) return;
        pending.master = RememberEvent(data, *response, calendar);
        if (!Safe(pending.master, 512) || !pending.master.ends_with("_0") ||
            !SaveSeriesProgress(file, pending))
        {
            client.Fail(FeishuResult::LocalRetained);
            return;
        }
    }
    const bool resuming = !pending.instances.empty();
    if (!ResolveUploadInstances(client, path, command, pending) ||
        (!resuming && !SaveSeriesProgress(file, pending)))
    {
        data.view.result = FeishuResult::Partial;
        return;
    }
    const auto firstUnconfirmed = pending.confirmed + 1;
    std::size_t index = 0;
    for (const auto& [origin, id] : pending.instances)
    {
        if (++index <= pending.confirmed) continue;
        const auto body = bodies.find(origin);
        const auto response = body == bodies.end() ? client.Api(path + "/" + Encode(id), L"DELETE") :
            client.Api(path + "/" + Encode(id), L"PATCH", body->second);
        if (!response)
        {
            // Only the first unconfirmed request may have lost its reply.
            // Never turn a failed PATCH or a permission error into success.
            if (body != bodies.end() || !resuming || index != firstUnconfirmed ||
                (data.view.errorCode != 193001 && data.view.errorCode != 193003))
            {
                data.view.result = FeishuResult::Partial;
                return;
            }
            client.Fail(FeishuResult::Ready);
        }
        pending.confirmed = index;
        if (!SaveSeriesProgress(file, pending))
        {
            client.Fail(FeishuResult::Partial);
            return;
        }
    }
    std::erase_if(pending.instances, [&](const auto& item) { return !bodies.contains(item.first); });
    data.createdBinding = FeishuBinding{account, calendar.id, calendar.name,
        data.account.region, {{"", pending.master}}, std::move(pending.instances)};
    data.completedSeries = file;
}

void Mutate(Client& client, Data& data, const FeishuCommand& command)
{
    const auto& event = command.event;
    const auto* calendar = SelectedCalendar(data, event.calendarId);
    const bool creating = command.action == FeishuAction::Create;
    const bool deleting = command.action == FeishuAction::Remove;
    auto found = std::ranges::find_if(data.view.events, [&](const FeishuEvent& item) {
        return item.calendarId == event.calendarId && item.id == event.id;
    });
    if (!command.boundTargets.empty())
    {
        const auto target = std::ranges::find(data.view.calendars, event.calendarId, &FeishuCalendarInfo::id);
        if (target == data.view.calendars.end() || !target->writable)
            client.Fail(FeishuResult::Unauthorized);
        else MutateBound(client, data, command, *target);
        return;
    }
    if (!calendar || !calendar->writable || (!creating && (found == data.view.events.end() || !found->writable)))
    {
        client.Fail(FeishuResult::Unauthorized);
        return;
    }
    if (command.action == FeishuAction::Update && event.revision > 0 && found->revision != event.revision)
    {
        data.view.completedEventRevision = found->revision;
        client.Fail(FeishuResult::Conflict);
        return;
    }
    if (creating && command.bindLocal && !client.EnsureBindingIdentity()) return;
    if (creating && !command.dates.empty())
    {
        CreateDates(client, data, command, *calendar);
        return;
    }
    const auto path = CalendarPath(calendar->id) + "/events";
    if (deleting)
    {
        if (client.Api(path + "/" + Encode(event.id), L"DELETE"))
        {
            data.view.completedEventId = Row(*found, found->startDate, {}).id;
            data.view.events.erase(found);
        }
        return;
    }
    const auto body = MutationBody(event, command.recurrence, command.reminderMinutes);
    if (!body || (creating && !Safe(command.requestId, 64)))
    {
        client.Fail(FeishuResult::InvalidInput);
        return;
    }
    const auto key = creating && command.bindLocal && !command.localId.empty()
        ? DateRequestKey(command.localId + "/" + std::to_string(command.localRevision) +
            "/" + calendar->id + "/" + *body, 0)
        : command.requestId;
    if (creating && key.empty())
    {
        client.Fail(FeishuResult::Failed);
        return;
    }
    if (creating && !command.uploadExceptions.empty())
    {
        CreateWithExceptions(client, data, command, *calendar, path, key, *body);
        return;
    }
    const auto response = creating
        ? client.Api(path + "?idempotency_key=" + Encode(key), L"POST", *body)
        : client.Api(path + "/" + Encode(event.id), L"PATCH", *body);
    if (!response) return;
    const auto id = RememberEvent(data, *response, *calendar);
    if (creating && command.bindLocal)
    {
        if (Safe(id, 512)) data.createdBinding = FeishuBinding{BindingAccountKey(data.account), calendar->id,
            calendar->name, data.account.region, {{"", id}}};
        else client.Fail(FeishuResult::LocalRetained);
    }
}

using EventDateRanges = std::vector<std::pair<std::string, std::string>>;

EventDateRanges AffectedEventDates(const Data& data, const FeishuCommand& command)
{
    // A recurrence change without explicit dates can affect the entire cache.
    if (!command.recurrence.empty() || (command.wholeSeries && command.dates.empty())) return {};
    EventDateRanges dates;
    for (const auto& date : command.dates) dates.emplace_back(date, date);
    for (const auto& [origin, change] : command.uploadExceptions)
        if (change && change->startDate != origin) dates.emplace_back(change->startDate, change->endDate);
    if (command.dates.empty() && command.action != FeishuAction::Remove)
        dates.emplace_back(command.event.startDate, command.event.endDate);
    if (command.action != FeishuAction::Create)
        for (const auto& event : data.view.events)
            if (event.calendarId == command.event.calendarId &&
                (event.id == command.event.id ||
                    std::ranges::find(command.boundTargets, event.id) != command.boundTargets.end()))
                dates.emplace_back(event.startDate, event.endDate);
    return dates;
}

void InvalidateEventMonths(Data& data, const EventDateRanges& dates)
{
    const auto overlaps = [](std::string_view month, const std::string& from, const std::string& to) {
        return std::string_view{from}.substr(0, 7) <= month && month <= std::string_view{to}.substr(0, 7);
    };
    for (auto& cached : data.monthEvents)
    {
        const auto month = std::string_view{cached.date}.substr(0, 7);
        if (!dates.empty() && std::ranges::none_of(dates, [&](const auto& range) {
            return overlaps(month, range.first, range.second);
        })) continue;

        cached.complete = false;
        cached.missingCalendars.clear();
        std::erase(data.view.loadedMonths, cached.date);
        std::vector<FeishuEvent> events;
        for (const auto& event : data.view.events)
            if (overlaps(month, event.startDate, event.endDate))
                events.push_back(event);
        cached.events = std::make_shared<const std::vector<FeishuEvent>>(std::move(events));
    }
}

void UpdateConnectedView(Data& data)
{
    data.view.connected = true;
    data.view.region = data.account.region;
    data.view.events.clear();
    data.view.loadedMonths.clear();
    data.monthEvents.clear();
    data.view.calendars.clear();
    data.view.selected = data.account.selected;
    data.view.extra = {};
    data.view.extra.tasksEnabled = data.account.tasksAuthorized;
    data.calendarsLoaded = false;
    data.pendingDates.reset();
    data.completedSeries.clear();
}

bool ConnectDevice(Client& client, Data& data, const FeishuCommand& command,
    const std::filesystem::path& path, const FeishuDevicePrompt& prompt, std::stop_token stop)
{
    const auto savedAppPath = PendingDevicePath(path, command.region);
    const auto pendingPath = PendingDevicePath(path, command.region, command.newTenant);
    auto pending = ReadPendingDevice(pendingPath);
    const bool currentApp = !command.newTenant && !data.account.id.empty() && data.account.region == command.region;
    if (currentApp)
    {
        const bool registeredTasks = pending.app.id == data.account.id && pending.tasks;
        auto userId = data.account.userId;
        if (userId.empty() && data.account.selectionSet && data.account.expires > Now())
            userId = client.DeviceUserId(command.region, data.account.access);
        pending = {{data.account.id, data.account.secret}, data.account.tasksAuthorized || registeredTasks,
            std::move(userId), data.account.selectionSet, data.account.selected};
    }
    if (!pending.tasks)
    {
        const auto result = RegisterFeishuDeviceApp(command.region, command.newTenant, pending.app, prompt, stop);
        if (result != FeishuResult::Ready) return client.Fail(result);
        pending.tasks = true;
        if (!SavePendingDevice(pendingPath, pending)) return client.Fail(FeishuResult::SaveFailed);
    }
    if (stop.stop_requested()) return client.Fail(FeishuResult::DeviceCancelled);
    FeishuDeviceToken token;
    const auto result = AuthorizeFeishuDeviceApp(command.region, pending.app, token, prompt, stop);
    if (result != FeishuResult::Ready) return client.Fail(result);
    if (stop.stop_requested()) return client.Fail(FeishuResult::DeviceCancelled);
    Account account;
    account.userId = client.DeviceUserId(command.region, token.access);
    if (stop.stop_requested()) return client.Fail(FeishuResult::DeviceCancelled);
    if (!account.userId.empty() && account.userId == pending.userId)
    {
        account.selected = pending.selected;
        account.selectionSet = pending.selectionSet;
    }
    account.id = pending.app.id;
    account.secret = pending.app.secret;
    account.region = command.region;
    account.deviceFlow = true;
    pending.userId = account.userId;
    pending.selected = account.selected;
    pending.selectionSet = account.selectionSet;
    if (!SavePendingDevice(savedAppPath, pending)) return client.Fail(FeishuResult::SaveFailed);
    if (!client.AcceptDeviceToken(std::move(account), std::move(token))) return false;
    if (command.newTenant)
    {
        std::error_code error;
        std::filesystem::remove(pendingPath, error);
    }
    UpdateConnectedView(data);
    return true;
}

Data Run(Data data, FeishuCommand command,
    const std::filesystem::path& path, const FeishuDevicePrompt& prompt, std::stop_token token,
    bool reloadMonth)
{
    data.view.result = FeishuResult::Ready;
    data.view.errorCode = 0;
    data.view.failedCalendars.clear();
    if (!command.requestId.empty())
    {
        data.view.completedEventId.clear();
        data.view.completedEventRevision = 0;
    }
    Client client(data, path, token);
    if (command.action == FeishuAction::BeginDevice && !ConnectDevice(client, data, command, path, prompt, token))
    {
        return data;
    }
    if (command.action == FeishuAction::Disconnect)
    {
        const auto& account = data.account;
        if (!account.id.empty())
        {
            const auto devicePath = PendingDevicePath(path, account.region);
            const auto old = ReadPendingDevice(devicePath);
            const bool tasks = account.tasksAuthorized || (old.app.id == account.id && old.tasks);
            if (!SavePendingDevice(devicePath, {{account.id, account.secret}, tasks,
                account.userId, account.selectionSet, account.selected}))
            {
                client.Fail(FeishuResult::SaveFailed);
                return data;
            }
        }
        std::error_code error;
        std::filesystem::remove(path, error);
        if (error)
            client.Fail(FeishuResult::SaveFailed);
        else
        {
            data.account = {};
            data.view = {};
            data.calendarsLoaded = false;
            data.pendingDates.reset();
            data.completedSeries.clear();
        }
        return data;
    }
    if (command.action == FeishuAction::SelectCalendars)
    {
        if (!client.SaveCalendarSelection(std::move(command.selected))) return data;
        data.monthEvents.clear();
        data.view.loadedMonths.clear();
        std::erase_if(data.view.events, [&](const FeishuEvent& event) {
            return std::ranges::find(data.account.selected, event.calendarId) == data.account.selected.end();
        });
    }
    if (command.action == FeishuAction::Create || command.action == FeishuAction::Update ||
        command.action == FeishuAction::Remove)
    {
        data.completedSeries.clear();
        const auto dates = AffectedEventDates(data, command);
        Mutate(client, data, command);
        if (data.view.result == FeishuResult::Ready || data.view.result == FeishuResult::Partial)
            InvalidateEventMonths(data, dates);
        return data;
    }
    if (command.action == FeishuAction::Extra)
    {
        const auto result = ApplyFeishuExtra(command.extra, data.view.extra,
            [&](const std::string& endpoint, const wchar_t* method, const std::string& body) {
                return client.UserApi(endpoint, method, body);
            });
        if (result == FeishuExtraResult::InvalidInput)
            client.Fail(FeishuResult::InvalidInput);
        else if (result == FeishuExtraResult::Failed && data.view.result == FeishuResult::Ready)
            client.Fail(FeishuResult::Failed);
        else if (result == FeishuExtraResult::Completed)
            client.Fail(FeishuResult::Ready);
        return data;
    }
    if ((command.action == FeishuAction::Refresh || command.action == FeishuAction::BeginDevice) &&
        !LoadCalendars(client, data))
        return data;
    const auto date = command.date.empty() ? CalendarService::CurrentLocalNow().date : command.date;
    const bool loadMonth = command.action == FeishuAction::LoadMonth;
    LoadEvents(client, data, date, !loadMonth, loadMonth && !reloadMonth);
    return data;
}

std::string RowId(const FeishuEvent& event, const std::string& date)
{
    return std::string(FeishuEventPrefix) + event.rowKey + "/" + date;
}

CalendarEvent Row(const FeishuEvent& event, const std::string& date, const std::wstring& calendar)
{
    CalendarEvent result;
    result.id = RowId(event, date);
    result.date = date;
    result.title = event.title.empty() ? "\xE2\x80\x94" : event.title;
    result.notes = event.notes;
    result.reminderMinutes = event.reminderMinutes;
    result.allDay = event.allDay;
    result.startMinutes = date == event.startDate ? event.startMinutes : 0;
    result.endMinutes = date == event.endDate ? event.endMinutes : 1440;
    result.subscriptionName = calendar;
    result.remoteCalendarId = event.calendarId;
    result.remoteEventId = event.id;
    result.remoteWritable = event.writable;
    result.remoteLinkable = event.linkable;
    result.revision = event.revision;
    return result;
}
}

bool SetFeishuSeries(FeishuCommand& command, const CalendarSeries& series)
{
    const auto first = CalendarEditorOccurrenceDate(series);
    if (!first) return false;
    command.event.startDate = command.event.endDate = *first;
    const auto& rule = series.rule;
    if (rule.kind == "dates")
    {
        command.dates = rule.dates;
        return true;
    }
    if (rule.kind == "weekly")
    {
        constexpr std::array<std::string_view, 7> names{"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
        command.recurrence = "FREQ=WEEKLY;WKST=MO;BYDAY=";
        bool firstDay = true;
        for (const auto day : rule.weekdays)
        {
            if (!firstDay) command.recurrence += ',';
            command.recurrence += names[static_cast<std::size_t>(day - 1)];
            firstDay = false;
        }
    }
    else if (rule.kind == "monthly")
        command.recurrence = "FREQ=MONTHLY;BYMONTHDAY=" + std::to_string(rule.monthDay == 0 ? -1 : rule.monthDay);
    else return false;
    command.recurrence += ";INTERVAL=" + std::to_string(rule.interval);
    if (!rule.endDate.empty())
    {
        const auto day = Day(rule.endDate);
        if (!day) return false;
        if (series.event.allDay)
            command.recurrence += ";UNTIL=" + std::format("{:%Y%m%d}", *day);
        else
            command.recurrence += ";UNTIL=" + std::format("{:%Y%m%dT%H%M%SZ}",
                current_zone()->to_sys(local_seconds{*day} + seconds{86399}, choose::latest));
    }
    return true;
}

struct FeishuCalendar::State
{
    explicit State(std::filesystem::path file) : path(std::move(file)) {}

    struct WindowRequest
    {
        std::string date;
        bool reload = false;
    };

    std::filesystem::path path;
    Data data;
    std::mutex deviceMutex;
    std::optional<std::pair<FeishuDeviceStep, std::wstring>> devicePrompt;
    std::future<Data> result;
    std::string activeRequest;
    std::string activeMonth;
    bool loadingEvents = false;
    std::optional<FeishuCommand> deferredMutation;
    MonthWindow window;
    std::deque<WindowRequest> windowRequests;
    std::deque<std::string> requestedMonths;
    std::map<std::string, steady_clock::time_point> monthRetry;
    steady_clock::time_point nextRefresh{};
    bool loaded = false;
    std::function<void()> wakeCallback;
    std::atomic_bool wakePending = false;
    // Join before destroying the state used by the worker.
    std::jthread worker;

    void SignalWake(const std::function<void()>& wake)
    {
        if (wake && !wakePending.exchange(true)) wake();
    }

    void WakeForQueuedMonths()
    {
        if (data.view.busy || !data.view.connected ||
            (windowRequests.empty() && requestedMonths.empty()))
            return;
        if (data.calendarsLoaded ? !data.account.selected.empty() : steady_clock::now() >= nextRefresh)
            SignalWake(wakeCallback);
    }

    bool HasMonth(const std::string& month) const
    {
        return std::ranges::find(data.view.loadedMonths, month) != data.view.loadedMonths.end();
    }

    bool CoolingDown(const std::string& month) const
    {
        const auto retry = monthRetry.find(month);
        return retry != monthRetry.end() && retry->second > steady_clock::now();
    }

    void RequestWindow(MonthWindow months, bool reload)
    {
        auto previous = std::exchange(windowRequests, {});
        window = std::move(months);
        for (const auto& month : window)
        {
            if (month.empty() || month == activeMonth) continue;
            const auto queued = std::ranges::find(previous, month, &WindowRequest::date);
            const bool force = reload || (queued != previous.end() && queued->reload);
            if (force || (!HasMonth(month) && !CoolingDown(month)))
                windowRequests.push_back({month, force});
        }
        WakeForQueuedMonths();
    }

    FeishuResult Start(FeishuCommand command, bool reloadMonth = false)
    {
        activeRequest = command.requestId;
        const bool device = command.action == FeishuAction::BeginDevice;
        const bool load = command.action == FeishuAction::Refresh || command.action == FeishuAction::LoadMonth;
        try
        {
            std::packaged_task<Data(std::stop_token)> task(
                [this, copy = data, protectedMonths = window, path = path, command = std::move(command), reloadMonth]
                (std::stop_token token) mutable {
                    copy.cacheWindow = std::move(protectedMonths);
                    const auto request = command.requestId;
                    auto finished = Run(std::move(copy), std::move(command), path,
                        [this](FeishuDeviceStep step, std::wstring url) {
                            const std::lock_guard lock(deviceMutex);
                            devicePrompt.emplace(step, std::move(url));
                        }, token, reloadMonth);
                    if (!request.empty())
                    {
                        finished.view.completedRequest = request;
                        finished.view.completedResult = finished.view.result;
                    }
                    return finished;
                });
            auto pending = task.get_future();
            worker = std::jthread([this, task = std::move(task), wake = wakeCallback](std::stop_token token) mutable {
                task(token);
                if (!token.stop_requested()) SignalWake(wake);
            });
            result = std::move(pending);
        }
        catch (const std::system_error&)
        {
            activeRequest.clear();
            return FeishuResult::Unavailable;
        }
        if (!activeRequest.empty() && data.view.completedRequest == activeRequest)
            data.view.completedRequest.clear();
        data.view.busy = true;
        loadingEvents = load;
        if (device)
        {
            data.view.deviceStep = FeishuDeviceStep::Preparing;
            data.view.authorizationUrl.clear();
        }
        ++data.view.revision;
        return FeishuResult::Ready;
    }
};

FeishuCalendar::FeishuCalendar(std::filesystem::path file) : state_(std::make_unique<State>(std::move(file))) {}
FeishuCalendar::~FeishuCalendar() = default;

void FeishuCalendar::SetWakeCallback(std::function<void()> wake)
{
    state_->wakeCallback = std::move(wake);
    state_->WakeForQueuedMonths();
}

bool FeishuCalendar::WakePending() const
{
    return state_->wakePending.load();
}

void FeishuCalendar::Load()
{
    if (state_->loaded) return;
    state_->data.account = ReadAccount(state_->path);
    auto& view = state_->data.view;
    view.connected = !state_->data.account.access.empty();
    if (view.connected) view.result = FeishuResult::Busy;
    view.region = state_->data.account.region;
    view.extra.tasksEnabled = state_->data.account.tasksAuthorized;
    view.selected = state_->data.account.selected;
    view.date = CalendarService::CurrentLocalNow().date;
    ++view.revision;
    state_->loaded = true;
}

FeishuResult FeishuCalendar::Apply(FeishuCommand command)
{
    auto& state = *state_;
    auto& view = state.data.view;
    if (!state.loaded) return FeishuResult::Unavailable;
    if (command.action == FeishuAction::LoadMonth)
    {
        // The panel supplies its visible month. Internal workers still read one
        // calendar month at a time through Start.
        if (!view.connected) return FeishuResult::Unauthorized;
        auto window = MonthsAround(command.date);
        if (window.front().empty()) return FeishuResult::InvalidInput;
        state.RequestWindow(std::move(window), false);
        return FeishuResult::Ready;
    }
    if (command.action == FeishuAction::CancelDevice)
    {
        if (view.deviceStep != FeishuDeviceStep::None) state.worker.request_stop();
        return FeishuResult::Ready;
    }
    if (view.busy)
    {
        const bool writesEvent = command.action == FeishuAction::Create ||
            command.action == FeishuAction::Update || command.action == FeishuAction::Remove;
        if (writesEvent && !command.requestId.empty() && state.loadingEvents && !state.deferredMutation)
        {
            if (view.completedRequest == command.requestId) view.completedRequest.clear();
            state.deferredMutation = std::move(command);
            ++view.revision;
            return FeishuResult::Ready;
        }
        return FeishuResult::Busy;
    }
    if (command.action == FeishuAction::BeginDevice)
    {
        if (command.region != FeishuRegion::Feishu && command.region != FeishuRegion::Lark)
            return FeishuResult::InvalidInput;
        return state.Start(std::move(command));
    }
    if (command.action == FeishuAction::Disconnect) return state.Start(std::move(command));
    if (!view.connected) return FeishuResult::Unauthorized;
    if (command.action == FeishuAction::Refresh)
    {
        if (command.date.empty()) command.date = CalendarService::CurrentLocalNow().date;
        auto window = MonthsAround(command.date);
        if (window.front().empty()) return FeishuResult::InvalidInput;
        const auto result = state.Start(std::move(command));
        if (result == FeishuResult::Ready)
        {
            state.activeMonth = window.front();
            state.RequestWindow(std::move(window), true);
        }
        return result;
    }
    if (command.action == FeishuAction::Extra)
    {
        const auto kind = command.extra.action;
        if (kind == FeishuExtraAction::Attendees || kind == FeishuExtraAction::Invite ||
            kind == FeishuExtraAction::RemoveAttendee || kind == FeishuExtraAction::Reply)
        {
            const auto event = std::ranges::find_if(view.events, [&](const FeishuEvent& entry) {
                return entry.calendarId == command.extra.calendarId && entry.id == command.extra.id;
            });
            if (event == view.events.end() || ((kind == FeishuExtraAction::Invite ||
                kind == FeishuExtraAction::RemoveAttendee) && !event->writable))
                return FeishuResult::Unauthorized;
        }
        else if (!view.extra.tasksEnabled) return FeishuResult::Unauthorized;
    }
    if (command.action == FeishuAction::SelectCalendars)
    {
        std::ranges::sort(command.selected);
        const auto duplicates = std::ranges::unique(command.selected);
        command.selected.erase(duplicates.begin(), duplicates.end());
        if (command.selected.size() > MaxSelected ||
            std::ranges::any_of(command.selected, [&](const std::string& id) {
                return std::ranges::find(view.calendars, id, &FeishuCalendarInfo::id) == view.calendars.end();
            }))
            return FeishuResult::InvalidInput;
    }
    return state.Start(std::move(command));
}

bool FeishuCalendar::Tick()
{
    auto& state = *state_;
    state.wakePending.store(false);
    auto& view = state.data.view;
    bool changed = false;
    {
        const std::lock_guard lock(state.deviceMutex);
        if (state.devicePrompt)
        {
            view.deviceStep = state.devicePrompt->first;
            view.authorizationUrl = std::move(state.devicePrompt->second);
            state.devicePrompt.reset();
            ++view.revision;
        }
    }
    if (view.busy && state.result.wait_for(seconds{0}) == std::future_status::ready)
    {
        const auto revision = view.revision + 1;
        try
        {
            auto result = state.result.get();
            if (state.loadingEvents && state.activeRequest.empty())
            {
                // Local persistence can finish after the read worker copied Data.
                result.view.completedRequest = view.completedRequest;
                result.view.completedResult = view.completedResult;
                result.view.completedEventId = view.completedEventId;
                result.view.completedEventRevision = view.completedEventRevision;
                result.createdBinding = std::move(state.data.createdBinding);
                result.completedSeries = std::move(state.data.completedSeries);
            }
            if (result.account.id != state.data.account.id || result.account.userId != state.data.account.userId ||
                result.account.region != state.data.account.region)
            {
                state.requestedMonths.clear();
                state.windowRequests.clear();
                state.window = {};
                state.monthRetry.clear();
            }
            else if (state.loadingEvents && result.cacheWindow != state.window)
            {
                // A page can change while WinHTTP is loading the old one. Keep
                // the new page's already cached months through that handoff.
                result.cacheWindow = state.window;
                bool restored = false;
                for (const auto& month : state.window)
                {
                    const auto cached = std::ranges::find(state.data.monthEvents, month, &Data::CachedMonth::date);
                    if (cached != state.data.monthEvents.end() &&
                        std::ranges::find(result.monthEvents, month, &Data::CachedMonth::date) == result.monthEvents.end())
                    {
                        StoreMonth(result, *cached);
                        std::rotate(result.monthEvents.begin(), result.monthEvents.end() - 1, result.monthEvents.end());
                        restored = true;
                    }
                }
                if (restored) RebuildMonthView(result);
            }
            changed = result.view.events != view.events || result.view.calendars != view.calendars ||
                result.view.selected != view.selected || result.view.connected != view.connected ||
                result.view.region != view.region || result.view.loadedMonths != view.loadedMonths ||
                result.view.failedCalendars != view.failedCalendars ||
                result.view.completedRequest != view.completedRequest ||
                result.view.completedResult != view.completedResult;
            state.data = std::move(result);
        }
        catch (const std::exception&)
        {
            view.result = FeishuResult::Failed;
            if (!state.activeRequest.empty())
            {
                view.completedRequest = state.activeRequest;
                view.completedResult = FeishuResult::Failed;
                view.completedEventId.clear();
                view.completedEventRevision = 0;
                changed = true;
            }
        }
        state.activeRequest.clear();
        state.loadingEvents = false;
        if (!state.activeMonth.empty())
        {
            if (view.result != FeishuResult::Ready)
                state.monthRetry[state.activeMonth] = steady_clock::now() + seconds{30};
            state.activeMonth.clear();
        }
        view.busy = false;
        view.deviceStep = FeishuDeviceStep::None;
        view.authorizationUrl.clear();
        view.revision = revision;
        state.nextRefresh = steady_clock::now() +
            (state.data.calendarsLoaded ? seconds{300} : seconds{30});
    }
    if (!view.busy && state.deferredMutation)
    {
        auto command = std::exchange(state.deferredMutation, std::nullopt);
        const auto request = command->requestId;
        if (state.Start(std::move(*command)) != FeishuResult::Ready)
        {
            view.result = view.completedResult = FeishuResult::Unavailable;
            view.errorCode = 0;
            view.completedRequest = request;
            view.completedEventId.clear();
            view.completedEventRevision = 0;
            ++view.revision;
            changed = true;
        }
    }
    if (view.connected && !view.busy && state.data.calendarsLoaded && !state.data.account.selected.empty())
    {
        while (!state.windowRequests.empty() || !state.requestedMonths.empty())
        {
            State::WindowRequest request;
            if (!state.windowRequests.empty())
            {
                request = std::move(state.windowRequests.front());
                state.windowRequests.pop_front();
            }
            else
            {
                request = {std::move(state.requestedMonths.front()), false};
                state.requestedMonths.pop_front();
            }
            if (!request.reload && (state.HasMonth(request.date) || state.CoolingDown(request.date))) continue;
            FeishuCommand command;
            command.action = FeishuAction::LoadMonth;
            command.date = request.date;
            if (state.Start(std::move(command), request.reload) == FeishuResult::Ready)
                state.activeMonth = std::move(request.date);
            else
                state.monthRetry[request.date] = steady_clock::now() + seconds{30};
            break;
        }
    }
    if (view.connected && !view.busy && steady_clock::now() >= state.nextRefresh)
    {
        FeishuCommand command;
        command.date = state.window.front().empty() ? view.date : state.window.front();
        auto month = MonthsAround(command.date);
        if (state.Start(std::move(command)) == FeishuResult::Ready)
            state.activeMonth = std::move(month.front());
        else
            state.nextRefresh = steady_clock::now() + minutes{1};
    }
    return changed;
}

void FeishuCalendar::RequestEvents(const std::string& from, const std::string& to)
{
    auto& state = *state_;
    if (!state.data.view.connected || state.data.account.selected.empty()) return;
    const auto start = Day(from);
    const auto end = Day(to);
    if (!start || !end || *end < *start) return;
    const year_month_day firstDate{sys_days{start->time_since_epoch()}};
    const year_month_day lastDate{sys_days{end->time_since_epoch()}};
    const auto lastMonth = lastDate.year() / lastDate.month();
    auto month = firstDate.year() / firstDate.month();
    // Keep bounded demand for the adjacent months in a normal month or agenda view.
    if (lastMonth - month >= months{static_cast<int>(CachedMonths)}) return;
    const auto now = steady_clock::now();
    std::erase_if(state.monthRetry, [&](const auto& entry) { return entry.second <= now; });
    const auto queue = [&](year_month wanted) {
        const auto date = DateString(local_days{wanted / 1});
        if (date == state.activeMonth || state.monthRetry.contains(date) ||
            state.HasMonth(date) ||
            std::ranges::find(state.windowRequests, date, &State::WindowRequest::date) != state.windowRequests.end() ||
            std::ranges::find(state.requestedMonths, date) != state.requestedMonths.end())
            return;
        if (state.requestedMonths.size() == CachedMonths) state.requestedMonths.pop_front();
        state.requestedMonths.push_back(date);
    };
    if (lastMonth - month == months{2}) queue(month + months{1});
    for (; month <= lastMonth; month += months{1}) queue(month);
    state.WakeForQueuedMonths();
}

std::optional<FeishuSnapshot> FeishuCalendar::Snapshot(std::uint64_t previous) const
{
    const auto& view = state_->data.view;
    return state_->loaded && view.revision != previous ? std::optional{view} : std::nullopt;
}

std::optional<FeishuBinding> FeishuCalendar::TakeCreatedBinding()
{
    return std::exchange(state_->data.createdBinding, std::nullopt);
}

std::string FeishuCalendar::AccountKey() const
{
    return BindingAccountKey(state_->data.account);
}

namespace
{
std::string MasterId(const FeishuEvent& event)
{
    if (!event.recurringEventId.empty())
        return event.recurringEventId.find('_') == std::string::npos ?
            event.recurringEventId + "_0" : event.recurringEventId;
    const auto separator = event.id.rfind('_');
    if (separator == std::string::npos) return event.id;
    const std::string_view suffix = std::string_view(event.id).substr(separator + 1);
    if (suffix.empty() || !std::ranges::all_of(suffix, [](char c) { return c >= '0' && c <= '9'; }))
        return event.id;
    return event.id.substr(0, separator + 1) + "0";
}
}

std::optional<std::string> FeishuCalendar::BoundOccurrence(const FeishuBinding& binding, const std::string& date) const
{
    if (const auto mapped = binding.eventIds.find(date); mapped != binding.eventIds.end())
        return mapped->second;
    const auto master = binding.eventIds.find("");
    if (master == binding.eventIds.end()) return std::nullopt;
    std::optional<std::string> match;
    for (const auto& event : state_->data.view.events)
        if (event.calendarId == binding.calendarId && event.startDate == date &&
            event.id != master->second && MasterId(event) == master->second)
        {
            // Exclude moved overrides already identified by their original
            // date. The other instance on this day remains independently editable.
            if (std::ranges::any_of(binding.occurrenceIds, [&](const auto& item) {
                    return item.second == event.id;
                })) continue;
            // Two occurrences can land on one day after rescheduling. Never
            // pick one by cache order for a destructive operation.
            if (match && *match != event.id) return std::nullopt;
            match = event.id;
        }
    return match;
}

void FeishuCalendar::CompleteLocalMutation(const std::string& id, int revision, bool ok)
{
    auto& view = state_->data.view;
    if (ok)
    {
        view.completedEventId = id;
        view.completedEventRevision = revision;
        // Keep the final checkpoint through a local save failure or exit.
        if (!state_->data.completedSeries.empty())
        {
            std::error_code error;
            std::filesystem::remove(state_->data.completedSeries, error);
            state_->data.completedSeries.clear();
        }
    }
    else
    {
        view.result = view.completedResult = FeishuResult::LocalRetained;
    }
    ++view.revision;
}

void FeishuCalendar::AppendEvents(std::vector<CalendarEvent>& output, const std::string& from,
    const std::string& to, const std::map<std::string, std::set<std::string>>& boundIds) const
{
    const auto& data = state_->data;
    for (const auto& event : data.view.events)
    {
        const auto* source = SelectedCalendar(data, event.calendarId);
        if (!source || event.startDate > to || event.endDate < from) continue;
        if (const auto bound = boundIds.find(event.calendarId); bound != boundIds.end() &&
            (bound->second.contains(event.id) || bound->second.contains(MasterId(event))))
            continue;
        const auto lastDate = std::min(to, event.endDate);
        auto date = std::max(from, event.startDate);
        while (date <= lastDate)
        {
            if (event.allDay || date != event.endDate || date == event.startDate || event.endMinutes != 0)
                output.push_back(Row(event, date, Utf8ToWide(source->name)));
            const auto next = CalendarService::AddDays(date, 1);
            if (!next) break;
            date = *next;
        }
    }
}

std::optional<CalendarEvent> FeishuCalendar::EventById(const std::string& id) const
{
    const auto slash = id.rfind('/');
    if (slash == id.npos) return std::nullopt;
    const auto date = id.substr(slash + 1);
    std::vector<CalendarEvent> rows;
    AppendEvents(rows, date, date, {});
    const auto found = std::ranges::find(rows, id, &CalendarEvent::id);
    return found == rows.end() ? std::nullopt : std::optional{*found};
}
}
