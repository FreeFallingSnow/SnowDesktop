#include "lua_stack.h"
#include "common/constants.h"
#include "collection_renderer_binding.h"
#include "widget_group_membership.h"

#include <algorithm>
#include <set>

namespace snowdesktop::lua_stack
{
namespace
{
void ClearDockStackMemberPlacement(DesktopWidget& member)
{
    auto choice = std::move(member.barPlacement.choice);
    member.barPlacement = {};
    member.barPlacement.choice = std::move(choice);
    member.gridCell = {};
    member.bounds = {};
    member.selected = false;
}

void KeepDockMember(DesktopWidget& member, const WidgetBarPlacement& placement)
{
    if (member.barPlacement.OnStatus()) return;
    if (!member.barPlacement.shortcut || !IsDockWidgetPosition(member.barPlacement.position))
    {
        ClearDockStackMemberPlacement(member);
        return;
    }
    // The shell owns the lane. The mapped card still owns its desktop geometry.
    member.barPlacement.position = placement.position;
    member.barPlacement.order = placement.order;
    member.barPlacement.visibility = placement.visibility;
}

// Moving an entire desktop stack transfers its originals, even if a member
// already has a shortcut in another Dock stack. Retire that reference first.
void MoveStackMemberToDock(std::vector<DesktopWidget>& widgets, DesktopWidget& member)
{
    const auto oldDock = DockOwner(widgets, member.id);
    if (oldDock < widgets.size()) std::erase(widgets[oldDock].childWidgetIds, member.id);
    const auto previous = member.barPlacement;
    ClearDockStackMemberPlacement(member);
    if (previous.OnStatus())
    {
        member.barPlacement = previous;
        member.barPlacement.shortcut = false;
        member.barPlacement.nativeShortcut = false;
        member.barPlacement.dockPrimary = true;
    }
}

void SetDockPlacement(DesktopWidget& widget, WidgetBarPlacement placement)
{
    if (widget.type == DesktopWidgetType::LuaStack) placement.choice.clear();
    else if (!widget.barPlacement.choice.empty()) placement.choice = widget.barPlacement.choice;
    if (widget.type == DesktopWidgetType::LuaScript && widget.barPlacement.shortcut &&
        IsDockWidgetPosition(widget.barPlacement.position))
    {
        KeepDockMember(widget, placement);
        return;
    }
    ClearDockStackMemberPlacement(widget);
    placement.shortcut = false;
    widget.barPlacement = placement;
}

bool IsMemberType(DesktopWidgetType type)
{
    return type == DesktopWidgetType::LuaScript || SupportsStorageRenderer(type);
}

}

bool IsSurface(DesktopWidgetType type) noexcept
{
    return type == DesktopWidgetType::LuaScript || type == DesktopWidgetType::LuaStack;
}

bool IsDesktopSurface(DesktopWidgetType type) noexcept
{
    return IsSurface(type) || SupportsStorageRenderer(type);
}

bool IsStorageMember(const DesktopWidget& widget) noexcept
{
    return SupportsStorageRenderer(widget.type) ||
        (widget.type == DesktopWidgetType::LuaScript && widget.collectionRenderer);
}

size_t StorageOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view member, bool native)
{
    for (size_t i = 0; i < widgets.size(); ++i)
    {
        const auto& stack = widgets[i];
        if (stack.type == DesktopWidgetType::LuaStack && stack.barPlacement.Native() == native &&
            std::ranges::find(stack.childWidgetIds, member) != stack.childWidgetIds.end()) return i;
    }
    return widgets.size();
}

size_t DockOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view member)
{
    for (size_t i = 0; i < widgets.size(); ++i)
    {
        const auto& stack = widgets[i];
        if (stack.type == DesktopWidgetType::LuaStack && IsDockWidgetPosition(stack.barPlacement.position) &&
            std::ranges::find(stack.childWidgetIds, member) != stack.childWidgetIds.end()) return i;
    }
    return widgets.size();
}

