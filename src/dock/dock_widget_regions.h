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
// Dock spacing is already in device pixels. Use the same insets and island
// gaps for live widgets, menu cards and off-screen widget previews.
inline int DockWidgetPadding(int spacing)
{
    return std::max(1, spacing / 2);
}

inline int DockWidgetEndPadding(int padding)
{
    return padding + std::max(1, (padding + 1) / 2);
}

inline int DockWidgetIslandGap(int spacing, bool vertical)
{
    return vertical ? std::max(1, DockWidgetPadding(spacing) / 2) : std::max(4, spacing);
}

struct DockWidgetItem
{
    std::wstring id;
    bool trailing = false;
    int length = 0;
    bool insertionPreview = false;
};

struct DockWidgetInsertionPreview
{
    std::wstring source;
    std::wstring neighbor;
    bool trailing = false;
    std::size_t index = 0;
    bool afterNeighbor = false;
    int length = 0;
    bool operator==(const DockWidgetInsertionPreview&) const = default;
};

struct DockWidgetPlacementHit
{
    bool trailing = false;
    std::size_t index = 0;
    RECT marker{};
    std::wstring neighbor;
    bool afterNeighbor = false;
    std::wstring stackTarget;
    RECT stackFrame{}; // The visible slot in the same coordinates as marker.
    int insertionLength = 0;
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
    int padding, int gap, int limit)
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
    return lengths;
}

inline std::array<int, 2> AllocateSingleIslandWidgetLengths(std::array<int, 2> desired, int available)
{
    available = std::max(0, available);
    const int first = std::min(desired[0], available / 2 + available % 2);
    const int last = std::min(desired[1], available - first);
    return {std::min(desired[0], available - last), last};
}

inline int DockWidgetAxisStart(RECT rect, bool vertical)
{
    return vertical ? rect.top : rect.left;
}

inline int DockWidgetAxisEnd(RECT rect, bool vertical)
{
    return vertical ? rect.bottom : rect.right;
}

inline bool IsDockWidgetStackPoint(RECT visible, POINT point, bool vertical)
{
    if (!PtInRect(&visible, point)) return false;
    const int start = DockWidgetAxisStart(visible, vertical);
    const int end = DockWidgetAxisEnd(visible, vertical);
    const int inset = (end - start) / 4;
    const int axis = vertical ? point.y : point.x;
    return inset > 0 && axis >= start + inset && axis < end - inset;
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
