#include "app/app.h"
#include "native_widget_layer.h"
#include "lua_stack_switch_menu.h"
#include "app/menus/background_menu_order.h"
#include "widgets/collection_renderer_binding.h"
#include "widgets/lua_logical_slot.h"
#include "widgets/lua_stack.h"
#include "widgets/widget_group_membership.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "dock/dock_stack_indicator.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/layout/grid_geometry.h"
#include "layout/grid_occupancy.h"
#include "layout/widget_displacement.h"
#include "core/widget.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace snowdesktop
{
namespace
{
using background_menu_order::kLuaStackSwitchFirst;
constexpr UINT kStackSwitchLast = 65534;
constexpr UINT kStackMoveFirst = 0x20000;
constexpr size_t kStackMenuRowSize = 3;
}

void LuaStackSwitchMenu::Append(HMENU menu, const std::vector<DesktopWidget>& widgets, size_t owner,
    const DesktopWidget* active)
{
    memberIds_.clear();
    if (owner >= widgets.size() || widgets[owner].type != DesktopWidgetType::LuaStack) return;
    std::vector<std::wstring> titles;
    std::unordered_map<std::wstring, size_t> titleCounts;
    for (const auto& id : widgets[owner].childWidgetIds)
    {
        if (memberIds_.size() > kStackSwitchLast - kLuaStackSwitchFirst) break;
        const auto member = std::ranges::find(widgets, id, &DesktopWidget::id);
        if (member == widgets.end()) continue;
        auto title = member->title.empty()
            ? (SupportsStorageRenderer(member->type)
                ? std::wstring(_LW(collection_renderer::StorageTypeTitleKey(member->type)))
                : WidgetEngine::GetWidgetDisplayName(member->packageId))
            : member->title;
        std::ranges::replace(title, L'\t', L' ');
        ++titleCounts[title];
        titles.push_back(std::move(title));
        memberIds_.push_back(id);
    }

    const HMENU submenu = memberIds_.size() > 1 ? CreatePopupMenu() : nullptr;
    bool complete = submenu != nullptr;
    for (size_t i = 0; complete && i < titles.size(); ++i)
    {
        auto& title = titles[i];
        if (title.empty() || titleCounts.at(title) > 1)
            title += L" (" + std::to_wstring(i + 1) + L")";
        for (size_t pos = title.find(L'&'); pos != std::wstring::npos; pos = title.find(L'&', pos + 2))
            title.insert(pos, 1, L'&');
        const bool checked = active && active->id == memberIds_[i];
        complete = AppendMenuW(submenu, MF_STRING | (checked ? MF_CHECKED : 0),
            kLuaStackSwitchFirst + static_cast<UINT>(i), title.c_str()) != FALSE;
    }
    std::wstring label = _LW("app.lua_stack.switch_to");
    MENUITEMINFOW entry{sizeof(entry)};
    entry.fMask = MIIM_ID | MIIM_STRING | MIIM_SUBMENU;
    entry.wID = kSubmenuCommand;
    entry.dwTypeData = label.data();
    entry.hSubMenu = submenu;
    if (complete && InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &entry)) return;
    if (submenu) DestroyMenu(submenu);
    memberIds_.clear();
}

void LuaStackSwitchMenu::Prepare(UINT command, std::vector<modern_menu::Item>& children) const
{
    if (command != kSubmenuCommand || children.empty() || children.front().inlinePrimary ||
        children.size() != memberIds_.size()) return;

    std::vector<modern_menu::Item> rows;
    rows.reserve(children.size() * kStackMenuRowSize);
    for (size_t i = 0; i < children.size(); ++i)
    {
        auto& member = children[i];
        member.inlineAction = true;
        member.inlinePrimary = true;
        member.inlineGroup = member.command;
        const UINT group = member.command;
        rows.push_back(std::move(member));

        modern_menu::Item up;
        up.command = kStackMoveFirst + static_cast<UINT>(i * 2);
        up.label = _LW("controlCenter.moveUp");
        up.enabled = i > 0;
        up.inlineAction = true;
        up.inlineGroup = group;
        up.compactInlineAction = true;
        up.measureInlineAction = true;
        up.fitInlineActionToContent = true;
        auto down = up;
        ++down.command;
        down.label = _LW("controlCenter.moveDown");
        down.enabled = i + 1 < children.size();
        rows.push_back(std::move(up));
        rows.push_back(std::move(down));
    }
    children = std::move(rows);
}

const std::wstring* LuaStackSwitchMenu::MemberForCommand(UINT command) const
{
    return command >= kLuaStackSwitchFirst && command - kLuaStackSwitchFirst < memberIds_.size()
        ? &memberIds_[command - kLuaStackSwitchFirst] : nullptr;
}

LuaStackSwitchMenu::MoveResult LuaStackSwitchMenu::Move(UINT command,
    std::vector<modern_menu::Item>& items, std::vector<DesktopWidget>& widgets, size_t owner) const
{
    if (command < kStackMoveFirst || command - kStackMoveFirst >= memberIds_.size() * 2)
        return MoveResult::Unhandled;
    const auto submenu = std::ranges::find(items, kSubmenuCommand, &modern_menu::Item::command);
    if (submenu == items.end()) return MoveResult::Stale;

    auto& rows = submenu->children;
    const auto action = std::ranges::find(rows, command, &modern_menu::Item::command);
    if (action == rows.end() || !action->enabled) return MoveResult::Stale;
    const size_t from = static_cast<size_t>(action - rows.begin()) / kStackMenuRowSize;
    const bool down = (command - kStackMoveFirst) % 2 != 0;
    const size_t count = rows.size() / kStackMenuRowSize;
    if (down ? from + 1 >= count : from == 0) return MoveResult::Stale;
    if (owner >= widgets.size()) return MoveResult::Stale;
    const auto& order = widgets[owner].childWidgetIds;
    if (order.size() != count) return MoveResult::Stale;
    for (size_t i = 0; i < count; ++i)
    {
        const auto* id = MemberForCommand(rows[i * kStackMenuRowSize].command);
        if (!id || *id != order[i]) return MoveResult::Stale;
    }
    const size_t to = down ? from + 1 : from - 1;
    const size_t fromItem = from * kStackMenuRowSize;
    const size_t toItem = to * kStackMenuRowSize;
    if (!lua_stack::MoveAdjacentMember(widgets, owner, order[from], order[to], down))
        return MoveResult::Stale;

    // Keep the submenu's backing vector and the row commands alive.
    std::swap_ranges(rows.begin() + fromItem, rows.begin() + fromItem + kStackMenuRowSize,
        rows.begin() + toItem);
    for (size_t i = 0; i < count; ++i)
    {
        auto* row = &rows[i * kStackMenuRowSize];
        row[1].enabled = i > 0;
        row[2].enabled = i + 1 < count;
    }
    return MoveResult::Moved;
}
}