void Unmap(DesktopWidget& widget)
{
    if (widget.barPlacement.OnStatus())
    {
        if (widget.barPlacement.dockPrimary) widget.barPlacement.shortcut = true;
        widget.barPlacement.dockPrimary = false;
        return;
    }
    const bool native = widget.barPlacement.Native();
    widget.barPlacement = {};
    if (native) widget.barPlacement.position = WidgetBarPosition::NativeDesktop;
}

WidgetBarPlacement DesktopPlacement(const std::vector<DesktopWidget>& widgets,
    const DesktopWidget& member, bool native)
{
    auto placement = member.barPlacement;
    if (!placement.shortcut && !placement.dockPrimary)
    {
        const auto dock = placement.OnStatus() ? DockOwner(widgets, member.id) : widgets.size();
        if (dock >= widgets.size())
        {
            placement = {};
            if (native) placement.position = WidgetBarPosition::NativeDesktop;
            return placement;
        }
        placement = widgets[dock].barPlacement;
        placement.choice = member.barPlacement.choice;
    }
    placement.shortcut = true;
    placement.nativeShortcut = native;
    placement.dockPrimary = false;
    return placement;
}

std::vector<std::wstring> ReturningMembers(const std::vector<DesktopWidget>& widgets, const DesktopWidget& stack)
{
    auto members = Members(stack);
    if (stack.type == DesktopWidgetType::LuaStack && IsDockWidgetPosition(stack.barPlacement.position))
        std::erase_if(members, [&](const auto& id) {
            const auto child = std::ranges::find(widgets, id, &DesktopWidget::id);
            return child != widgets.end() && child->barPlacement.DockReference();
        });
    return members;
}

size_t Owner(const std::vector<DesktopWidget>& widgets, std::wstring_view member)
{
    const auto first = widget_groups::FindParent(widgets, member, DesktopWidgetType::LuaStack);
    if (!first) return widgets.size();
    const auto child = std::ranges::find(widgets, member, &DesktopWidget::id);
    if (child != widgets.end() && SupportsStorageRenderer(child->type) &&
        widgets[*first].barPlacement.Native() != child->IsProjectedStorage())
        return StorageOwner(widgets, member, child->IsProjectedStorage());
    if (child != widgets.end() && (child->barPlacement.shortcut || child->barPlacement.OnStatus()) &&
        IsDockWidgetPosition(widgets[*first].barPlacement.position))
    {
        for (size_t i = *first + 1; i < widgets.size(); ++i)
            if (widgets[i].type == DesktopWidgetType::LuaStack && !IsDockWidgetPosition(widgets[i].barPlacement.position) &&
                std::ranges::find(widgets[i].childWidgetIds, member) != widgets[i].childWidgetIds.end()) return i;
        return widgets.size();
    }
    return *first;
}

const WidgetBarPlacement& Placement(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget)
{
    if (widget.type == DesktopWidgetType::LuaScript && (!widget.barPlacement.OnBar() || widget.barPlacement.shortcut))
    {
        const auto parent = DockOwner(widgets, widget.id);
        if (parent < widgets.size() && IsDockWidgetPosition(widgets[parent].barPlacement.position))
            return widgets[parent].barPlacement;
    }
    return widget.barPlacement;
}

const char* SettingsSurface(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget,
    std::string_view requested)
{
    if (!requested.empty())
    {
        const auto& slot = widget.barPlacement;
        if (requested == "statusBar" && slot.OnStatus()) return "statusBar";
        const bool dock = IsDockWidgetPosition(slot.position) || DockOwner(widgets, widget.id) < widgets.size();
        if (requested == "dock" && dock) return "dock";
        if (requested == "desktop" && (slot.shortcut || (!slot.OnBar() && !dock))) return "desktop";
        return "";
    }
    const auto& placed = Placement(widgets, widget);
    if (!placed.OnBar()) return "desktop";
    return IsDockWidgetPosition(placed.position) ? "dock" : "statusBar";
}

