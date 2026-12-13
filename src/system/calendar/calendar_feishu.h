#pragma once

#include "calendar_feishu_types.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string_view>

namespace snowdesktop::calendar
{
struct CalendarEvent;
struct CalendarSeries;

bool SetFeishuSeries(FeishuCommand& command, const CalendarSeries& series);

class FeishuCalendar
{
public:
    explicit FeishuCalendar(std::filesystem::path accountPath);
    ~FeishuCalendar();

    void Load();
    // The callback posts work to the owner thread and may be invoked by the worker.
    void SetWakeCallback(std::function<void()> wake);
    bool WakePending() const;
    bool Tick();
    std::optional<FeishuSnapshot> Snapshot(std::uint64_t previous) const;
    FeishuResult Apply(FeishuCommand command);
    std::optional<FeishuBinding> TakeCreatedBinding();
    std::string AccountKey() const;
    std::optional<std::string> BoundOccurrence(const FeishuBinding& binding, const std::string& date) const;
    void CompleteLocalMutation(const std::string& id, int revision, bool ok);
    void RequestEvents(const std::string& from, const std::string& to);
    void AppendEvents(std::vector<CalendarEvent>& output, const std::string& from, const std::string& to,
        const std::map<std::string, std::set<std::string>>& boundIds) const;
    std::optional<CalendarEvent> EventById(const std::string& id) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

inline constexpr std::string_view FeishuEventPrefix = "ics-feishu-";
}