const DesktopWidget* DesktopApp::ResolveLuaWidgetContent(const DesktopWidget* widget) const
{
    if (!widget) return nullptr;
    if (widget->HasCollectionRenderer())
    {
        const auto index = FindWidgetIndexById(widget->collectionRendererId);
        return index < widgets_.size() && widgets_[index].collectionRenderer ? &widgets_[index] : nullptr;
    }
    if (widget->type == DesktopWidgetType::LuaScript) return widget;
    const auto* active = ResolveDesktopStackMember(*widget);
    return active ? ResolveLuaWidgetContent(active) : nullptr;
}

DesktopWidget* DesktopApp::ResolveLuaWidgetContent(DesktopWidget* widget) const
{
    return const_cast<DesktopWidget*>(ResolveLuaWidgetContent(static_cast<const DesktopWidget*>(widget)));
}

const DesktopWidget& DesktopApp::ResolveLuaWidgetFrameOwner(const DesktopWidget& widget) const
{
    if (widget.type != DesktopWidgetType::LuaScript) return widget;
    if (widget.collectionRenderer)
    {
        const auto index = snowdesktop::collection_renderer::Owner(widgets_, widget.id);
        if (index < widgets_.size()) return widgets_[index];
    }
    const size_t owner = snowdesktop::lua_stack::Owner(widgets_, widget.id);
    return owner < widgets_.size() ? widgets_[owner] : widget;
}

const DesktopWidget* DesktopApp::ResolveDesktopStackMember(const DesktopWidget& stack) const
{
    if (stack.type != DesktopWidgetType::LuaStack) return nullptr;
    const size_t owner = FindWidgetIndexById(stack.id);
    const bool movingStack = widgetAction_ == WidgetAction::Move && mouseDownWidgetIndex_ == owner;
    if (revealDesktopStackStorage_ && !stack.barPlacement.OnBar() && !movingStack)
    {
        const size_t storage = snowdesktop::lua_stack::StorageMember(widgets_, stack);
        if (storage < widgets_.size())
        {
            const auto& member = widgets_[storage];
            if (SupportsStorageRenderer(member.type) || revealUnboundStackStorage_) return &member;
            const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), member.id);
            if (manifest && manifest->autoCreateOnDrop)
                return &member;
        }
    }
    const size_t active = snowdesktop::lua_stack::Active(widgets_, owner, &luaStackMemberDrag_);
    if (stack.barPlacement.Native() && !NativeStorageActive() && active < widgets_.size() &&
        SupportsStorageRenderer(widgets_[active].type))
    {
        for (const auto& id : stack.childWidgetIds)
        {
            const auto index = FindWidgetIndexById(id);
            if (index < widgets_.size() && widgets_[index].type == DesktopWidgetType::LuaScript) return &widgets_[index];
        }
        return nullptr;
    }
    return active < widgets_.size() ? &widgets_[active] : nullptr;
}

bool DesktopApp::IsPresentedStackStorage(const DesktopWidget& widget) const
{
    return SupportsStorageRenderer(widget.type) && !IsRectEmpty(&widget.bounds) &&
        snowdesktop::lua_stack::Owner(widgets_, widget.id) < widgets_.size();
}

void DesktopApp::RefreshDesktopStackStorageProjection()
{
    using namespace snowdesktop::lua_stack;
    for (auto& stack : widgets_)
    {
        if (stack.type != DesktopWidgetType::LuaStack || stack.barPlacement.OnBar() || stack.barPlacement.Native()) continue;
        const size_t storage = StorageMember(widgets_, stack);
        if (storage >= widgets_.size()) continue;
        auto& member = widgets_[storage];
        if (!SupportsStorageRenderer(member.type) || member.IsProjectedStorage()) continue;
        const bool showing = ResolveDesktopStackMember(stack) == &member;
        const RECT next = showing ? stack.bounds : RECT{};
        const bool geometryChanged = !EqualRect(&member.bounds, &next) || member.cellScale != stack.cellScale;
        member.bounds = next;
        member.cellScale = stack.cellScale;
        member.gridSpan = stack.gridSpan;
        if (!geometryChanged) continue;
        for (const auto& container : containers_)
            if (auto* view = dynamic_cast<WidgetContainer*>(container.get()); view && view->GetWidgetData() == &member)
            {
                view->InvalidateSlots();
                break;
            }
    }
}

void DesktopApp::SetDesktopStackStorageDrag(bool reveal, bool componentDrag)
{
    // Standalone hover-only targets and collapsed cards also respond to a
    // drag, including drags that do not change the active stack member.
    if (!customDesktopVisible_ && nativeWidgets_) nativeWidgets_->RefreshInteraction();
    const bool showUnbound = reveal && componentDrag;
    if (revealDesktopStackStorage_ == reveal && revealUnboundStackStorage_ == showUnbound) return;
    if (dragSession_.IsActive()) dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
    revealDesktopStackStorage_ = reveal;
    revealUnboundStackStorage_ = showUnbound;
    if (!reveal)
    {
        const auto* popup = GetOpenPopupWidget();
        if (!popupAnchoredToDock_ && dockFolderPopupOpen_)
        {
            if (const auto* component = GetFolderPreviewComponent()) popup = component;
            else if (const auto mapping = FindWidgetIndexById(dockFolderPopupMappingWidgetId_); mapping < widgets_.size())
                popup = &widgets_[mapping];
        }
        const auto owner = popup ? snowdesktop::lua_stack::Owner(widgets_, popup->id) : widgets_.size();
        if (owner < widgets_.size() && widgets_[owner].activeCategoryId != popup->id && !popupAnchoredToDock_)
        {
            if (GetInlineFolderPreviewData(*popup)) SuspendInlineFolderPreview();
            else CloseCollectionPopup(false, false);
        }
    }
    if (NativeStorageActive())
    {
        if (std::ranges::any_of(widgets_, [this](const auto& stack) {
            return stack.barPlacement.Native() && stack.type == DesktopWidgetType::LuaStack &&
                snowdesktop::lua_stack::StorageMember(widgets_, stack) < widgets_.size();
        })) RefreshNativeWidgets();
        return;
    }
    RefreshDesktopStackStorageProjection();
    for (const auto& stack : widgets_)
    {
        if (stack.type != DesktopWidgetType::LuaStack || stack.barPlacement.OnBar() || IsRectEmpty(&stack.bounds))
            continue;
        const size_t storage = snowdesktop::lua_stack::StorageMember(widgets_, stack);
        if (storage >= widgets_.size() || stack.activeCategoryId == widgets_[storage].id) continue;
        RECT dirty = GetStandaloneWidgetFrameRect(stack);
        if (!IsRectEmpty(&dirty))
        {
            InflateRect(&dirty, 3, 3);
            InvalidateRect(hwnd_, &dirty, FALSE);
        }
    }
}