bool PositionLocked(const std::vector<DesktopWidget>& widgets, const DesktopWidget& frame)
{
    // A storage member can render its own chrome inside the stack's desktop frame.
    if (SupportsStorageRenderer(frame.type))
    {
        const auto owner = Owner(widgets, frame.id);
        if (owner < widgets.size()) return widgets[owner].positionLocked;
        if (frame.IsProjectedStorage()) return frame.nativeStorageLocked;
    }
    return frame.positionLocked;
}

size_t StorageMember(const std::vector<DesktopWidget>& widgets, const DesktopWidget& stack)
{
    if (stack.type != DesktopWidgetType::LuaStack) return widgets.size();
    for (const auto& id : stack.childWidgetIds)
    {
        const auto member = std::find_if(widgets.begin(), widgets.end(), [&](const auto& child) {
            return child.id == id && IsStorageMember(child);
        });
        if (member != widgets.end()) return static_cast<size_t>(member - widgets.begin());
    }
    return widgets.size();
}

size_t Active(const std::vector<DesktopWidget>& widgets, size_t owner, const MemberDrag* presentation)
{
    if (owner >= widgets.size()) return widgets.size();
    if (presentation && presentation->OwnerIndex(widgets) == owner)
        if (const size_t preview = presentation->PreviewMemberIndex(widgets); preview < widgets.size()) return preview;
    const auto& widget = widgets[owner];
    if (widget.type == DesktopWidgetType::LuaScript) return owner;
    if (widget.type != DesktopWidgetType::LuaStack) return widgets.size();
    const auto find = [&](const std::wstring& id) {
        const auto it = std::find_if(widgets.begin(), widgets.end(), [&](const auto& child) {
            return child.id == id && IsMemberType(child.type);
        });
        return static_cast<size_t>(it - widgets.begin());
    };
    if (std::find(widget.childWidgetIds.begin(), widget.childWidgetIds.end(), widget.activeCategoryId) !=
            widget.childWidgetIds.end())
        if (const size_t active = find(widget.activeCategoryId); active < widgets.size()) return active;
    for (const auto& id : widget.childWidgetIds)
        if (const size_t active = find(id); active < widgets.size()) return active;
    return widgets.size();
}

std::vector<std::wstring> Members(const DesktopWidget& widget)
{
    return widget.type == DesktopWidgetType::LuaStack ? widget.childWidgetIds
        : std::vector<std::wstring>{widget.id};
}

bool MoveAdjacentMember(std::vector<DesktopWidget>& widgets, size_t owner,
    std::wstring_view member, std::wstring_view neighbor, bool down)
{
    if (owner >= widgets.size() || widgets[owner].type != DesktopWidgetType::LuaStack)
        return false;
    auto& stack = widgets[owner];
    auto& members = stack.childWidgetIds;
    const auto from = std::ranges::find(members, member);
    if (from == members.end() || (down ? from + 1 == members.end() : from == members.begin()))
        return false;
    const auto to = down ? from + 1 : from - 1;
    if (*to != neighbor || *from == *to) return false;

    const auto active = Active(widgets, owner);
    if (active >= widgets.size()) return false;
    // An older layout may rely on the first valid member as its active fallback.
    if (stack.activeCategoryId != widgets[active].id)
        stack.activeCategoryId = widgets[active].id;
    std::iter_swap(from, to);
    return true;
}

bool MemberDrag::Begin(const std::vector<DesktopWidget>& widgets, size_t owner)
{
    Reset();
    if (owner >= widgets.size() || widgets[owner].type != DesktopWidgetType::LuaStack ||
        widgets[owner].childWidgetIds.size() < 2) return false;
    const size_t member = Active(widgets, owner);
    if (member >= widgets.size()) return false;
    ownerId_ = widgets[owner].id;
    memberId_ = widgets[member].id;
    return true;
}

size_t MemberDrag::OwnerIndex(const std::vector<DesktopWidget>& widgets) const
{
    if (!Armed()) return widgets.size();
    const auto owner = std::ranges::find(widgets, ownerId_, &DesktopWidget::id);
    if (owner == widgets.end() || owner->type != DesktopWidgetType::LuaStack ||
        std::ranges::find(owner->childWidgetIds, memberId_) == owner->childWidgetIds.end()) return widgets.size();
    return static_cast<size_t>(owner - widgets.begin());
}

