#pragma once
#include "usage_guide.h"
#include "settings/settings_search_index.h"
#include <algorithm>
namespace snowdesktop::usage_guide
{
inline bool IsLessonVisible(const Lesson& lesson,
    const std::vector<StaticSettingSearchDescriptor>& settings)
{
    if (lesson.practice) return true;
    return std::any_of(settings.begin(), settings.end(), [&](const auto& entry) {
        return entry.visible && entry.focusId == lesson.settingsFocus;
    });
}
}
