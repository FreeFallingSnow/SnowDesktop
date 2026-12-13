#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace snowdesktop::calendar
{
enum class FeishuExtraAction : std::uint8_t
{
    None, TaskLists, Tasks, Subtasks, TaskCreate, TaskUpdate, TaskComplete, TaskRemove,
    Attendees, Invite, RemoveAttendee, Reply
};

struct FeishuExtraCommand
{
    FeishuExtraAction action = FeishuExtraAction::None;
    std::string id, calendarId, parentTask, taskList, title, notes, value;
    bool completed = false;
};

struct FeishuTaskItem
{
    std::string id, title, notes, due;
    bool completed = false;
    bool operator==(const FeishuTaskItem&) const = default;
};

struct FeishuNamedItem
{
    std::string id, name, status;
    bool operator==(const FeishuNamedItem&) const = default;
};

struct FeishuExtras
{
    bool tasksEnabled = false;
    std::string taskList, parentTask, calendarId, eventId;
    std::vector<FeishuTaskItem> tasks;
    std::vector<FeishuNamedItem> lists, attendees;
};
}