bool DesktopApp::ResolveStackMemberGridLimits(const DesktopWidget& member, DesktopWidget& limits) const
{
    if (member.type != DesktopWidgetType::LuaScript && !SupportsStorageRenderer(member.type)) return false;
    const auto* lua = ResolveLuaWidgetContent(&member);
    limits.type = member.type;
    ConfigureWidgetGridLimits(limits);
    if (!lua) return member.type != DesktopWidgetType::LuaScript;
    // Pointer hit testing visits the same stack repeatedly. Loaded instances
    // already own the manifest for their current VM, including after a reload.
    const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), lua->id);
    std::optional<LuaWidgetManifest> unloaded;
    if (!manifest)
    {
        unloaded.emplace(WidgetEngine::GetWidgetManifest(lua->packageId));
        manifest = &*unloaded;
    }
    if (!manifest->hasManifest) return false;
    limits.minGridSpan.columns = std::max(limits.minGridSpan.columns, manifest->minColumns);
    limits.minGridSpan.rows = std::max(limits.minGridSpan.rows, manifest->minRows);
    limits.maxGridSpan = {manifest->maxColumns, manifest->maxRows};
    return true;
}

bool DesktopApp::IsLuaDesktopSurface(const DesktopWidget& widget) const
{
    return widget.HasCollectionRenderer() || snowdesktop::lua_stack::IsSurface(widget.type);
}

bool DesktopApp::CanStackLuaWidgets(size_t source, size_t target,
    const snowdesktop::lua_stack::MemberDrag* memberDrag) const
{
    if (!snowdesktop::lua_stack::CanCombine(widgets_, source, target, false, memberDrag)) return false;
    if (SupportsStorageRenderer(widgets_[source].type) && IsDockExclusiveWidgetId(widgets_[source].id)) return false;
    const auto& destination = widgets_[target];
    const GridPage* page = FindGridPage(gridPages_, destination.gridCell.pageId);
    if (!destination.barPlacement.Native() && !destination.IsProjectedStorage() &&
        (!page || !snowdesktop::grid_occupancy::Fits(*page, destination.gridCell, destination.gridSpan))) return false;
    const auto supportsDestination = [&](const std::wstring& id) {
        const size_t child = FindWidgetIndexById(id);
        if (child >= widgets_.size()) return false;
        DesktopWidget limits;
        return ResolveStackMemberGridLimits(widgets_[child], limits) &&
            snowdesktop::lua_stack::Supports(limits, destination.ViewSpan());
    };
    const auto incoming = memberDrag
        ? std::vector<std::wstring>{widgets_[memberDrag->MemberIndex(widgets_)].id}
        : snowdesktop::lua_stack::ReturningMembers(widgets_, widgets_[source]);
    const auto existing = snowdesktop::lua_stack::Members(destination);
    return std::ranges::all_of(incoming, supportsDestination) &&
        std::ranges::all_of(existing, supportsDestination);
}