size_t MemberDrag::MemberIndex(const std::vector<DesktopWidget>& widgets) const
{
    const size_t owner = OwnerIndex(widgets);
    if (owner >= widgets.size()) return widgets.size();
    const size_t member = Active(widgets, owner);
    return member < widgets.size() && widgets[member].id == memberId_ ? member : widgets.size();
}

size_t MemberDrag::PreviewMemberIndex(const std::vector<DesktopWidget>& widgets) const
{
    const size_t owner = OwnerIndex(widgets);
    if (owner >= widgets.size() || MemberIndex(widgets) >= widgets.size()) return widgets.size();
    // Match Normalize's fallback after detachment, while leaving the saved
    // active member untouched until placement commits.
    for (const auto& id : widgets[owner].childWidgetIds)
    {
        if (id == memberId_) continue;
        const auto found = std::find_if(widgets.begin(), widgets.end(), [&](const auto& widget) {
            return widget.id == id && IsMemberType(widget.type);
        });
        if (found != widgets.end()) return static_cast<size_t>(found - widgets.begin());
    }
    return widgets.size();
}

bool MemberDrag::Detach(std::vector<DesktopWidget>& widgets, GridCell landing) const
{
    const size_t owner = OwnerIndex(widgets), member = MemberIndex(widgets);
    if (owner >= widgets.size() || member >= widgets.size() || landing.pageId.empty() ||
        landing.column < 0 || landing.row < 0) return false;
    auto& widget = widgets[member];
    if (IsDockWidgetPosition(widgets[owner].barPlacement.position) && widget.barPlacement.DockReference())
    {
        Unmap(widget);
        RemoveFromOwner(widgets, owner);
        return true;
    }
    if (IsDockWidgetPosition(widgets[owner].barPlacement.position))
        Unmap(widget);
    else
        widget.gridSpan = widgets[owner].gridSpan;
    widget.gridCell = std::move(landing);
    widget.selected = true;
    RemoveFromOwner(widgets, owner);
    return true;
}

bool MemberDrag::DetachToDock(std::vector<DesktopWidget>& widgets, WidgetBarPlacement placement) const
{
    if (!IsDockWidgetPosition(placement.position)) return false;
    const size_t owner = OwnerIndex(widgets), member = MemberIndex(widgets);
    if (owner >= widgets.size() || member >= widgets.size() || IsStorageMember(widgets[member])) return false;
    auto& widget = widgets[member];
    if (!IsDockWidgetPosition(widgets[owner].barPlacement.position))
        widget.gridSpan = widgets[owner].gridSpan;
    SetDockPlacement(widget, placement);
    RemoveFromOwner(widgets, owner);
    return true;
}

void MemberDrag::RemoveFromOwner(std::vector<DesktopWidget>& widgets, size_t owner) const
{
    widgets[owner].selected = false;
    std::erase(widgets[owner].childWidgetIds, memberId_);
    Normalize(widgets);
    Dissolve(widgets);
}

size_t SurfaceOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view instance,
    const MemberDrag* presentation)
{
    const auto child = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) {
        return w.id == instance && w.type == DesktopWidgetType::LuaScript;
    });
    if (child == widgets.end()) return widgets.size();
    const size_t index = static_cast<size_t>(child - widgets.begin());
    if (child->collectionRenderer)
    {
        const auto bound = collection_renderer::Owner(widgets, instance);
        if (bound < widgets.size())
        {
            const size_t owner = Owner(widgets, widgets[bound].id);
            if (owner >= widgets.size()) return bound;
            return Active(widgets, owner, presentation) == bound ? bound : widgets.size();
        }
    }
    const size_t owner = Owner(widgets, instance);
    if (owner >= widgets.size()) return child->barPlacement.ReplacesDesktop() ? widgets.size() : index;
    return !widgets[owner].barPlacement.ReplacesDesktop() && Active(widgets, owner, presentation) == index
        ? owner : widgets.size();
}

