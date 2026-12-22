#pragma once

#include <windows.h>
#include <span>
#include <string>
#include <vector>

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
    std::wstring id, legacyDevice;
    HMONITOR monitor{};
    RECT screen{}, work{};
    UINT dpi = 96;
    bool primary = false;
    POINT iconSpacing{}; // Explorer icon pitch in this monitor's physical pixels.
    POINT gridCounts{}; // Zero uses the Explorer pitch until this role is edited.
};

struct Item
{
    std::wstring id, contentId;
    std::wstring storageId; // Presented storage source, also when a stack hosts it.
    bool hidden = false;
    Placement saved;
    int cols = 1, rows = 1, minCols = 1, minRows = 1, maxCols = 0, maxRows = 0;
    bool locked = false, compacted = false, hoverOnly = false;
    // Temporary monitor fallback never edits saved.
    RECT rect{};
    float zoom = 100.f, scale = 1.f;
    size_t screen = 0;
};

// The first page belongs to the Windows primary display. A missing page has
// no projected items. Its saved placements remain in the desktop model.
void AssignPages(std::vector<Display>& displays);
unsigned PageNumber(const std::wstring& id);
void Project(std::vector<Item>& items, std::span<const Display> displays);
bool Place(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin, bool automatic, std::span<const RECT> icons = {});
bool JoinEdges(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin);
void Commit(std::span<Item> items, size_t index, std::span<const Display> displays);
}