bool DesktopApp::CommitLuaWidgetStack(size_t source, size_t target,
    const snowdesktop::lua_stack::MemberDrag* memberDrag)
{
    if (!CanStackLuaWidgets(source, target, memberDrag)) return false;
    HideLuaStackIndicator();
    auto proposed = widgets_;
    for (size_t i = 0; i < proposed.size(); ++i)
    {
        if (proposed[i].type == DesktopWidgetType::LuaStack) continue;
        DesktopWidget limits;
        if (!ResolveStackMemberGridLimits(widgets_[i], limits)) continue;
        proposed[i].minGridSpan = limits.minGridSpan;
        proposed[i].maxGridSpan = limits.maxGridSpan;
    }
    if (!snowdesktop::lua_stack::Combine(proposed, source, target, MakeNewWidgetId(), memberDrag)) return false;
    // Keep the retired model alive through page mapping and container rebuild.
    widgets_.swap(proposed);
    for (auto& widget : widgets_)
        if (widget.type == DesktopWidgetType::LuaStack) ConfigureWidgetGridLimits(widget);
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

bool DesktopApp::WantsLuaStackMemberDrag() const
{
    using snowdesktop::private_pointer::AsyncKeyState;
    return !rightButtonItemDrag_ && (AsyncKeyState(VK_CONTROL) & 0x8000) != 0 &&
        (AsyncKeyState(VK_SHIFT) & 0x8000) == 0 && (AsyncKeyState(VK_MENU) & 0x8000) == 0;
}

bool DesktopApp::SelectLuaStackMember(std::wstring stackId, std::wstring memberId)
{
    const size_t index = FindWidgetIndexById(stackId);
    if (index >= widgets_.size() || widgets_[index].type != DesktopWidgetType::LuaStack ||
        (luaWidgetPanelRequest_.modal && !luaWidgetPanelRequest_.widgetId.empty()) ||
        widgetAction_ != WidgetAction::None || dragSession_.HasContext()) return false;
    auto& stack = widgets_[index];
    if (std::find(stack.childWidgetIds.begin(), stack.childWidgetIds.end(), memberId) == stack.childWidgetIds.end()) return false;
    if (stack.barPlacement.Native() && !NativeStorageActive())
    {
        const auto target = FindWidgetIndexById(memberId);
        if (target < widgets_.size() && SupportsStorageRenderer(widgets_[target].type)) return false;
    }
    if (stack.activeCategoryId == memberId) return true;
    const auto originalPosition = stack.barPlacement.position;
    const bool dock = snowdesktop::IsDockWidgetPosition(originalPosition);
    if (dock)
    {
        const auto target = FindWidgetIndexById(memberId);
        if (!widgetEngine_ || target >= widgets_.size()) return false;
        const auto package = widgets_[target].packageId;
        if (widgetEngine_->EnsureWidgetLoaded(memberId, package))
        {
            const auto presentation = widgetEngine_->GetBarPresentation(memberId);
            if (!presentation || !presentation->dock) return false;
        }
        else if (!snowdesktop::widget_runtime::ShowsHostPlaceholder(
                     widgetEngine_->GetWidgetHostState(memberId, package).kind))
        {
            return false;
        }
    }
    const auto rebound = FindWidgetIndexById(stackId);
    if (rebound >= widgets_.size() || widgets_[rebound].type != DesktopWidgetType::LuaStack ||
        widgets_[rebound].barPlacement.position != originalPosition) return false;
    const auto* old = ResolveLuaWidgetContent(&widgets_[rebound]);
    const std::wstring oldId = old ? old->id : L"";
    const auto* previousMember = ResolveDesktopStackMember(widgets_[rebound]);
    if (previousMember && SupportsStorageRenderer(previousMember->type))
    {
        const auto previousId = previousMember->id;
        const auto popupBelongsToPrevious = [&] {
            if (const auto* host = GetFolderPreviewComponent()) return host->id == previousId;
            if (dockFolderPopupOpen_) return dockFolderPopupMappingWidgetId_ == previousId;
            const auto* popup = GetOpenPopupWidget();
            return popup && popup->id == previousId;
        };
        if (GetInlineFolderPreviewData(*previousMember)) SuspendInlineFolderPreview();
        else if (popupBelongsToPrevious())
        {
            CloseCollectionPopup(false);
            if (popupBelongsToPrevious() && dockFolderPopupContainer_ && dockFolderPopupContainer_->IsSearchFocused())
                dockFolderPopupContainer_->SetSearchFocused(false);
        }
        const auto previous = FindWidgetIndexById(previousId);
        if (previous < widgets_.size())
        {
            if (keyboardNavWidgetIndex_ == previous)
            {
                keyboardNavInsideWidget_ = false;
                keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
            }
            for (const auto& container : containers_)
                if (auto* view = dynamic_cast<ScrollingItemWidget*>(container.get());
                    view && view->GetWidgetData() == &widgets_[previous] && view->IsSearchFocused())
                {
                    view->SetSearchFocused(false);
                    break;
                }
        }
    }
    if (luaInlineEdit_ && luaInlineEditWidgetId_ == oldId)
        CommitLuaInlineTextEdit(false);
    if (widgetEngine_)
    {
        widgetEngine_->BlurHostInput(false);
        UpdateHostInputImePosition();
        widgetEngine_->CancelInteractionPointerPress("desktop");
    }
    if (!oldId.empty() && luaWidgetPanelRequest_.widgetId == oldId)
        CloseLuaWidgetPanel(oldId, "host");
    // Close callbacks may rebuild the model: reacquire both stable identities.
    const size_t current = FindWidgetIndexById(stackId);
    const size_t incoming = FindWidgetIndexById(memberId);
    if (current >= widgets_.size() || incoming >= widgets_.size() ||
        widgets_[current].type != DesktopWidgetType::LuaStack ||
        widgets_[current].barPlacement.position != originalPosition ||
        (dock && widgets_[incoming].type != DesktopWidgetType::LuaScript) ||
        std::find(widgets_[current].childWidgetIds.begin(), widgets_[current].childWidgetIds.end(), memberId) ==
            widgets_[current].childWidgetIds.end()) return false;
    if (widgets_[current].barPlacement.Native())
    {
        widgets_[current].activeCategoryId = memberId;
        RefreshNativeWidgets();
        if (luaStackIndicator_.stackId == stackId) InvalidateFloatingPopupWindow();
        RequestLayoutSave();
        return true;
    }
    if (dock)
    {
        widgets_[current].activeCategoryId = memberId;
        if (widgetEngine_)
        {
            // Hand off a shared subscription before retiring its previous view.
            const bool dockVisible = !gameMode_.dockMasked && !BarWidgetMonitors(true).empty();
            if (dockVisible) widgetEngine_->SetWidgetBarVisible(memberId, true);
            // An inactive Dock member can still have a live status bar slot.
            const auto previous = FindWidgetIndexById(oldId);
            if (!dockVisible || gameMode_.active ||
                (previous < widgets_.size() && widgets_[previous].barPlacement.OnStatus()))
                SyncBarWidgetRuntime();
            else if (!oldId.empty() && oldId != memberId)
                widgetEngine_->SetWidgetBarVisible(oldId, false);
        }
        RequestLayoutSave();
        QueueBarWidgetRefresh(memberId, true);
        return true;
    }
    const bool removesLogicalSlots = !oldId.empty() &&
        std::ranges::any_of(containers_, [&](const auto& container) {
            const auto* slot = dynamic_cast<const LuaLogicalSlotContainer*>(container.get());
            return slot && slot->WidgetId() == oldId;
        });
    const bool addsLogicalSlots = widgetEngine_ &&
        !WidgetEngine::GetWidgetManifest(widgets_[incoming].packageId).logicalSlots.empty();
    widgets_[current].activeCategoryId = memberId;
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    RefreshDesktopStackStorageProjection();
    // The stack wrapper already resolves its active member when it draws.
    // Only a logical-slot change needs a rebuilt tree and a Dock rebind.
    const bool rebuild = removesLogicalSlots || addsLogicalSlots;
    if (rebuild)
        RebuildContainersAndItems();
    else
        InvalidateDragStaticScene(false);
    RequestLayoutSave();
    // The desktop paint updates member visibility before drawing the new
    // body. Hiding here would commit the old member's marquee removal alone.
    if (rebuild)
        InvalidateRect(hwnd_, nullptr, FALSE);
    else
    {
        RECT dirty = GetStandaloneWidgetFrameRect(widgets_[current]);
        if (!IsRectEmpty(&dirty))
        {
            InflateRect(&dirty, 3, 3);
            InvalidateRect(hwnd_, &dirty, FALSE);
        }
    }
    if (luaStackIndicator_.stackId == stackId && floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_))
        InvalidateRect(floatingPopupHwnd_, nullptr, FALSE);
    return true;
}

bool DesktopApp::ScrollLuaWidgetStack(const std::wstring& stackId, int delta)
{
    return StepLuaWidgetStack(stackId, luaStackWheel_.Consume(stackId, delta, GetTickCount64()));
}

bool DesktopApp::StepLuaWidgetStack(const std::wstring& stackId, int step)
{
    const std::wstring stableId(stackId);
    const size_t index = FindWidgetIndexById(stableId);
    if (index >= widgets_.size() || widgets_[index].type != DesktopWidgetType::LuaStack) return false;
    if (!step) return true;
    auto members = widgets_[index].childWidgetIds;
    if (widgets_[index].barPlacement.Native() && !NativeStorageActive())
        std::erase_if(members, [&](const auto& id) {
            const auto child = FindWidgetIndexById(id);
            return child >= widgets_.size() || SupportsStorageRenderer(widgets_[child].type);
        });
    if (members.empty()) return true;
    const auto* shown = ResolveDesktopStackMember(widgets_[index]);
    const auto active = std::find(members.begin(), members.end(), shown ? shown->id : widgets_[index].activeCategoryId);
    const auto count = static_cast<std::int64_t>(members.size());
    const auto position = active == members.end() ? 0 : static_cast<std::int64_t>(active - members.begin());
    const size_t next = static_cast<size_t>(((position + step) % count + count) % count);
    const bool dock = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
    if (!SelectLuaStackMember(stableId, members[next])) return false;
    if (!dock) UpdateLuaStackIndicator(lastMousePoint_, stableId);
    else if (luaStackIndicator_.stackId == stableId && luaStackIndicator_.dockAnchor)
    {
        UpdateLuaStackIndicator(lastMousePoint_, stableId, luaStackIndicator_.dockAnchor);
        InvalidateFloatingPopupWindow();
    }
    return true;
}