WheelGesture::Burst& WheelGesture::RecordEvent(std::wstring_view stack, std::uint64_t now)
{
    std::erase_if(bursts_, [now](const Burst& burst) {
        return now < burst.lastEvent || now - burst.lastEvent >= QuietMilliseconds;
    });
    const auto found = std::find_if(bursts_.begin(), bursts_.end(), [stack](const Burst& burst) {
        return burst.stack == stack;
    });
    if (found != bursts_.end())
    {
        found->lastEvent = now;
        return *found;
    }
    return bursts_.emplace_back(Burst{std::wstring(stack), now});
}

int WheelGesture::Consume(std::wstring_view stack, int delta, std::uint64_t now,
    bool controlOwnsWheel)
{
    if (controlOwnsWheel)
    {
        // An internal control owns this entire burst, including its momentum
        // after reaching an edge. Only a quiet gap can rearm stack switching.
        Hold(stack, now);
        return 0;
    }
    auto& burst = RecordEvent(stack, now);
    if (burst.blocksPaging) return 0;
    const std::int64_t total = static_cast<std::int64_t>(burst.remainder) + delta;
    if (total >= 120 || total <= -120)
    {
        burst.blocksPaging = true;
        burst.remainder = 0;
        return total > 0 ? -1 : 1;
    }
    burst.remainder = static_cast<int>(total);
    return 0;
}

void WheelGesture::StorageScrolled(std::wstring_view stack, std::uint64_t now)
{
    // Storage owns the burst through its edge. A quiet gap rearms paging.
    Hold(stack, now);
}

void WheelGesture::Hold(std::wstring_view stack, std::uint64_t now)
{
    auto& burst = RecordEvent(stack, now);
    burst.remainder = 0;
    burst.blocksPaging = true;
}

bool Supports(const DesktopWidget& widget, GridSpan span) noexcept
{
    return span.columns >= widget.minGridSpan.columns && span.rows >= widget.minGridSpan.rows &&
        (!widget.maxGridSpan.columns || span.columns <= widget.maxGridSpan.columns) &&
        (!widget.maxGridSpan.rows || span.rows <= widget.maxGridSpan.rows);
}

bool CanCombine(const std::vector<DesktopWidget>& widgets, size_t source, size_t target,
    bool checkCachedSizes, const MemberDrag* memberDrag, bool dockTarget)
{
    if (source >= widgets.size() || target >= widgets.size() || source == target ||
        !IsDesktopSurface(widgets[source].type) || !IsDesktopSurface(widgets[target].type) ||
        (!IsSurface(widgets[source].type) && !IsSurface(widgets[target].type)) ||
        widget_groups::HasNativeGroup(widgets, widgets[source]) ||
        widget_groups::HasNativeGroup(widgets, widgets[target])) return false;
    const auto& targetPlacement = widgets[target].barPlacement;
    const bool dock = IsDockWidgetPosition(targetPlacement.position) && (dockTarget || !targetPlacement.shortcut);
    const auto owned = [&](const DesktopWidget& card) {
        return dock && card.barPlacement.shortcut ? DockOwner(widgets, card.id) < widgets.size() :
            Owner(widgets, card.id) < widgets.size();
    };
    if (owned(widgets[source]) || owned(widgets[target])) return false;
    if (targetPlacement.ReplacesDesktop() && !targetPlacement.Native() && !dock) return false;
    const size_t member = memberDrag ? memberDrag->MemberIndex(widgets) : widgets.size();
    if (memberDrag && (member >= widgets.size() || memberDrag->OwnerIndex(widgets) != source ||
        widgets[source].childWidgetIds.size() < 2)) return false;
    if (!dock && memberDrag && IsDockWidgetPosition(widgets[source].barPlacement.position) &&
        widgets[member].barPlacement.DockReference()) return false;
    const auto destination = Members(widgets[target]);
    const auto incoming = memberDrag ? std::vector<std::wstring>{widgets[member].id} :
        dock ? Members(widgets[source]) : ReturningMembers(widgets, widgets[source]);
    if (destination.empty() || incoming.empty()) return false;
    std::set<std::wstring> unique;
    bool hasStorage = false;
    for (const auto& ids : {destination, incoming})
        for (const auto& id : ids)
        {
            const auto child = std::find_if(widgets.begin(), widgets.end(), [&](const auto& value) {
                return value.id == id && IsMemberType(value.type);
            });
            if (id.empty() || !unique.insert(id).second || child == widgets.end()) return false;
            if (child->collectionRenderer && collection_renderer::Owner(widgets, id) < widgets.size()) return false;
            if (IsStorageMember(*child))
            {
                if (hasStorage || dock || child->barPlacement.OnBar() || child->gridCell.pageId == kDockPageId) return false;
                const bool native = targetPlacement.Native() || widgets[target].IsProjectedStorage();
                if (native && !widgets[source].barPlacement.Native() && !widgets[source].IsProjectedStorage() &&
                    !widgets[source].barPlacement.OnBar()) return false;
                if (native && !SupportsStorageRenderer(child->type)) return false;
                hasStorage = true;
            }
            if (child->barPlacement.ReplacesDesktop() && !child->barPlacement.shortcut && !child->barPlacement.OnStatus() && id != widgets[source].id && id != widgets[target].id)
                return false;
            if (!dock && checkCachedSizes && !Supports(*child, widgets[target].ViewSpan())) return false;
        }
    return true;
}

