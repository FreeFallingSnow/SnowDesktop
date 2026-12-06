#pragma once

#include "common/types.h"
#include "collection_renderer_binding.h"
#include "lua_stack.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

namespace snowdesktop::widget_groups
{
inline std::optional<std::size_t> FindParent(const std::vector<DesktopWidget>& widgets,
    std::wstring_view child, DesktopWidgetType groupType)
{
    for (std::size_t i = 0; i < widgets.size(); ++i)
    {
        const auto& group = widgets[i];
        if (group.type == groupType && std::find(group.childWidgetIds.begin(),
                group.childWidgetIds.end(), child) != group.childWidgetIds.end())
            return i;
    }
    return std::nullopt;
}

inline bool HasNativeGroup(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget)
{
    using Type = DesktopWidgetType;
    if (widget.type == Type::Collection)
        return FindParent(widgets, widget.id, Type::CollectionGroup).has_value();
    if (widget.type == Type::FileCategories || widget.type == Type::FolderMapping)
        return FindParent(widgets, widget.id, Type::FileGroup).has_value();
    return false;
}

inline bool HasOwner(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget)
{
    return (widget.collectionRenderer && collection_renderer::Owner(widgets, widget.id) < widgets.size()) ||
        (lua_stack::IsDesktopSurface(widget.type) && lua_stack::Owner(widgets, widget.id) < widgets.size()) ||
        HasNativeGroup(widgets, widget);
}
}
