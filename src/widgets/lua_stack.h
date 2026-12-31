#pragma once

#include "common/types.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace snowdesktop::lua_stack
{
class MemberDrag;
bool IsSurface(DesktopWidgetType type) noexcept;
bool IsDesktopSurface(DesktopWidgetType type) noexcept;
bool IsStorageMember(const DesktopWidget& widget) noexcept;
// A shared storage widget may be in one stack per desktop. Lua instances
// can have a desktop frame and a separate Dock stack containing their shortcut.
// Owner follows the desktop frame for shortcuts and the owning stack otherwise.
size_t DockOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view member);
std::vector<std::wstring> ReturningMembers(const std::vector<DesktopWidget>& widgets, const DesktopWidget& stack);
void Unmap(DesktopWidget& widget);
// Move the original to a desktop frame, retaining any reference on the other bar.
WidgetBarPlacement DesktopPlacement(const std::vector<DesktopWidget>& widgets,
    const DesktopWidget& member, bool native);
size_t StorageOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view member, bool native);
size_t Owner(const std::vector<DesktopWidget>& widgets, std::wstring_view member);
// Stack children own their content choice. The shell owns the Dock lane and display scope.
const WidgetBarPlacement& Placement(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget);
const char* SettingsSurface(const std::vector<DesktopWidget>& widgets, const DesktopWidget& widget,
    std::string_view requested = {});
bool PositionLocked(const std::vector<DesktopWidget>& widgets, const DesktopWidget& frame);
size_t StorageMember(const std::vector<DesktopWidget>& widgets, const DesktopWidget& stack);
size_t Active(const std::vector<DesktopWidget>& widgets, size_t owner, const MemberDrag* presentation = nullptr);
// Return the actual desktop surface only for a currently displayed Lua instance.
size_t SurfaceOwner(const std::vector<DesktopWidget>& widgets, std::wstring_view instance,
    const MemberDrag* presentation = nullptr);
std::vector<std::wstring> Members(const DesktopWidget& widget);
bool MoveAdjacentMember(std::vector<DesktopWidget>& widgets, size_t owner,
    std::wstring_view member, std::wstring_view neighbor, bool down);
bool Supports(const DesktopWidget& widget, GridSpan span) noexcept;
// When dragging a member, source is still its owning stack.
bool CanCombine(const std::vector<DesktopWidget>& widgets, size_t source, size_t target,
    bool checkCachedSizes = true, const MemberDrag* memberDrag = nullptr, bool dockTarget = false);
// The target provides the placement and remains active in the resulting stack.
bool Combine(std::vector<DesktopWidget>& widgets, size_t source, size_t target,
    std::wstring newId, const MemberDrag* memberDrag = nullptr, std::wstring* resultingOwnerId = nullptr,
    bool dockTarget = false);
bool PlaceOnDock(std::vector<DesktopWidget>& widgets, size_t index, WidgetBarPlacement placement);
void Normalize(std::vector<DesktopWidget>& widgets);
// Dissolution inherits the wrapper's geometry; no member settings/storage are copied.
void Dissolve(std::vector<DesktopWidget>& widgets);

// A drag keeps membership intact until the host has a valid placement plan.
// Resolve identities again on every update/commit; indices can change on reload.
class MemberDrag
{
public:
    bool Begin(const std::vector<DesktopWidget>& widgets, size_t owner);
    bool Armed() const noexcept { return !memberId_.empty(); }
    void Reset() { ownerId_.clear(); memberId_.clear(); }
    size_t OwnerIndex(const std::vector<DesktopWidget>& widgets) const;
    size_t MemberIndex(const std::vector<DesktopWidget>& widgets) const;
    size_t PreviewMemberIndex(const std::vector<DesktopWidget>& widgets) const;
    bool Detach(std::vector<DesktopWidget>& widgets, GridCell landing) const;
    bool DetachToDock(std::vector<DesktopWidget>& widgets, WidgetBarPlacement placement) const;

private:
    void RemoveFromOwner(std::vector<DesktopWidget>& widgets, size_t owner) const;
    std::wstring ownerId_;
    std::wstring memberId_;
};

class WheelGesture
{
public:
    static constexpr std::uint64_t QuietMilliseconds = 300;
    // +1 is the next member, -1 the previous; a burst can produce one step.
    int Consume(std::wstring_view stack, int delta, std::uint64_t now,
        bool controlOwnsWheel = false);
    void StorageScrolled(std::wstring_view stack, std::uint64_t now);
    void Hold(std::wstring_view stack, std::uint64_t now);
private:
    struct Burst
    {
        std::wstring stack;
        std::uint64_t lastEvent;
        int remainder = 0;
        bool blocksPaging = false;
    };

    Burst& RecordEvent(std::wstring_view stack, std::uint64_t now);
    std::vector<Burst> bursts_;
};
}
