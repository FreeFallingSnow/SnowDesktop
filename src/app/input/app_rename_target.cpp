#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "widgets/single_cell_widget_rules.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/utils.h"

DesktopApp::RenameClickHit DesktopApp::HitTestRenameClick(POINT point) const
{
    if (renameController_.IsActive() || quickNavigation_->open || largeIconGesture_ ||
        !luaWidgetPanelRequest_.widgetId.empty() || HasActiveContextMenuSession() ||
        IsPointInUsageGuide(point))
        return {};

    const auto desktopHit = [&](const DesktopItem& item, RECT label,
                                const std::wstring& surface) -> RenameClickHit {
        if (!item.desktopIconClsid.empty() || item.layoutKey.empty()) return {};
        return {{RenameTargetKind::DesktopItem, item.layoutKey, surface},
            label, item.selected};
    };

    auto* popupGroup = IsPointOccludedByOpenPopup(point) ? GetGroupPopupView() : nullptr;
    if (IsPointOccludedByOpenPopup(point) && !popupGroup)
    {
        const auto* popupWidget = GetOpenPopupWidget();
        if (!popupWidget || !IsCollectionPopupInteractive()) return {};
        const RECT popup = GetCollectionPopupRect(*popupWidget);
        const RECT content = GetCollectionPopupContentRect(popup);
        if (!PtInRect(&content, point)) return {};
        const auto keys = dockFolderPopupOpen_ ? std::vector<std::wstring>{}
            : GetPopupItemKeys(*popupWidget);
        const size_t count = dockFolderPopupOpen_
            ? GetPopupItemCount(dockFolderPopupWidget_) : keys.size();
        for (size_t i = 0; i < count; ++i)
        {
            if (!HitTestCollectionPopupItem(popup, i, point)) continue;
            const RECT label = GetCollectionPopupItemTextRect(
                GetCollectionPopupItemRect(popup, i));
            if (dockFolderPopupOpen_)
            {
                const auto& entry = dockFolderPopupWidget_.folderEntries[GetPopupFolderEntryIndex(dockFolderPopupWidget_, i)];
                return {{RenameTargetKind::DockFolderEntry, entry.fullPath,
                    L"popup:" + dockFolderPopupSourceId_}, label, entry.selected};
            }
            const size_t index = FindItemIndexByKey(keys[i]);
            return index < items_.size() ? desktopHit(items_[index], label,
                L"popup:" + popupWidget->id) : RenameClickHit{};
        }
        return {};
    }
    // Dock icons have launch/switch semantics and no persistent name label.
    if (!popupGroup && GetDockContainerAtPoint(point)) return {};
    for (size_t n = widgets_.size(); n > 0; --n)
        if (!popupGroup && HitTestStandaloneWidget(n - 1, point) != WidgetHit::None)
            return {};

    // Use the same widget ordering, chrome and clipped slots as pointer-down.
    for (const auto& widget : widgets_)
    {
        if (popupGroup && popupGroup->GetWidgetData() != &widget) continue;
        if (desktopIconsHidden_ && !widget.keepWhenDesktopHidden) continue;
        for (const auto& container : containers_)
        {
            auto* wc = dynamic_cast<WidgetContainer*>(container.get());
            if (!wc || wc->GetWidgetData() != &widget) continue;
            const auto hit = wc->HitTestWidget(point);
            if (hit == WidgetHit::None) break;
            if (snowdesktop::single_cell_widget::IsIconMode(widget) && wc->IsSingleCellDesktopPoint(point))
            {
                if (hit == WidgetHit::ResizeHandle) return {};
                return {{RenameTargetKind::Widget, widget.id,
                    L"desktop:" + widget.gridCell.pageId},
                    GetItemTextRect(widget.bounds, true), widget.selected};
            }
            if (hit != WidgetHit::Content) return {};
            const RECT body = wc->GetBodyRect();
            if (!PtInRect(&body, point)) return {};
            for (const auto& slot : wc->GetSlots())
            {
                const RECT bounds = slot->GetBounds();
                Item* item = slot->GetItem();
                if (!item || !PtInRect(&bounds, point)) continue;
                const auto* list = dynamic_cast<const ScrollingItemWidget*>(wc);
                const RECT label = list && list->SingleColumn()
                    ? list->GetListItemTextRect(bounds) : GetItemTextRect(bounds, true);
                if (const auto* icon = dynamic_cast<const DesktopIcon*>(item))
                    return desktopHit(*icon->GetDesktopItem(), label, widget.id);
                if (const auto* icon = dynamic_cast<const FolderEntryIcon*>(item))
                {
                    const auto* group = dynamic_cast<const FileGroup*>(wc);
                    const auto* source = group ? group->GetSourceContainerForItem(icon) : nullptr;
                    const auto* owner = source ? source->GetWidgetData() : &widget;
                    return {{RenameTargetKind::FolderEntry,
                        icon->GetFolderEntry()->fullPath, owner->id},
                        label, item->IsSelected()};
                }
                return {};
            }
            return {};
        }
    }
    if (popupGroup) return {};
    if (const auto* icon = HitTestIcon(point))
    {
        // Large cards render effect-specific inner titles, not the ordinary
        // grid label. Do not treat part of their artwork as a filename.
        if (icon->GetDesktopItem()->largeIcon) return {};
        return desktopHit(*icon->GetDesktopItem(),
            GetItemTextRect(icon->GetBounds(), true), L"desktop");
    }
    return {};
}

