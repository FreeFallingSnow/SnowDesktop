#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "ui/input/touch_input.h"
#include "app/app.h"
#include "native_widget_layer.h"
#include "lua_stack_switch_menu.h"
#include "widgets/collection_renderer_binding.h"
#include "common/l10n.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "common/utils.h"
#include "settings/settings_window.h"
#include "widgets/single_cell_widget_rules.h"
#include "app/menus/sort_menu.h"
#include "app/menus/background_menu_order.h"
#include "platform/demo_collection_rules.h"
#include "layout/collection_popup_layout.h"
#include "widget/runtime/widget_item_layout.h"
#include "layout/list_detail_rules.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/modern_menu_input.h"
#include "ui/menu/right_click_contract.h"
#include "widget/packages/widget_removal.h"
#include "widgets/collection_group_rules.h"
#include "widgets/lua_stack.h"
#include "widgets/file_category_auto_collect_rules.h"
#include "widgets/storage_title_bar_layout.h"
#include "settings/control_native_widget_settings.h"
#include "shell/shell_new_menu.h"

#include <commctrl.h>
#include <functional>

// Widget editor, group-tab and generic widget context menus.

namespace
{
constexpr UINT kReleaseCollectionRenderer = 43789;
constexpr UINT kLuaStackRelease = 43788;
constexpr UINT kDockChooseIcon = 43770;
constexpr UINT kDockRestoreIcon = 43771;
constexpr UINT kRestoreMappedTabName = 43772;
constexpr wchar_t kRestoreDefaultNameIcon[] = L"\uF19A"; // Arrow undo, Fluent regular.
constexpr UINT kDockBeautifyIcon = 43786, kDockInheritIcon = 43787;
bool ShowWidgetRemovalConfirmation(HWND owner, POINT anchor,
    const std::wstring& widgetTitle)
{
    const auto content = _LFW("app.widget.removal.content", widgetTitle);
    const TASKDIALOG_BUTTON buttons[] = {
        { IDYES, _LW("app.settings.delete") },
        { IDCANCEL, _LW("app.settings.cancel") },
    };
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    dialog.pszWindowTitle = L"SnowDesktop";
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.pszMainInstruction = _LW("app.widget.removal.title");
    dialog.pszContent = content.c_str();
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDCANCEL;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&anchor);
    dialog.pfCallback = +[](HWND window, UINT notification,
        WPARAM, LPARAM, LONG_PTR data) -> HRESULT {
        if (notification != TDN_CREATED) return S_OK;
        const auto point = *reinterpret_cast<const POINT*>(data);
        RECT rect{};
        MONITORINFO monitor{ sizeof(monitor) };
        UINT flags = SWP_NOSIZE | SWP_SHOWWINDOW;
        int x = 0;
        int y = 0;
        if (GetWindowRect(window, &rect) && GetMonitorInfoW(
                MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor))
        {
            const auto position = snowdesktop::widget_runtime::
                CenterConsentDialogInWorkArea(monitor.rcWork.left,
                    monitor.rcWork.top, monitor.rcWork.right,
                    monitor.rcWork.bottom, rect.right - rect.left,
                    rect.bottom - rect.top);
            x = position.x;
            y = position.y;
        }
        else flags |= SWP_NOMOVE;
        SetWindowPos(window, HWND_TOPMOST, x, y, 0, 0, flags);
        snowdesktop::private_pointer::SetInputForeground(window);
        return S_OK;
    };
    int selected = IDCANCEL;
    return SUCCEEDED(snowdesktop::operation_feedback::ShowTaskDialog(&dialog, &selected, nullptr, nullptr)) &&
        selected == IDYES;
}
}

