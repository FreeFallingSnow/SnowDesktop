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
    const external_drop_content::ApplicationSource& application, const std::vector<DesktopItem>& desktopItems)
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
    if (auto existing = external_drop_content::FindMatchingApplicationShortcut(application, paths); !existing.empty())
        return existing;

    // The software desktop also exposes files from its other sources.
    // Lookup uses the live path in that shared model.
    external_drop_content::Paths otherPaths;
    for (const auto& item : desktopItems)
    {
        const std::filesystem::path path(item.parsingName);
        if (!path.is_absolute() || std::ranges::any_of(roots, [&](const auto& root) {
                return PathsEqualInsensitive(path.parent_path().wstring(), root.wstring());
            })) continue;
        otherPaths.push_back(item.parsingName);
    }
    return external_drop_content::FindMatchingApplicationShortcut(application, otherPaths);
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
