#pragma once

#include "common/types.h"
#include "collection_renderer_binding.h"
#include "lua_stack.h"
#include "desktop/desktop_membership_recovery.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace snowdesktop::widget_pair_drop
{
enum class Action
{
    None,
    Merge,
    CreateCollectionGroup,
    CreateFileGroup,
    CreateLuaStack,
    BindCollection,
};

struct Options
{
    bool merge = false;
    Action group = Action::None;

    bool Available() const { return merge || group != Action::None; }
};

constexpr Options GetOptions(DesktopWidgetType source, DesktopWidgetType target)
{
    if (SupportsStorageRenderer(source) && target == DesktopWidgetType::LuaScript)
        return {false, Action::BindCollection};
    if ((source == DesktopWidgetType::LuaScript || source == DesktopWidgetType::LuaStack) &&
        (target == DesktopWidgetType::LuaScript || target == DesktopWidgetType::LuaStack))
        return {false, Action::CreateLuaStack};
    if (source == DesktopWidgetType::Collection &&
        target == DesktopWidgetType::Collection)
        return {true, Action::CreateCollectionGroup};
    if (source == DesktopWidgetType::FileCategories &&
        target == DesktopWidgetType::FileCategories)
        return {true, Action::CreateFileGroup};
    if ((source == DesktopWidgetType::FileCategories ||
         source == DesktopWidgetType::FolderMapping) &&
        (target == DesktopWidgetType::FileCategories ||
         target == DesktopWidgetType::FolderMapping))
        return {false, Action::CreateFileGroup};
    return {};
}

inline size_t BindingTarget(const std::vector<DesktopWidget>& widgets, size_t source, size_t target)
{
    if (source >= widgets.size() || target >= widgets.size() || !SupportsStorageRenderer(widgets[source].type))
        return widgets.size();
    const auto& surface = widgets[target];
    if (surface.type == DesktopWidgetType::LuaStack)
    {
        if (surface.barPlacement.OnBar()) return widgets.size();
        target = lua_stack::StorageMember(widgets, surface);
    }
    return collection_renderer::CanBind(widgets, source, target) ? target : widgets.size();
}

inline Options GetOptions(const std::vector<DesktopWidget>& widgets, size_t source, size_t target,
    std::wstring_view sourceGroupId = {})
{
    if (source >= widgets.size() || target >= widgets.size() || source == target) return {};
    if (BindingTarget(widgets, source, target) < widgets.size()) return {false, Action::BindCollection};
    const auto fallback = GetOptions(widgets[source].type, widgets[target].type);
    if (fallback.group == Action::CreateLuaStack || fallback.group == Action::BindCollection || !fallback.Available())
        return sourceGroupId.empty() && lua_stack::CanCombine(widgets, source, target, false)
            ? Options{false, Action::CreateLuaStack} : Options{};
    return fallback;
}

constexpr Action ResolveAction(Options options, bool control, bool shift, bool alt)
{
    if (control || alt) return Action::None;
    if (shift) return options.merge ? Action::Merge : Action::None;
    return options.group;
}

inline bool IsOtherStackPlacement(const DesktopWidget& group, const DesktopWidget& member)
{
    if (group.type != DesktopWidgetType::LuaStack) return false;
    // A Dock stack can hold a shortcut while the original joins a desktop stack.
    if (member.type == DesktopWidgetType::LuaScript)
        return member.barPlacement.DockReference() && IsDockWidgetPosition(group.barPlacement.position);
    return SupportsStorageRenderer(member.type) && group.barPlacement.Native() != member.IsProjectedStorage();
}

inline bool CanUseSource(const std::vector<DesktopWidget>& widgets,
    size_t sourceIndex, std::wstring_view sourceGroupId = {})
{
    if (sourceIndex >= widgets.size() || widgets[sourceIndex].id.empty())
        return false;
    const auto& source = widgets[sourceIndex];
    const DesktopWidget* owner = nullptr;
    for (const auto& widget : widgets)
    {
        if (IsOtherStackPlacement(widget, source)) continue;
        for (const auto& child : widget.childWidgetIds)
            if (child == source.id)
            {
                if (owner) return false;
                owner = &widget;
            }
    }
    if (sourceGroupId.empty()) return owner == nullptr;
    if (!owner || owner->id != sourceGroupId) return false;
    const auto group = GetOptions(source.type, source.type).group;
    return (owner->type == DesktopWidgetType::CollectionGroup &&
            group == Action::CreateCollectionGroup) ||
        (owner->type == DesktopWidgetType::FileGroup &&
            group == Action::CreateFileGroup);
}

inline bool CanPair(const std::vector<DesktopWidget>& widgets,
    size_t sourceIndex, size_t targetIndex, std::wstring_view sourceGroupId = {})
{
    if (sourceIndex >= widgets.size() || targetIndex >= widgets.size() ||
        sourceIndex == targetIndex)
        return false;
    const auto& source = widgets[sourceIndex];
    const auto& target = widgets[targetIndex];
    const auto options = GetOptions(widgets, sourceIndex, targetIndex, sourceGroupId);
    if (source.id.empty() || target.id.empty() || source.id == target.id || !options.Available())
        return false;
    // Only an explicitly dragged label can release a child from its current
    // owner. Targets remain standalone; stale or ambiguous ownership rejects.
    if (!CanUseSource(widgets, sourceIndex, sourceGroupId)) return false;
    if (options.group != Action::BindCollection && options.group != Action::CreateLuaStack &&
        (target.collectionRenderer || source.collectionRenderer)) return false;
    for (const auto& widget : widgets)
    {
        if (IsOtherStackPlacement(widget, target)) continue;
        for (const auto& child : widget.childWidgetIds)
            if (child == target.id) return false;
    }
    return true;
}

inline void DetachGroupedSource(std::vector<DesktopWidget>& widgets,
    const std::wstring& sourceId, std::wstring_view sourceGroupId)
{
    if (sourceGroupId.empty()) return;
    for (auto& group : widgets)
    {
        if (group.id != sourceGroupId) continue;
        const auto member = std::find(group.childWidgetIds.begin(),
            group.childWidgetIds.end(), sourceId);
        const size_t index = static_cast<size_t>(
            std::distance(group.childWidgetIds.begin(), member));
        std::erase(group.childWidgetIds, sourceId);
        if (group.activeCategoryId == sourceId)
            group.activeCategoryId = group.childWidgetIds.empty() ? L"" :
                group.childWidgetIds[std::min(index, group.childWidgetIds.size() - 1)];
        return;
    }
}

// Production model transaction. No filesystem operation is involved: item keys
// retain their existing files, and grouping retains each child's full settings.
// Validate everything before changing ownership or removing the empty source.
template <typename NormalizeKey>
bool Apply(std::vector<DesktopWidget>& widgets, std::vector<DockEntry>& dock,
    size_t sourceIndex, size_t targetIndex, Action action,
    DesktopWidget group, NormalizeKey&& normalizeKey,
    std::wstring_view sourceGroupId = {})
{
    if (!CanPair(widgets, sourceIndex, targetIndex, sourceGroupId)) return false;
    const auto options = GetOptions(widgets[sourceIndex].type, widgets[targetIndex].type);
    if (action == Action::None ||
        (action == Action::Merge ? !options.merge : action != options.group))
        return false;
    const std::wstring sourceId = widgets[sourceIndex].id;
    const std::wstring targetId = widgets[targetIndex].id;
    const std::wstring sourceOwnerId(sourceGroupId);
    if (action == Action::Merge)
    {
        auto keys = widgets[targetIndex].itemKeys;
        std::vector<std::wstring> claimed;
        for (const auto& key : keys) claimed.push_back(normalizeKey(key));
        for (const auto& key : widgets[sourceIndex].itemKeys)
        {
            const auto normalized = normalizeKey(key);
            if (std::find(claimed.begin(), claimed.end(), normalized) == claimed.end())
            {
                keys.push_back(key);
                claimed.push_back(normalized);
            }
        }
        DetachGroupedSource(widgets, sourceId, sourceOwnerId);
        desktop_membership_recovery::MergeMissing(
            widgets[targetIndex], widgets[sourceIndex], keys);
        widgets[targetIndex].itemKeys = std::move(keys);
        widgets[sourceIndex].itemKeys.clear();
        widgets.erase(widgets.begin() + static_cast<std::ptrdiff_t>(sourceIndex));
    }
    else
    {
        if (group.id.empty() || std::any_of(widgets.begin(), widgets.end(),
                [&](const auto& widget) { return widget.id == group.id; }))
            return false;
        group.type = action == Action::CreateCollectionGroup
            ? DesktopWidgetType::CollectionGroup : DesktopWidgetType::FileGroup;
        const auto& destination = widgets[targetIndex];
        if (destination.nativeStorageSpan.columns > 0 || destination.IsProjectedStorage())
        {
            group.nativePlacement = destination.nativePlacement;
            const auto native = destination.NativeSpan();
            group.nativeStorageSpan = {std::max(group.minGridSpan.columns, native.columns),
                std::max(group.minGridSpan.rows, native.rows)};
            group.nativeStorageLocked = destination.nativeStorageLocked;
            group.nativeStorageHidden = destination.nativeStorageHidden;
        }
        group.childWidgetIds = {targetId, sourceId};
        group.activeCategoryId = targetId;
        group.dissolveWhenSingle = true;
        // Only the drop destination can adopt the new group as its source.
        const bool transferRenderer = collection_renderer::CanTransfer(widgets, targetIndex, group);
        if (transferRenderer)
            group.collectionRendererId = widgets[targetIndex].collectionRendererId;
        widgets.push_back(std::move(group));
        if (transferRenderer)
            widgets[targetIndex].collectionRendererId.clear();
        DetachGroupedSource(widgets, sourceId, sourceOwnerId);
        widgets[sourceIndex].selected = false;
        widgets[targetIndex].selected = false;
    }
    std::erase_if(dock, [&](const DockEntry& entry) {
        return IsWidgetDockEntryType(entry.type) &&
            (entry.reference == sourceId ||
             (action != Action::Merge && entry.reference == targetId));
    });
    return true;
}

inline bool ShouldDissolve(const DesktopWidget& group)
{
    return group.dissolveWhenSingle &&
        (group.type == DesktopWidgetType::CollectionGroup ||
         group.type == DesktopWidgetType::FileGroup) &&
        group.childWidgetIds.size() <= 1;
}

// The host plans a free landing before this ownership transaction. Keep the
// original content settings, inherit the wrapper's size and lock, and remove the wrapper.
inline bool Dissolve(std::vector<DesktopWidget>& widgets, size_t groupIndex,
    GridCell landing)
{
    if (groupIndex >= widgets.size() || !ShouldDissolve(widgets[groupIndex]))
        return false;
    auto& group = widgets[groupIndex];
    if (!group.childWidgetIds.empty())
    {
        const auto child = std::find_if(widgets.begin(), widgets.end(),
            [&](const auto& widget) { return widget.id == group.childWidgetIds.front(); });
        if (child == widgets.end() || child == widgets.begin() + groupIndex)
            return false;
        const auto expected = GetOptions(child->type, child->type).group;
        if ((group.type == DesktopWidgetType::CollectionGroup &&
             expected != Action::CreateCollectionGroup) ||
            (group.type == DesktopWidgetType::FileGroup && expected != Action::CreateFileGroup))
            return false;
        for (size_t i = 0; i < widgets.size(); ++i)
            if (i != groupIndex && std::find(widgets[i].childWidgetIds.begin(),
                    widgets[i].childWidgetIds.end(), child->id) != widgets[i].childWidgetIds.end())
                return false;
        child->gridCell = std::move(landing);
        child->gridSpan = group.gridSpan;
        child->positionLocked = group.positionLocked;
        if (group.nativeStorageSpan.columns > 0)
        {
            child->nativeStorageSpan = group.nativeStorageSpan;
            child->nativePlacement = group.nativePlacement;
            child->nativeStorageLocked = group.nativeStorageLocked;
            child->nativeStorageHidden = group.nativeStorageHidden;
        }
        if (collection_renderer::CanTransfer(widgets, groupIndex, *child))
            child->collectionRendererId = std::move(group.collectionRendererId);
    }
    widgets.erase(widgets.begin() + static_cast<std::ptrdiff_t>(groupIndex));
    return true;
}
}
