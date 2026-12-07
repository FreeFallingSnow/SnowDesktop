#pragma once

#include "common/types.h"
#include "common/utils.h"
#include "drag_drop/external_drop_content.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

namespace snowdesktop
{
inline std::wstring FindDesktopApplicationShortcut(
    const external_drop_content::ApplicationSource& application,
    const std::vector<DesktopItem>& items, const std::unordered_set<std::wstring>& collectedKeys)
{
    external_drop_content::Paths uncollected, collected;
    for (const auto& item : items)
    {
        if (item.parsingName.empty()) continue;
        const bool owned = item.gridCell.pageId == kDockPageId || collectedKeys.contains(ToUpperInvariant(item.layoutKey));
        (owned ? collected : uncollected).push_back(item.parsingName);
    }
    // Prefer an uncollected shortcut among equal matches while retaining every candidate.
    uncollected.insert(uncollected.end(), collected.begin(), collected.end());
    return external_drop_content::FindMatchingApplicationShortcut(application, uncollected);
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