bool DesktopApp::RemoveLuaStackMember(const std::wstring& stackId, POINT screenPoint,
    std::wstring_view expectedMemberId)
{
    const size_t owner = FindWidgetIndexById(stackId);
    if (owner >= widgets_.size() || widgets_[owner].type != DesktopWidgetType::LuaStack) return false;
    const size_t index = snowdesktop::lua_stack::Active(widgets_, owner);
    if (index >= widgets_.size() || (!expectedMemberId.empty() && widgets_[index].id != expectedMemberId))
        return false;
    const std::wstring id = widgets_[index].id;
    if (SupportsStorageRenderer(widgets_[index].type))
    {
        DeleteWidgetFromContextMenu(id, widgets_[index].packageId, widgets_[index].type, screenPoint);
        return FindWidgetIndexById(id) >= widgets_.size();
    }
    const bool confirmation = !widgetEngine_ || widgetEngine_->RequiresRemovalConfirmation(id, widgets_[index].packageId);
    const auto approved = snowdesktop::widget_runtime::ConfirmWidgetRemoval(widgets_, index, confirmation,
        [&](const std::wstring& title) { return ShowWidgetRemovalConfirmation(hwnd_, screenPoint, title); });
    if (!approved) return false;
    const size_t currentOwner = FindWidgetIndexById(stackId);
    if (currentOwner >= widgets_.size() || snowdesktop::lua_stack::Active(widgets_, currentOwner) != *approved)
        return false;
    HideLuaStackIndicator();
    if (luaWidgetPanelRequest_.widgetId == id) CloseLuaWidgetPanel(id, "host");
    // Closing a surface can invoke Lua and rebuild model vectors.
    const size_t reboundOwner = FindWidgetIndexById(stackId);
    const size_t reboundMember = FindWidgetIndexById(id);
    if (reboundOwner >= widgets_.size() || reboundMember >= widgets_.size() ||
        snowdesktop::lua_stack::Active(widgets_, reboundOwner) != reboundMember) return false;
    const bool dock = snowdesktop::IsDockWidgetPosition(widgets_[reboundOwner].barPlacement.position);
    auto proposed = widgets_;
    std::erase(proposed[reboundOwner].childWidgetIds, id);
    proposed.erase(proposed.begin() + static_cast<std::ptrdiff_t>(reboundMember));
    snowdesktop::lua_stack::Normalize(proposed);
    snowdesktop::lua_stack::Dissolve(proposed);
    widgets_.swap(proposed);
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    LayoutItems();
    RemoveDesktopWidgetComposition(id);
    if (widgetEngine_) widgetEngine_->DeleteWidgetInstance(id);
    RequestLayoutSave();
    if (dock) RefreshBarWidgetPresentation();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void DesktopApp::ShowWidgetEditorHost(size_t widgetIndex)
{
    if (!settingsWindow_ || widgetIndex >= widgets_.size()) return;
    const auto* widget = ResolveLuaWidgetContent(&widgets_[widgetIndex]);
    if (!widget) return;
    ShowSettingsWindow(snowdesktop::SettingsRoute::ForWidget(widget->id));
}

/**
 * @brief 显示窗口小部件的右键上下文菜单
 * @param screenPoint 屏幕坐标点
 * @param widgetIndex 小部件索引
 */
void DesktopApp::ShowCollectionGroupTabContextMenu(
    POINT screenPoint, size_t groupIndex,
    const std::wstring& collectionId)
{
    if (groupIndex >= widgets_.size() ||
        widgets_[groupIndex].type !=
            DesktopWidgetType::CollectionGroup)
        return;
    const size_t childIndex =
        FindWidgetIndexById(collectionId);
    if (childIndex >= widgets_.size() ||
        widgets_[childIndex].type !=
            DesktopWidgetType::Collection ||
        std::find(
            widgets_[groupIndex].childWidgetIds.begin(),
            widgets_[groupIndex].childWidgetIds.end(),
            collectionId) ==
            widgets_[groupIndex].childWidgetIds.end())
        return;

    PrepareMenuIconsForPoint(screenPoint);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto clipboardTarget = CaptureWidgetPasteDestination(widgets_[childIndex]);
    if (clipboardTarget) AppendClipboardMenuActions(menu);
    AppendMenuW(
        menu, MF_STRING,
        kContextWidgetRename,
        _LW("app.menu.rename"));
    SetMenuItemIcon(
        menu, kContextWidgetRename, L"\U000F0A39",
        MenuIconFont::FluentRegular);
    RestoreInteractionInputFocus();
    const UINT command = ShowModernMenu(menu, screenPoint, hwnd_);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    if (clipboardTarget && HandleClipboardMenuCommand(command, *clipboardTarget)) return;
    if (command == kContextWidgetRename)
    {
        ClearSelection();
        widgets_[childIndex].selected = true;
        keyboardNavInsideWidget_ = true;
        keyboardNavWidgetIndex_ = groupIndex;
        auto it = std::find(
            widgets_[groupIndex].childWidgetIds.begin(),
            widgets_[groupIndex].childWidgetIds.end(),
            collectionId);
        keyboardNavMemberIndex_ =
            it == widgets_[groupIndex].childWidgetIds.end()
                ? 0
                : static_cast<int>(
                    std::distance(
                        widgets_[groupIndex].childWidgetIds.begin(),
                        it));
        keyboardNavCollectionGroupTabs_ = true;
        BeginRenameSelected();
    }
    else
    {
        RestoreInteractionInputFocus();
    }
}

void DesktopApp::ShowFileGroupSourceTabContextMenu(
    POINT screenPoint, size_t groupIndex,
    const std::wstring& childId)
{
    if (groupIndex >= widgets_.size() ||
        widgets_[groupIndex].type !=
            DesktopWidgetType::FileGroup)
        return;
    const size_t childIndex =
        FindWidgetIndexById(childId);
    if (childIndex >= widgets_.size() ||
        (widgets_[childIndex].type !=
             DesktopWidgetType::FileCategories &&
         widgets_[childIndex].type !=
             DesktopWidgetType::FolderMapping) ||
        std::find(
            widgets_[groupIndex].childWidgetIds.begin(),
            widgets_[groupIndex].childWidgetIds.end(),
            childId) ==
            widgets_[groupIndex].childWidgetIds.end())
        return;

    const auto groupId = widgets_[groupIndex].id;
    const auto targetId = childId;
    PrepareMenuIconsForPoint(screenPoint);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto clipboardTarget = CaptureWidgetPasteDestination(widgets_[childIndex]);
    if (clipboardTarget) AppendClipboardMenuActions(menu);
    AppendMenuW(menu, MF_STRING,
        kContextWidgetRename,
        _LW("app.menu.rename"));
    SetMenuItemIcon(
        menu, kContextWidgetRename, L"\U000F0A39",
        MenuIconFont::FluentRegular);
    if (widgets_[childIndex].type == DesktopWidgetType::FolderMapping)
    {
        const auto state = widgets_[childIndex].customTitle.empty() ? MF_GRAYED : MF_ENABLED;
        AppendMenuW(menu, MF_STRING | state, kRestoreMappedTabName, _LW("app.library.restoreDefaultName"));
        SetMenuItemIcon(menu, kRestoreMappedTabName, kRestoreDefaultNameIcon, MenuIconFont::FluentRegular);
    }
    RestoreInteractionInputFocus();
    const UINT command = ShowModernMenu(menu, screenPoint, hwnd_);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    if (clipboardTarget && HandleClipboardMenuCommand(command, *clipboardTarget)) return;
    const auto currentGroup = FindWidgetIndexById(groupId);
    const auto currentChild = FindWidgetIndexById(targetId);
    if (currentGroup >= widgets_.size() || currentChild >= widgets_.size()) return;
    auto& group = widgets_[currentGroup];
    if (std::ranges::find(group.childWidgetIds, targetId) == group.childWidgetIds.end()) return;
    if (command == kRestoreMappedTabName)
    {
        if (widgets_[currentChild].type != DesktopWidgetType::FolderMapping) return;
        try
        {
            const auto state = CaptureNativeWidgetSettings(targetId);
            const auto reset = snowdesktop::control_settings::ParseNativeWidgetSettingsPatch(state,
                snowdesktop::control::Object({{"title", snowdesktop::control::String("")}}));
            if (!ApplyNativeWidgetSettings(state, reset)) MessageBeep(MB_ICONWARNING);
        }
        catch (const snowdesktop::control::Error&) { MessageBeep(MB_ICONWARNING); }
        return;
    }
    if (command == kContextWidgetRename)
    {
        ClearSelection();
        widgets_[currentChild].selected = true;
        keyboardNavInsideWidget_ = true;
        keyboardNavWidgetIndex_ = currentGroup;
        const auto it = std::find(
            group.childWidgetIds.begin(), group.childWidgetIds.end(), targetId);
        keyboardNavMemberIndex_ =
            it == group.childWidgetIds.end()
                ? 0
                : static_cast<int>(std::distance(group.childWidgetIds.begin(), it));
        keyboardNavCollectionGroupTabs_ = true;
        BeginRenameSelected();
    }
    else
    {
        RestoreInteractionInputFocus();
    }
}

void DesktopApp::BeginLibraryTabRename(const std::wstring& address, const std::wstring& path,
    const std::wstring& label, RECT anchor, const std::wstring& ownerId)
{
    if (IsRectEmpty(&anchor)) return;
    if (renameController_.IsActive()) CommitRename(false);
    const auto* previewHost = ownerId == dockFolderPopupWidget_.id ? GetFolderPreviewComponent() : nullptr;
    renameController_.BeginLibraryTab(address, path);
    if (!BeginAdjacentRename(label, anchor, -1, RenameAnchorSide::Below, previewHost ? previewHost->id : ownerId))
        renameController_.Reset();
}

void DesktopApp::ShowLibraryTabContextMenu(POINT screenPoint, RECT anchor, std::wstring address,
    std::wstring path, std::wstring label, std::wstring ownerId)
{
    enum : UINT { Rename = 1, RestoreName };
    const auto key = snowdesktop::shell_refresh::FolderKey(path);
    const bool hasName = !folderPreviewViews_.LibraryTabName(address, key).empty();

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    PrepareMenuIconsForPoint(screenPoint);
    AppendMenuW(menu, MF_STRING, Rename, _LW("app.menu.rename"));
    SetMenuItemIcon(menu, Rename, L"\U000F0A39", MenuIconFont::FluentRegular);
    AppendMenuW(menu, MF_STRING | (hasName ? MF_ENABLED : MF_GRAYED), RestoreName, _LW("app.library.restoreDefaultName"));
    SetMenuItemIcon(menu, RestoreName, kRestoreDefaultNameIcon, MenuIconFont::FluentRegular);
    RestoreInteractionInputFocus();
    const UINT command = TrackFolderPreviewPathMenu(menu, screenPoint, false);
    RestoreDesktopWindowLayer();
    if (command == Rename)
        BeginLibraryTabRename(address, path, label, anchor, ownerId);
    else if (command == RestoreName)
        SetLibraryTabName(address, path, {});
}

void DesktopApp::ShowLuaLogicalSlotItemContextMenu(
    POINT screenPoint, const std::wstring& widgetId,
    const std::string& slotId, const std::string& itemId,
    bool collection, size_t itemIndex, size_t itemCount,
    bool canRemove)
{
    if (!widgetEngine_) return;
    PrepareMenuIconsForPoint(screenPoint);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    if (collection)
    {
        AppendMenuW(menu,
            MF_STRING | (itemIndex == 0 ? MF_GRAYED : 0),
            kContextLuaLogicalSlotMovePrevious,
            _LW("app.interact.logical_slot_move_previous"));
        AppendMenuW(menu,
            MF_STRING |
                (itemIndex + 1 >= itemCount ? MF_GRAYED : 0),
            kContextLuaLogicalSlotMoveNext,
            _LW("app.interact.logical_slot_move_next"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        SetMenuItemIcon(menu, kContextLuaLogicalSlotMovePrevious,
            L"\uE74A", MenuIconFont::FluentRegular);
        SetMenuItemIcon(menu, kContextLuaLogicalSlotMoveNext,
            L"\uE74B", MenuIconFont::FluentRegular);
    }
    AppendMenuW(menu, MF_STRING | (canRemove ? 0 : MF_GRAYED),
        kContextLuaLogicalSlotRemove,
        _LW("app.interact.logical_slot_remove"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING,
        kContextWidgetOpenComponentPanel,
        _LW("app.interact.open_component_panel"));
    SetMenuItemIcon(menu, kContextLuaLogicalSlotRemove,
        L"\uF34C", MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextWidgetOpenComponentPanel,
        snowdesktop::menu_fluent_glyphs::kChevronRight,
        MenuIconFont::FluentRegular);

    RestoreInteractionInputFocus();
    const UINT command = ShowModernMenu(menu, screenPoint, hwnd_);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    if (command == kContextWidgetOpenComponentPanel)
    {
        const size_t widgetIndex = FindWidgetIndexById(widgetId);
        if (widgetIndex < widgets_.size())
        {
            ShowWidgetContextMenu(screenPoint, widgetIndex,
                std::nullopt, std::nullopt, "desktop", true);
        }
        else
        {
            RestoreInteractionInputFocus();
        }
        return;
    }

    snowdesktop::widget_runtime::LogicalSlotChange change;
    std::string error;
    bool handled = false;
    bool succeeded = true;
    if (command == kContextLuaLogicalSlotMovePrevious && itemIndex > 0)
    {
        handled = true;
        succeeded = widgetEngine_->RuntimeMoveHostLogicalSlotItem(
            widgetId, slotId, itemId, itemIndex - 1, change, error);
    }
    else if (command == kContextLuaLogicalSlotMoveNext &&
        itemIndex + 1 < itemCount)
    {
        handled = true;
        succeeded = widgetEngine_->RuntimeMoveHostLogicalSlotItem(
            widgetId, slotId, itemId, itemIndex + 1, change, error);
    }
    else if (command == kContextLuaLogicalSlotRemove && canRemove)
    {
        handled = true;
        succeeded = widgetEngine_->RuntimeRemoveHostLogicalSlotItem(
            widgetId, slotId, itemId, change, error);
    }
    if (handled && !succeeded)
    {
        widgetEngine_->RuntimeRecordError(widgetId,
            "logical slot host menu: " + error);
        MessageBeep(MB_ICONWARNING);
    }
    if (handled) InvalidateRect(hwnd_, nullptr, FALSE);
    RestoreInteractionInputFocus();
}

void DesktopApp::SetLuaWidgetMenuItemIcon(HMENU menu, UINT_PTR command,
    const std::wstring& widgetId, const LuaWidgetMenuItem& item)
{
    if (!item.imageResourceName.empty())
    {
        if (widgetEngine_)
            if (const auto* image = widgetEngine_->RuntimeFindPackageImageSource(widgetId, item.imageResourceName))
                SetMenuItemImage(menu, command, *image);
        return;
    }
    if (item.icon.empty()) return;
    const auto glyph = Utf8ToWide(item.icon);
    const bool fluent = _stricmp(item.iconFont.c_str(), "fluent") == 0 ||
        _stricmp(item.iconFont.c_str(), "fluent-regular") == 0;
    SetMenuItemIcon(menu, command, glyph.c_str(),
        fluent ? MenuIconFont::FluentRegular : MenuIconFont::FontAwesomeSolid);
}

void DesktopApp::AppendWidgetContextMenuQuickAction(HMENU menu, UINT command,
    const wchar_t* label, const wchar_t* glyph)
{
    if (!AppendMenuW(menu, MF_STRING, command, label)) return;
    SetMenuItemIcon(menu, command, glyph, MenuIconFont::FluentRegular);
    SetMenuItemQuickAction(menu, command);
}

bool DesktopApp::AppendLuaWidgetContextMenuItems(HMENU menu, const std::wstring& widgetId,
    const std::vector<LuaWidgetMenuItem>& items, std::vector<LuaWidgetMenuItem>& actions)
{
    UINT submenuCommand = kContextLuaWidgetMenuLast;
    const auto append = [&](auto&& self, HMENU target,
                            const std::vector<LuaWidgetMenuItem>& rows) -> bool {
        for (const auto& row : rows)
        {
            if (row.separator)
            {
                if (!AppendMenuW(target, MF_SEPARATOR, 0, nullptr)) return false;
                continue;
            }
            auto label = Utf8ToWide(row.label);
            if (!row.children.empty())
            {
                const UINT command = submenuCommand--;
                HMENU submenu = CreatePopupMenu();
                if (!submenu) return false;
                MENUITEMINFOW info{sizeof(info)};
                info.fMask = MIIM_ID | MIIM_STATE | MIIM_STRING | MIIM_SUBMENU;
                info.wID = command;
                info.fState = (row.enabled ? MFS_ENABLED : MFS_DISABLED) |
                    (row.checked ? MFS_CHECKED : MFS_UNCHECKED);
                info.dwTypeData = label.data();
                info.hSubMenu = submenu;
                if (!InsertMenuItemW(target, GetMenuItemCount(target), TRUE, &info))
                {
                    DestroyMenu(submenu);
                    return false;
                }
                SetLuaWidgetMenuItemIcon(target, command, widgetId, row);
                if (!self(self, submenu, row.children)) return false;
                continue;
            }
            const UINT command = kContextLuaWidgetMenuFirst + static_cast<UINT>(actions.size());
            const UINT appendFlags = MF_STRING | (row.enabled ? 0 : MF_GRAYED) |
                (row.checked ? MF_CHECKED : 0);
            if (!AppendMenuW(target, appendFlags, command, label.c_str())) return false;
            SetLuaWidgetMenuItemIcon(target, command, widgetId, row);
            actions.push_back(row);
        }
        return true;
    };
    // The Lua parser caps the entire tree at 64 entries. Leaves count up
    // and parents count down within the 200 reserved command IDs.
    return append(append, menu, items);
}

bool DesktopApp::RefreshLuaWidgetContextMenuItems(const std::wstring& widgetId,
    const std::vector<LuaWidgetMenuItem>& previous, const std::vector<LuaWidgetMenuItem>& updated,
    std::vector<LuaWidgetMenuItem>& actions, std::vector<std::unique_ptr<MenuIconEntry>>& refreshIcons,
    std::vector<snowdesktop::modern_menu::Item>& visibleItems)
{
    const auto sameStructure = [](auto&& self, const auto& before,
                                  const auto& after) -> bool {
        if (before.size() != after.size()) return false;
        for (size_t i = 0; i < before.size(); ++i)
        {
            if (before[i].separator != after[i].separator ||
                before[i].actionId != after[i].actionId ||
                !self(self, before[i].children, after[i].children))
                return false;
        }
        return true;
    };
    if (!sameStructure(sameStructure, previous, updated))
        return false;

    std::vector<LuaWidgetMenuItem> updatedActions;
    const HMENU freshMenu = CreatePopupMenu();
    if (!freshMenu) return false;
    const size_t initialIcons = menuIconPool_.size();
    const bool appended = AppendLuaWidgetContextMenuItems(freshMenu, widgetId, updated, updatedActions);
    auto refreshedRows = appended ? BuildModernMenuItems(freshMenu)
        : std::vector<snowdesktop::modern_menu::Item>{};
    DestroyMenu(freshMenu);
    std::vector<std::unique_ptr<MenuIconEntry>> refreshedIcons;
    for (size_t i = initialIcons; i < menuIconPool_.size(); ++i)
        refreshedIcons.push_back(std::move(menuIconPool_[i]));
    menuIconPool_.resize(initialIcons);
    if (!appended) return false;
    snowdesktop::modern_menu::VisitItems(refreshedRows, [&](const auto& updatedRow) {
        if (updatedRow.separator) return;
        snowdesktop::modern_menu::VisitItems(visibleItems, [&](auto& row) {
            if (row.command != updatedRow.command) return;
            row.label = updatedRow.label;
            row.accessKey = updatedRow.accessKey;
            row.enabled = updatedRow.enabled;
            row.checked = updatedRow.checked;
            row.glyph = updatedRow.glyph;
            row.iconFont = updatedRow.iconFont;
            row.image = updatedRow.image;
        });
    });
    refreshIcons = std::move(refreshedIcons);
    actions = std::move(updatedActions);
    return true;
}

void DesktopApp::DeleteWidgetFromContextMenu(const std::wstring& widgetId,
    const std::wstring& packageId, DesktopWidgetType type, POINT screenPoint,
    std::optional<snowdesktop::WidgetBarPosition> requiredBarPosition)
{
    const auto matches = [&](std::size_t index) {
        return index < widgets_.size() && widgets_[index].type == type &&
            widgets_[index].packageId == packageId &&
            (!requiredBarPosition || widgets_[index].barPlacement.position == *requiredBarPosition);
    };
    auto widgetIndex = FindWidgetIndexById(widgetId);
    if (!matches(widgetIndex)) return;
    if (widgets_[widgetIndex].HasCollectionRenderer())
    {
        const auto renderer = FindWidgetIndexById(widgets_[widgetIndex].collectionRendererId);
        if (renderer >= widgets_.size() || !widgets_[renderer].collectionRenderer) return;
        const auto id = widgets_[renderer].id;
        const auto package = widgets_[renderer].packageId;
        DeleteWidgetFromContextMenu(id, package, DesktopWidgetType::LuaScript, screenPoint);
        return;
    }
    const bool requiresConfirmation =
        widgets_[widgetIndex].type == DesktopWidgetType::LuaScript &&
        (!widgetEngine_ || widgetEngine_->RequiresRemovalConfirmation(
            widgets_[widgetIndex].id, widgets_[widgetIndex].packageId));
    const auto removalIndex = snowdesktop::widget_runtime::ConfirmWidgetRemoval(
        widgets_, widgetIndex, requiresConfirmation,
        [&](const std::wstring& title) {
            return ShowWidgetRemovalConfirmation(hwnd_, screenPoint, title);
        });
    if (!removalIndex || !matches(*removalIndex)) return;
    // widgets_ 的下标会在删除后整体移动，不能让关闭动画继续引用
    // 即将失效的弹窗数据源。
    if (GetOpenPopupWidget())
    {
        CloseCollectionPopup();
        FinalizeCloseCollectionPopup();
    }
    if (luaWidgetPanelRequest_.widgetId == widgetId)
    {
        CloseLuaWidgetPanel(widgetId, "host");
        if (luaWidgetPanelRequest_.widgetId == widgetId) FinalizeCloseLuaWidgetPanel();
    }
    widgetIndex = FindWidgetIndexById(widgetId);
    if (!matches(widgetIndex)) return;
    for (size_t i = 0; i < dockEntries_.size(); ++i)
        if (IsWidgetDockEntryType(dockEntries_[i].type) &&
            dockEntries_[i].reference == widgetId)
            for (const auto& container : containers_)
                if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                    dock->PrepareEntryRemoval(i);
    const std::wstring deletedWidgetId = widgets_[widgetIndex].id;
    const auto bound = snowdesktop::collection_renderer::Owner(widgets_, deletedWidgetId);
    if (bound < widgets_.size()) widgets_[bound].collectionRendererId.clear();
    const auto deletedBarPlacement = widgets_[widgetIndex].barPlacement;
    const bool deletedLuaInstance = widgets_[widgetIndex].HasLuaRenderer();
    const bool releasedGroupChildren = (type == DesktopWidgetType::CollectionGroup || type == DesktopWidgetType::FileGroup) &&
        std::ranges::any_of(widgets_[widgetIndex].childWidgetIds, [&](const auto& id) {
            return FindWidgetIndexById(id) < widgets_.size();
        });
    if (widgets_[widgetIndex].type == DesktopWidgetType::CollectionGroup)
    {
        if (popupWidgetIndex_ < widgets_.size() &&
            std::find(
                widgets_[widgetIndex].childWidgetIds.begin(),
                widgets_[widgetIndex].childWidgetIds.end(),
                widgets_[popupWidgetIndex_].id) !=
                widgets_[widgetIndex].childWidgetIds.end())
            CloseCollectionPopup();
        ReleaseCollectionGroupChildren(widgetIndex);
    }
    else if (widgets_[widgetIndex].type ==
             DesktopWidgetType::FileGroup)
    {
        ReleaseFileGroupChildren(widgetIndex);
    }
    ReleaseDesktopItemsFromWidget(widgetIndex);
    for (auto& group : widgets_)
    {
        if (group.id == deletedWidgetId ||
            (group.type !=
                 DesktopWidgetType::CollectionGroup &&
             group.type !=
                 DesktopWidgetType::FileGroup))
            continue;
        std::erase(
            group.childWidgetIds,
            deletedWidgetId);
        group.activeCategoryId =
            snowdesktop::collection_group_rules::
                ResolveActiveItem(
                    group.childWidgetIds,
                    group.activeCategoryId);
    }
    // 成员落点已在删除前逐个分配；移除组件后重新进入桌面容器。
    widgets_.erase(widgets_.begin() + static_cast<std::ptrdiff_t>(widgetIndex));
    std::erase_if(dockEntries_, [&](const DockEntry& entry) {
        return (IsWidgetDockEntryType(entry.type)) &&
            entry.reference == deletedWidgetId;
    });
    EnsureNavTabOrder();
    // 删除组件可能使页面变空（溢出区空页后面有非空页时应立即清理顺延）
    ApplyPageMapping();
    LayoutItems();
    RebuildContainersAndItems();
    // Remove the model and rebuild its wrappers before retiring pixels.
    // Runtime disposal can invalidate surfaces or pump paints; it must
    // observe no owner and no retained content/backdrop to redraw.
    RemoveDesktopWidgetComposition(deletedWidgetId);
    if (deletedLuaInstance && widgetEngine_)
        widgetEngine_->DeleteWidgetInstance(deletedWidgetId);
    if (deletedBarPlacement.OnBar() && !snowdesktop::IsDockWidgetPosition(deletedBarPlacement.position))
        UpdateBarWidgetStatusOrder(deletedWidgetId, nullptr);
    if (deletedBarPlacement.OnBar()) RefreshBarWidgetPresentation();
    if (SaveLayoutSlots() && releasedGroupChildren)
        ShowOperationHint(OperationHint::ActionResult, _LW("app.overlay.group_dissolved"), screenPoint);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

// Resolve against the current native view: a popup tab can change or a file
// can disappear between the renderer snapshot and this trusted right-click.
void DesktopApp::ShowStorageMemberContextMenu(POINT screenPoint, size_t widgetIndex,
    const std::string& reference, RECT anchorClient)
{
    // Complete selection drawing before Win32 enters the modal menu loop.
    const auto ownerId = widgets_[widgetIndex].id;
    if (QueueDesktopWidgetComposition(ownerId)) PresentQueuedDesktopWidgetComposition();
    widgetIndex = FindWidgetIndexById(ownerId);
    if (widgetIndex >= widgets_.size()) return;
    const auto member = FindStorageRendererMember(widgetIndex, reference);
    if (!member) return;
    const RendererRenameAnchor renameAnchor{anchorClient, ownerId};
    const auto* source = member->source;
    if (source->type == DesktopWidgetType::FolderMapping)
    {
        const auto index = member->folderIndex;
        const auto sourceIndex = FindWidgetIndexById(source->id);
        if (sourceIndex < widgets_.size() && index < source->folderEntries.size() &&
            source->folderEntries[index].fullPath == member->key)
        {
            widgets_[sourceIndex].folderEntries[index].selected = true;
            ShowFolderEntryContextMenu(screenPoint, sourceIndex, index, false, renameAnchor);
        }
        else ShowShellItemContextMenuForPaths({member->key}, screenPoint, renameAnchor);
    }
    else if (const auto index = FindItemIndexByKey(member->key); index < items_.size())
    {
        items_[index].selected = true;
        ShowItemContextMenu(screenPoint, static_cast<int>(index), false, false, {}, {}, false, {}, renameAnchor);
    }
}

void DesktopApp::ShowWidgetContextMenu(
    POINT screenPoint, size_t widgetIndex,
    std::optional<RECT> dockRenameAnchor,
    std::optional<POINT> luaLocalPoint,
    std::string_view luaSurface,
    bool forceComponentMenu)
{
    if (widgetIndex >= widgets_.size()) return;
    if (widgets_[widgetIndex].collectionRenderer)
        widgetIndex = FindWidgetIndexById(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex]).id);
    if (widgets_[widgetIndex].type == DesktopWidgetType::LuaStack)
    {
        const auto* member = ResolveDesktopStackMember(widgets_[widgetIndex]);
        if (!member) return;
        widgetIndex = FindWidgetIndexById(member->id);
    }
    const auto stackOwner = snowdesktop::lua_stack::Owner(widgets_, widgets_[widgetIndex].id);
    const std::wstring stackMenuId = stackOwner < widgets_.size() ? widgets_[stackOwner].id : L"";
    HideLuaStackIndicator();
    PrepareMenuIconsForPoint(screenPoint);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto setFluentIcon = [this](
        HMENU targetMenu, UINT_PTR item, const wchar_t* glyph) {
        SetMenuItemIcon(targetMenu, item, glyph,
            MenuIconFont::FluentRegular);
    };

    const auto& widget = widgets_[widgetIndex];
    size_t effectiveSourceIndex = widgetIndex;
    const auto menuWidgetId = widget.id;
    const auto applyNativeSettings = [&](snowdesktop::control::Value changes) {
        try
        {
            const auto state = CaptureNativeWidgetSettings(menuWidgetId);
            const auto patch = snowdesktop::control_settings::ParseNativeWidgetSettingsPatch(state, changes);
            const bool saved = ApplyNativeWidgetSettings(state, patch);
            if (!saved) MessageBeep(MB_ICONWARNING);
            return saved;
        }
        catch (const snowdesktop::control::Error&) { MessageBeep(MB_ICONWARNING); return false; }
    };
    const auto menuPackageId = widget.packageId;
    const auto boundRendererId = widget.collectionRendererId;
    const auto menuWidgetType = widget.type;
    const bool dockIconMenu = ((dockRenameAnchor.has_value() && widget.gridCell.pageId == kDockPageId) ||
        snowdesktop::single_cell_widget::IsIconMode(widget)) &&
        (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories ||
         widget.type == DesktopWidgetType::CollectionGroup || widget.type == DesktopWidgetType::FileGroup ||
         widget.type == DesktopWidgetType::FolderMapping);
    if (widget.type == DesktopWidgetType::FileGroup)
    {
        // The group displays its first visible source while no active source is
        // stored, so menu source options must resolve to that displayed source
        // instead of falling back to the group itself.
        for (const auto& container : containers_)
        {
            const auto* group = dynamic_cast<const FileGroup*>(container.get());
            if (!group || group->GetWidgetData() != &widget) continue;
            effectiveSourceIndex =
                FindWidgetIndexById(group->GetActiveSourceId());
            break;
        }
        if (effectiveSourceIndex >= widgets_.size())
            effectiveSourceIndex =
                FindWidgetIndexById(widget.activeCategoryId);
        if (effectiveSourceIndex >= widgets_.size())
        {
            for (const auto& childId : widget.childWidgetIds)
            {
                const size_t childIndex = FindWidgetIndexById(childId);
                if (childIndex < widgets_.size() &&
                    (widgets_[childIndex].type ==
                         DesktopWidgetType::FileCategories ||
                     widgets_[childIndex].type ==
                         DesktopWidgetType::FolderMapping))
                {
                    effectiveSourceIndex = childIndex;
                    break;
                }
            }
        }
        if (effectiveSourceIndex >= widgets_.size())
            effectiveSourceIndex = widgetIndex;
    }
    const DesktopWidget& effectiveSource =
        widgets_[effectiveSourceIndex];
    std::wstring newItemDirectory;
    std::optional<NewItemTarget> newItemTarget;
    if (effectiveSource.type == DesktopWidgetType::FolderMapping)
    {
        newItemDirectory = effectiveSource.sourceFolderPath;
        newItemTarget = NewItemTarget{NewItemTarget::Surface::FolderMapping, {}, effectiveSource.id};
    }
    else if (effectiveSource.type == DesktopWidgetType::FileCategories)
    {
        newItemDirectory = NewDesktopFileDirectory(&effectiveSource);
        newItemTarget = NewItemTarget{NewItemTarget::Surface::FileCategories, {}, effectiveSource.id};
    }
    std::unique_ptr<snowdesktop::ShellNewMenu> shellNewMenu;
    size_t contentSortTargetIndex = effectiveSourceIndex;
    if (widget.type == DesktopWidgetType::FileGroup)
    {
        for (const auto& container : containers_)
        {
            const auto* group = dynamic_cast<const FileGroup*>(
                container.get());
            if (group && group->GetWidgetData() == &widget &&
                group->IsGroupSearchActive())
            {
                contentSortTargetIndex = widgetIndex;
                break;
            }
        }
    }
    const auto& contentView = *ResolveWidgetContentViewData(&widgets_[widgetIndex]);
    const auto clipboardTarget = CaptureWidgetPasteDestination(
        contentView.type == DesktopWidgetType::FileGroup ? effectiveSource : contentView);
    const auto* luaContent = ResolveLuaWidgetContent(&widget);
    const std::wstring luaWidgetId = luaContent ? luaContent->id : L"";
    snowdesktop::widget::CollectionMenuVisibility collectionMenu;
    std::vector<LuaWidgetMenuItem> luaMenuItems;
    POINT luaPoint{};
    bool componentScopeOnly = forceComponentMenu;
    if (luaContent && widgetEngine_)
    {
        widgetEngine_->EnsureWidgetLoaded(luaWidgetId, luaContent->packageId);
        POINT client = screenPoint;
        ScreenToClient(hwnd_, &client);
        if (widget.HasCollectionRenderer() && !dockRenameAnchor && !IsPointOccludedByOpenPopup(client))
        {
            const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), luaWidgetId);
            if (manifest && manifest->extendsCollection) collectionMenu = manifest->collectionMenu;
        }
        const RECT frame = GetStandaloneWidgetFrameRect(widget);
        luaPoint = luaLocalPoint.value_or(POINT{client.x - frame.left, client.y - frame.top});
        // The native entrance and popup background can only offer component-wide actions.
        if (widget.HasCollectionRenderer() && !luaLocalPoint &&
            (dockIconMenu || IsPointOccludedByOpenPopup(client)))
            componentScopeOnly = true;
        std::string collectionItem;
        std::optional<RECT> memberAnchor;
        luaMenuItems = widgetEngine_->GetContextMenu(luaWidgetId, luaPoint.x, luaPoint.y,
            luaSurface, componentScopeOnly, nullptr, nullptr,
            luaLocalPoint && widget.HasCollectionRenderer() ? &collectionItem : nullptr, &memberAnchor);
        if (!collectionItem.empty())
        {
            RECT anchor{};
            const RECT localFrame{0, 0, frame.right - frame.left, frame.bottom - frame.top};
            if (!memberAnchor || !IntersectRect(&anchor, &localFrame, &*memberAnchor) || !PtInRect(&anchor, luaPoint))
            {
                const LONG gap = std::max(1L, std::lround(ScaleWidgetCu(8.0f, GetWidgetCellScale(widget))));
                anchor = {luaPoint.x - gap, luaPoint.y - gap, luaPoint.x + gap, luaPoint.y + gap};
            }
            OffsetRect(&anchor, frame.left, frame.top);
            DestroyMenu(menu);
            ClearMenuIcons();
            ShowStorageMemberContextMenu(screenPoint, widgetIndex, collectionItem, anchor);
            return;
        }
    }
    namespace menuContract = snowdesktop::right_click_contract;
    const bool floating = snowdesktop::widget_runtime::IsFloatingSurface(luaSurface);
    const auto luaMenuScope = menuContract::ResolveLuaWidgetMenuScope(
        menuContract::HasLuaElementMenuAction(luaMenuItems), floating);
    const bool showWidgetCommands = luaMenuScope == menuContract::LuaWidgetMenuScope::Widget;
    if (floating && luaMenuItems.empty())
    {
        DestroyMenu(menu);
        ClearMenuIcons();
        return;
    }
    if (clipboardTarget && showWidgetCommands) AppendClipboardMenuActions(menu);
    const auto statusLabel = [](const wchar_t* title,
                                const wchar_t* status) {
        std::wstring label = title;
        label += L"\t";
        label += status;
        return label;
    };
    const auto autoCollectOptionLabel = [&](const wchar_t* title, bool selected) {
        return selected ? statusLabel(title, L"\u2713") : std::wstring(title);
    };
    const auto visibilityLabel = [&](const wchar_t* title,
                                     bool visible) {
        return statusLabel(title,
            visible
                ? _LW("app.interact.shown")
                : _LW("app.interact.hidden"));
    };
    const std::wstring displayTypeLabel = statusLabel(
        _LW("app.interact.display_type"),
        contentView.listMode
            ? _LW("app.interact.list_view_state")
            : _LW("app.interact.icon_view_state"));
    HMENU detailsMenu = nullptr;
    HMENU autoCollectMenu = nullptr;
    std::vector<std::wstring> autoCollectCategories;
    const auto appendAutoCollectMenu = [&]() {
        autoCollectMenu = CreatePopupMenu();
        if (!autoCollectMenu) return;
        AppendMenuW(autoCollectMenu, MF_STRING, kContextWidgetAutoCollectAll,
            autoCollectOptionLabel(_LW("app.interact.auto_collect_all"),
                effectiveSource.autoCollect && effectiveSource.autoCollectCategoryIds.empty()).c_str());
        setFluentIcon(autoCollectMenu, kContextWidgetAutoCollectAll,
            snowdesktop::menu_fluent_glyphs::kCollectItems);
        AppendMenuW(autoCollectMenu, MF_SEPARATOR, 0, nullptr);
        for (const auto& category : GetCategoryOrder(categorySettings_))
        {
            if (category == L"all" ||
                (category == L"programs" && !categorySettings_.collectProgramsEnabled))
                continue;
            const UINT commandId = kContextWidgetAutoCollectCategoryFirst +
                static_cast<UINT>(autoCollectCategories.size());
            if (commandId > kContextWidgetAutoCollectCategoryLast) break;
            autoCollectCategories.push_back(category);
            const bool checked =
                snowdesktop::file_category_auto_collect_rules::AutoCollectsCategory(
                    effectiveSource, category);
            AppendMenuW(autoCollectMenu, MF_STRING, commandId,
                autoCollectOptionLabel(GetCategoryLabel(categorySettings_, category).c_str(), checked).c_str());
            setFluentIcon(autoCollectMenu, commandId,
                snowdesktop::menu_fluent_glyphs::kCategoryBar);
        }
        AppendMenuW(autoCollectMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(autoCollectMenu, MF_STRING, kContextWidgetToggleAutoCollect,
            autoCollectOptionLabel(_LW("app.interact.auto_collect_off"), !effectiveSource.autoCollect).c_str());
        setFluentIcon(autoCollectMenu, kContextWidgetToggleAutoCollect,
            snowdesktop::menu_fluent_glyphs::kAutoCollect);
        const auto label = statusLabel(_LW("app.interact.auto_collect"),
            effectiveSource.autoCollect ? _LW("app.interact.on") : _LW("app.interact.off"));
        AppendMenuW(menu, MF_POPUP,
            reinterpret_cast<UINT_PTR>(autoCollectMenu), label.c_str());
        setFluentIcon(menu, reinterpret_cast<UINT_PTR>(autoCollectMenu),
            snowdesktop::menu_fluent_glyphs::kAutoCollect);
    };
    const auto appendContentView = [&]() {
        if (collectionMenu.contentView)
            AppendMenuW(menu, MF_STRING, kContextWidgetToggleListMode, displayTypeLabel.c_str());
    };
    const auto appendDetailsMenu = [&]() {
        HMENU columnsMenu = collectionMenu.listColumns ? CreatePopupMenu() : nullptr;
        if (columnsMenu)
        {
            const int selected = snowdesktop::list_detail_rules::ListColumns(contentView);
            for (int columns = 1; columns <= 4; ++columns)
            {
                const UINT id = kContextWidgetListColumnsFirst + columns - 1;
                AppendMenuW(columnsMenu, MF_STRING | (columns == selected ? MF_CHECKED : 0),
                    id, std::to_wstring(columns).c_str());
            }
            AppendMenuW(menu, MF_POPUP | (contentView.listMode ? 0 : MF_GRAYED),
                reinterpret_cast<UINT_PTR>(columnsMenu), _LW("app.interact.list_columns"));
            setFluentIcon(menu, reinterpret_cast<UINT_PTR>(columnsMenu),
                snowdesktop::menu_fluent_glyphs::kContentLayout);
        }
        if (!collectionMenu.listDetails) return;
        detailsMenu = CreatePopupMenu();
        if (!detailsMenu) return;
        AppendMenuW(detailsMenu,
            MF_STRING | MF_CHECKED | MF_GRAYED,
            kContextWidgetDetailName,
            _LW("widget.details.name"));
        AppendMenuW(detailsMenu,
            MF_STRING |
                (contentView.detailShowModified ? MF_CHECKED : 0),
            kContextWidgetDetailModified,
            _LW("widget.details.modified"));
        AppendMenuW(detailsMenu,
            MF_STRING |
                (contentView.detailShowType ? MF_CHECKED : 0),
            kContextWidgetDetailType,
            _LW("widget.details.type"));
        AppendMenuW(detailsMenu,
            MF_STRING |
                (contentView.detailShowSize ? MF_CHECKED : 0),
            kContextWidgetDetailSize,
            _LW("widget.details.size"));
        AppendMenuW(menu,
            MF_POPUP | (contentView.listMode ? 0 : MF_GRAYED),
            reinterpret_cast<UINT_PTR>(detailsMenu),
            _LW("app.interact.show_details"));
    };
    const std::wstring categoryVisibilityLabel = visibilityLabel(
        _LW("app.interact.file_categories"),
        contentView.showFileCategories);
    const std::wstring searchVisibilityLabel = visibilityLabel(
        _LW("app.interact.search_box"),
        widget.showSearchBox);
    const std::wstring dateVisibilityLabel = visibilityLabel(
        _LW("app.interact.date_header"),
        contentView.dateHeaders);
    const std::wstring collectionModeLabel = statusLabel(
        _LW("app.interact.display_mode"),
        widget.scrollContainerMode
            ? _LW("app.interact.popup_container")
            : _LW("app.interact.large_folder"));
    const auto appendFilterToggle = [&](UINT command, const std::wstring& label) {
        if (collectionMenu.fileFilters) AppendMenuW(menu, MF_STRING, command, label.c_str());
    };
    const auto canToggleFan = [&] {
        using snowdesktop::collection_popup_layout::SupportsFanOnDock;
        if (dockRenameAnchor && widgets_[widgetIndex].gridCell.pageId == kDockPageId)
            return SupportsFanOnDock(
                DockLayoutForMonitor(MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST)).position);
        return popupWidgetIndex_ == widgetIndex && popupAnchoredToDock_ &&
            SupportsFanOnDock(popupDockPosition_);
    };
    const auto appendFanToggle = [&] {
        if (!canToggleFan()) return;
        const auto label = statusLabel(_LW("app.interact.popup_fan"),
            widget.fanPopup ? _LW("app.interact.on") : _LW("app.interact.off"));
        AppendMenuW(menu, MF_STRING, kContextPopupFan, label.c_str());
    };
    std::vector<LuaWidgetMenuItem> luaMenuActions;
    std::function<bool(UINT)> floatingCommand;
    std::vector<std::unique_ptr<MenuIconEntry>> luaRefreshIcons;
    HMENU demoCategoryMenu = nullptr;

    if (showWidgetCommands && !widget.IsProjectedStorage() && collectionMenu.singleCellDisplay &&
        snowdesktop::single_cell_widget::IsSingleCell(widget) && widget.gridCell.pageId != kDockPageId)
    {
        const auto label = statusLabel(_LW("app.interact.single_cell_display"),
            widget.singleCellIconMode ? _LW("app.interact.single_cell_icon")
                : _LW("app.interact.single_cell_component"));
        AppendMenuW(menu, MF_STRING, kContextWidgetToggleSingleCellMode, label.c_str());
        setFluentIcon(menu, kContextWidgetToggleSingleCellMode,
            snowdesktop::menu_fluent_glyphs::kCollection);
    }

    const bool expandedCollection = widget.type == DesktopWidgetType::Collection &&
        !snowdesktop::widget_item_layout::IsCompactCollectionSpan(
            widget.ViewSpan().columns, widget.ViewSpan().rows);
    if (widget.type == DesktopWidgetType::Collection && showWidgetCommands)
    {
        AppendMenuW(menu, MF_STRING, kContextWidgetOpen, _LW("app.interact.open_all"));
        appendFanToggle();
        if (collectionMenu.demoIconCategory && generalSettings_.demoModeEnabled &&
            demoIdentityAssetsAvailable_)
        {
            demoCategoryMenu = CreatePopupMenu();
            if (demoCategoryMenu)
            {
                UINT flags = MF_STRING;
                if (widget.demoIconCategory.empty()) flags |= MF_CHECKED;
                AppendMenuW(demoCategoryMenu, flags,
                    kContextWidgetDemoCategoryFirst,
                    _LW("app.demo_category.auto"));
                for (size_t index = 0;
                    index < snowdesktop::demo_collection_rules::
                        kCategories.size(); ++index)
                {
                    const auto& category =
                        snowdesktop::demo_collection_rules::
                            kCategories[index];
                    flags = MF_STRING;
                    if (snowdesktop::demo_collection_rules::
                            EqualsAsciiInsensitive(
                                widget.demoIconCategory, category.id))
                        flags |= MF_CHECKED;
                    AppendMenuW(demoCategoryMenu, flags,
                        kContextWidgetDemoCategoryFirst + 1 +
                            static_cast<UINT>(index),
                        _LW(category.titleKey));
                }
                AppendMenuW(menu, MF_POPUP,
                    reinterpret_cast<UINT_PTR>(demoCategoryMenu),
                    _LW("app.demo_category.icon_category"));
            }
        }
        if (collectionMenu.displayMode && expandedCollection)
        {
            AppendMenuW(menu, MF_STRING,
                kContextWidgetToggleCollectionMode,
                collectionModeLabel.c_str());
        }
        if (!snowdesktop::storage_title_bar::IsTitlelessScroll(widget))
        {
            appendContentView();
            appendDetailsMenu();
        }
    }
    else if (showWidgetCommands && widget.type == DesktopWidgetType::CollectionGroup)
    {
        appendContentView();
        appendDetailsMenu();
        appendFilterToggle(kContextWidgetToggleSearchBox, searchVisibilityLabel);
    }
    else if (showWidgetCommands && widget.type == DesktopWidgetType::FileGroup)
    {
        if (effectiveSource.type ==
            DesktopWidgetType::FileCategories)
        {
            AppendShellNewSubmenu(menu, newItemDirectory);
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING,
                kContextWidgetManualCollect,
                _LW("app.interact.collect_now"));
            appendAutoCollectMenu();
        }
        else if (effectiveSource.type ==
                 DesktopWidgetType::FolderMapping)
        {
            AppendMenuW(menu, MF_STRING,
                kContextWidgetOpenFolder,
                _LW("app.interact.open_folder"));
        }
        appendContentView();
        appendDetailsMenu();
        appendFilterToggle(kContextWidgetToggleFileCategories, categoryVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleSearchBox, searchVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleDateGroup, dateVisibilityLabel);
        if (effectiveSource.type ==
            DesktopWidgetType::FolderMapping)
        {
            AppendShellNewSubmenu(menu, newItemDirectory);
            AppendMenuW(menu, MF_STRING,
                kContextMoreCommand,
                _LW("app.menu.more_options"));
        }
    }
    else if (showWidgetCommands && widget.type == DesktopWidgetType::FileCategories)
    {
        AppendShellNewSubmenu(menu, newItemDirectory);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kContextWidgetManualCollect, _LW("app.interact.collect_now"));
        appendAutoCollectMenu();
        appendContentView();
        appendDetailsMenu();
        appendFilterToggle(kContextWidgetToggleFileCategories, categoryVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleSearchBox, searchVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleDateGroup, dateVisibilityLabel);
    }
    else if (showWidgetCommands && widget.type == DesktopWidgetType::FolderMapping)
    {
        AppendMenuW(menu, MF_STRING, kContextWidgetOpenFolder, _LW("app.interact.open_folder"));
        appendFanToggle();
        appendContentView();
        appendDetailsMenu();
        appendFilterToggle(kContextWidgetToggleFileCategories, categoryVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleSearchBox, searchVisibilityLabel);
        appendFilterToggle(kContextWidgetToggleDateGroup, dateVisibilityLabel);
        AppendShellNewSubmenu(menu, newItemDirectory);
        AppendMenuW(menu, MF_STRING, kContextMoreCommand, _LW("app.menu.more_options"));
    }
    if (!luaWidgetId.empty() && widgetEngine_)
    {
        if (showWidgetCommands)
        {
            AppendWidgetContextMenuQuickAction(menu, kContextWidgetEdit,
                _LW("app.interact.detailed_settings"), L"\uF6A9");
        }
        if (!AppendLuaWidgetContextMenuItems(menu, luaWidgetId, luaMenuItems, luaMenuActions))
        {
            DestroyMenu(menu);
            ClearMenuIcons();
            return;
        }
        if (showWidgetCommands) floatingCommand = AppendFloatingMenu(menu, luaWidgetId);
        if (menuContract::ShouldOfferComponentPanelShortcut(luaMenuScope))
        {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kContextWidgetOpenComponentPanel,
                _LW("app.interact.open_component_panel"));
        }
    }

    HMENU sortMenu = nullptr;
    if (showWidgetCommands && (widget.type == DesktopWidgetType::FileCategories ||
        widget.type == DesktopWidgetType::FolderMapping ||
        widget.type == DesktopWidgetType::Collection ||
        widget.type == DesktopWidgetType::CollectionGroup ||
        widget.type == DesktopWidgetType::FileGroup))
    {
        sortMenu = snowdesktop::sort_menu::Create(
            [](const char* key) { return _LW(key); });
        if (sortMenu)
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu), _LW("app.menu.sort_by"));
    }

    const auto& visibilityOwner = stackOwner < widgets_.size() ? widgets_[stackOwner] : widget;
    const bool nativeStorage = visibilityOwner.IsProjectedStorage();
    const bool nativeLayer = visibilityOwner.barPlacement.Native() || nativeStorage;
    constexpr UINT kNativeStorageHide = 40032;
    constexpr UINT kNativeShapeSquare = 40030, kNativeShapeClassic = 40031;
    const bool canLock = !floating && visibilityOwner.gridCell.pageId != kDockPageId &&
        (nativeLayer || !visibilityOwner.barPlacement.ReplacesDesktop()) && !IsGroupedWidget(visibilityOwner);
    const bool lockRequested = !(nativeStorage ? visibilityOwner.nativeStorageLocked : visibilityOwner.positionLocked);
    const UINT hoverToggleCommand = visibilityOwner.showOnHoverOnly
        ? kContextWidgetShowOnHoverOff
        : kContextWidgetShowOnHoverOn;
    const UINT keepToggleCommand = visibilityOwner.keepWhenDesktopHidden
        ? kContextWidgetKeepWhenHiddenOff
        : kContextWidgetKeepWhenHiddenOn;
    const UINT privacyToggleCommand = widget.privacyMode
        ? kContextWidgetPrivacyModeOff
        : kContextWidgetPrivacyModeOn;
    const bool showLargeFolderTitlelessOption =
        collectionMenu.largeFolderTitleless && expandedCollection;
    const bool showExpandOnHoverOption = collectionMenu.expandOnHover && snowdesktop::storage_title_bar::UsesTop(
        widget, CurrentPersonalization().scrollableTitleBarOnTop);
    snowdesktop::LuaStackSwitchMenu stackSwitch;
    if (showWidgetCommands)
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (CanRenameWidget(widget))
        {
            AppendWidgetContextMenuQuickAction(menu, kContextWidgetRename,
                _LW("app.menu.rename"), L"\U000F0A39");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        auto toggleLabel = [](const wchar_t* title, bool enabled) {
            std::wstring label = title;
            label += L"\t";
            label += enabled
                ? _LW("app.interact.on")
                : _LW("app.interact.off");
            return label;
        };
        const std::wstring hoverLabel = toggleLabel(
            _LW("app.interact.hover_only"), visibilityOwner.showOnHoverOnly);
        const std::wstring keepLabel = toggleLabel(
            _LW("app.interact.keep_when_hidden"),
            visibilityOwner.keepWhenDesktopHidden);
        if (nativeLayer)
        {
            if (HMENU dimensions = CreatePopupMenu())
            {
                const bool legacy = visibilityOwner.nativePlacement.legacy;
                const auto monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
                const auto label = [&](bool classic) {
                    const auto grid = nativeWidgets_ ? nativeWidgets_->GridFor(monitor, classic) :
                        snowdesktop::native_widgets::SizeGrid{};
                    return std::to_wstring(grid.Width(1)) + L" × " + std::to_wstring(grid.Height(1));
                };
                AppendMenuW(dimensions, MF_STRING | (!legacy ? MF_CHECKED : 0), kNativeShapeSquare, label(false).c_str());
                AppendMenuW(dimensions, MF_STRING | (legacy ? MF_CHECKED : 0), kNativeShapeClassic, label(true).c_str());
                AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(dimensions), _LW("widget.details.size"));
                setFluentIcon(menu, reinterpret_cast<UINT_PTR>(dimensions), snowdesktop::menu_fluent_glyphs::kCompactGrid);
            }
        }
        AppendMenuW(menu, MF_STRING, hoverToggleCommand, hoverLabel.c_str());
        if (showExpandOnHoverOption)
        {
            const std::wstring expandLabel = toggleLabel(
                _LW("app.interact.expand_on_hover"), widget.titleBarExpandOnHover);
            AppendMenuW(menu, MF_STRING, kContextWidgetToggleExpandOnHover,
                expandLabel.c_str());
        }
        if (!nativeLayer) AppendMenuW(menu, MF_STRING, keepToggleCommand, keepLabel.c_str());
        if (widget.type == DesktopWidgetType::Collection ||
            widget.type == DesktopWidgetType::FileCategories ||
            widget.type == DesktopWidgetType::FolderMapping ||
            widget.type == DesktopWidgetType::CollectionGroup ||
            widget.type == DesktopWidgetType::FileGroup)
        {
            const std::wstring privacyLabel = toggleLabel(
                _LW("app.interact.privacy_mode"), widget.privacyMode);
            AppendMenuW(menu, MF_STRING,
                privacyToggleCommand, privacyLabel.c_str());
        }
        if (canLock)
        {
            const auto lockLabel = toggleLabel(
                _LW("app.interact.lock_widget"), !lockRequested);
            AppendMenuW(menu, MF_STRING, kContextWidgetToggleLock, lockLabel.c_str());
            setFluentIcon(menu, kContextWidgetToggleLock, snowdesktop::menu_fluent_glyphs::kPin);
        }
        if (showLargeFolderTitlelessOption)
        {
            const std::wstring titlelessLabel = toggleLabel(
                _LW("app.interact.large_folder_titleless"),
                widget.largeFolderTitleless);
            AppendMenuW(menu, MF_STRING,
                kContextWidgetToggleLargeFolderTitleless,
                titlelessLabel.c_str());
        }
        if (!stackMenuId.empty())
        {
            stackSwitch.Append(menu, widgets_, stackOwner, ResolveDesktopStackMember(visibilityOwner));
            setFluentIcon(menu, snowdesktop::LuaStackSwitchMenu::kSubmenuCommand,
                snowdesktop::menu_fluent_glyphs::kPages);
            AppendWidgetContextMenuQuickAction(menu, kLuaStackRelease,
                _LW("app.lua_stack.release"), L"\uF582");
        }
        if (widget.HasCollectionRenderer())
            AppendWidgetContextMenuQuickAction(menu, kReleaseCollectionRenderer,
                widget.type == DesktopWidgetType::Collection ? _LW("app.collection_renderer.release") : _LW("app.storage_renderer.release"), L"\uE773"); // link_dismiss_20_regular
        if (nativeStorage)
        {
            AppendMenuW(menu, MF_STRING, kNativeStorageHide, _LW("app.interact.hide_native_storage"));
            setFluentIcon(menu, kNativeStorageHide, snowdesktop::menu_fluent_glyphs::kHideFrequent);
        }
        AppendWidgetContextMenuQuickAction(menu, kContextWidgetDelete,
            _LW(stackMenuId.empty() ? "app.interact.delete_widget" : "app.lua_stack.remove_current"), L"\uF34C");
    }

    setFluentIcon(menu, kContextPopupFan, snowdesktop::menu_fluent_glyphs::kFanExpansion);
    setFluentIcon(menu, kContextWidgetOpen, L"\uF582");
    setFluentIcon(menu, kContextWidgetManualCollect,
        snowdesktop::menu_fluent_glyphs::kCollectItems);
    setFluentIcon(menu, kContextWidgetToggleListMode,
        snowdesktop::menu_fluent_glyphs::kContentLayout);
    if (detailsMenu)
        setFluentIcon(menu,
            reinterpret_cast<UINT_PTR>(detailsMenu), L"\uF168");
    setFluentIcon(menu, kContextWidgetToggleDateGroup,
        snowdesktop::menu_fluent_glyphs::kDateHeader);
    setFluentIcon(menu, kContextWidgetOpenFolder, L"\uF42E");
    setFluentIcon(menu, kContextWidgetToggleFileCategories,
        snowdesktop::menu_fluent_glyphs::kCategoryBar);
    setFluentIcon(menu, kContextWidgetToggleSearchBox, L"\uF68F");
    SetMenuItemIcon(menu, kContextNewMenu,
        snowdesktop::menu_fluent_glyphs::kNewItem,
        MenuIconFont::FluentRegular, snowdesktop::menu_icon::BuiltinIcon::NewItem);
    setFluentIcon(menu, kContextMoreCommand,
        snowdesktop::menu_fluent_glyphs::kMoreOptions);
    setFluentIcon(menu, kContextWidgetOpenComponentPanel,
        snowdesktop::menu_fluent_glyphs::kChevronRight);
    setFluentIcon(menu, hoverToggleCommand, snowdesktop::menu_fluent_glyphs::kWidgetHoverOnly);
    if (showExpandOnHoverOption)
        setFluentIcon(menu, kContextWidgetToggleExpandOnHover,
            snowdesktop::menu_fluent_glyphs::kChevronRight);
    setFluentIcon(menu, keepToggleCommand, snowdesktop::menu_fluent_glyphs::kWidgetKeepWhenHidden);
    if (widget.type == DesktopWidgetType::Collection ||
        widget.type == DesktopWidgetType::FileCategories ||
        widget.type == DesktopWidgetType::FolderMapping ||
        widget.type == DesktopWidgetType::CollectionGroup ||
        widget.type == DesktopWidgetType::FileGroup)
    {
        setFluentIcon(menu, privacyToggleCommand,
            widget.privacyMode ? snowdesktop::menu_fluent_glyphs::kWidgetPrivacyOn
                               : snowdesktop::menu_fluent_glyphs::kWidgetPrivacyOff);
    }
    if (showLargeFolderTitlelessOption)
    {
        setFluentIcon(menu,
            kContextWidgetToggleLargeFolderTitleless,
            snowdesktop::menu_fluent_glyphs::kCompactGrid);
    }
    if (sortMenu)
    {
        setFluentIcon(menu, reinterpret_cast<UINT_PTR>(sortMenu),
            snowdesktop::menu_fluent_glyphs::kSort);
        snowdesktop::sort_menu::SetIcons(sortMenu,
            [this](HMENU target, UINT commandId, const wchar_t* glyph) {
                SetMenuItemIcon(target, commandId, glyph, MenuIconFont::FluentRegular);
            });
    }
    if (widget.type == DesktopWidgetType::Collection)
        setFluentIcon(menu, kContextWidgetToggleCollectionMode,
            snowdesktop::menu_fluent_glyphs::kCollection);
    if (demoCategoryMenu)
        setFluentIcon(menu,
            reinterpret_cast<UINT_PTR>(demoCategoryMenu), L"\uF18B");

    if (dockIconMenu && showWidgetCommands)
    {
        const auto iconMenu = CreatePopupMenu();
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(iconMenu), _LW("iconLibrary.personalization"));
        setFluentIcon(menu, reinterpret_cast<UINT_PTR>(iconMenu), snowdesktop::menu_fluent_glyphs::kIconPersonalization);
        AppendMenuW(iconMenu, MF_STRING, kDockChooseIcon, _LW("iconLibrary.change"));
        setFluentIcon(iconMenu, kDockChooseIcon, L"\uF489"); // image_24_regular
        if (!widget.dockIconAssetId.empty())
        {
            AppendMenuW(iconMenu, MF_STRING, kDockRestoreIcon, _LW("iconLibrary.restore"));
            setFluentIcon(iconMenu, kDockRestoreIcon, L"\uF19A"); // arrow_undo_24_regular
        }
        AppendMenuW(iconMenu, MF_STRING, kDockBeautifyIcon, _LW("iconAppearance.edit"));
        setFluentIcon(iconMenu, kDockBeautifyIcon, L"\uF592");
        if (iconAppearanceOverrides_.contains(L"widget:" + widget.id))
        {
            AppendMenuW(iconMenu, MF_STRING, kDockInheritIcon, _LW("iconAppearance.inherit"));
            setFluentIcon(iconMenu, kDockInheritIcon, L"\uF19A");
        }
    }

    // Record the window under the menu before requesting activation for the
    // desktop proxy. The right-button press may already have activated it.
    HWND menuReturnForeground = GetForegroundWindow();
    auto isExternalForeground = [this](HWND window) {
        DWORD process = 0;
        return window && GetWindowThreadProcessId(window, &process) && process &&
            (process != GetCurrentProcessId() || IsSettingsApplicationWindow(window)) &&
            !IsShellDesktopForegroundWindow(window);
    };
    if (!isExternalForeground(menuReturnForeground))
    {
        const HWND observedForeground = dockForegroundWindow_.load();
        menuReturnForeground = observedForeground == menuReturnForeground
            ? dockPreviousForegroundWindow_.load() : observedForeground;
        if (!isExternalForeground(menuReturnForeground))
            menuReturnForeground = nullptr;
    }
    if (!nativeLayer) RestoreInteractionInputFocus();
    snowdesktop::shell_extensions::Request shellRequest;
    if (effectiveSourceIndex < widgets_.size() &&
        widgets_[effectiveSourceIndex].type == DesktopWidgetType::FolderMapping &&
        !widgets_[effectiveSourceIndex].sourceFolderPath.empty())
    {
        shellRequest.paths.push_back(widgets_[effectiveSourceIndex].sourceFolderPath);
        shellRequest.background = true;
        shellRequest.extended = !snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
            (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    }
    // Toggling an auto-collect option is a continuous configuration step: keep
    // the submenu open, refresh its selection marks in place, and apply the
    // resulting collection/layout work once the menu session ends.
    bool autoCollectPending = false;
    DesktopWidget autoCollectCandidate;
    autoCollectCandidate.autoCollect = effectiveSource.autoCollect;
    autoCollectCandidate.autoCollectCategoryIds = effectiveSource.autoCollectCategoryIds;
    const auto applyAutoCollectMenuCommand = [&](UINT menuCommand,
        std::vector<snowdesktop::modern_menu::Item>& items) -> bool {
        if (effectiveSourceIndex >= widgets_.size() ||
            widgets_[effectiveSourceIndex].type != DesktopWidgetType::FileCategories)
            return false;
        auto& source = autoCollectCandidate;
        if (menuCommand == kContextWidgetAutoCollectAll)
        {
            source.autoCollect = true;
            source.autoCollectCategoryIds.clear();
        }
        else if (menuCommand == kContextWidgetToggleAutoCollect)
        {
            source.autoCollect = false;
        }
        else if (menuCommand >= kContextWidgetAutoCollectCategoryFirst &&
            menuCommand <= kContextWidgetAutoCollectCategoryLast)
        {
            const size_t categoryIndex =
                menuCommand - kContextWidgetAutoCollectCategoryFirst;
            if (categoryIndex >= autoCollectCategories.size()) return false;
            snowdesktop::file_category_auto_collect_rules::ToggleCategory(
                source, autoCollectCategories[categoryIndex],
                GetCategoryOrder(categorySettings_));
        }
        else
            return false;

        autoCollectPending = true;
        for (auto& item : items)
        {
            const bool holdsAutoCollect = std::any_of(
                item.children.begin(), item.children.end(),
                [](const auto& child) {
                    return child.command == kContextWidgetAutoCollectAll ||
                        child.command == kContextWidgetToggleAutoCollect ||
                        (child.command >= kContextWidgetAutoCollectCategoryFirst &&
                            child.command <= kContextWidgetAutoCollectCategoryLast);
                });
            if (!holdsAutoCollect) continue;
            for (auto& child : item.children)
            {
                if (child.command == kContextWidgetAutoCollectAll)
                {
                    child.label = autoCollectOptionLabel(_LW("app.interact.auto_collect_all"),
                        source.autoCollect && source.autoCollectCategoryIds.empty());
                }
                else if (child.command == kContextWidgetToggleAutoCollect)
                {
                    child.label = autoCollectOptionLabel(_LW("app.interact.auto_collect_off"), !source.autoCollect);
                }
                else if (child.command >= kContextWidgetAutoCollectCategoryFirst &&
                    child.command <= kContextWidgetAutoCollectCategoryLast)
                {
                    const size_t categoryIndex =
                        child.command - kContextWidgetAutoCollectCategoryFirst;
                    if (categoryIndex >= autoCollectCategories.size()) continue;
                    const auto& category = autoCollectCategories[categoryIndex];
                    const bool checked =
                        snowdesktop::file_category_auto_collect_rules::AutoCollectsCategory(source, category);
                    child.label = autoCollectOptionLabel(GetCategoryLabel(categorySettings_, category).c_str(), checked);
                }
            }
            item.label = statusLabel(_LW("app.interact.auto_collect"),
                source.autoCollect ? _LW("app.interact.on")
                                   : _LW("app.interact.off"));
            break;
        }
        return true;
    };
    const auto prepareSubmenu = [&](UINT submenuCommand,
        std::vector<snowdesktop::modern_menu::Item>& children) {
        if (submenuCommand == kContextNewMenu)
            PrepareShellNewSubmenu(shellNewMenu, newItemDirectory, children,
                newItemTarget);
        else stackSwitch.Prepare(submenuCommand, children);
    };
    const auto currentLuaOwner = [&]() {
        const auto owner = FindWidgetIndexById(menuWidgetId);
        const auto* content = owner < widgets_.size() ? ResolveLuaWidgetContent(&widgets_[owner]) : nullptr;
        return content && content->id == luaWidgetId ? owner : widgets_.size();
    };
    const auto applyMenuCommand = [&](UINT menuCommand,
        std::vector<snowdesktop::modern_menu::Item>& items) {
        using MoveResult = snowdesktop::LuaStackSwitchMenu::MoveResult;
        const auto move = stackSwitch.Move(menuCommand, items, widgets_, FindWidgetIndexById(stackMenuId));
        if (move != MoveResult::Unhandled)
        {
            if (move == MoveResult::Moved) RequestLayoutSave();
            else snowdesktop::modern_menu::DismissActive();
            return true;
        }
        if (menuCommand < kContextLuaWidgetMenuFirst)
            return applyAutoCollectMenuCommand(menuCommand, items);
        const size_t index = menuCommand - kContextLuaWidgetMenuFirst;
        if (index >= luaMenuActions.size() || !luaMenuActions[index].keepOpen)
            return applyAutoCollectMenuCommand(menuCommand, items);

        const auto selected = luaMenuActions[index];
        const auto closeMenu = [] {
            snowdesktop::modern_menu::DismissActive();
            return true; // The normal close path must not dispatch this action again.
        };
        if (!widgetEngine_ || currentLuaOwner() >= widgets_.size() ||
            !widgetEngine_->InvokeMenu(luaWidgetId, selected))
            return closeMenu();
        const auto updated = widgetEngine_->GetContextMenu(luaWidgetId, luaPoint.x, luaPoint.y,
            luaSurface, componentScopeOnly, &selected);
        if (!RefreshLuaWidgetContextMenuItems(luaWidgetId, luaMenuItems, updated,
                luaMenuActions, luaRefreshIcons, items)) return closeMenu();
        return true;
    };
    const bool nativeMenu = nativeLayer && !floating;
    if (nativeMenu)
    {
        if (GetMenuItemCount(menu) > 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendBarAddWidgetMenu(menu);
        AppendMenuW(menu, MF_STRING, kContextSettingsCommand, _LW("app.menu.settings"));
        SetMenuItemIcon(menu, kContextSettingsCommand, L"\uF013",
            MenuIconFont::BuiltinFluentFromLegacy, snowdesktop::menu_icon::BuiltinIcon::Settings);
    }
    if (showWidgetCommands) snowdesktop::background_menu_order::Mark(menu);
    std::function<void()> applyNativeWidget;
    std::function<void()> applyDockMenu;
    const UINT command = nativeMenu
        ? ShowBarWidgetContextMenu(menu, screenPoint, controlHwnd_ ? controlHwnd_ : hwnd_,
            AddWidgetSurface::NativeDesktop, MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST),
            false, applyMenuCommand, applyNativeWidget, nullptr, {}, &shellRequest, prepareSubmenu)
        : dockRenameAnchor && widget.gridCell.pageId == kDockPageId
        ? ShowDockItemContextMenu(menu, screenPoint, hwnd_, applyDockMenu,
            applyMenuCommand, &shellRequest, prepareSubmenu)
        : ShowModernMenu(menu, screenPoint, nativeLayer ? controlHwnd_ : hwnd_, dockRenameAnchor.has_value(), false, nullptr,
            applyMenuCommand, {}, {}, &shellRequest, {}, false, 0, 0, prepareSubmenu);
    const bool touchMenuCommand = snowdesktop::modern_menu::ConsumeTouchCommand(command);
    DestroyMenu(menu);
    ClearMenuIcons();

    if (applyNativeWidget) return applyNativeWidget();
    if (nativeMenu && command == kContextSettingsCommand)
    {
        ShowSettingsWindow();
        return;
    }
    if (nativeStorage && command == kNativeStorageHide)
    {
        const auto index = FindWidgetIndexById(menuWidgetId);
        if (index < widgets_.size() && widgets_[index].IsProjectedStorage())
        {
            widgets_[index].nativeStorageHidden = true;
            RequestLayoutSave();
            RefreshNativeWidgets();
        }
        return;
    }
    if (nativeMenu && (command == kContextWidgetShowOnHoverOn || command == kContextWidgetShowOnHoverOff))
    {
        const auto index = FindWidgetIndexById(stackMenuId.empty() ? menuWidgetId : stackMenuId);
        if (index < widgets_.size() && (widgets_[index].barPlacement.Native() || widgets_[index].IsProjectedStorage()))
        {
            widgets_[index].showOnHoverOnly = command == kContextWidgetShowOnHoverOn;
            RefreshNativeWidgets();
            RequestLayoutSave();
        }
        return;
    }
    if (nativeLayer && (command == kNativeShapeSquare || command == kNativeShapeClassic ||
        (command == kContextWidgetToggleLock && canLock)))
    {
        const auto index = FindWidgetIndexById(stackMenuId.empty() ? menuWidgetId : stackMenuId);
        if (index >= widgets_.size() || (!widgets_[index].barPlacement.Native() && !widgets_[index].IsProjectedStorage())) return;
        auto& frame = widgets_[index];
        if (command == kContextWidgetToggleLock)
        {
            if (frame.IsProjectedStorage()) frame.nativeStorageLocked = lockRequested;
            else frame.positionLocked = lockRequested;
        }
        else
        {
            frame.nativePlacement.legacy = command == kNativeShapeClassic;
            frame.nativePlacement.group.clear();
            frame.nativePlacement.fitAxis = 0;
            frame.nativePlacement.x = frame.nativePlacement.y = 0;
        }
        RequestLayoutSave();
        RefreshNativeWidgets();
        return;
    }
    if (floatingCommand && floatingCommand(command)) return;
    if (command == kReleaseCollectionRenderer)
    {
        const auto owner = FindWidgetIndexById(menuWidgetId);
        const auto child = FindWidgetIndexById(boundRendererId);
        if (owner >= widgets_.size() || child >= widgets_.size() || boundRendererId.empty() ||
            widgets_[owner].collectionRendererId != boundRendererId) return;
        if (IsDockExclusiveWidgetId(menuWidgetId))
        {
            const auto packageId = widgets_[child].packageId;
            DeleteWidgetFromContextMenu(boundRendererId, packageId, DesktopWidgetType::LuaScript, screenPoint);
            return;
        }
        if (GetOpenPopupWidget() == &widgets_[owner] ||
            (dockFolderPopupOpen_ && dockFolderPopupMappingWidgetId_ == menuWidgetId) ||
            (folderPreview_ && folderPreview_->hostWidgetId == menuWidgetId))
        {
            pendingCollectionPopupOpen_.reset();
            CloseCollectionPopup(false, false);
            if (GetOpenPopupWidget()) FinalizeCloseCollectionPopup();
        }
        const auto liveOwner = FindWidgetIndexById(menuWidgetId);
        const auto liveChild = FindWidgetIndexById(boundRendererId);
        if (liveOwner >= widgets_.size() || liveChild >= widgets_.size() ||
            widgets_[liveOwner].collectionRendererId != boundRendererId) return;
        auto& collection = widgets_[liveOwner];
        auto& renderer = widgets_[liveChild];
        const auto liveStack = snowdesktop::lua_stack::Owner(widgets_, collection.id);
        if (liveStack < widgets_.size() ? widgets_[liveStack].id != stackMenuId : !stackMenuId.empty()) return;
        if (nativeLayer)
        {
            if (!NativeStorageActive() || !nativeWidgets_ || !collection.IsProjectedStorage()) return;
            // Releasing a face in a stack leaves the Lua widget in the stack.
            // The shared collection keeps its grid placement in both cases.
            const bool stacked = liveStack < widgets_.size();
            auto released = stacked ? collection : renderer;
            released.nativePlacement = {};
            released.selected = false;
            if (stacked)
            {
                const auto& wrapper = widgets_[liveStack];
                if (!wrapper.barPlacement.Native() ||
                    std::ranges::find(wrapper.childWidgetIds, collection.id) == wrapper.childWidgetIds.end() ||
                    std::ranges::find(wrapper.childWidgetIds, renderer.id) != wrapper.childWidgetIds.end()) return;
                released.nativeStorageSpan = wrapper.gridSpan;
                released.nativeStorageHidden = false;
                released.collectionRendererId.clear();
            }
            else
            {
                released.barPlacement = {};
                released.barPlacement.position = snowdesktop::WidgetBarPosition::NativeDesktop;
                released.gridCell = {};
                released.gridSpan = collection.NativeSpan();
            }
            ConfigureWidgetGridLimits(released);
            if (!nativeWidgets_->Add(released, screenPoint))
            {
                MessageBeep(MB_ICONWARNING);
                return;
            }
            if (stacked)
            {
                auto& wrapper = widgets_[liveStack];
                *std::ranges::find(wrapper.childWidgetIds, collection.id) = renderer.id;
                if (wrapper.activeCategoryId == collection.id) wrapper.activeCategoryId = renderer.id;
                renderer.gridSpan = wrapper.gridSpan;
                renderer.gridCell = {};
                renderer.barPlacement = {};
                collection.nativeStorageSpan = released.nativeStorageSpan;
                collection.nativeStorageHidden = false;
                collection.nativePlacement = released.nativePlacement;
            }
            else renderer = std::move(released);
            collection.collectionRendererId.clear();
            if (widgetEngine_) widgetEngine_->UnloadWidget(boundRendererId);
            LayoutItems();
            RequestLayoutSave();
            return;
        }
        std::unordered_set<std::wstring> occupied;
        const auto releasedIndex = liveStack < widgets_.size() ? liveOwner : liveChild;
        GridSpan span = widgets_[releasedIndex].gridSpan;
        const GridCell preferred = renderer.gridCell;
        auto landing = FindFileGroupReleaseLanding(releasedIndex, preferred, occupied, &span);
        if (!landing)
        {
            GridCell freeCell;
            if (!FindDockReturnCell(occupied, preferred.pageId, 0, span, freeCell))
            {
                MessageBeep(MB_ICONWARNING);
                return;
            }
            landing = freeCell;
        }
        const DesktopWidget* retainedFrame = nullptr;
        if (liveStack < widgets_.size())
        {
            auto& wrapper = widgets_[liveStack];
            auto member = std::ranges::find(wrapper.childWidgetIds, collection.id);
            if (member == wrapper.childWidgetIds.end() ||
                std::ranges::find(wrapper.childWidgetIds, renderer.id) != wrapper.childWidgetIds.end()) return;
            *member = renderer.id;
            if (wrapper.activeCategoryId == collection.id)
                wrapper.activeCategoryId = renderer.id;
            retainedFrame = &wrapper;
        }
        else if (!IsGroupedWidget(collection) && collection.gridCell.pageId != kDockPageId)
            retainedFrame = &collection;
        if (retainedFrame)
        {
            const bool parkedLock = renderer.positionLocked;
            renderer.gridCell = retainedFrame->gridCell;
            renderer.gridSpan = retainedFrame->gridSpan;
            renderer.positionLocked = retainedFrame->positionLocked;
            collection.gridCell = *landing;
            collection.gridSpan = span;
            collection.positionLocked = parkedLock;
        }
        else
        {
            renderer.gridCell = *landing;
            renderer.gridSpan = span;
        }
        collection.collectionRendererId.clear();
        if (widgetEngine_) widgetEngine_->UnloadWidget(boundRendererId);
        LayoutItems();
        RequestLayoutSave();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (autoCollectPending && effectiveSourceIndex < widgets_.size() &&
        widgets_[effectiveSourceIndex].type == DesktopWidgetType::FileCategories)
    {
        // The submenu stays open for consecutive changes; collect and relayout
        // once after the menu session so the desktop does not rebuild under it.
        const auto sourceId = widgets_[effectiveSourceIndex].id;
        const auto sortId = widgets_[contentSortTargetIndex].id;
        auto categories = snowdesktop::control::Array();
        for (const auto& category : autoCollectCandidate.autoCollectCategoryIds)
            categories.array.push_back(snowdesktop::control::String(WideToUtf8(category)));
        (void)applyNativeSettings(snowdesktop::control::Object({
            {"autoCollect", snowdesktop::control::Boolean(autoCollectCandidate.autoCollect)},
            {"autoCollectCategoryIds", std::move(categories)}}));
        widgetIndex = FindWidgetIndexById(menuWidgetId);
        effectiveSourceIndex = FindWidgetIndexById(sourceId);
        contentSortTargetIndex = FindWidgetIndexById(sortId);
        if (widgetIndex >= widgets_.size() || effectiveSourceIndex >= widgets_.size()) return;
    }

    if (dockIconMenu && (command == kDockBeautifyIcon || command == kDockInheritIcon))
    {
        RestoreDesktopWindowLayer();
        const auto target = L"widget:" + menuWidgetId;
        if (command == kDockBeautifyIcon) OpenIconAppearance(target);
        else { snowdesktop::IconAppearanceRequest request; request.action = "inherit"; request.target = target; (void)EditIconAppearance(request); }
        return;
    }
    if (dockIconMenu && (command == kDockChooseIcon || command == kDockRestoreIcon))
    {
        RestoreDesktopWindowLayer();
        if (command == kDockChooseIcon) OpenDockIconLibrary(menuWidgetId);
        else if (!SetDockIconAsset(menuWidgetId, {}))
            snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("iconLibrary.saveFailed"), L"SnowDesktop", MB_OK | MB_ICONWARNING);
        return;
    }

    if (applyDockMenu)
    {
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        applyDockMenu();
        return;
    }

    if (command == kContextWidgetOpenComponentPanel && menuContract::ShouldOfferComponentPanelShortcut(luaMenuScope))
    {
        RestoreDesktopWindowLayer();
        ShowWidgetContextMenu(screenPoint, currentLuaOwner(),
            dockRenameAnchor, luaPoint, luaSurface, true);
        return;
    }

    if (command >= kContextLuaWidgetMenuFirst && command <= kContextLuaWidgetMenuLast)
    {
        // Finish restoring the desktop menu owner before dispatching the Lua
        // action. The action may synchronously open another interaction
        // surface (for example the logical-slot picker), which must keep the
        // focus it establishes.
        RestoreDesktopWindowLayer();
        if (!nativeLayer) RestoreInteractionInputFocus();
        size_t itemIndex = static_cast<size_t>(command - kContextLuaWidgetMenuFirst);
        if (itemIndex < luaMenuActions.size() && widgetEngine_ && currentLuaOwner() < widgets_.size())
        {
            widgetEngine_->InvokeMenu(luaWidgetId, luaMenuActions[itemIndex]);
            if (nativeLayer) RefreshNativeWidgets();
            else if (!floating) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    if (const auto* member = stackSwitch.MemberForCommand(command))
    {
        const bool touch = !snowdesktop::private_pointer::Active() &&
            snowdesktop::touch_input::IsCurrentTouchInput();
        if (nativeLayer)
        {
            SelectLuaStackMember(stackMenuId, *member);
            return;
        }
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        if (SelectLuaStackMember(stackMenuId, *member))
        {
            if (touch) SelectWidgetInteractionOwner(stackMenuId);
            UpdateLuaStackIndicator(lastMousePoint_, stackMenuId);
        }
        return;
    }

    if (command >= kContextWidgetDemoCategoryFirst && command <= kContextWidgetDemoCategoryLast)
    {
        std::string category;
        const auto selected = static_cast<size_t>(command - kContextWidgetDemoCategoryFirst);
        if (selected > 0 && selected <= snowdesktop::demo_collection_rules::kCategories.size())
            category = WideToUtf8(std::wstring(snowdesktop::demo_collection_rules::kCategories[selected - 1].id));
        (void)applyNativeSettings(snowdesktop::control::Object({{"demoIconCategory", snowdesktop::control::String(category)}}));
        RestoreDesktopWindowLayer(); RestoreInteractionInputFocus();
        return;
    }
    bool needsDesktopFocus = true;
    if (shellNewMenu && shellNewMenu->Contains(command))
    {
        InvokeNewMenuCommand(shellNewMenu->Context(), command, newItemDirectory);
        RequestShellRefresh();
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        return;
    }
    if (const auto sort = snowdesktop::sort_menu::ResolveCommand(command))
        SortWidgetContents(contentSortTargetIndex, sort->mode, sort->ascending);

    switch (command)
    {
    case kContextWidgetToggleSingleCellMode:
        if (widgets_[widgetIndex].IsProjectedStorage()) break;
        SelectWidgetOnly(widgetIndex);
        (void)applyNativeSettings(snowdesktop::control::Object({{"singleCellIconMode", snowdesktop::control::Boolean(!widgets_[widgetIndex].singleCellIconMode)}}));
        break;
    case kContextWidgetOpen:
    {
        // Complete the menu's focus handoff before a touch-opened popup
        // takes foreground so the generic menu cleanup cannot take it back.
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();

        const size_t target = FindWidgetIndexById(menuWidgetId);
        if (target >= widgets_.size() || widgets_[target].type != DesktopWidgetType::Collection)
            return;
        POINT clientPoint = screenPoint;
        if (!ScreenToClient(hwnd_, &clientPoint))
            return;
        // A different collection may have to wait for the existing close
        // animation. Retire input queued for the outgoing popup before
        // handing it a pending open.
        if (GetOpenPopupWidget())
            AdvanceFloatingPopupContentGeneration();
        const HWND touchReturnForeground = touchMenuCommand ? menuReturnForeground : nullptr;
        if (IsCollectionPopupInteractive() && GetOpenPopupWidget() == &widgets_[target])
        {
            // The explicit Open command retains an already visible collection.
            collectionPopupMenuReturnForeground_ = touchReturnForeground;
            UpdateFloatingPopupWindowBounds(false);
            return;
        }
        OpenCollectionPopupAt(target, clientPoint, L"", false, touchReturnForeground);
        return;
    }
    case kContextWidgetOpenFolder:
        needsDesktopFocus = false;
        if (widgets_[effectiveSourceIndex].type ==
                DesktopWidgetType::FolderMapping &&
            !widgets_[effectiveSourceIndex].sourceFolderPath.empty())
            shellLaunchWorker_.Enqueue(
                hwnd_, widgets_[effectiveSourceIndex].sourceFolderPath);
        break;
    case kContextPopupFan:
        if (canToggleFan())
            (void)applyNativeSettings(snowdesktop::control::Object({{"fanPopup", snowdesktop::control::Boolean(!widgets_[widgetIndex].fanPopup)}}));
        break;
    case kContextWidgetListColumnsFirst:
    case kContextWidgetListColumnsFirst + 1:
    case kContextWidgetListColumnsFirst + 2:
    case kContextWidgetListColumnsLast:
    case kContextWidgetToggleListMode:
    {
        const auto state = CaptureNativeWidgetSettings(menuWidgetId);
        if (command == kContextWidgetToggleListMode)
            (void)applyNativeSettings(snowdesktop::control::Object({{"listMode", snowdesktop::control::Boolean(!state.values.listMode)}}));
        else if (state.values.listMode)
            (void)applyNativeSettings(snowdesktop::control::Object({{"listColumns", snowdesktop::control::Number(static_cast<int>(command - kContextWidgetListColumnsFirst) + 1)}}));
        break;
    }
    case kContextWidgetDetailModified:
    case kContextWidgetDetailType:
    case kContextWidgetDetailSize:
    {
        const auto state = CaptureNativeWidgetSettings(menuWidgetId);
        if (!state.values.listMode) break;
        const auto* key = command == kContextWidgetDetailModified ? "detailShowModified" : command == kContextWidgetDetailType ? "detailShowType" : "detailShowSize";
        const bool enabled = command == kContextWidgetDetailModified ? state.values.detailShowModified : command == kContextWidgetDetailType ? state.values.detailShowType : state.values.detailShowSize;
        (void)applyNativeSettings(snowdesktop::control::Object({{key, snowdesktop::control::Boolean(!enabled)}}));
        break;
    }
    case kContextWidgetToggleDateGroup:
    {
        const auto state = CaptureNativeWidgetSettings(menuWidgetId);
        (void)applyNativeSettings(snowdesktop::control::Object({{"dateHeaders", snowdesktop::control::Boolean(!state.values.dateHeaders)}}));
        break;
    }
    case kContextWidgetToggleFileCategories:
    {
        const auto state = CaptureNativeWidgetSettings(menuWidgetId);
        (void)applyNativeSettings(snowdesktop::control::Object({{"showFileCategories", snowdesktop::control::Boolean(!state.values.showFileCategories)}}));
        break;
    }
    case kContextWidgetToggleSearchBox:
        (void)applyNativeSettings(snowdesktop::control::Object({{"showSearchBox", snowdesktop::control::Boolean(!widgets_[widgetIndex].showSearchBox)}}));
        break;
    case kContextWidgetManualCollect:
    {
        const auto state = CaptureNativeWidgetSettings(menuWidgetId);
        snowdesktop::control_settings::NativeWidgetSettingsPatch patch;
        patch.values = state.values; patch.collectNow = true;
        if (!ApplyNativeWidgetSettings(state, patch)) MessageBeep(MB_ICONWARNING);
        break;
    }
    case kContextWidgetRename:
    {
        RestoreDesktopWindowLayer();
        const auto beginRename = [this, menuWidgetId, dockRenameAnchor] {
            const auto index = FindWidgetIndexById(menuWidgetId);
            if (exitRequested_ || reloading_ || renameController_.IsActive() ||
                HasActiveContextMenuSession() || index >= widgets_.size() || !CanRenameWidget(widgets_[index]))
                return;
            if (ResolveLuaWidgetFrameOwner(widgets_[index]).barPlacement.Native())
            {
                if (customDesktopVisible_ || !nativeWidgets_ || !nativeWidgets_->WindowFor(menuWidgetId)) return;
                const auto anchor = GetStandaloneWidgetMoveHandleRect(widgets_[index]);
                renameController_.BeginWidget(index);
                if (!BeginAdjacentRename(widgets_[index].title, anchor, -1, RenameAnchorSide::Below))
                    renameController_.Reset();
                return;
            }
            SelectWidgetOnly(index);
            BeginRenameSelected(dockRenameAnchor);
        };
        if (!touchMenuCommand || !uiAnimationScheduler_.ScheduleOnce(
                snowdesktop::modern_menu::kTouchCommandEditorDelayMs, [beginRename](auto) { beginRename(); }))
            beginRename();
        return;
    }
    case kContextWidgetEdit:
        needsDesktopFocus = false;
        ShowWidgetEditorHost(currentLuaOwner());
        break;
    case kLuaStackRelease:
        (void)ReleaseLuaStackMember(stackMenuId, menuWidgetId);
        break;
    case kContextWidgetDelete:
        if (!stackMenuId.empty() && menuWidgetType == DesktopWidgetType::LuaScript)
            (void)RemoveLuaStackMember(stackMenuId, screenPoint, menuWidgetId);
        else DeleteWidgetFromContextMenu(menuWidgetId, menuPackageId, menuWidgetType, screenPoint);
        break;
    case kContextNewMenu:
        if (!newItemDirectory.empty())
        {
            ShowNewMenuAndInvoke(screenPoint, newItemDirectory, false,
                newItemTarget);
            RequestShellRefresh();
        }
        break;
    case kContextMoreCommand:
        needsDesktopFocus = false;
        if (effectiveSourceIndex < widgets_.size() &&
            widgets_[effectiveSourceIndex].type ==
                DesktopWidgetType::FolderMapping &&
            !widgets_[effectiveSourceIndex].
                sourceFolderPath.empty())
        {
            ShowShellContextMenuForPath(
                widgets_[effectiveSourceIndex].
                    sourceFolderPath, screenPoint);
        }
        break;
    case kContextWidgetShowOnHoverOn:
        if (snowdesktop::single_cell_widget::Supports(menuWidgetType))
        { (void)applyNativeSettings(snowdesktop::control::Object({{"showOnHoverOnly", snowdesktop::control::Boolean(true)}})); break; }
        const_cast<DesktopWidget&>(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex])).showOnHoverOnly = true;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, TRUE);
        break;
    case kContextWidgetToggleExpandOnHover:
        if (snowdesktop::single_cell_widget::Supports(menuWidgetType))
        { (void)applyNativeSettings(snowdesktop::control::Object({{"titleBarExpandOnHover", snowdesktop::control::Boolean(!widgets_[widgetIndex].titleBarExpandOnHover)}})); break; }
        if (snowdesktop::storage_title_bar::UsesTop(widgets_[widgetIndex],
                CurrentPersonalization().scrollableTitleBarOnTop))
        {
            auto& target = widgets_[widgetIndex];
            target.titleBarExpandOnHover = !target.titleBarExpandOnHover;
            UpdateWidgetHoverExpansion(lastMousePoint_);
            SaveLayoutSlots();
            InvalidateDragStaticScene();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        break;
    case kContextWidgetShowOnHoverOff:
        if (snowdesktop::single_cell_widget::Supports(menuWidgetType))
        { (void)applyNativeSettings(snowdesktop::control::Object({{"showOnHoverOnly", snowdesktop::control::Boolean(false)}})); break; }
        const_cast<DesktopWidget&>(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex])).showOnHoverOnly = false;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, TRUE);
        break;
    case kContextWidgetKeepWhenHiddenOn:
        if (snowdesktop::single_cell_widget::Supports(menuWidgetType))
        { (void)applyNativeSettings(snowdesktop::control::Object({{"keepWhenDesktopHidden", snowdesktop::control::Boolean(true)}})); break; }
        const_cast<DesktopWidget&>(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex])).keepWhenDesktopHidden = true;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, TRUE);
        break;
    case kContextWidgetKeepWhenHiddenOff:
        if (snowdesktop::single_cell_widget::Supports(menuWidgetType))
        { (void)applyNativeSettings(snowdesktop::control::Object({{"keepWhenDesktopHidden", snowdesktop::control::Boolean(false)}})); break; }
        const_cast<DesktopWidget&>(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex])).keepWhenDesktopHidden = false;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, TRUE);
        break;
    case kContextWidgetToggleLock:
    {
        if (!canLock) break;
        const auto index = FindWidgetIndexById(stackMenuId.empty() ? menuWidgetId : stackMenuId);
        if (index >= widgets_.size()) break;
        auto& frame = widgets_[index];
        if (frame.gridCell.pageId == kDockPageId || frame.barPlacement.ReplacesDesktop() ||
            IsGroupedWidget(frame) || frame.positionLocked == lockRequested) break;
        if (snowdesktop::single_cell_widget::Supports(frame.type))
        {
            (void)applyNativeSettings(snowdesktop::control::Object({
                {"positionLocked", snowdesktop::control::Boolean(lockRequested)}}));
            break;
        }
        const auto frameId = frame.id;
        frame.positionLocked = lockRequested;
        const bool saved = SaveLayoutSlots();
        const auto live = FindWidgetIndexById(frameId);
        if (live >= widgets_.size()) break;
        if (!saved) widgets_[live].positionLocked = !lockRequested;
        InvalidateDragStaticScene();
        const auto* active = ResolveDesktopStackMember(widgets_[live]);
        const auto& surface = active && SupportsStorageRenderer(active->type) ? *active : widgets_[live];
        if (!QueueDesktopWidgetComposition(surface.id)) InvalidateRect(hwnd_, &surface.bounds, FALSE);
        break;
    }
    case kContextWidgetPrivacyModeOn:
        (void)applyNativeSettings(snowdesktop::control::Object({{"privacyMode", snowdesktop::control::Boolean(true)}}));
        break;
    case kContextWidgetPrivacyModeOff:
        (void)applyNativeSettings(snowdesktop::control::Object({{"privacyMode", snowdesktop::control::Boolean(false)}}));
        break;
    case kContextWidgetToggleLargeFolderTitleless:
        (void)applyNativeSettings(snowdesktop::control::Object({{"largeFolderTitleless", snowdesktop::control::Boolean(!widgets_[widgetIndex].largeFolderTitleless)}}));
        break;
    case kContextWidgetToggleCollectionMode:
        (void)applyNativeSettings(snowdesktop::control::Object({{"scrollContainerMode", snowdesktop::control::Boolean(!widgets_[widgetIndex].scrollContainerMode)}}));
        break;
    default:
        if (clipboardTarget) HandleClipboardMenuCommand(command, *clipboardTarget);
        break;
    }
    RestoreDesktopWindowLayer();
    if (needsDesktopFocus)
        RestoreInteractionInputFocus();
}

// Tray implementation lives in app_tray.cpp.