bool DesktopApp::ReleaseLuaStackMember(const std::wstring& stackId, std::wstring_view expectedMemberId)
{
    const size_t index = FindWidgetIndexById(stackId);
    if (index >= widgets_.size() || widgets_[index].type != DesktopWidgetType::LuaStack) return false;
    snowdesktop::lua_stack::MemberDrag release;
    if (!release.Begin(widgets_, index)) return false;
    const size_t member = release.MemberIndex(widgets_);
    if (member >= widgets_.size() || widgets_[member].id != expectedMemberId) return false;
    const bool dock = snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position);
    if (widgets_[index].barPlacement.Native())
    {
        POINT point{};
        GetCursorPos(&point);
        return MoveWidgetToNativeDesktop(stackId, point, &release, true);
    }
    if (dock && widgets_[member].barPlacement.DockReference())
    {
        const auto id = widgets_[member].id;
        return RemoveBarWidgetPlacement(id, {}, {}, true);
    }
    const GridSpan span = dock ? widgets_[member].gridSpan : widgets_[index].gridSpan;
    const GridCell preferred = widgets_[index].gridCell;
    std::unordered_set<std::wstring> occupied;
    for (const auto& widget : widgets_)
        if (!IsGroupedWidget(widget) && !widget.barPlacement.ReplacesDesktop())
            snowdesktop::grid_occupancy::MarkWidget(occupied, widget);
    for (const auto& item : items_)
        if (!item.name.empty() && !IsItemInAnyWidget(item)) MarkGridArea(occupied, item.gridCell, item.gridSpan);
    GridCell landing;
    const int start = SlotFromCell(gridPages_, preferred);
    if (!TryFindFreeCell(span, occupied, landing, preferred.pageId, start) &&
        !TryFindFreeCell(span, occupied, landing, L"", 0) &&
        !FindDockReturnCell(occupied, preferred.pageId, start, span, landing)) return false;
    HideLuaStackIndicator();
    auto proposed = widgets_;
    if (!release.Detach(proposed, std::move(landing))) return false;
    // Layout reads retained containers before rebuilding them. Keep their
    // model storage alive even if this release dissolves the stack wrapper.
    widgets_.swap(proposed);
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    if (dock) RefreshBarWidgetPresentation();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

bool DesktopApp::CommitLuaStackMemberDrag(GridCell targetCell, const snowdesktop::lua_stack::MemberDrag* barMember)
{
    const auto& drag = barMember ? *barMember : luaStackMemberDrag_;
    const size_t owner = drag.OwnerIndex(widgets_);
    const size_t member = drag.MemberIndex(widgets_);
    if (owner >= widgets_.size() || member >= widgets_.size()) return false;
    const bool dock = snowdesktop::IsDockWidgetPosition(widgets_[owner].barPlacement.position);
    const GridSpan span = widgets_[dock ? member : owner].gridSpan;
    if (!barMember && (span.columns != widgetPreviewSpan_.columns || span.rows != widgetPreviewSpan_.rows)) return false;
    const auto* page = FindGridPage(gridPages_, targetCell.pageId);
    if (!page || !snowdesktop::grid_occupancy::Fits(*page, targetCell, span)) return false;
    const std::wstring memberId = widgets_[member].id;
    auto proposed = widgets_;
    if (!drag.Detach(proposed, targetCell)) return false;
    const auto moving = std::find_if(proposed.begin(), proposed.end(), [&](const auto& widget) {
        return widget.id == memberId;
    });
    if (moving == proposed.end()) return false;
    const size_t movingIndex = static_cast<size_t>(moving - proposed.begin());
    // Detaching preserves the stack size even when a package update now needs
    // a placeholder. The general placement clamp must not silently resize it.
    const auto minimum = moving->minGridSpan, maximum = moving->maxGridSpan;
    moving->minGridSpan = moving->maxGridSpan = span;
    const auto order = BuildMonitorRenderOrder();
    snowdesktop::widget_displacement::Services services;
    services.grouped = [&proposed](const DesktopWidget& widget) {
        // A dissolved stack's remaining member reserves the former stack footprint.
        return widget.barPlacement.ReplacesDesktop() || snowdesktop::widget_groups::HasOwner(proposed, widget);
    };
    services.owned = [this](const auto& item) { return IsItemInAnyWidget(item); };
    services.generatePageId = [this] { return GeneratePageId(); };
    services.committed = [] {};
    if (!snowdesktop::widget_displacement::Place(
            {proposed, items_, gridPages_, order, savedPageIds_, savedPageColumns_, savedPageRows_},
            movingIndex, targetCell, span, false, services)) return false;
    proposed[movingIndex].minGridSpan = minimum;
    proposed[movingIndex].maxGridSpan = maximum;
    // Existing containers still point into the old model while LayoutItems
    // saves their presentation state. Keep it alive in proposed until rebuild.
    widgets_.swap(proposed);
    HideLuaStackIndicator();
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    if (dock) RefreshBarWidgetPresentation();
    return true;
}

bool DesktopApp::IsLuaStackIndicatorVisible() const
{
    if (luaStackIndicator_.stackId.empty() || IsRectEmpty(&luaStackIndicator_.bounds) ||
        HasActiveContextMenuSession() || barWidgetPointer_.dragging ||
        widgetAction_ != WidgetAction::None || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() ||
        (IsLuaPanelHostedByFloatingWindow() && luaWidgetPanelRequest_.modal)) return false;
    const size_t index = FindWidgetIndexById(luaStackIndicator_.stackId);
    if (index >= widgets_.size() || widgets_[index].type != DesktopWidgetType::LuaStack ||
        widgets_[index].childWidgetIds.size() < 2 || IsLuaStackIndicatorOccluded(luaStackIndicator_.bounds))
        return false;
    if (const auto& anchor = luaStackIndicator_.dockAnchor)
        return snowdesktop::IsDockWidgetPosition(widgets_[index].barPlacement.position) &&
            IsWindowVisible(anchor->owner);
    if (widgets_[index].barPlacement.Native())
        return !customDesktopVisible_ && nativeWidgets_ &&
            IsWindowVisible(nativeWidgets_->WindowFor(widgets_[index].id));
    return customDesktopVisible_ && !desktopPassthroughActive_ &&
        (!desktopIconsHidden_ || widgets_[index].keepWhenDesktopHidden) && !IsRectEmpty(&widgets_[index].bounds);
}

