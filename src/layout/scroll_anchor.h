#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <utility>
#include <vector>

namespace snowdesktop
{
// Item extents are measured from the start of the unscrolled viewport.
// Input can change the offset independently between layout passes.
template<class Key>
class ScrollAnchor
{
public:
    struct Item
    {
        Key key;
        int start;
        int end;
        bool operator==(const Item&) const = default;
    };

    int Resolve(int offset, int viewport, int maximum, std::span<const Item> items) const
    {
        if (viewport <= 0 || maximum == 0) return 0;
        if (AtEnd(offset)) return maximum;
        if (offset <= 0) return 0;
        if (viewport == viewport_ && std::ranges::equal(items_, items))
            return std::clamp(offset, 0, maximum);

        const auto center = static_cast<std::int64_t>(offset) + viewport_ / 2;
        auto bestDistance = std::numeric_limits<std::int64_t>::max();
        auto nextOffset = static_cast<std::int64_t>(offset);
        for (const auto& previous : items_)
        {
            if (previous.end <= offset || previous.start >= static_cast<std::int64_t>(offset) + viewport_)
                continue;
            const auto distance = std::max({center - previous.end, previous.start - center, std::int64_t{0}});
            if (distance >= bestDistance) continue;
            const auto current = std::ranges::find(items, previous.key, &Item::key);
            if (current == items.end()) continue;
            bestDistance = distance;
            nextOffset = center + std::midpoint(current->start, current->end) -
                std::midpoint(previous.start, previous.end) - viewport / 2;
        }
        return static_cast<int>(std::clamp(nextOffset, std::int64_t{0}, static_cast<std::int64_t>(maximum)));
    }

    int Arrange(int offset, int viewport, int maximum, std::vector<Item> items)
    {
        if (viewport <= 0) maximum = 0;
        const int next = Resolve(offset, viewport, maximum, items);
        retainEnd_ = AtEnd(offset);
        viewport_ = viewport;
        maximum_ = maximum;
        items_ = std::move(items);
        return next;
    }

private:
    bool AtEnd(int offset) const { return maximum_ > 0 ? offset >= maximum_ : retainEnd_; }

    int viewport_ = 0;
    int maximum_ = 0;
    bool retainEnd_ = false;
    std::vector<Item> items_;
};
}
