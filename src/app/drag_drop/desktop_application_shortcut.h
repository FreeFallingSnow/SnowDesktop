#pragma once

#include "common/types.h"
#include "common/utils.h"
#include "desktop/desktop_source.h"
#include "diagnostics/debug_profile.h"
#include "drag_drop/external_drop_content.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

namespace snowdesktop
{
inline std::wstring FindDesktopApplicationShortcut(
    const external_drop_content::ApplicationSource& application)
{
    const auto roots = debug_profile::Enabled()
        ? std::vector<std::filesystem::path>{desktop_source::Directory()}
        : desktop_source::SystemDesktops();
    external_drop_content::Paths paths;
    for (const auto& root : roots)
    {
        if (root.empty()) continue;
        std::error_code error;
        std::filesystem::directory_iterator entry(root, error), end;
        for (; !error && entry != end; entry.increment(error))
        {
            const auto extension = entry->path().extension().wstring();
            if (_wcsicmp(extension.c_str(), L".lnk") != 0 && _wcsicmp(extension.c_str(), L".url") != 0)
                continue;
            std::error_code fileError;
            if (entry->is_regular_file(fileError)) paths.push_back(entry->path().wstring());
        }
    }
    return external_drop_content::FindMatchingApplicationShortcut(application, paths);
}

inline const DockEntry* FindPinnedApplicationShortcut(
    const external_drop_content::ApplicationSource& application, const std::vector<DockEntry>& entries)
{
    external_drop_content::Paths paths;
    for (const auto& entry : entries)
        if (entry.type == DockEntryType::DesktopItem && !entry.reference.empty())
            paths.push_back(entry.reference);
    const auto path = external_drop_content::FindMatchingApplicationShortcut(application, paths);
    if (path.empty()) return nullptr;
    const auto entry = std::ranges::find_if(entries, [&](const auto& candidate) {
        return candidate.type == DockEntryType::DesktopItem && PathsEqualInsensitive(candidate.reference, path);
    });
    return entry != entries.end() ? &*entry : nullptr;
}
}