bool DesktopApp::IsPointOnLuaDockStackIndicator(POINT point, HMONITOR monitor) const
{
    const auto& anchor = luaStackIndicator_.dockAnchor;
    return anchor && PtInRect(&luaStackIndicator_.bounds, point) && IsLuaStackIndicatorVisible() &&
        (!monitor || MonitorFromWindow(anchor->owner, MONITOR_DEFAULTTONULL) == monitor);
}

RECT DesktopApp::DockStackIndicatorBounds(std::wstring_view stackId, HMONITOR monitor) const
{
    const auto& indicator = luaStackIndicator_;
    if (stackId.empty() || indicator.stackId != stackId || !indicator.dockAnchor ||
        !IsLuaStackIndicatorVisible()) return {};
    RECT screen = indicator.bounds;
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screen), 2);
    return MonitorFromRect(&screen, MONITOR_DEFAULTTONULL) == monitor ? indicator.bounds : RECT{};
}

void DesktopApp::AvoidDockStackTooltip(std::wstring_view stackId, RECT screenTooltip)
{
    auto& indicator = luaStackIndicator_;
    if (stackId.empty() || indicator.stackId != stackId || !indicator.dockAnchor ||
        !indicator.pressedMember.empty() || IsRectEmpty(&screenTooltip)) return;
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&screenTooltip), 2);
    // Work-area clamping can push an unusually large tooltip back over the dots.
    RECT overlap{};
    if (IsRectEmpty(&indicator.dockTooltip) && !IntersectRect(&overlap, &indicator.bounds, &screenTooltip)) return;
    if (EqualRect(&indicator.dockTooltip, &screenTooltip) || !IsLuaStackIndicatorVisible()) return;
    indicator.dockTooltip = screenTooltip;
    UpdateLuaStackIndicator(lastMousePoint_, stackId, indicator.dockAnchor);
}

bool DesktopApp::IsLuaStackIndicatorOccluded(const RECT& bounds) const
{
    RECT overlap{};
    const RECT collection = GetFloatingCollectionPopupRegion();
    if (IntersectRect(&overlap, &bounds, &collection)) return true;
    if (!IsLuaPanelHostedByFloatingWindow()) return false;
    const RECT panel = GetLuaWidgetPanelRect();
    return IntersectRect(&overlap, &bounds, &panel) != FALSE;
}

void DesktopApp::InvalidateLuaStackHoverVisibility(const std::wstring& stackId)
{
    if (!hwnd_ || stackId.empty()) return;
    const size_t index = FindWidgetIndexById(stackId);
    if (index >= widgets_.size() || !widgets_[index].ViewHoverOnly()) return;
    if (!customDesktopVisible_ && nativeWidgets_)
    {
        nativeWidgets_->RefreshInteraction();
        return;
    }
    const RECT frame = GetStandaloneWidgetFrameRect(widgets_[index]);
    if (!IsRectEmpty(&frame)) InvalidateRect(hwnd_, &frame, FALSE);
}

void DesktopApp::HideLuaStackIndicator()
{
    const bool shown = !IsRectEmpty(&luaStackIndicator_.bounds);
    // The leave timer can close the indicator after the final pointer sample.
    // Its hover-only owner still needs a desktop paint to start fading out.
    if (shown) InvalidateLuaStackHoverVisibility(luaStackIndicator_.stackId);
    const bool pressed = !luaStackIndicator_.pressedMember.empty();
    uiAnimationScheduler_.Cancel(luaStackIndicator_.pageFeedbackTimer);
    luaStackIndicator_ = {};
    if (pressed && snowdesktop::private_pointer::Capture() == floatingPopupHwnd_)
        snowdesktop::private_pointer::ReleasePointerCapture();
    if (shown) UpdateFloatingPopupWindowBounds();
}