bool Combine(std::vector<DesktopWidget>& widgets, size_t source, size_t target,
    std::wstring newId, const MemberDrag* memberDrag, std::wstring* resultingOwnerId, bool dockTarget)
{
    if (!CanCombine(widgets, source, target, true, memberDrag, dockTarget)) return false;
    const auto targetPlacement = widgets[target].barPlacement;
    const bool dock = IsDockWidgetPosition(targetPlacement.position) && (dockTarget || !targetPlacement.shortcut);
    auto destination = Members(widgets[target]);
    const auto incoming = memberDrag
        ? std::vector<std::wstring>{widgets[memberDrag->MemberIndex(widgets)].id}
        : dock ? Members(widgets[source]) : ReturningMembers(widgets, widgets[source]);
    const std::wstring sourceId = widgets[source].id;
    const bool removeSource = widgets[source].type == DesktopWidgetType::LuaStack;
    const bool sourceDock = IsDockWidgetPosition(widgets[source].barPlacement.position);
    if (!dock && sourceDock && removeSource && !memberDrag)
        for (auto& child : widgets)
            if (child.barPlacement.DockReference() && DockOwner(widgets, child.id) == source) Unmap(child);
    if (widgets[target].type != DesktopWidgetType::LuaStack)
    {
        if (newId.empty() || std::any_of(widgets.begin(), widgets.end(), [&](const auto& w) { return w.id == newId; }))
            return false;
        DesktopWidget wrapper;
        wrapper.id = std::move(newId);
        wrapper.type = DesktopWidgetType::LuaStack;
        if (targetPlacement.Native() || widgets[target].IsProjectedStorage())
        {
            wrapper.barPlacement.position = WidgetBarPosition::NativeDesktop;
            wrapper.nativePlacement = widgets[target].nativePlacement;
        }
        else wrapper.gridCell = widgets[target].gridCell;
        wrapper.gridSpan = widgets[target].ViewSpan();
        wrapper.showOnHoverOnly = widgets[target].ViewHoverOnly();
        wrapper.keepWhenDesktopHidden = widgets[target].keepWhenDesktopHidden;
        wrapper.positionLocked = PositionLocked(widgets, widgets[target]);
        wrapper.activeCategoryId = widgets[target].id;
        wrapper.childWidgetIds = destination;
        widgets.push_back(std::move(wrapper));
        target = widgets.size() - 1;
    }
    auto& wrapper = widgets[target];
    if (dock && removeSource && !sourceDock && !memberDrag)
        for (auto& child : widgets)
            if (std::ranges::find(incoming, child.id) != incoming.end())
                MoveStackMemberToDock(widgets, child);
    if (dock) SetDockPlacement(wrapper, targetPlacement);
    wrapper.childWidgetIds.insert(wrapper.childWidgetIds.end(), incoming.begin(), incoming.end());
    for (auto& child : widgets)
        if (std::find(wrapper.childWidgetIds.begin(), wrapper.childWidgetIds.end(), child.id) != wrapper.childWidgetIds.end())
        {
            if (!dock || !child.barPlacement.shortcut) child.selected = false;
            if (dock)
                KeepDockMember(child, wrapper.barPlacement);
            else if (child.type == DesktopWidgetType::LuaScript)
                child.barPlacement = DesktopPlacement(widgets, child, false);
            else if (child.barPlacement.ReplacesDesktop())
                child.barPlacement = {};
        }
    wrapper.selected = !dock && !wrapper.barPlacement.Native();
    if (resultingOwnerId) *resultingOwnerId = wrapper.id;
    if (memberDrag)
    {
        if (dock && !sourceDock && widgets[memberDrag->MemberIndex(widgets)].barPlacement.shortcut)
            return true;
        widgets[source].selected = false;
        std::erase(widgets[source].childWidgetIds, incoming.front());
        Normalize(widgets);
        Dissolve(widgets);
    }
    else if (removeSource) std::erase_if(widgets, [&](const auto& value) { return value.id == sourceId; });
    return true;
}