bool DesktopApp::HasSingleRenameClickSelection() const
{
    size_t count = 0;
    const auto countRange = [&count](const auto& values) {
        for (const auto& value : values)
            if (value.selected) ++count;
    };
    countRange(items_);
    countRange(dockEntries_);
    countRange(dockUnpinnedRunningApps_);
    countRange(widgets_);
    for (const auto& widget : widgets_) countRange(widget.folderEntries);
    if (dockFolderPopupOpen_) countRange(dockFolderPopupWidget_.folderEntries);
    return count == 1;
}

namespace
{
bool RenameClickUnmodified(WPARAM modifiers)
{
    return (modifiers & (MK_CONTROL | MK_SHIFT | MK_RBUTTON | MK_MBUTTON)) == 0 &&
        ((snowdesktop::private_pointer::AsyncKeyState(VK_CONTROL) | snowdesktop::private_pointer::AsyncKeyState(VK_SHIFT) |
            snowdesktop::private_pointer::AsyncKeyState(VK_MENU) | snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON) |
            snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON)) & 0x8000) == 0;
}
}

void DesktopApp::BeginRenameClick(WPARAM modifiers, POINT point)
{
    KillTimer(hwnd_, kRenameClickTimerId);
    const auto hit = HitTestRenameClick(point);
    renameClickController_.Press(hit.target, hit.label, point,
        hit.selected && HasSingleRenameClickSelection(),
        RenameClickUnmodified(modifiers));
}

void DesktopApp::CompleteRenameClick(WPARAM modifiers, POINT point)
{
    if (!renameClickController_.Active()) return;
    renameClickController_.Move(point, GetSystemMetrics(SM_CXDRAG),
        GetSystemMetrics(SM_CYDRAG));
    const auto hit = HitTestRenameClick(point);
    const UINT delay = GetDoubleClickTime();
    if (!renameClickController_.Release(hit.target, hit.label, point,
            mouseDown_ && !marqueeActive_ && !dragSession_.IsActive() &&
            !dragDropController_.IsTransportActive() && hit.selected &&
            HasSingleRenameClickSelection() && RenameClickUnmodified(modifiers),
            GetTickCount64(), delay))
        return;
    renameClickPoint_ = point;
    renameClickForeground_ = snowdesktop::private_pointer::ForegroundWindow();
    if (!SetTimer(hwnd_, kRenameClickTimerId, delay, nullptr))
        CancelRenameClick();
}

void DesktopApp::CancelRenameClick()
{
    if (hwnd_) KillTimer(hwnd_, kRenameClickTimerId);
    renameClickController_.Cancel();
}