void DesktopApp::UpdateLuaStackIndicator(POINT point, std::wstring_view changedStack,
    std::optional<LuaWidgetBarPopupAnchor> dockAnchor)
{
    if (widgetAction_ != WidgetAction::None || dragSession_.HasContext() ||
        dragDropController_.IsTransportActive() || barWidgetPointer_.dragging ||
        HasActiveContextMenuSession() ||
        (IsLuaPanelHostedByFloatingWindow() && luaWidgetPanelRequest_.modal))
    {
        HideLuaStackIndicator();
        return;
    }
    if (!luaStackIndicator_.pressedMember.empty())
    {
        if (!IsLuaStackIndicatorVisible()) HideLuaStackIndicator();
        return;
    }
    if (changedStack.empty() && !snowdesktop::touch_input::CanHover() &&
        !snowdesktop::private_pointer::Active())
    {
        // A touch page change owns its feedback window. A passive update
        // cannot replace it with a stack under the resting mouse cursor.
        if (!luaStackIndicator_.stackId.empty() &&
            (!luaStackIndicator_.pageFeedbackTimer || !IsLuaStackIndicatorVisible()))
            HideLuaStackIndicator();
        return;
    }
    // The indicator and its bridge own hover before components underneath.
    const bool indicatorHover = IsLuaStackIndicatorVisible() &&
        (PtInRect(&luaStackIndicator_.bounds, point) || PtInRect(&luaStackIndicator_.bridge, point));
    if (changedStack.empty() && luaStackIndicator_.dockAnchor &&
        (indicatorHover || (PtInRect(&luaStackIndicator_.dockAnchor->bounds, point) && IsLuaStackIndicatorVisible())))
    {
        luaStackIndicator_.hideAfter = 0;
        return;
    }
    const RECT pointer{point.x, point.y, point.x + 1, point.y + 1};
    size_t target = static_cast<size_t>(-1);
    if (!changedStack.empty())
        target = FindWidgetIndexById(std::wstring(changedStack));
    else if (!customDesktopVisible_ && nativeWidgets_ && !handlingFloatingDockInput_ &&
        !IsPointOccludedByOpenPopup(point) && !IsLuaStackIndicatorOccluded(pointer))
    {
        if (indicatorHover) target = FindWidgetIndexById(luaStackIndicator_.stackId);
        else
        {
            const auto window = nativeWidgets_->WindowAt({point.x + virtualLeft_, point.y + virtualTop_});
            if (window)
                for (size_t i = 0; i < widgets_.size(); ++i)
                    if (widgets_[i].barPlacement.Native() && widgets_[i].type == DesktopWidgetType::LuaStack &&
                        nativeWidgets_->WindowFor(widgets_[i].id) == window) { target = i; break; }
        }
    }
    else if (customDesktopVisible_ && !desktopPassthroughActive_ && !handlingFloatingDockInput_ &&
        !IsPointOccludedByOpenPopup(point) && !IsLuaStackIndicatorOccluded(pointer))
        target = indicatorHover ? FindWidgetIndexById(luaStackIndicator_.stackId)
            : HitTestStandaloneWidgetIndex(point);
    if (!dockAnchor && !indicatorHover && !IsPointOccludedByOpenPopup(point))
    {
        if (target < widgets_.size() && IsPresentedStackStorage(widgets_[target]))
            target = snowdesktop::lua_stack::Owner(widgets_, widgets_[target].id);
        else if (target >= widgets_.size() && changedStack.empty() && customDesktopVisible_ &&
            !desktopPassthroughActive_ && !handlingFloatingDockInput_ && !IsLuaStackIndicatorOccluded(pointer))
        {
            for (size_t i = widgets_.size(); i-- > 0;)
            {
                const auto& member = widgets_[i];
                if (!IsPresentedStackStorage(member)) continue;
                const auto owner = snowdesktop::lua_stack::Owner(widgets_, member.id);
                if (desktopIconsHidden_ && !widgets_[owner].keepWhenDesktopHidden) continue;
                const RECT frame = GetStandaloneWidgetFrameRect(member);
                if (PtInRect(&frame, point)) { target = owner; break; }
            }
        }
    }
    if (target >= widgets_.size() || widgets_[target].type != DesktopWidgetType::LuaStack)
    {
        if (luaStackIndicator_.pageFeedbackTimer && IsLuaStackIndicatorVisible()) return;
        if (!luaStackIndicator_.stackId.empty())
        {
            const ULONGLONG now = GetTickCount64();
            if (!luaStackIndicator_.hideAfter) luaStackIndicator_.hideAfter = now + 80;
            else if (now >= luaStackIndicator_.hideAfter) HideLuaStackIndicator();
        }
        return;
    }
    const auto& stack = widgets_[target];
    const auto& ids = stack.childWidgetIds;
    if (ids.size() < 2) { HideLuaStackIndicator(); return; }
    const HWND oldSource = luaStackIndicator_.dockAnchor ? luaStackIndicator_.dockAnchor->owner : nullptr;
    const bool newTarget = luaStackIndicator_.stackId != stack.id ||
        oldSource != (dockAnchor ? dockAnchor->owner : nullptr);
    const RECT oldBounds = luaStackIndicator_.bounds;
    const RECT frame = dockAnchor ? dockAnchor->bounds : GetStandaloneWidgetFrameRect(stack);
    RECT screenFrame = frame;
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screenFrame), 2);
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromRect(&screenFrame, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    RECT work = dockAnchor ? monitor.rcMonitor : monitor.rcWork;
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&work), 2);
    const auto* page = dockAnchor ? GridPageFromPoint(
        {work.left + (work.right - work.left) / 2, work.top + (work.bottom - work.top) / 2}) : nullptr;
    const float scale = dockAnchor
        ? (page ? GetGridPageCuScale(*page) : GetDpiForWindow(dockAnchor->owner) / 96.f)
        : GetWidgetCellScale(stack);
    const auto cu = [&](float value) { return std::max(1, ScaleWidgetCu(value, scale)); };
    const int pitch = cu(16), padding = cu(8), width = cu(24), gap = cu(6);
    const bool horizontal = dockAnchor && snowdesktop::DockStackIndicatorRunsHorizontally(dockAnchor->edge);
    const LONG available = horizontal ? work.right - work.left : work.bottom - work.top;
    const size_t visible = std::min(ids.size(), static_cast<size_t>(std::max<LONG>(1, (available - padding * 2) / pitch)));
    const int length = static_cast<int>(visible) * pitch + padding * 2;
    RECT bounds{}, bridge{};
    if (dockAnchor)
    {
        const auto geometry = snowdesktop::PlaceDockStackIndicator(frame, work, dockAnchor->edge,
            length, width, gap, newTarget ? RECT{} : luaStackIndicator_.dockTooltip);
        bounds = geometry.bounds;
        bridge = geometry.bridge;
    }
    else
    {
        const int top = std::clamp<int>((frame.top + frame.bottom - length) / 2,
            work.top, std::max<int>(work.top, work.bottom - length));
        const LONG right = frame.right + gap;
        const LONG left = frame.left - gap - width;
        const bool preferRight = right + width <= work.right;
        const auto boundsAt = [&](LONG x) {
            x = std::clamp(x, work.left, std::max<LONG>(work.left, work.right - width));
            return RECT{x, top, x + width, top + length};
        };
        bounds = boundsAt(preferRight ? right : left);
        if (IsLuaStackIndicatorOccluded(bounds))
        {
            bounds = boundsAt(preferRight ? left : right);
        }
        bridge = {std::min(frame.right, bounds.right), std::max(frame.top, bounds.top),
            std::max(frame.left, bounds.left), std::min(frame.bottom, bounds.bottom)};
    }
    if (IsRectEmpty(&bounds) || IsLuaStackIndicatorOccluded(bounds))
    {
        HideLuaStackIndicator();
        return;
    }
    if (newTarget)
    {
        InvalidateLuaStackHoverVisibility(luaStackIndicator_.stackId);
        uiAnimationScheduler_.Cancel(luaStackIndicator_.pageFeedbackTimer);
        luaStackIndicator_ = {};
    }
    luaStackIndicator_.stackId = stack.id;
    luaStackIndicator_.hideAfter = 0;
    luaStackIndicator_.bounds = bounds;
    luaStackIndicator_.bridge = bridge;
    luaStackIndicator_.dockAnchor = dockAnchor;
    const auto active = std::find(ids.begin(), ids.end(), stack.activeCategoryId);
    const size_t activeIndex = active == ids.end() ? 0 : static_cast<size_t>(active - ids.begin());
    const size_t first = std::min(activeIndex > visible / 2 ? activeIndex - visible / 2 : 0, ids.size() - visible);
    const bool rowsChanged = first != luaStackIndicator_.first || visible != luaStackIndicator_.visibleCount ||
        pitch != luaStackIndicator_.pitch || padding != luaStackIndicator_.padding || scale != luaStackIndicator_.scale;
    luaStackIndicator_.pitch = pitch;
    luaStackIndicator_.padding = padding;
    luaStackIndicator_.scale = scale;
    luaStackIndicator_.visibleCount = visible;
    luaStackIndicator_.first = first;
    if (!changedStack.empty() && !dockAnchor)
    {
        uiAnimationScheduler_.Cancel(luaStackIndicator_.pageFeedbackTimer);
        luaStackIndicator_.pageFeedbackTimer = uiAnimationScheduler_.ScheduleOnce(
            1500, [this](snowdesktop::UiScheduleToken timer) {
                if (luaStackIndicator_.pageFeedbackTimer != timer) return;
                luaStackIndicator_.pageFeedbackTimer = {};
                const auto index = FindWidgetIndexById(luaStackIndicator_.stackId);
                if ((snowdesktop::touch_input::CanHover() || snowdesktop::private_pointer::Active()) &&
                    index < widgets_.size())
                {
                    const RECT currentFrame = GetStandaloneWidgetFrameRect(widgets_[index]);
                    if (PtInRect(&currentFrame, lastMousePoint_) ||
                        PtInRect(&luaStackIndicator_.bounds, lastMousePoint_) ||
                        PtInRect(&luaStackIndicator_.bridge, lastMousePoint_))
                    {
                        UpdateLuaStackIndicator(lastMousePoint_);
                        return;
                    }
                }
                HideLuaStackIndicator();
            });
    }
    if (newTarget) InvalidateLuaStackHoverVisibility(stack.id);
    if (newTarget || !EqualRect(&oldBounds, &luaStackIndicator_.bounds)) UpdateFloatingPopupWindowBounds(true);
    else if (rowsChanged && floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_))
        InvalidateRect(floatingPopupHwnd_, nullptr, FALSE);
}

