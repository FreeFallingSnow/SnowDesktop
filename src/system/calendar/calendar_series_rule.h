#pragma once

#include <string>
#include <vector>

namespace snowdesktop::calendar
{
struct CalendarSeriesRule
{
    std::string kind; // dates, weekly, monthly
    std::vector<std::string> dates;
    std::string startDate;
    std::string endDate;
    int interval = 1;
    std::vector<int> weekdays; // 1 = Sunday
    int monthDay = 0; // 0 = last day of month
    bool operator==(const CalendarSeriesRule&) const = default;
};
}
