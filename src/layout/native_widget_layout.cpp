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

float Scale(const Display& display, float zoom)
{
    // Even a single cell must fit on this output. Limit the projected scale
    // before converting to pixels, without truncating the saved preference.
    return std::min({static_cast<float>(display.dpi) * std::max(1.f, zoom) / 9600.f,
        static_cast<float>(display.work.right - display.work.left) / 92.f,
        static_cast<float>(display.work.bottom - display.work.top) / 92.f});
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

static bool ProjectGroups(std::span<Item> items, std::span<const Display> displays, float factor)
{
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
        float requested = Scale(d, items[i].zoom);
        if (group.size() > 1 && root.fitAxis)
        {
            const float horizontal = static_cast<float>(d.work.right - d.work.left) / (right - left + 32);
            const float vertical = static_cast<float>(d.work.bottom - d.work.top) / (bottom - top + 32);
            requested = std::min(horizontal, vertical);
        }
        const float scale = std::min({requested * factor,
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
                if (!FreeRect(box, work, occupied, Px(8, scale))) return false;
                break;
            }
        }
        for (auto j : group)
        {
            auto& it = items[j];
            it.screen = static_cast<size_t>(match - displays.begin());
            it.rect = member(it);
            if (IsRectEmpty(&it.rect)) return false;
            it.scale = scale;
            occupied.push_back(it.rect);
        }
    }
    return true;
}

// Keep saved monitor identities and anchors immutable during topology changes.
// Try the original sizes first. On overflow, give each displaced display its
// own temporary area and reduce the whole layout together within that area.
void Project(std::span<Item> items, std::span<const Display> displays)
{
    if (displays.empty() || items.empty()) return;
    for (auto& it : items) it.compacted = false;
    if (ProjectGroups(items, displays, 1.f)) return;
    for (size_t screen = 0; screen < displays.size(); ++screen)
    {
        std::vector<std::wstring> sources;
        for (const auto& it : items)
        {
            const auto found = std::ranges::find(displays, it.saved.display, &Display::id);
            if ((found == displays.end() ? size_t{0} : static_cast<size_t>(found - displays.begin())) != screen)
                continue;
            if (std::ranges::find(sources, it.saved.display) == sources.end()) sources.push_back(it.saved.display);
        }
        if (sources.empty()) continue;
        const auto& display = displays[screen];
        const auto work = display.work;
        const int width = work.right - work.left, height = work.bottom - work.top;
        const int count = static_cast<int>(sources.size());
        const int columns = std::clamp(static_cast<int>(std::lround(std::sqrt(
            static_cast<double>(count) * width / height))), 1, count);
        const int rows = (count + columns - 1) / columns;
        for (int part = 0; part < count; ++part)
        {
            Display area = display;
            area.id = sources[part];
            const int x = part % columns, y = part / columns;
            const int across = std::min(columns, count - y * columns);
            area.work = {work.left + width * x / across, work.top + height * y / rows,
                work.left + width * (x + 1) / across, work.top + height * (y + 1) / rows};
            std::vector<Item> group;
            for (const auto& it : items)
                if (it.saved.display == area.id) group.push_back(it);
            // Layout can fail before a full area is occupied because of gaps
            // or locked group geometry. Retry at successively smaller scales.
            float factor = 1.f;
            while (!ProjectGroups(group, std::span<const Display>(&area, 1), factor))
            {
                factor *= .9f;
                if (factor < .001f)
                {
                    // Extremely small work areas may have fewer pixels than
                    // the combined logical spans. Keep each instance reachable.
                    const int n = static_cast<int>(group.size());
                    const int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
                    const int lines = (n + cols - 1) / cols;
                    const auto w = std::max(1L, (area.work.right - area.work.left) / cols);
                    const auto h = std::max(1L, (area.work.bottom - area.work.top) / lines);
                    for (int k = 0; k < n; ++k)
                    {
                        auto& it = group[k];
                        it.scale = std::min(static_cast<float>(w) / Width(it), static_cast<float>(h) / Height(it));
                        it.rect = At(area.work.left + k % cols * w, area.work.top + k / cols * h,
                            std::max(1L, Px(Width(it), it.scale)), std::max(1L, Px(Height(it), it.scale)));
                    }
                    break;
                }
            }
            size_t next = 0;
            for (auto& it : items)
                if (it.saved.display == area.id)
                {
                    it = std::move(group[next++]);
                    it.screen = screen;
                    it.compacted = count > 1 || factor < 1.f;
                }
        }
    }
}

