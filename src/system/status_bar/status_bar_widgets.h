#pragma once

#include "widget/runtime/widget_bar_placement.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

struct ID2D1DeviceContext;

namespace snowdesktop
{
struct StatusBarWidgetTooltip
{
    std::string key;
    std::wstring title, text;
    std::function<void(RECT)> onPanelPlaced;
    RECT stackIndicator{}; // Visible indicator in screen pixels, if present.
};

struct StatusBarWidgetItem
{
    std::wstring id, title, glyph;
    WidgetBarPosition position = WidgetBarPosition::StatusLeading;
    int length = 0;
    std::function<void(ID2D1DeviceContext*, RECT)> render;
    std::uint64_t contentRevision = 0;
    std::function<std::optional<StatusBarWidgetTooltip>(LONG, LONG)> tooltip;
    std::string systemReadout;
    int systemReadoutMode = -1;
};

struct BarWidgetDropCapabilities
{
    bool icons = false;
    bool dock = false;
    bool content = false;
    bool dockWholeStack = false;
    bool operator==(const BarWidgetDropCapabilities&) const = default;
    explicit operator bool() const noexcept { return icons || dock || content; }
};

struct StatusBarAppNameAnchors
{
    std::string before, after;
    bool operator==(const StatusBarAppNameAnchors&) const = default;
};

inline StatusBarAppNameAnchors StatusBarAppNameBeside(std::string_view key, bool itemAfterName)
{
    return itemAfterName ? StatusBarAppNameAnchors{std::string(key), {}}
                         : StatusBarAppNameAnchors{{}, std::string(key)};
}

struct BarWidgetDropTarget
{
    WidgetBarPosition position = WidgetBarPosition::StatusLeading;
    std::size_t index = 0;
    RECT marker{};
    std::wstring neighbor;
    bool afterNeighbor = false;
    std::string mixedNeighbor;
    std::wstring stackTarget;
    RECT stackFrame{}; // The visible slot in the same coordinates as marker.
    HMONITOR statusMonitor = nullptr; // The status or fused bar owning this target.
    LONG requestedExtent = 0;        // Measured insertion width before viewport clipping.
    HMONITOR dockMonitor = nullptr;
    std::wstring draggedId;
    std::string leftNeighbor;
    std::optional<bool> afterAppName;
    std::string choice;
    // Only set when an unmodified stack drag resolves to its active member.
    std::wstring memberOwnerId;
    bool wholeStack = false;
    // While the mode menu is open, the reserved slot paints the source without
    // changing its placement, order, or membership.
    std::function<void(ID2D1DeviceContext*, RECT, UINT, bool)> renderMapping;
};
}