void DesktopApp::OnRenameClickTimer()
{
    const ULONGLONG now = GetTickCount64();
    KillTimer(hwnd_, kRenameClickTimerId);
    if (const UINT remaining = renameClickController_.RemainingDelay(now))
    {
        // An early/previously queued WM_TIMER must not add a full extra interval.
        if (!SetTimer(hwnd_, kRenameClickTimerId, remaining, nullptr))
            CancelRenameClick();
        return;
    }
    const auto hit = HitTestRenameClick(renameClickPoint_);
    const bool eligible = !mouseDown_ && widgetAction_ == WidgetAction::None &&
        !middleButtonWidgetMove_ && !dragSession_.IsActive() &&
        !dragDropController_.IsTransportActive() &&
        snowdesktop::private_pointer::ForegroundWindow() == renameClickForeground_ &&
        (snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000) == 0 &&
        RenameClickUnmodified(0) && hit.selected && HasSingleRenameClickSelection();
    if (!renameClickController_.TakeReady(hit.target, hit.label, eligible, now)) return;
    BeginRenameSelected();
}

bool DesktopApp::CanRenameWidget(
    const DesktopWidget& widget) const
{
    return widget.type != DesktopWidgetType::Guide &&
        (widget.type != DesktopWidgetType::LuaScript || widget.showTitle);
}

size_t DesktopApp::ResolveRenameVisibilityWidgetIndex(
    size_t widgetIndex) const
{
    if (widgetIndex >= widgets_.size())
        return RenameController::InvalidIndex;

    const DesktopWidget& widget = widgets_[widgetIndex];
    const auto& frameOwner = ResolveLuaWidgetFrameOwner(widget);
    if (&frameOwner != &widget)
        return FindWidgetIndexById(frameOwner.id);
    if (widget.type == DesktopWidgetType::Collection)
    {
        const size_t groupIndex =
            FindCollectionGroupIndexForChild(widget.id);
        if (groupIndex < widgets_.size())
            return groupIndex;
    }
    if (widget.type == DesktopWidgetType::FileCategories ||
        widget.type == DesktopWidgetType::FolderMapping)
    {
        const size_t groupIndex =
            FindFileGroupIndexForChild(widget.id);
        if (groupIndex < widgets_.size())
            return groupIndex;
    }
    return widgetIndex;
}

RECT DesktopApp::GetVisibleCollectionItemBounds(
    size_t itemIndex, size_t* visibilityWidgetIndex) const
{
    if (visibilityWidgetIndex)
        *visibilityWidgetIndex = RenameController::InvalidIndex;
    if (itemIndex >= items_.size()) return {};
    std::wstring key = ToUpperInvariant(items_[itemIndex].layoutKey);

    if (snowdesktop::popup_animation_rules::
            ShouldUsePopupItemBounds(
                popupWidgetIndex_ < widgets_.size(),
                IsCollectionPopupInteractive()))
    {
        const DesktopWidget& widget = widgets_[popupWidgetIndex_];
        std::vector<std::wstring> keys = GetPopupItemKeys(widget);
        RECT popup = GetCollectionPopupRect(widget);
        RECT content = GetCollectionPopupContentRect(popup);
        for (size_t i = 0; i < keys.size(); ++i)
        {
            if (ToUpperInvariant(keys[i]) != key) continue;
            RECT rect = GetCollectionPopupItemRect(popup, i);
            if (RectsIntersect(rect, content))
            {
                if (visibilityWidgetIndex)
                {
                    *visibilityWidgetIndex =
                        ResolveRenameVisibilityWidgetIndex(
                            popupWidgetIndex_);
                }
                return rect;
            }
        }
    }

    for (const auto& c : containers_)
    {
        auto* wc = dynamic_cast<WidgetContainer*>(c.get());
        if (!wc) continue;
        for (const auto& slot : wc->GetSlots())
        {
            auto* icon = dynamic_cast<DesktopIcon*>(slot->GetItem());
            if (icon && icon->GetDesktopItem() == &items_[itemIndex])
            {
                if (visibilityWidgetIndex)
                {
                    const DesktopWidget* widget =
                        wc->GetWidgetData();
                    *visibilityWidgetIndex = widget
                        ? ResolveRenameVisibilityWidgetIndex(
                            FindWidgetIndexById(widget->id))
                        : RenameController::InvalidIndex;
                }
                return slot->GetBounds();
            }
        }
    }
    return {};
}

