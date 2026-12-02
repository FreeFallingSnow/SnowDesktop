#pragma once

#include "common/types.h"
#include <algorithm>
#include <string_view>

namespace snowdesktop::collection_renderer
{
inline size_t Owner(const std::vector<DesktopWidget>& widgets, std::wstring_view renderer)
{
    if (renderer.empty()) return widgets.size();
    const auto found = std::find_if(widgets.begin(), widgets.end(), [&](const DesktopWidget& widget) {
        return widget.HasCollectionRenderer() && widget.collectionRendererId == renderer;
    });
    return static_cast<size_t>(found - widgets.begin());
}

inline bool CanBind(const std::vector<DesktopWidget>& widgets, size_t collection, size_t renderer)
{
    if (collection >= widgets.size() || renderer >= widgets.size()) return false;
    const auto& source = widgets[collection];
    const auto& target = widgets[renderer];
    return SupportsStorageRenderer(source.type) && !source.HasCollectionRenderer() &&
        (source.type == DesktopWidgetType::Collection || target.acceptsStorageSources) &&
        target.type == DesktopWidgetType::LuaScript && target.collectionRenderer &&
        !target.barPlacement.OnBar() && !source.id.empty() && !target.id.empty() &&
        Owner(widgets, target.id) == widgets.size();
}

// Keep the original collection and its ID. Park the renderer in the vacated
// desktop cell so it has a preferred landing on a later manual release.
inline void Bind(DesktopWidget& collection, DesktopWidget& renderer)
{
    collection.collectionRendererId = renderer.id;
    std::swap(collection.gridCell, renderer.gridCell);
    std::swap(collection.gridSpan, renderer.gridSpan);
    renderer.selected = false;
    renderer.bounds = {};
}
}
