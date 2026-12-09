#include "calendar_feishu_extras.h"

#include "common/utils.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace snowdesktop::calendar
{
namespace
{
constexpr std::string_view TaskBase = "/open-apis/task/v2/tasks";
constexpr std::string_view ListBase = "/open-apis/task/v2/tasklists";

std::string GetString(const JsonValue& value, const char* key)
{
    const auto* field = value.Find(key);
    return field && field->IsString() ? field->string : std::string{};
}

std::string Quote(const std::string& input)
{
    return "\"" + JsonEscapeUtf8(Utf8ToWide(input)) + "\"";
}

std::string Encode(std::string_view value)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char byte : value)
    {
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.')
            encoded += static_cast<char>(byte);
        else
        {
            encoded += '%';
            encoded += hex[byte >> 4];
            encoded += hex[byte & 15];
        }
    }
    return encoded;
}

bool ValidId(const std::string& id)
{
    return !id.empty() && id.size() <= 512 && std::ranges::none_of(id,
        [](unsigned char value) { return value <= ' ' || value == 127; });
}

template <class Row, class Parse>
std::optional<std::vector<Row>> ReadList(const std::string& path,
    const FeishuRequest& request, Parse parse)
{
    std::string token;
    std::vector<Row> result;
    for (int page = 0; page < 12; ++page)
    {
        const auto response = request(path + "?page_size=50" +
            (token.empty() ? "" : "&page_token=" + Encode(token)), L"GET", {});
        const auto* data = response ? response->Find("data") : nullptr;
        if (!data || !data->IsObject()) return std::nullopt;
        if (const auto* rows = data->Find("items"); rows && rows->IsArray())
        {
            for (const auto& row : rows->array)
            {
                Row value = parse(row);
                if (!value.id.empty()) result.push_back(std::move(value));
            }
        }
        const auto* more = data->Find("has_more");
        if (!more || !more->IsBoolean() || !more->boolean) return result;
        auto next = GetString(*data, "page_token");
        if (next.empty() || next == token || next.size() > 4096) return std::nullopt;
        token = std::move(next);
    }
    return std::nullopt;
}

FeishuTaskItem ReadTask(const JsonValue& row)
{
    const auto completed = GetString(row, "completed_at");
    const auto* due = row.Find("due");
    return {GetString(row, "guid"), GetString(row, "summary"), GetString(row, "description"),
        due ? GetString(*due, "timestamp") : std::string{}, !completed.empty() && completed != "0"};
}

bool LoadTasks(FeishuExtras& state, const FeishuRequest& request,
    const std::string& taskList, const std::string& parent)
{
    const auto path = !parent.empty() ? std::string(TaskBase) + "/" + Encode(parent) + "/subtasks" :
        taskList.empty() ? std::string(TaskBase) : std::string(ListBase) + "/" + Encode(taskList) + "/tasks";
    auto rows = ReadList<FeishuTaskItem>(path, request, ReadTask);
    if (!rows) return false;
    state.tasks = std::move(*rows);
    state.taskList = taskList;
    state.parentTask = parent;
    return true;
}

bool LoadAttendees(FeishuExtras& state, const FeishuRequest& request,
    const std::string& calendar, const std::string& event, const std::string& path)
{
    auto rows = ReadList<FeishuNamedItem>(path + "/attendees", request, [](const JsonValue& row) {
        auto name = GetString(row, "display_name");
        if (name.empty()) name = GetString(row, "third_party_email");
        if (name.empty()) name = GetString(row, "attendee_id");
        return FeishuNamedItem{GetString(row, "attendee_id"), std::move(name), GetString(row, "rsvp_status")};
    });
    if (!rows) return false;
    state.attendees = std::move(*rows);
    state.calendarId = calendar;
    state.eventId = event;
    return true;
}