bool DesktopApp::FindSingleSelectedFolderEntry(size_t& widgetIndex, size_t& memberIndex) const
{
    size_t foundWidget = static_cast<size_t>(-1);
    size_t foundMember = static_cast<size_t>(-1);
    int count = 0;
    for (size_t wi = 0; wi < widgets_.size(); ++wi)
    {
        const auto& widget = widgets_[wi];
        if (widget.type != DesktopWidgetType::FolderMapping) continue;
        for (size_t mi = 0; mi < widget.folderEntries.size(); ++mi)
        {
            if (!widget.folderEntries[mi].selected) continue;
            foundWidget = wi;
            foundMember = mi;
            ++count;
        }
    }
    if (count != 1) return false;
    widgetIndex = foundWidget;
    memberIndex = foundMember;
    return true;
}

RECT DesktopApp::GetFolderEntryRenameRect(size_t widgetIndex, size_t memberIndex) const
{
    if (widgetIndex >= widgets_.size() ||
        memberIndex >= widgets_[widgetIndex].folderEntries.size())
        return {};

    const size_t owner = ResolveRenameVisibilityWidgetIndex(widgetIndex);
    for (const auto& c : containers_)
    {
        auto* wc = dynamic_cast<WidgetContainer*>(c.get());
        if (!wc || owner >= widgets_.size() || wc->GetWidgetData() != &widgets_[owner])
            continue;
        for (const auto& slot : wc->GetSlots())
        {
            const auto* icon = dynamic_cast<const FolderEntryIcon*>(slot->GetItem());
            if (!icon || icon->GetFolderEntry() != &widgets_[widgetIndex].folderEntries[memberIndex])
                continue;
            const RECT bounds = slot->GetBounds();
            const auto* list = dynamic_cast<const ScrollingItemWidget*>(wc);
            return list && list->SingleColumn() ? list->GetListItemTextRect(bounds)
                : GetItemRenameRect(bounds, ResolveItemTitleLines(wc->GetWidgetData()));
        }
    }
    return {};
}

bool DesktopApp::IsRenamingItem(const DesktopItem* item) const
{
    return renameInputWindow_ && renameController_.IsDesktopItem() &&
        renameController_.Index() < items_.size() &&
        item == &items_[renameController_.Index()];
}

bool DesktopApp::IsRenamingItem(const FolderEntry* entry) const
{
    if (!renameInputWindow_ || !renameController_.IsFolderEntry()) return false;
    if (renameController_.IsSearchResult())
        return entry && _wcsicmp(entry->fullPath.c_str(), renameController_.Path().c_str()) == 0;
    const auto index = renameController_.Index();
    if (renameController_.IsDockFolderEntry())
        return dockFolderPopupOpen_ && index < dockFolderPopupWidget_.folderEntries.size() &&
            entry == &dockFolderPopupWidget_.folderEntries[index];
    const auto owner = renameController_.OwnerIndex();
    return owner < widgets_.size() && index < widgets_[owner].folderEntries.size() &&
        entry == &widgets_[owner].folderEntries[index];
}

/**
 * @brief 开始对文件夹条目进行重命名（创建弹出式编辑框）
 * @param widgetIndex 部件索引
 * @param memberIndex 条目索引
 */


/**
 * @brief 获取文件夹条目重命名编辑框的矩形位置
 * @param widgetIndex 部件索引
 * @param memberIndex 条目索引
 * @return 重命名编辑框的矩形
 */


/**
 * @brief 查找唯一选中的文件夹条目
 * @param widgetIndex [out] 部件索引
 * @param memberIndex [out] 条目在部件中的索引
 * @return 是否恰好有一个选中条目
 */
