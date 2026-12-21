#pragma once

#include <windows.h>
#include <span>
#include <string>

namespace snowdesktop::native_widgets
{
// Members sharing a group use the same work-area anchor and offsets in
// logical units from its origin. No software desktop page is required.
struct Placement
{
    std::wstring display, group;
    int anchorX = 10000, anchorY = 0;
    int x = 0, y = 0;
    bool legacy = false;
    int fitAxis = 0; // 1 spans the work area horizontally, 2 vertically.
};

struct Display
{
    std::wstring id;
    HMONITOR monitor{};
    RECT screen{}, work{};
    UINT dpi = 96;
    bool primary = false;
};

struct Item
{
    std::wstring id, contentId;
    Placement saved;
    int cols = 1, rows = 1, minCols = 1, minRows = 1, maxCols = 0, maxRows = 0;
    bool locked = false, compacted = false, hoverOnly = false;
    // Temporary monitor fallback never edits saved.
    RECT rect{};
    float zoom = 100.f, scale = 1.f;
    size_t screen = 0;
};

void Project(std::span<Item> items, std::span<const Display> displays);
bool Place(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin, bool automatic, std::span<const RECT> icons = {});
bool JoinEdges(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin);
void Commit(std::span<Item> items, size_t index, std::span<const Display> displays);
}