FeishuExtraResult ApplyAttendees(const FeishuExtraCommand& command,
    FeishuExtras& state, const FeishuRequest& request)
{
    using enum FeishuExtraAction;
    using enum FeishuExtraResult;
    if (!ValidId(command.calendarId) || !ValidId(command.id)) return InvalidInput;
    const auto path = "/open-apis/calendar/v4/calendars/" + Encode(command.calendarId) +
        "/events/" + Encode(command.id);
    if (command.action == Attendees)
        return LoadAttendees(state, request, command.calendarId, command.id, path) ? Completed : Failed;
    if (command.action == Reply)
    {
        if (command.value != "accept" && command.value != "decline" && command.value != "tentative")
            return InvalidInput;
        return request(path + "/reply", L"POST", "{\"rsvp_status\":" + Quote(command.value) + "}")
            ? Completed : Failed;
    }
    if (!ValidId(command.value)) return InvalidInput;
    if (command.action == Invite)
    {
        const auto at = command.value.find('@');
        if (at == std::string::npos || at == 0 || at + 1 == command.value.size()) return InvalidInput;
        if (!request(path + "/attendees", L"POST",
            "{\"attendees\":[{\"type\":\"third_party\",\"third_party_email\":" + Quote(command.value) + "}]}"))
            return Failed;
    }
    else if (!request(path + "/attendees/batch_delete", L"POST",
        "{\"attendee_ids\":[" + Quote(command.value) + "]}"))
        return Failed;
    LoadAttendees(state, request, command.calendarId, command.id, path);
    return Completed;
}

FeishuExtraResult ApplyTasks(const FeishuExtraCommand& command,
    FeishuExtras& state, const FeishuRequest& request)
{
    using enum FeishuExtraAction;
    using enum FeishuExtraResult;
    if ((!command.taskList.empty() && !ValidId(command.taskList)) ||
        (!command.parentTask.empty() && !ValidId(command.parentTask)))
        return InvalidInput;
    if (command.action == TaskLists)
    {
        auto lists = ReadList<FeishuNamedItem>(std::string(ListBase), request, [](const JsonValue& item) {
            return FeishuNamedItem{GetString(item, "guid"), GetString(item, "name"), {}};
        });
        if (!lists) return Failed;
        state.lists = std::move(*lists);
        return LoadTasks(state, request, {}, {}) ? Completed : Failed;
    }
    if (command.action == Tasks || command.action == Subtasks)
        return LoadTasks(state, request, command.taskList, command.parentTask) ? Completed : Failed;

    const bool creating = command.action == TaskCreate;
    if ((!creating && !ValidId(command.id)) || (creating && !command.id.empty()))
        return InvalidInput;
    const auto path = std::string(TaskBase) + (creating ? (command.parentTask.empty() ? "" :
        "/" + Encode(command.parentTask) + "/subtasks") : "/" + Encode(command.id));
    if (command.action == TaskRemove)
    {
        if (!request(path, L"DELETE", {})) return Failed;
        std::erase_if(state.tasks, [&](const FeishuTaskItem& row) { return row.id == command.id; });
        return Completed;
    }
    std::string data;
    if (command.action == TaskComplete)
    {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        data = "{\"task\":{\"completed_at\":" + Quote(command.completed ? std::to_string(now) : "0") +
            "},\"update_fields\":[\"completed_at\"]}";
    }
    else
    {
        if (command.title.empty() || command.title.size() > 1024 || command.notes.size() > 8192)
            return InvalidInput;
        const auto fields = "\"summary\":" + Quote(command.title) + ",\"description\":" + Quote(command.notes);
        if (!creating)
            data = "{\"task\":{" + fields + "},\"update_fields\":[\"summary\",\"description\"]}";
        else
            data = "{" + fields + (command.taskList.empty() ? "" :
                ",\"tasklists\":[{\"tasklist_guid\":" + Quote(command.taskList) + "}]") + "}";
    }
    const auto response = request(path, creating ? L"POST" : L"PATCH", data);
    if (!response) return Failed;
    const auto* payload = response->Find("data");
    const auto* task = payload ? payload->Find("task") : nullptr;
    if (task)
    {
        auto row = ReadTask(*task);
        if (!row.id.empty())
        {
            const auto existing = std::ranges::find(state.tasks, row.id, &FeishuTaskItem::id);
            if (existing == state.tasks.end()) state.tasks.insert(state.tasks.begin(), std::move(row));
            else *existing = std::move(row);
        }
    }
    return Completed;
}
}

FeishuExtraResult ApplyFeishuExtra(const FeishuExtraCommand& command,
    FeishuExtras& state, const FeishuRequest& request)
{
    switch (command.action)
    {
    case FeishuExtraAction::Attendees:
    case FeishuExtraAction::Invite:
    case FeishuExtraAction::RemoveAttendee:
    case FeishuExtraAction::Reply:
        return ApplyAttendees(command, state, request);
    case FeishuExtraAction::None:
        return FeishuExtraResult::InvalidInput;
    default:
        return state.tasksEnabled ? ApplyTasks(command, state, request) : FeishuExtraResult::InvalidInput;
    }
}
}