bool DesktopApp::HandleLuaStackIndicatorPointer(POINT point, bool pressed)
{
    if (!IsLuaStackIndicatorVisible() || !PtInRect(&luaStackIndicator_.bounds, point))
    {
        if (!pressed) luaStackIndicator_.pressedMember.clear();
        return false;
    }
    // This popup consumes the press before the desktop's ordinary input route.
    if (pressed && widgetEngine_ && widgetEngine_->DismissExpandedSelects() &&
        (!IsLuaStackIndicatorVisible() || !PtInRect(&luaStackIndicator_.bounds, point)))
        return true;
    const size_t index = FindWidgetIndexById(luaStackIndicator_.stackId);
    const bool horizontal = luaStackIndicator_.dockAnchor &&
        snowdesktop::DockStackIndicatorRunsHorizontally(luaStackIndicator_.dockAnchor->edge);
    const int along = horizontal ? point.x - luaStackIndicator_.bounds.left : point.y - luaStackIndicator_.bounds.top;
    const int row = (along - luaStackIndicator_.padding) / luaStackIndicator_.pitch;
    const size_t member = luaStackIndicator_.first + static_cast<size_t>(std::max(0, row));
    if (along < luaStackIndicator_.padding || row < 0 ||
        static_cast<size_t>(row) >= luaStackIndicator_.visibleCount || member >= widgets_[index].childWidgetIds.size())
    {
        if (!pressed)
        {
            luaStackIndicator_.pressedMember.clear();
            snowdesktop::private_pointer::ReleasePointerCapture();
        }
        return true;
    }
    const std::wstring id = widgets_[index].childWidgetIds[member];
    if (pressed)
    {
        luaStackIndicator_.pressedMember = id;
        snowdesktop::private_pointer::SetPointerCapture(floatingPopupHwnd_);
    }
    else
    {
        const bool activate = luaStackIndicator_.pressedMember == id;
        luaStackIndicator_.pressedMember.clear();
        snowdesktop::private_pointer::ReleasePointerCapture();
        luaStackWheel_.Hold(luaStackIndicator_.stackId, GetTickCount64());
        const auto stackId = luaStackIndicator_.stackId;
        const auto dockAnchor = luaStackIndicator_.dockAnchor;
        const bool touch = !snowdesktop::private_pointer::Active() && snowdesktop::touch_input::IsCurrentTouchInput();
        if (activate && SelectLuaStackMember(stackId, id))
        {
            if (touch && !dockAnchor && customDesktopVisible_) SelectWidgetInteractionOwner(stackId);
            UpdateLuaStackIndicator(point, stackId, dockAnchor);
            if (dockAnchor) InvalidateFloatingPopupWindow();
        }
        else UpdateLuaStackIndicator(point);
    }
    return true;
}

void DesktopApp::DrawLuaStackIndicator(ID2D1DeviceContext* context)
{
    if (!context || !IsLuaStackIndicatorVisible()) return;
    const size_t index = FindWidgetIndexById(luaStackIndicator_.stackId);
    const auto& stack = widgets_[index];
    const float scale = luaStackIndicator_.scale;
    auto appearance = CurrentPersonalization();
    appearance.widgetEdgeHighlightEnabled = false;
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const auto systemColor = [](int index) {
        const COLORREF color = GetSysColor(index);
        return D2D1::ColorF(GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f);
    };
    const float corner = static_cast<float>(ScaleWidgetCu(12.0f, scale));
    if (highContrast)
        DrawD2DRoundedRectangle(context, luaStackIndicator_.bounds, corner,
            systemColor(COLOR_WINDOW), systemColor(COLOR_WINDOWTEXT), std::max(1.0f, scale));
    else
        DrawWidgetPanelBackground(context, luaStackIndicator_.bounds, corner,
            D2D1::ColorF(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha),
            D2D1::ColorF(appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB, appearance.widgetBorderAlpha),
            false, scale, &appearance, false, 0, scale);
    ComPtr<ID2D1SolidColorBrush> brush;
    const bool light = IsLightContentTheme();
    const D2D1_COLOR_F foreground = highContrast ? systemColor(COLOR_WINDOWTEXT) :
        (light ? D2D1::ColorF(0, 0, 0, 0.8f) : D2D1::ColorF(1, 1, 1, 0.9f));
    if (FAILED(context->CreateSolidColorBrush(foreground, &brush))) return;
    const float radius = static_cast<float>(ScaleWidgetCu(3.0f, scale));
    const bool horizontal = luaStackIndicator_.dockAnchor &&
        snowdesktop::DockStackIndicatorRunsHorizontally(luaStackIndicator_.dockAnchor->edge);
    const auto& bounds = luaStackIndicator_.bounds;
    for (size_t row = 0; row < luaStackIndicator_.visibleCount &&
        luaStackIndicator_.first + row < stack.childWidgetIds.size(); ++row)
    {
        const float along = static_cast<float>(luaStackIndicator_.padding) +
            (static_cast<float>(row) + 0.5f) * luaStackIndicator_.pitch;
        const auto center = horizontal
            ? D2D1::Point2F(static_cast<float>(bounds.left) + along, (bounds.top + bounds.bottom) * 0.5f)
            : D2D1::Point2F((bounds.left + bounds.right) * 0.5f, static_cast<float>(bounds.top) + along);
        const auto dot = D2D1::Ellipse(center, radius, radius);
        if (stack.childWidgetIds[luaStackIndicator_.first + row] == stack.activeCategoryId)
        { brush->SetOpacity(1.0f); context->FillEllipse(dot, brush.Get()); }
        else
        { brush->SetOpacity(highContrast ? 1.0f : 0.55f); context->DrawEllipse(dot, brush.Get(), std::max(1.0f, scale)); }
    }
}