bool Place(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin, bool automatic, std::span<const RECT> icons)
{
    auto& it = items[index];
    const auto& d = displays[target];
    const float scale = std::min({it.compacted && it.screen == target ? it.scale : Scale(d, it.zoom),
        static_cast<float>(d.work.right - d.work.left) / Width(it),
        static_cast<float>(d.work.bottom - d.work.top) / Height(it)});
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
    if (!FreeRect(rect, work, obstacles, gap))
    {
        if (!automatic) return false;
        // Adding to a full layout must not overwrite another widget. Project
        // will compute a temporary fit after the new anchor has been saved.
        it.saved.display = d.id;
        it.saved.group.clear();
        it.saved.x = it.saved.y = 0;
        it.saved.anchorX = 10000;
        it.saved.anchorY = 0;
        it.compacted = true;
        it.screen = target;
        it.rect = At(work.right - w, work.top, w, h);
        it.scale = scale;
        return true;
    }
    it.rect = rect;
    it.screen = target;
    it.scale = scale;
    return true;
}

// The last widget in a row can be slightly wider than the gap left at
// the edge. Match the intended drop before FreeRect moves it to another row.
// Work in logical pitches, rounding shared boundaries only once on projection.
bool JoinEdges(std::span<Item> items, size_t index, std::span<const Display> displays,
    size_t target, POINT origin)
{
    const auto& d = displays[target];
    const auto& moving = items[index];
    const float scale = Scale(d, moving.zoom);
    const auto w = Px(Width(moving), scale), h = Px(Height(moving), scale);
    const auto area = Interior(d, scale, w, h);
    const auto tolerance = Px(24, scale);
    for (const bool horizontal : {true, false})
    {
        const auto first = [&](RECT r) { return horizontal ? r.left : r.top; };
        const auto last = [&](RECT r) { return horizontal ? r.right : r.bottom; };
        const auto nearSide = [&](RECT r) { return horizontal ? r.top : r.left; };
        const auto farSide = [&](RECT r) { return horizontal ? r.bottom : r.right; };
        const auto dropped = At(origin.x, origin.y, w, h);
        const bool farEdge = std::abs(farSide(dropped) - farSide(area)) <= tolerance;
        if (!farEdge && std::abs(nearSide(dropped) - nearSide(area)) > tolerance) continue;
        const bool prepend = first(dropped) <= first(area) + tolerance;
        if (!prepend && last(dropped) < last(area) - tolerance) continue;
        std::vector<size_t> run;
        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& other = items[i];
            if (i == index || other.screen != target || other.compacted || other.saved.display != d.id) continue;
            const auto error = farEdge ? farSide(other.rect) - farSide(area) : nearSide(other.rect) - nearSide(area);
            if (std::abs(error) <= tolerance) run.push_back(i);
        }
        if (run.empty()) continue;
        std::ranges::sort(run, {}, [&](size_t i) { return first(items[i].rect); });
        if (prepend ? last(items[run.back()].rect) < last(area) - tolerance :
            first(items[run.front()].rect) > first(area) + tolerance) continue;
        bool connected = true;
        for (size_t i = 1; i < run.size(); ++i)
            if (std::abs(first(items[run[i]].rect) - last(items[run[i - 1]].rect) - Px(8, scale)) > tolerance)
                connected = false;
        if (!connected) continue;
        const auto remaining = prepend ? first(items[run.front()].rect) - first(area)
            : last(area) - last(items[run.back()].rect);
        const auto pitch = horizontal ? Width(moving) + 8 : Height(moving) + 8;
        if (std::abs(remaining - Px(pitch, scale)) > Px(horizontal ? 100 : 124, scale)) continue;
        run.insert(prepend ? run.begin() : run.end(), index);
        int cross = 0;
        for (auto i : run) cross = std::max(cross, horizontal ? Height(items[i]) : Width(items[i]));
        auto group = moving.id + L":edge";
        while (std::ranges::any_of(items, [&](const auto& it) { return it.saved.group == group; }))
            group += L"#";
        int offset = 0;
        for (auto i : run)
        {
            auto& it = items[i];
            auto& p = it.saved;
            p.display = d.id;
            p.group = group;
            p.fitAxis = horizontal ? 1 : 2;
            p.anchorX = !horizontal && farEdge ? 10000 : 0;
            p.anchorY = horizontal && farEdge ? 10000 : 0;
            p.x = horizontal ? offset : farEdge ? cross - Width(it) : 0;
            p.y = !horizontal ? offset : farEdge ? cross - Height(it) : 0;
            offset += (horizontal ? Width(it) : Height(it)) + 8;
        }
        return true;
    }
    return false;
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
                other.compacted || other.scale != scale || !Adjacent(r, other.rect, Px(8, scale)) ||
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
            if (item.compacted || item.saved.display != displays[item.screen].id) continue;
            item.saved.fitAxis = 0;
            item.saved.group = items[remaining.front()].id;
            const auto& home = displays[item.screen];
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
        it.saved.fitAxis = 0;
        it.saved.group = group;
        it.saved.anchorX = ax;
        it.saved.anchorY = ay;
        it.saved.x = std::lround((it.rect.left - bounds.left) / scale);
        it.saved.y = std::lround((it.rect.top - bounds.top) / scale);
    }
}
}
