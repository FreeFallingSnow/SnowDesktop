#pragma once

#include "widget/api/widget_panel_options.h"

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace snowdesktop::widget_runtime
{
// Internal routing keys are never exposed as Lua surface names.
inline bool IsFloatingSurface(std::string_view surface) noexcept
{
    return surface.starts_with("floating:") && surface.size() > 9;
}

struct FloatingPlacementBounds
{
    // Normalized outer-frame coordinates. The clearance is in device pixels.
    double left = 0, top = 0, right = 1, bottom = 1;
    int marginPx = 0;
};

struct FloatingOptions
{
    std::wstring title;
    int width = 320, height = 240;
    int minWidth = 32, minHeight = 32;
    int padding = 12;
    int cornerRadius = widget_api::kPanelCornerRadius;
    bool popup = true;
    bool header = true;
    bool draggable = true;
    bool defaultTopmost = false;
    bool startDrag = false;
    bool dragMotion = false;
    int followSpeed = 360;
    std::uint64_t followerGeneration = 0;
    bool resizable = false;
    bool focusable = true;
    bool rememberPosition = false;
    bool rememberSize = false;
    bool closeOnEscape = false;
    float opacity = 1.f;
    enum class Hit { Bounds, Regions, None } hit = Hit::Bounds;
    std::string anchor = "center";
    int inset = 16;
    int offsetX = 0, offsetY = 0;
    std::optional<POINT> position;
    std::optional<FloatingPlacementBounds> placementBounds;
};

struct FloatingDrop
{
    std::string surface;
    POINT local{};
};

struct FloatingWindow
{
    std::uint64_t generation = 0;
    std::uint64_t revision = 1;
    std::uint64_t placementRevision = 1;
    FloatingOptions options;
    bool closing = false;
    bool opened = false;
    bool visible = false;
    bool dragging = false;
    bool focused = false;
    POINT followOffset{};
    std::optional<POINT> travel, dragPoint;
    std::optional<POINT> followPoint;
    int cornerRadius = 0; // Effective radius after layout, in physical pixels.
    POINT position{};
    SIZE size{};
};
}