bool PlaceOnDock(std::vector<DesktopWidget>& widgets, size_t index, WidgetBarPlacement placement)
{
    if (!IsDockWidgetPosition(placement.position) || index >= widgets.size()) return false;
    auto& widget = widgets[index];
    if (!IsSurface(widget.type) || IsStorageMember(widget) || Owner(widgets, widget.id) < widgets.size()) return false;
    if (widget.type == DesktopWidgetType::LuaStack)
    {
        if (widget.childWidgetIds.empty()) return false;
        std::vector<DesktopWidget*> members;
        members.reserve(widget.childWidgetIds.size());
        for (const auto& id : widget.childWidgetIds)
        {
            const auto child = std::find_if(widgets.begin(), widgets.end(), [&](const auto& candidate) {
                return candidate.id == id && candidate.type == DesktopWidgetType::LuaScript && !IsStorageMember(candidate);
            });
            const bool inDock = IsDockWidgetPosition(widget.barPlacement.position);
            if (child == widgets.end() || (child->barPlacement.ReplacesDesktop() && !child->barPlacement.shortcut && !child->barPlacement.OnStatus()) ||
                (inDock ? DockOwner(widgets, id) : Owner(widgets, id)) != index || std::find(members.begin(), members.end(), &*child) != members.end())
                return false;
            members.push_back(&*child);
        }
        for (auto* member : members)
            if (IsDockWidgetPosition(widget.barPlacement.position)) KeepDockMember(*member, placement);
            else MoveStackMemberToDock(widgets, *member);
    }
    SetDockPlacement(widget, placement);
    return true;
}

