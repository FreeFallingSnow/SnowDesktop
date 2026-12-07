#pragma once

#include "common/types.h"
#include "common/utils.h"
#include "drag_drop/external_drop_content.h"

#include <unordered_set>
#include <vector>

namespace snowdesktop
{
inline std::wstring FindDesktopApplicationShortcut(
    const external_drop_content::ApplicationSource& application,
    const std::vector<DesktopItem>& items, const std::unordered_set<std::wstring>& collectedKeys)
{
    external_drop_content::Paths candidates;
    for (const auto& item : items)
        if (!item.parsingName.empty() && item.gridCell.pageId != kDockPageId &&
            !collectedKeys.contains(ToUpperInvariant(item.layoutKey)))
            candidates.push_back(item.parsingName);
    return external_drop_content::FindMatchingApplicationShortcut(application, candidates);
}
}
