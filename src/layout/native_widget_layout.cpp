#include "native_widget_layout.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace snowdesktop::native_widgets
{
namespace
{
int Width(const Item& item) { return item.cols * 100 - 8; }
int Height(const Item& item) { return item.rows * (item.saved.legacy ? 124 : 100) - 8; }
LONG Px(int value, float scale) { return std::lround(value * scale); }

float Scale(const Display& display, int zoom)
{
    return static_cast<float>(display.dpi) * std::clamp(zoom, 75, 150) / 9600.f;
}

RECT Interior(const Display& display, float scale, LONG width, LONG height)
{
    RECT work = display.work;
    const auto margin = Px(16, scale);
    InflateRect(&work, -std::min(margin, std::max(0L, (work.right - work.left - width) / 2)),
        -std::min(margin, std::max(0L, (work.bottom - work.top - height) / 2)));
    return work;
}

RECT At(LONG x, LONG y, LONG w, LONG h) { return {x, y, x + w, y + h}; }

bool Adjacent(const RECT& a, const RECT& b, LONG gap)
{
    const auto withinGap = [gap](LONG d) { return std::abs(d - gap) <= 1; };
    return ((withinGap(a.left - b.right) || withinGap(b.left - a.right)) &&
            a.top < b.bottom && a.bottom > b.top) ||
        ((withinGap(a.top - b.bottom) || withinGap(b.top - a.bottom)) &&
            a.left < b.right && a.right > b.left);
}

// Choose the nearest free corner formed by the work area and obstacle
// edges. Do not quantize an isolated widget to a screen-wide lattice.
bool FreeRect(RECT& rect, RECT work, std::span<const RECT> obstacles, LONG gap)
{
    const auto w = rect.right - rect.left, h = rect.bottom - rect.top;
    if (w > work.right - work.left || h > work.bottom - work.top) return false;
    const auto x0 = std::clamp(rect.left, work.left, work.right - w);
    const auto y0 = std::clamp(rect.top, work.top, work.bottom - h);
    std::vector<LONG> xs{x0}, ys{y0};
    for (auto r : obstacles)
    {
        xs.push_back(r.left - gap - w);
        xs.push_back(r.right + gap);
        ys.push_back(r.top - gap - h);
        ys.push_back(r.bottom + gap);
    }
    double best = (std::numeric_limits<double>::max)();
    bool found = false;
    for (auto x : xs)
    {
        if (x < work.left || x + w > work.right) continue;
        for (auto y : ys)
        {
            if (y < work.top || y + h > work.bottom) continue;
            const double dx = x - x0, dy = y - y0, score = dx * dx + dy * dy;
            if (score >= best) continue;
            if (std::ranges::any_of(obstacles, [&](RECT r) {
                return x < r.right + gap && x + w + gap > r.left &&
                    y < r.bottom + gap && y + h + gap > r.top;
            })) continue;
            rect = At(x, y, w, h);
            if (score == 0) return true;
            best = score;
            found = true;
        }
    }
    return found;
}

// 0..10000 are normalized positions across the available travel. Negative
// and >10000 values keep the small near/far edge inset in logical units.
LONG Restore(int anchor, LONG travel, float scale)
{
    if (travel <= 0) return 0;
    if (anchor < 0) return std::min(travel, Px(-anchor, scale));
    if (anchor > 10000) return std::max(0L, travel - Px(anchor - 10000, scale));
    return MulDiv(anchor, travel, 10000);
}

int Anchor(LONG pos, LONG travel, float scale)
{
    if (travel <= 0 || pos <= 0) return 0;
    if (pos >= travel) return 10000;
    if (pos <= Px(32, scale)) return -std::lround(pos / scale);
    if (travel - pos <= Px(32, scale)) return 10000 + std::lround((travel - pos) / scale);
    return MulDiv(pos, 10000, travel);
}
}

void Project(std::span<Item> items, std::span<const Display> displays)
{
    if (displays.empty()) return;
    std::vector<bool> used(items.size());
    std::vector<RECT> occupied;
    // Give the attached screens priority over temporarily displaced groups.
    for (bool fallback : {false, true})
    for (size_t i = 0; i < items.size(); ++i)
    {
        if (used[i]) continue;
        auto& root = items[i].saved;
        auto match = std::ranges::find(displays, root.display, &Display::id);
        if ((match == displays.end()) != fallback) continue;
        if (fallback) match = displays.begin();
        const auto& d = *match;
        std::vector<size_t> group;
        int left = 65536, top = 65536, right = 0, bottom = 0;
        for (size_t j = i; j < items.size(); ++j)
        {
            const auto& p = items[j].saved;
            if (j != i && (root.group.empty() || p.group != root.group || p.display != root.display)) continue;
            used[j] = true;
            group.push_back(j);
            left = std::min(left, p.x);
            top = std::min(top, p.y);
            right = std::max(right, p.x + Width(items[j]));
            bottom = std::max(bottom, p.y + Height(items[j]));
        }
        const float scale = std::min({Scale(d, root.zoom),
            static_cast<float>(d.work.right - d.work.left) / (right - left),
            static_cast<float>(d.work.bottom - d.work.top) / (bottom - top)});
        const LONG w = Px(right - left, scale), h = Px(bottom - top, scale);
        const auto work = Interior(d, scale, w, h);
        RECT box = At(work.left + Restore(root.anchorX, work.right - work.left - w, scale),
            work.top + Restore(root.anchorY, work.bottom - work.top - h, scale), w, h);
        // Group bounds can include empty cells occupied by unrelated items.
        // Only displace a group if an actual member would overlap.
        auto member = [&](const Item& it) {
            const int x = it.saved.x - left, y = it.saved.y - top;
            return RECT{box.left + Px(x, scale), box.top + Px(y, scale),
                box.left + Px(x + Width(it), scale), box.top + Px(y + Height(it), scale)};
        };
        for (auto j : group)
        {
            RECT candidate = member(items[j]), hit{};
            if (std::ranges::any_of(occupied, [&](const RECT& r) { return IntersectRect(&hit, &r, &candidate); }))
            {
                FreeRect(box, work, occupied, Px(8, scale));
                break;
            }
        }
        for (auto j : group)
        {
            auto& it = items[j];
            it.screen = static_cast<size_t>(match - displays.begin());
            it.rect = member(it);
            it.scale = scale;
            occupied.push_back(it.rect);
        }
    }
}

bool Place(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin, bool automatic, std::span<const RECT> icons)
{
    auto& it = items[index];
    const auto& d = displays[target];
    const float scale = Scale(d, it.saved.zoom);
    const LONG w = Px(Width(it), scale), h = Px(Height(it), scale);
    const LONG gap = Px(8, scale), radius = Px(12, scale);
    const auto work = Interior(d, scale, w, h);
    if (automatic) origin = {work.right - w, work.top};
    const auto snap = [radius](LONG& v, LONG pos) {
        if (std::abs(v - pos) <= radius) v = pos;
    };
    for (LONG x : {work.left, work.right - w, (work.left + work.right - w) / 2}) snap(origin.x, x);
    for (LONG y : {work.top, work.bottom - h, (work.top + work.bottom - h) / 2}) snap(origin.y, y);
    std::vector<RECT> obstacles;
    for (const auto& other : items)
    {
        if (&other == &it || other.screen != target) continue;
        const auto r = other.rect;
        obstacles.push_back(r);
        if (automatic) continue;
        if (origin.y + h > r.top - radius && origin.y < r.bottom + radius)
        {
            snap(origin.x, r.right + gap);
            snap(origin.x, r.left - w - gap);
            snap(origin.x, r.left);
            snap(origin.x, r.right - w);
        }
        if (origin.x + w >= r.left - radius && origin.x <= r.right + radius)
        {
            snap(origin.y, r.bottom + gap);
            snap(origin.y, r.top - h - gap);
            snap(origin.y, r.top);
            snap(origin.y, r.bottom - h);
        }
    }
    RECT rect = At(origin.x, origin.y, w, h);
    if (!icons.empty())
    {
        const auto count = obstacles.size();
        obstacles.insert(obstacles.end(), icons.begin(), icons.end());
        if (!FreeRect(rect, work, obstacles, gap)) obstacles.resize(count);
    }
    if (!FreeRect(rect, work, obstacles, gap)) return false;
    it.rect = rect;
    it.screen = target;
    it.scale = scale;
    return true;
}

void Commit(std::span<Item> items, size_t index, std::span<const Display> displays)
{
    const size_t target = items[index].screen;
    const auto& display = displays[target];
    items[index].saved.display = display.id;
    // Rebuild only the connected component touched by this drop. Detached
    // members retain their original home even while their screen is missing.
    const float scale = items[index].scale;
    std::vector<size_t> members{index};
    RECT bounds = items[index].rect;
    for (size_t k = 0; k < members.size(); ++k)
    {
        const auto r = items[members[k]].rect;
        for (size_t j = 0; j < items.size(); ++j)
        {
            auto& other = items[j];
            if (other.screen != target || other.saved.display != display.id ||
                other.scale != scale || !Adjacent(r, other.rect, Px(8, scale)) ||
                std::ranges::find(members, j) != members.end()) continue;
            members.push_back(j);
            UnionRect(&bounds, &bounds, &other.rect);
        }
    }
    const auto work = Interior(display, scale, bounds.right - bounds.left, bounds.bottom - bounds.top);
    const auto ax = Anchor(bounds.left - work.left, work.right - work.left - (bounds.right - bounds.left), scale);
    const auto ay = Anchor(bounds.top - work.top, work.bottom - work.top - (bounds.bottom - bounds.top), scale);
    // Preserve the positions of stationary members when a group splits.
    // Never rebase a temporarily displaced group on the fallback screen.
    auto group = items[index].id;
    while (std::ranges::any_of(items, [&](const auto& it) {
        return it.saved.group == group && it.saved.group != items[index].saved.group;
    })) group += L"#";
    const auto oldGroup = items[index].saved.group;
    if (!oldGroup.empty())
    {
        std::vector<size_t> remaining;
        RECT rest{};
        for (size_t j = 0; j < items.size(); ++j)
        {
            if (items[j].saved.group != oldGroup || std::ranges::find(members, j) != members.end()) continue;
            remaining.push_back(j);
            UnionRect(&rest, &rest, &items[j].rect);
        }
        for (auto j : remaining)
        {
            auto& item = items[j];
            item.saved.group = items[remaining.front()].id;
            const auto& home = displays[item.screen];
            if (item.saved.display != home.id) continue;
            const auto area = Interior(home, item.scale, rest.right - rest.left, rest.bottom - rest.top);
            item.saved.anchorX = Anchor(rest.left - area.left, area.right - area.left - (rest.right - rest.left), item.scale);
            item.saved.anchorY = Anchor(rest.top - area.top, area.bottom - area.top - (rest.bottom - rest.top), item.scale);
            item.saved.x = std::lround((item.rect.left - rest.left) / item.scale);
            item.saved.y = std::lround((item.rect.top - rest.top) / item.scale);
        }
    }
    for (auto j : members)
    {
        auto& it = items[j];
        it.saved.group = group;
        it.saved.anchorX = ax;
        it.saved.anchorY = ay;
        it.saved.x = std::lround((it.rect.left - bounds.left) / scale);
        it.saved.y = std::lround((it.rect.top - bounds.top) / scale);
    }
}
}