void Normalize(std::vector<DesktopWidget>& widgets)
{
    std::set<std::wstring> claimed, nativeStorage, mappedDock;
    for (auto& wrapper : widgets)
    {
        if (wrapper.type != DesktopWidgetType::LuaStack) continue;
        const bool dock = IsDockWidgetPosition(wrapper.barPlacement.position);
        if (dock) SetDockPlacement(wrapper, wrapper.barPlacement);
        bool hasStorage = false;
        for (auto& id : wrapper.childWidgetIds)
        {
            const size_t bound = collection_renderer::Owner(widgets, id);
            if (bound >= widgets.size()) continue;
            const auto& replacement = widgets[bound].id;
            if (wrapper.activeCategoryId == id) wrapper.activeCategoryId = replacement;
            id = replacement;
        }
        std::erase_if(wrapper.childWidgetIds, [&](const auto& id) {
            const auto child = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) {
                return w.id == id && IsMemberType(w.type) &&
                    (!w.barPlacement.ReplacesDesktop() || (dock && (w.barPlacement.OnStatus() || w.barPlacement.shortcut)));
            });
            if (child == widgets.end() || widget_groups::HasNativeGroup(widgets, *child)) return true;
            auto& owners = dock && (child->barPlacement.shortcut || child->barPlacement.OnStatus())
                ? mappedDock : wrapper.barPlacement.Native() && SupportsStorageRenderer(child->type) ? nativeStorage : claimed;
            if (owners.contains(id)) return true;
            if (IsStorageMember(*child))
            {
                if (hasStorage || dock || child->barPlacement.OnBar() || child->gridCell.pageId == kDockPageId ||
                    (wrapper.barPlacement.Native() && !SupportsStorageRenderer(child->type))) return true;
                hasStorage = true;
            }
            owners.insert(id);
            if (dock) KeepDockMember(*child, wrapper.barPlacement);
            return false;
        });
        if (std::find(wrapper.childWidgetIds.begin(), wrapper.childWidgetIds.end(), wrapper.activeCategoryId) == wrapper.childWidgetIds.end())
            wrapper.activeCategoryId = wrapper.childWidgetIds.empty() ? L"" : wrapper.childWidgetIds.front();
    }
    // A status placement without a surviving Dock frame owns the instance.
    for (auto& widget : widgets)
        if (widget.barPlacement.dockPrimary && !mappedDock.contains(widget.id))
            widget.barPlacement.dockPrimary = false;
}

void Dissolve(std::vector<DesktopWidget>& widgets)
{
    for (size_t i = widgets.size(); i-- > 0;)
    {
        const auto& wrapper = widgets[i];
        if (wrapper.type != DesktopWidgetType::LuaStack || wrapper.childWidgetIds.size() > 1) continue;
        const bool dock = IsDockWidgetPosition(wrapper.barPlacement.position);
        if (dock && !wrapper.childWidgetIds.empty())
        {
            const auto child = std::ranges::find(widgets, wrapper.childWidgetIds.front(), &DesktopWidget::id);
            if (child != widgets.end() && child->barPlacement.OnStatus()) continue;
        }
        if (!wrapper.childWidgetIds.empty())
            for (auto& child : widgets)
                if (child.id == wrapper.childWidgetIds.front() && IsMemberType(child.type) &&
                    (!dock || !child.barPlacement.ReplacesDesktop() || child.barPlacement.shortcut))
                {
                    if (wrapper.barPlacement.Native() && SupportsStorageRenderer(child.type))
                    {
                        // Unwrapping this view must never move the software grid cell.
                        child.nativePlacement = wrapper.nativePlacement;
                        child.nativeStorageSpan = wrapper.gridSpan;
                        child.nativeStorageLocked = wrapper.positionLocked;
                        child.nativeStorageHoverOnly = wrapper.showOnHoverOnly;
                        child.nativeStorageHidden = false;
                        break;
                    }
                    if (dock)
                    {
                        SetDockPlacement(child, wrapper.barPlacement);
                        if (child.barPlacement.shortcut) break;
                    }
                    else
                    {
                        if (wrapper.barPlacement.Native())
                        {
                            if (child.barPlacement.shortcut) child.barPlacement.nativeShortcut = true;
                            else child.barPlacement = wrapper.barPlacement;
                            child.nativePlacement = wrapper.nativePlacement;
                        }
                        child.gridCell = wrapper.gridCell;
                        child.gridSpan = wrapper.gridSpan;
                        child.selected = wrapper.selected;
                    }
                    child.showOnHoverOnly = wrapper.showOnHoverOnly;
                    child.keepWhenDesktopHidden = wrapper.keepWhenDesktopHidden;
                    child.positionLocked = wrapper.positionLocked;
                    break;
                }
        widgets.erase(widgets.begin() + static_cast<std::ptrdiff_t>(i));
    }
}
}
