#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace snowdesktop
{
struct DockWidgetItem
{
    std::wstring id;
    bool trailing = false;
    int length = 0;
};

struct DockWidgetPlacementHit
{
    bool trailing = false;
    std::size_t index = 0;
    RECT marker{};
    std::wstring neighbor;
    bool afterNeighbor = false;
};

struct DockWidgetItemHit
{
    std::wstring id;
    bool trailing = false;
    std::size_t index = 0;
    RECT bounds{};
    RECT contentBounds{};
};

struct DockWidgetRegionItem
{
    DockWidgetItem item;
    RECT bounds{};
};

struct DockWidgetRegion
{
    RECT bounds{};
    RECT viewport{};
    int offset = 0;
    int maxOffset = 0;
    std::vector<DockWidgetRegionItem> items;
};

inline std::array<int, 2> DockWidgetRegionLengths(std::span<const DockWidgetItem> items,
    int padding, int gap, int emptyLength, int limit)
{
    std::array<int, 2> lengths{};
    for (const auto& item : items)
    {
        if (item.length <= 0) continue;
        auto& length = lengths[item.trailing ? 1 : 0];
        length = static_cast<int>(std::clamp<long long>(
            static_cast<long long>(length) + (length ? gap : padding * 2) + item.length,
            0, limit));
    }
    for (auto& length : lengths)
        if (!length) length = std::min(emptyLength, limit);
    return lengths;
}

inline int DockWidgetAxisStart(RECT rect, bool vertical)
{
    return vertical ? rect.top : rect.left;
}

inline int DockWidgetAxisEnd(RECT rect, bool vertical)
{
    return vertical ? rect.bottom : rect.right;
}

inline RECT DockWidgetAxisRect(RECT crossAxis, bool vertical, int start, int end)
{
    if (vertical)
    {
        crossAxis.top = start;
        crossAxis.bottom = end;
    }
    else
    {
        crossAxis.left = start;
        crossAxis.right = end;
    }
    return crossAxis;
}
}
