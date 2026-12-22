#pragma once

#include "common/types.h"
#include "widget/packages/widget_script_manifest.h"
#include <algorithm>
#include <string_view>
#include <utility>

namespace snowdesktop::collection_renderer
{
inline const char* StorageTypeTitleKey(DesktopWidgetType type)
{
    switch (type)
    {
    case DesktopWidgetType::CollectionGroup: return "widget.collection_group";
    case DesktopWidgetType::FileCategories: return "widget.desktop_files";
    case DesktopWidgetType::FolderMapping: return "widget.folder_mapping";
    case DesktopWidgetType::FileGroup: return "widget.file_group";
    default: return "widget.collection";
    }
}

inline size_t Owner(const std::vector<DesktopWidget>& widgets, std::wstring_view renderer)
{
    if (renderer.empty()) return widgets.size();
    const auto found = std::find_if(widgets.begin(), widgets.end(), [&](const DesktopWidget& widget) {
        return widget.HasCollectionRenderer() && widget.collectionRendererId == renderer;
    });
    return static_cast<size_t>(found - widgets.begin());
}

inline bool CanAcceptBinding(const DesktopWidget& source, const DesktopWidget& target)
{
    return SupportsStorageRenderer(source.type) && !source.HasCollectionRenderer() &&
        (source.type == DesktopWidgetType::Collection || target.acceptsStorageSources) &&
        target.type == DesktopWidgetType::LuaScript && target.collectionRenderer &&
        !target.barPlacement.OnBar() && !source.id.empty() && !target.id.empty();
}

inline bool CanBind(const std::vector<DesktopWidget>& widgets, size_t collection, size_t renderer)
{
    return collection < widgets.size() && renderer < widgets.size() &&
        CanAcceptBinding(widgets[collection], widgets[renderer]) &&
        Owner(widgets, widgets[renderer].id) == widgets.size();
}

inline bool CanTransfer(const std::vector<DesktopWidget>& widgets, size_t from,
    const DesktopWidget& replacement)
{
    if (from >= widgets.size() || !widgets[from].HasCollectionRenderer())
        return false;
    const auto& rendererId = widgets[from].collectionRendererId;
    if (Owner(widgets, rendererId) != from) return false;
    const auto renderer = std::find_if(widgets.begin(), widgets.end(),
        [&](const auto& widget) { return widget.id == rendererId; });
    return renderer != widgets.end() && CanAcceptBinding(replacement, *renderer);
}

// Keep the original collection and its ID. Park the renderer in the vacated
// desktop cell so it has a preferred landing on a later manual release.
inline void Bind(DesktopWidget& collection, DesktopWidget& renderer)
{
    collection.collectionRendererId = renderer.id;
    if (renderer.barPlacement.Native())
    {
        collection.nativeStorageSpan = renderer.gridSpan;
        collection.nativePlacement = renderer.nativePlacement;
        collection.nativeStorageLocked = renderer.positionLocked;
        collection.nativeStorageHidden = false;
        renderer.barPlacement = {};
    }
    else if (!collection.IsProjectedStorage())
    {
        std::swap(collection.gridCell, renderer.gridCell);
        std::swap(collection.gridSpan, renderer.gridSpan);
        // Park the source lock with its old placement until the binding is released.
        std::swap(collection.positionLocked, renderer.positionLocked);
    }
    renderer.selected = false;
    renderer.bounds = {};
}
}
