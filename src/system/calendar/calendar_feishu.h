#pragma once

#include "calendar_feishu_types.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

namespace snowdesktop::calendar
{
struct CalendarEvent;

class FeishuCalendar
{
public:
    explicit FeishuCalendar(std::filesystem::path accountPath);
    ~FeishuCalendar();

    void Load();
    bool Tick();
    std::optional<FeishuSnapshot> Snapshot(std::uint64_t previous) const;
    FeishuResult Apply(FeishuCommand command);
    std::optional<std::pair<std::string, int>> TakeConvertedLocalEvent();
    void SetLocalRetained();
    void RequestEvents(const std::string& from, const std::string& to);
    void AppendEvents(std::vector<CalendarEvent>& output, const std::string& from, const std::string& to) const;
    std::optional<CalendarEvent> EventById(const std::string& id) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

inline constexpr std::string_view FeishuEventPrefix = "ics-feishu-";
}
