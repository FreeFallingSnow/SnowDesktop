#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/menus/bar_monitor_visibility_menu.h"
#include "app/menus/bar_display_mode_menu.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "settings/settings_snapshot.h"
#include "common/utils.h"
#include "settings/settings_controller.h"
#include "dock/dock_settings.h"
#include "shell/power_user_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "settings/bar_settings_rules.h"
#include "dock/dock_settings_rules.h"
#include "dock/dock_drop_model.h"
#include "dock_platform_helpers.h"
#include "dock_running_app_pin_rules.h"
#include "dock_running_launch.h"
#include "dock_explorer_pin.h"
#include "app/shell/shell_icon_request.h"
#include "desktop/desktop_source.h"
#include "desktop/desktop_style_presets.h"
#include "layout/logical_slot_picker_rules.h"
#include "steam/steam_entitlement.h"
#include <algorithm>
#include <commctrl.h>

// Dock and running-application context menus.

namespace
{
constexpr UINT kDockStatusBarSettingsCommand = 1;
constexpr UINT kDockTaskManagerCommand = 2;
constexpr UINT kDockAddSeparator = 41896;
constexpr UINT kDockRemoveSeparator = 41897;
constexpr UINT kDockFreeItemOrder = 41898;
constexpr UINT kDockMinimizeWindowsIntoApplicationIcon = 41899;
constexpr UINT kDockEdgeSpread = 41937, kDockEdgeCenter = 41938, kDockRunningArea = 41939;
constexpr UINT kDockShowWindowTitles = 41940;
constexpr UINT kDockWindowTitleScope = 41941;
constexpr UINT kDockMultiIsland = 41942, kDockSingleIsland = 41943;
constexpr UINT kDockRunningAreaScope = 41944, kDockRunningAreaAll = 41945, kDockRunningAreaCurrent = 41946;
constexpr UINT kMergedCenterWidthScaleFirst = 41950;
constexpr UINT kDockScaleFirst = 41840;
constexpr int kDockScalePercent[]{50, 75, 100, 125, 150, 175, 200};
constexpr UINT kMergedDockScaleFirst = 41850;
constexpr UINT kMergedBarHeightFirst = 41860;
constexpr int kMergedBarHeights[]{32, 40, 48, 56, 64, 72, 80, 96};
constexpr UINT kDockRevealGestureFirst = 41870;
constexpr UINT kDockReserveDesktop = 41872;
constexpr UINT kDockDisplayModeFirst = 41960;
constexpr UINT kDockStartButton = 41874;
constexpr UINT kDockQuickSearchButton = 41875;
constexpr UINT kDockStartIcon = 41876, kDockSearchIcon = 41877;
constexpr UINT kDockStartRestoreIcon = 41878, kDockSearchRestoreIcon = 41879;
constexpr UINT kDockStartBeautify = 41890, kDockStartInherit = 41891;
constexpr UINT kDockSearchBeautify = 41892, kDockSearchInherit = 41893;
constexpr UINT kDockStartIconBorder = 41894, kDockSearchIconBorder = 41895;
constexpr UINT kDesktopStyleFirst = 41880;
constexpr wchar_t const* kDesktopStyles[]{L"native", L"taskbar-dock", L"island", L"merged", L"side"};
constexpr char const* kDesktopStyleLabels[]{"settings.desktopStyle.native.title", "settings.desktopStyle.taskbar-dock.title",
    "settings.desktopStyle.island.title", "settings.desktopStyle.merged.title", "settings.desktopStyle.side.title"};
constexpr char const* kDesktopStyleAnimations[]{nullptr, nullptr, "settings.desktopStyle.island.animations",
    "settings.desktopStyle.merged.animations", "settings.desktopStyle.side.animations"};
static_assert(std::size(kDesktopStyles) == std::size(kDesktopStyleLabels) &&
    std::size(kDesktopStyles) == std::size(kDesktopStyleAnimations));

bool DockSettingsContainsCommand(HMENU menu, UINT command)
{
    const int count = GetMenuItemCount(menu);
    for (int index = 0; index < count; ++index)
    {
        if (const auto child = GetSubMenu(menu, index))
        {
            if (DockSettingsContainsCommand(child, command)) return true;
        }
        else if (GetMenuItemID(menu, index) == command) return true;
    }
    return false;
}

int ChooseBarMenuAction(HWND owner, const wchar_t* title, const wchar_t* message,
    const wchar_t* accept, const wchar_t* cancel, const wchar_t* shared = nullptr)
{
    std::vector<TASKDIALOG_BUTTON> buttons{{IDYES, accept}};
    if (shared) buttons.push_back({IDNO, shared});
    buttons.push_back({IDCANCEL, cancel});
    POINT anchor{};
    snowdesktop::private_pointer::CursorPosition(&anchor);
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    dialog.pszWindowTitle = L"SnowDesktop";
    dialog.pszMainInstruction = title;
    dialog.pszContent = message;
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons.data();
    dialog.nDefaultButton = IDCANCEL;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&anchor);
    dialog.pfCallback = +[](HWND window, UINT notification, WPARAM, LPARAM, LONG_PTR data) -> HRESULT {
        if (notification == TDN_CREATED)
        {
            const auto point = *reinterpret_cast<const POINT*>(data);
            MONITORINFO monitor{sizeof(monitor)};
            RECT bounds{};
            UINT flags = SWP_NOSIZE | SWP_SHOWWINDOW;
            int x = 0, y = 0;
            if (GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor) && GetWindowRect(window, &bounds))
            {
                x = monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - bounds.right + bounds.left) / 2;
                y = monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - bounds.bottom + bounds.top) / 2;
            }
            else flags |= SWP_NOMOVE;
            SetWindowPos(window, HWND_TOPMOST, x, y, 0, 0, flags);
            snowdesktop::private_pointer::SetInputForeground(window);
        }
        return S_OK;
    };
    int selected = IDCANCEL;
    return SUCCEEDED(snowdesktop::operation_feedback::ShowTaskDialog(&dialog, &selected, nullptr, nullptr)) ? selected : IDCANCEL;
}

bool ConfirmBarMenuAction(HWND owner, const wchar_t* title, const wchar_t* message,
    const wchar_t* accept, const wchar_t* cancel)
{
    return ChooseBarMenuAction(owner, title, message, accept, cancel) == IDYES;
}
}

bool snowdesktop::BarMonitorVisibilityMenu::Toggle(
    UINT command, std::vector<modern_menu::Item>& items, SettingsController* controller)
{
    if (!Handles(command)) return false;
    const auto snapshot = controller ? controller->Snapshot() : nullptr;
    if (!snapshot) return true;
    const auto& values = snapshot->values;
    const bool dock = firstCommand_ == kDockMonitorVisibilityFirst;
    const auto& bar = values.general.statusBar;
    const bool enabled = dock ? values.general.dockEnabled : bar.enabled;
    const int current = !enabled ? 0 : dock
        ? BarMonitorVisibility(values.dock.monitorScope, values.dock.monitorVisibility)
        : BarMonitorVisibility(bar.monitorScope, bar.monitorVisibility);
    SettingsHostActions::Request request;
    using Action = SettingsHostActions::Action;
    request.action = dock ? Action::SetDockMonitorVisibility : Action::SetStatusBarMonitorVisibility;
    request.barMonitorVisibility = current ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(command - firstCommand_));
    // Hiding the Dock on its last selected display explicitly turns it off.
    request.boolValue = dock && request.barMonitorVisibility == 0;
    auto result = controller->InvokeHostAction(request);
    if (result.Succeeded()) result = controller->FlushPending();
    if (!result.Succeeded())
    {
        MessageBeep(MB_ICONWARNING);
        return true;
    }
    selected_ = request.barMonitorVisibility;
    modern_menu::VisitItems(items, [&](auto& item) {
        if (!Handles(item.command)) return;
        const UINT index = item.command - firstCommand_;
        item.label = Label(index, IsVisible(index));
    });
    return true;
}

bool DesktopApp::BarMonitorOverrideAvailable() const
{
    return steamEntitlementService_ && steamEntitlementService_->Current().bridgeAvailable;
}

bool DesktopApp::CanEditBarMonitorOverrides() const
{
    return BarMonitorOverrideAvailable() && steamEntitlementService_->Current().registered;
}

DesktopApp::BarMonitorEditTarget DesktopApp::ConfirmBarMonitorOverride(HMONITOR monitor,
    BarMonitorRole role, bool inherited, const wchar_t* setting, bool allowShared, const wchar_t* sharedLabel)
{
    using Target = BarMonitorEditTarget;
    if (role == BarMonitorRole::First) return Target::Shared;
    if (!BarMonitorOverrideAvailable()) return Target::Cancel;
    int selected = IDYES;
    if (inherited)
    {
        const bool last = role == BarMonitorRole::Last;
        const auto count = std::ranges::count_if(barMonitorRoles_, [role](const auto& entry) {
            return entry.second == role;
        });
        const std::wstring message = last ? std::wstring(setting) :
            std::wstring(setting) + L"\n" + _LFW("settings.bar.monitorOverrides.otherCount", std::to_wstring(count));
        selected = ChooseBarMenuAction(hwnd_,
            _LW(last ? "settings.bar.monitorOverrides.lastPrompt" : "settings.bar.monitorOverrides.otherPrompt"),
            message.c_str(),
            _LW(last ? "settings.bar.monitorOverrides.applyLast" : "settings.bar.monitorOverrides.applyOther"),
            _LW("settings.dialog.cancel"),
            allowShared ? (sharedLabel ? sharedLabel : _LW("settings.bar.monitorOverrides.applyShared")) : nullptr);
    }
    if (BarRoleForMonitor(monitor) != role) return Target::Cancel;
    if (selected == IDNO && allowShared) return Target::Shared;
    if (selected != IDYES) return Target::Cancel;
    if (CanEditBarMonitorOverrides()) return Target::Independent;
    if (BarMonitorOverrideAvailable())
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
            snowdesktop::SettingsPage::General, "general.advancedFeatures.unlockRequired"));
    return Target::Cancel;
}

HMENU DesktopApp::CreateDockContextMenu(bool includeStatusBar, HMONITOR monitor,
    HMENU* mergedPositionMenu, bool mergedItemMenu)
{
    using namespace snowdesktop::menu_fluent_glyphs;
    const auto role = BarRoleForMonitor(monitor);
    const auto layout = DockLayoutForMonitor(monitor);
    const bool canShowLayout = role == BarMonitorRole::First || BarMonitorOverrideAvailable();
    HMENU menu = CreatePopupMenu();
    HMENU positionMenu = CreatePopupMenu();
    HMENU layoutMenu = CreatePopupMenu();
    HMENU monitorMenu = CreatePopupMenu();
    HMENU scaleMenu = CreatePopupMenu();
    HMENU revealMenu = CreatePopupMenu();
    HMENU independentMenu = includeStatusBar ? CreatePopupMenu() : menu;
    if (!menu || !positionMenu || !layoutMenu || !monitorMenu || !scaleMenu || !revealMenu || !independentMenu)
    {
        if (positionMenu) DestroyMenu(positionMenu);
        if (layoutMenu) DestroyMenu(layoutMenu);
        if (monitorMenu) DestroyMenu(monitorMenu);
        if (scaleMenu) DestroyMenu(scaleMenu);
        if (revealMenu) DestroyMenu(revealMenu);
        if (includeStatusBar && independentMenu) DestroyMenu(independentMenu);
        if (menu) DestroyMenu(menu);
        return nullptr;
    }

    const auto addChoice = [&](HMENU target, UINT command, const wchar_t* title,
                              bool selected, const wchar_t* glyph = nullptr) {
        std::wstring label = title;
        if (selected) { label += L"\t"; label += _LW("statusBar.menu.current"); }
        AppendMenuW(target, MF_STRING, command, label.c_str());
        if (glyph) SetMenuItemIcon(target, command, glyph, MenuIconFont::FluentRegular);
    };
    const auto addDesktopStyles = [&](HMENU parent) {
        const HMENU styles = CreatePopupMenu();
        if (!styles) return;
        if (!AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(styles), _LW("settings.desktopStyle.title")))
        { DestroyMenu(styles); return; }
        SetMenuItemIcon(parent, reinterpret_cast<UINT_PTR>(styles), L"\U000F06AA", MenuIconFont::FluentRegular); // window_brush_20
        using Icon = snowdesktop::menu_icon::BuiltinIcon;
        constexpr Icon icons[]{Icon::StyleNative, Icon::StyleCompanion, Icon::StyleIsland, Icon::StyleMerged, Icon::StyleSide};
        static_assert(std::size(icons) == std::size(kDesktopStyles));
        for (UINT index = 0; index < std::size(kDesktopStyles); ++index)
        {
            AppendMenuW(styles, MF_STRING, kDesktopStyleFirst + index, _LW(kDesktopStyleLabels[index]));
            SetMenuItemIcon(styles, kDesktopStyleFirst + index, L"\uE4D0", MenuIconFont::FluentRegular, icons[index]);
        }
    };
    addChoice(positionMenu, kContextDockPositionBottom, _LW("app.dock.bottom"), layout.position == DockPosition::Bottom, L"\uF148");
    addChoice(positionMenu, kContextDockPositionTop, _LW("app.dock.top"), layout.position == DockPosition::Top, L"\uF19B");
    addChoice(positionMenu, kContextDockPositionLeft, _LW("app.dock.left"), layout.position == DockPosition::Left, L"\uF15B");
    addChoice(positionMenu, kContextDockPositionRight, _LW("app.dock.right"), layout.position == DockPosition::Right, L"\uF181");
    addChoice(layoutMenu, kContextDockLayoutIsland, _LW("app.dock.island"), false, L"\uE4D0"); // dock_20
    AppendMenuW(layoutMenu, MF_STRING, kDockMultiIsland, _LW("settings.dock.multiIsland"));
    AppendMenuW(layoutMenu, MF_STRING, kDockSingleIsland, _LW("settings.dock.singleIsland"));
    SetMenuItemInlineAction(layoutMenu, kContextDockLayoutIsland, kDockMultiIsland);
    SetMenuItemInlineAction(layoutMenu, kDockMultiIsland, kDockMultiIsland, true, false, true);
    SetMenuItemInlineAction(layoutMenu, kDockSingleIsland, kDockMultiIsland, true, false, true);
    addChoice(layoutMenu, kContextDockLayoutEdge, _LW("app.dock.edge"), false, L"\uE8AC"); // panel_bottom_20
    AppendMenuW(layoutMenu, MF_STRING, kDockEdgeSpread, _LW("settings.dock.edgeSpread"));
    AppendMenuW(layoutMenu, MF_STRING, kDockEdgeCenter, _LW("settings.dock.edgeCenter"));
    SetMenuItemInlineAction(layoutMenu, kContextDockLayoutEdge, kDockEdgeSpread);
    SetMenuItemInlineAction(layoutMenu, kDockEdgeSpread, kDockEdgeSpread, true, false, true);
    SetMenuItemInlineAction(layoutMenu, kDockEdgeCenter, kDockEdgeSpread, true, false, true);
    if (layout.edgeAttached)
        CheckMenuItem(layoutMenu, layout.edgeCentered ? kDockEdgeCenter : kDockEdgeSpread, MF_BYCOMMAND | MF_CHECKED);
    else
        CheckMenuItem(layoutMenu, layout.singleIsland ? kDockSingleIsland : kDockMultiIsland, MF_BYCOMMAND | MF_CHECKED);

    if (canShowLayout)
    {
        AppendMenuW(independentMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(positionMenu), _LW("app.dock.position"));
        AppendMenuW(independentMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(layoutMenu), _LW("app.dock.layout"));
    }
    if (canShowLayout) AppendMenuW(independentMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(scaleMenu), _LW("app.settings.dock_thickness"));
    AppendMenuW(independentMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(monitorMenu), _LW("settings.dock.monitor"));
    if (!includeStatusBar || canShowLayout) AppendMenuW(independentMenu, MF_SEPARATOR, 0, nullptr);
    const bool edgeRevealEnabled = snowdesktop::dock_settings_rules::IsFloatingEdgeSwipeEnabled(
        layout.showOnlyWhenSummoned, dockSettings_.floatingEdgeSwipeEnabled);
    const HMENU revealParent = includeStatusBar && !edgeRevealEnabled ? independentMenu : menu;
    AppendMenuW(revealParent, MF_POPUP,
        reinterpret_cast<UINT_PTR>(revealMenu), _LW("settings.dock.edgeRevealGesture"));
    addChoice(revealMenu, kDockRevealGestureFirst, _LW("settings.dock.gestureSwipe"),
        dockSettings_.edgeRevealGesture == 0, kBarEdgeGesture);
    addChoice(revealMenu, kDockRevealGestureFirst + 1, _LW("settings.dock.gestureHover"),
        dockSettings_.edgeRevealGesture == 1, kBarHover);
    snowdesktop::BarMonitorVisibilityMenu(snowdesktop::kDockMonitorVisibilityFirst, generalSettings_.dockEnabled,
        dockSettings_.monitorScope, dockSettings_.monitorVisibility).Append(monitorMenu);
    for (UINT index = 0; index < std::size(kDockScalePercent); ++index)
    {
        const auto label = std::to_wstring(kDockScalePercent[index]) + L"%";
        addChoice(scaleMenu, kDockScaleFirst + index, label.c_str(),
            std::abs(layout.thicknessScale * 100 - kDockScalePercent[index]) < .5f);
    }
    auto toggleLabel = [](const wchar_t* title, bool enabled) {
        std::wstring label = title;
        label += L"\t";
        label += enabled
            ? _LW("app.interact.on")
            : _LW("app.interact.off");
        return label;
    };
    std::vector<std::pair<UINT_PTR, const wchar_t*>> dockActionIcons;
    const auto addToggle = [&](HMENU target, UINT command, const wchar_t* title, bool enabled,
                               const wchar_t* glyph, bool available = true, bool visibility = false) {
        const auto label = visibility ? std::wstring(title) + L"\t" +
            _LW(enabled ? "app.interact.shown" : "app.interact.hidden") : toggleLabel(title, enabled);
        AppendMenuW(target, MF_STRING | (available ? 0 : MF_GRAYED), command, label.c_str());
        if (target == menu) dockActionIcons.emplace_back(command, glyph);
        else SetMenuItemIcon(target, command, glyph, MenuIconFont::FluentRegular);
    };
    if (canShowLayout)
    {
        const UINT keepToggleCommand = layout.keepWhenDesktopHidden
            ? kContextDockKeepWhenHiddenOff : kContextDockKeepWhenHiddenOn;
        if (const auto modes = snowdesktop::AppendBarDisplayModeMenu(menu, kDockDisplayModeFirst, snowdesktop::GetBarDisplayMode(layout)))
            dockActionIcons.emplace_back(reinterpret_cast<UINT_PTR>(modes), L"\uE5F2");
        addToggle(menu, keepToggleCommand, _LW("app.dock.keep_when_hidden"),
            layout.keepWhenDesktopHidden, kKeepWhenDesktopHidden);
        addToggle(menu, kDockReserveDesktop, _LW("settings.dock.allowDesktopContentOverlap"),
            !layout.allowDesktopContentOverlap, L"\uE490", !layout.showOnlyWhenSummoned); // desktop_edit_20
    }
    if (revealParent == menu || canShowLayout) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const auto addIconPersonalization = [&](UINT change, UINT restore, const wchar_t* target,
        const wchar_t* title, UINT border, bool withBorder) {
        const HMENU submenu=CreatePopupMenu(); if(!submenu)return submenu;
        AppendMenuW(submenu,MF_STRING,change,_LW("iconLibrary.change"));
        AppendMenuW(submenu,MF_STRING | (iconOverrides_.contains(target)?0:MF_GRAYED),restore,_LW("iconLibrary.restore"));
        SetMenuItemIcon(submenu,change,L"\uF489",MenuIconFont::FluentRegular);
        SetMenuItemIcon(submenu,restore,L"\uF19A",MenuIconFont::FluentRegular);
        const UINT beauty = change == kDockStartIcon ? kDockStartBeautify : kDockSearchBeautify;
        AppendMenuW(submenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(submenu, MF_STRING, beauty, _LW("iconAppearance.edit"));
        SetMenuItemIcon(submenu, beauty, L"\uF592", MenuIconFont::FluentRegular);
        if (iconAppearanceOverrides_.contains(target))
        {
            AppendMenuW(submenu, MF_STRING, beauty + 1, _LW("iconAppearance.inherit"));
            SetMenuItemIcon(submenu, beauty + 1, L"\uF19A", MenuIconFont::FluentRegular);
        }
        if (!iconOverrides_.contains(target) && !ResolveIconAppearance(target).enabled)
            addToggle(submenu, border, _LW("app.dock.add_icon_border"), withBorder,
                snowdesktop::menu_fluent_glyphs::kIconBorder);
        const auto label = std::wstring(title) + L"\t" + _LW("iconLibrary.personalize");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), label.c_str());
        return submenu;
    };
    const auto startIconMenu = addIconPersonalization(kDockStartIcon, kDockStartRestoreIcon,
        L"control:start", _LW("app.dock.start_button"), kDockStartIconBorder, dockSettings_.startIconBorder);
    if (startIconMenu) AppendMenuW(menu, MF_STRING, kDockStartButton,
        _LW(dockSettings_.showWindowsButton ? "app.interact.shown" : "app.interact.hidden"));
    else addToggle(menu, kDockStartButton, _LW("app.dock.start_button"), dockSettings_.showWindowsButton,
        L"\uF133", true, true);
    const auto searchIconMenu = addIconPersonalization(kDockSearchIcon, kDockSearchRestoreIcon,
        L"control:search", _LW("app.dock.quick_search"), kDockSearchIconBorder, dockSettings_.quickSearchIconBorder);
    if (searchIconMenu) AppendMenuW(menu, MF_STRING, kDockQuickSearchButton,
        _LW(dockSettings_.showQuickSearchButton ? "app.interact.shown" : "app.interact.hidden"));
    else addToggle(menu, kDockQuickSearchButton, _LW("app.dock.quick_search"), dockSettings_.showQuickSearchButton,
        L"\uF68F", true, true); // search_20
    if (canShowLayout) addToggle(menu, kContextDockShowFrequentItems, _LW("app.dock.show_frequent"),
        layout.showFrequentItems, layout.showFrequentItems ? kShowFrequent : kHideFrequent);
    addToggle(menu, kContextDockSingleClickLaunch, _LW("app.dock.single_click_launch"),
        dockSettings_.singleClickLaunchItems, L"\uE445"); // cursor_click_20
    addToggle(menu, kDockFreeItemOrder, _LW("settings.dock.freeItemOrder"),
        dockSettings_.freeItemOrder, L"\uF18D", settingsController_ != nullptr); // arrow_swap_20_regular
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (role != BarMonitorRole::First && (canShowLayout || !layout.showRunningArea))
        addToggle(menu, kDockRunningArea, _LW("settings.dock.showRunningArea"),
            layout.showRunningArea, L"\uF8BC", settingsController_ != nullptr, true); // window_multiple_20
    const auto runningAreaFlags = MF_STRING | (settingsController_ ? 0 : MF_GRAYED);
    const auto runningAreaLabel = std::wstring(_LW("settings.dock.runningAreaScope")) + L"\t";
    AppendMenuW(menu, runningAreaFlags, kDockRunningAreaScope, runningAreaLabel.c_str());
    AppendMenuW(menu, runningAreaFlags | (dockSettings_.runningAreaCurrentMonitorOnly ? 0 : MF_CHECKED),
        kDockRunningAreaAll, _LW("settings.dock.runningAreaScope.all"));
    AppendMenuW(menu, runningAreaFlags | (dockSettings_.runningAreaCurrentMonitorOnly ? MF_CHECKED : 0),
        kDockRunningAreaCurrent, _LW("settings.dock.runningAreaScope.current"));
    dockActionIcons.emplace_back(kDockRunningAreaScope, kBarDisplayScope);
    const auto windowTitleFlags = MF_STRING | (settingsController_ ? 0 : MF_GRAYED);
    const auto windowTitlesLabel = toggleLabel(_LW("settings.dock.showWindowTitles"), dockSettings_.showWindowTitles);
    AppendMenuW(menu, windowTitleFlags, kDockShowWindowTitles, windowTitlesLabel.c_str());
    AppendMenuW(menu, windowTitleFlags, kDockWindowTitleScope,
        _LW(dockSettings_.windowTitlesOnlyMultiple ? "settings.dock.windowTitles.multiple" : "settings.dock.windowTitles.all"));
    dockActionIcons.emplace_back(kDockShowWindowTitles, L"\uE05E"); // app_title_20
    addToggle(menu, kDockMinimizeWindowsIntoApplicationIcon,
        _LW("settings.dock.minimizeWindowsIntoApplicationIcon"), dockSettings_.minimizeWindowsIntoApplicationIcon,
        L"\uF165", settingsController_ != nullptr); // arrow_minimize_20_regular

    if (!includeStatusBar)
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        addDesktopStyles(menu);
        AppendBarAddWidgetMenu(menu);
        AppendMenuW(menu, MF_STRING, kContextDockDetailedSettings, _LW("app.dock.detailed"));
        SetMenuItemIcon(menu, kContextDockDetailedSettings, L"\uF6A9", MenuIconFont::FluentRegular);
    }
    if (canShowLayout)
    {
        SetMenuItemIcon(independentMenu, reinterpret_cast<UINT_PTR>(positionMenu), kBarPosition, MenuIconFont::FluentRegular);
        SetMenuItemIcon(independentMenu, reinterpret_cast<UINT_PTR>(layoutMenu), L"\U000F0A29", MenuIconFont::FluentRegular); // layout_dynamic_20
        SetMenuItemIcon(independentMenu, reinterpret_cast<UINT_PTR>(scaleMenu), L"\uF66C", MenuIconFont::FluentRegular); // resize_20
    }
    else
    {
        DestroyMenu(positionMenu);
        DestroyMenu(layoutMenu);
        DestroyMenu(scaleMenu);
    }
    SetMenuItemIcon(independentMenu, reinterpret_cast<UINT_PTR>(monitorMenu), kBarDisplayScope, MenuIconFont::FluentRegular);
    if (revealParent != menu)
        SetMenuItemIcon(revealParent, reinterpret_cast<UINT_PTR>(revealMenu), kBarEdgeGesture, MenuIconFont::FluentRegular);
    const auto bindFinalDockPresentation = [&] {
        // The merged bar inserts rows before the Dock actions. Both icons and
        // inline groups are stored by position and must use the final indices.
        SetMenuItemInlineAction(menu, kDockShowWindowTitles, kDockShowWindowTitles, false, false, true);
        SetMenuItemInlineAction(menu, kDockWindowTitleScope, kDockShowWindowTitles, true, false, true);
        SetMenuItemInlineAction(menu, kDockRunningAreaScope, kDockRunningAreaScope);
        SetMenuItemInlineAction(menu, kDockRunningAreaAll, kDockRunningAreaScope, true, false, true);
        SetMenuItemInlineAction(menu, kDockRunningAreaCurrent, kDockRunningAreaScope, true, false, true);
        SetMenuItemInlineAction(menu, kDockStartButton, kDockStartButton, startIconMenu != nullptr, false, startIconMenu != nullptr);
        if (startIconMenu)
        {
            SetMenuItemInlineAction(menu, reinterpret_cast<UINT_PTR>(startIconMenu), kDockStartButton);
            SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(startIconMenu), L"\uF133", MenuIconFont::FluentRegular);
        }
        SetMenuItemInlineAction(menu, kDockQuickSearchButton, kDockQuickSearchButton, searchIconMenu != nullptr, false, searchIconMenu != nullptr);
        if (searchIconMenu)
        {
            SetMenuItemInlineAction(menu, reinterpret_cast<UINT_PTR>(searchIconMenu), kDockQuickSearchButton);
            SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(searchIconMenu), L"\uF68F", MenuIconFont::FluentRegular);
        }
        for (const auto& [command, glyph] : dockActionIcons)
            SetMenuItemIcon(menu, command, glyph, MenuIconFont::FluentRegular);
        if (revealParent == menu)
            SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(revealMenu), kBarEdgeGesture, MenuIconFont::FluentRegular);
    };
    if (includeStatusBar)
    {
        const HMENU root = CreatePopupMenu();
        if (!root) { DestroyMenu(menu); DestroyMenu(independentMenu); return nullptr; }
        AppendMenuW(root, MF_STRING, kDockTaskManagerCommand, _LW("statusBar.taskManager"));
        AppendMenuW(root, MF_SEPARATOR, 0, nullptr);
        // Dock actions belong directly to the merged bar's settings level.
        const HMENU mergedMenu = menu;
        if (!AppendMenuW(root, MF_POPUP, reinterpret_cast<UINT_PTR>(mergedMenu), _LW("settings.bars.mergedBar")))
        { DestroyMenu(menu); DestroyMenu(independentMenu); DestroyMenu(root); return nullptr; }
        SetMenuItemIcon(root, kDockTaskManagerCommand, L"\uE49D", MenuIconFont::FluentRegular);
        SetMenuItemIcon(root, reinterpret_cast<UINT_PTR>(mergedMenu), kMergedBar, MenuIconFont::FluentRegular);
        if (!mergedItemMenu)
        {
            AppendBarAddWidgetMenu(root);
            addDesktopStyles(root);
        }
        UINT firstGroupCount = 0;
        const auto insertMergedSubmenu = [&](const char* label, const wchar_t* glyph) -> HMENU {
            const HMENU child = CreatePopupMenu();
            if (!child) return nullptr;
            if (!InsertMenuW(mergedMenu, firstGroupCount, MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(child), _LW(label)))
            { DestroyMenu(child); return nullptr; }
            ++firstGroupCount;
            SetMenuItemIcon(mergedMenu, reinterpret_cast<UINT_PTR>(child), glyph, MenuIconFont::FluentRegular);
            return child;
        };
        const HMENU edgeMenu = mergedPositionMenu && canShowLayout
            ? insertMergedSubmenu("statusBar.position", kBarPosition) : nullptr;
        const HMENU heightMenu = insertMergedSubmenu("settings.bars.height", L"\uF66C"); // resize_20
        const HMENU widthMenu = insertMergedSubmenu("settings.bars.centerWidth", L"\uF66C"); // resize_20
        const HMENU iconMenu = insertMergedSubmenu("settings.bars.iconSize", L"\uF462"); // grid_20
        if (!heightMenu || !widthMenu || !iconMenu || (mergedPositionMenu && canShowLayout && !edgeMenu))
        { DestroyMenu(independentMenu); DestroyMenu(root); return nullptr; }
        InsertMenuW(mergedMenu, firstGroupCount, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        for (UINT index = 0; index < std::size(kMergedBarHeights); ++index)
        {
            const auto label = std::to_wstring(kMergedBarHeights[index]);
            addChoice(heightMenu, kMergedBarHeightFirst + index, label.c_str(),
                dockSettings_.mergedBarHeight == kMergedBarHeights[index]);
        }
        for (UINT index = 0; index < std::size(kDockScalePercent); ++index)
        {
            const auto label = std::to_wstring(kDockScalePercent[index]) + L"%";
            addChoice(widthMenu, kMergedCenterWidthScaleFirst + index, label.c_str(),
                dockSettings_.mergedCenterWidthScalePercent == kDockScalePercent[index]);
        }
        for (UINT index = 0; index < 3; ++index)
        {
            const auto label = std::to_wstring(kDockScalePercent[index]) + L"%";
            addChoice(iconMenu, kMergedDockScaleFirst + index, label.c_str(),
                std::abs(dockSettings_.mergedIconScale * 100 - kDockScalePercent[index]) < .5f);
        }
        if (mergedItemMenu)
        {
            AppendMenuW(mergedMenu, MF_SEPARATOR, 0, nullptr);
            addDesktopStyles(mergedMenu);
        }
        AppendMenuW(mergedMenu, MF_SEPARATOR, 0, nullptr);
        if (!AppendMenuW(mergedMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(independentMenu), _LW("app.settings.dock_bar")))
        { DestroyMenu(independentMenu); DestroyMenu(root); return nullptr; }
        SetMenuItemIcon(mergedMenu, reinterpret_cast<UINT_PTR>(independentMenu), kDockBar, MenuIconFont::FluentRegular);
        bindFinalDockPresentation();
        if (mergedPositionMenu) *mergedPositionMenu = edgeMenu;
        return root;
    }
    bindFinalDockPresentation();
    return menu;
}

HMENU DesktopApp::AppendBarSettingsSubmenu(HMENU parent, HMENU settings, AddWidgetSurface surface)
{
    if (!settings) return nullptr;
    using namespace snowdesktop::menu_fluent_glyphs;
    const int count = GetMenuItemCount(parent);
    const char* labelKey = "winx.dockSettings";
    const wchar_t* glyph = kDockBar;
    if (surface == AddWidgetSurface::MergedBar)
    {
        labelKey = "settings.bars.mergedBar";
        glyph = kMergedBar;
    }
    else if (surface == AddWidgetSurface::StatusBar)
    {
        labelKey = "settings.nav.statusBar";
        glyph = kStatusBar;
    }
    std::wstring label = _LW(labelKey);
    MENUITEMINFOW item{sizeof(item)};
    item.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_STRING;
    item.wID = kContextDockSettingsSubmenu;
    item.hSubMenu = settings;
    item.dwTypeData = label.data();
    if (count < 0 || !InsertMenuItemW(parent, static_cast<UINT>(count), TRUE, &item))
    {
        DestroyMenu(settings);
        return nullptr;
    }
    if (count)
    {
        MENUITEMINFOW previous{sizeof(previous)};
        previous.fMask = MIIM_FTYPE;
        if (GetMenuItemInfoW(parent, static_cast<UINT>(count - 1), TRUE, &previous) &&
            !(previous.fType & MFT_SEPARATOR))
            InsertMenuW(parent, static_cast<UINT>(count), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
    }
    SetMenuItemIcon(parent, reinterpret_cast<UINT_PTR>(settings), glyph, MenuIconFont::FluentRegular);
    return settings;
}

bool DesktopApp::KeepDockContextMenuCommand(UINT command,
    std::vector<snowdesktop::modern_menu::Item>& items, HMONITOR monitor)
{
    snowdesktop::BarMonitorVisibilityMenu visibility(snowdesktop::kDockMonitorVisibilityFirst,
        generalSettings_.dockEnabled, dockSettings_.monitorScope, dockSettings_.monitorVisibility);
    return visibility.Toggle(command, items, settingsController_.get()) ||
        ApplyDockVisibilityMenuCommand(command, items, monitor);
}

UINT DesktopApp::ShowDockItemContextMenu(HMENU menu, POINT screenPoint, HWND owner,
    std::function<void()>& applyDockMenu, const StatusBarMenuCommandHandler& keepOpen,
    const snowdesktop::shell_extensions::Request* shellRequest,
    const std::function<void(UINT, std::vector<snowdesktop::modern_menu::Item>&)>& prepareSubmenu,
    const std::function<void(snowdesktop::modern_menu::Options&)>& configure)
{
    const auto monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
    const HWND barOwner = statusBar_ ? statusBar_->InteractionWindow(monitor) : nullptr;
    const auto mergedBounds = barOwner ? statusBar_->MergedStripBounds(monitor) : std::nullopt;
    POINT dockPoint = screenPoint;
    const auto* dock = mergedBounds && hwnd_ && ScreenToClient(hwnd_, &dockPoint)
        ? GetDockContainerAtPoint(dockPoint) : nullptr;
    const bool merged = mergedBounds && (owner == barOwner || (dock && dock->IsMergedWithStatusBar()));
    const auto surface = merged ? AddWidgetSurface::MergedBar : AddWidgetSurface::Dock;
    const auto show = [&](HMENU settings, const StatusBarMenuCommandHandler& keepBarOpen) {
        return ShowBarWidgetContextMenu(menu, screenPoint, owner, surface, monitor, true,
            [&](UINT choice, auto& items) {
                return (choice && settings && DockSettingsContainsCommand(settings, choice) &&
                    keepBarOpen && keepBarOpen(choice, items)) || (keepOpen && keepOpen(choice, items));
            }, applyDockMenu, nullptr, [&](auto& options) {
                using snowdesktop::modern_menu::RootPlacement;
                if (merged && options.rootPlacement == RootPlacement::Default)
                {
                    const auto role = BarRoleForMonitor(monitor);
                    const auto edge = generalSettings_.statusBar.MonitorLayout(role).position;
                    options.anchorRect = {screenPoint.x, mergedBounds->top, screenPoint.x, mergedBounds->bottom};
                    options.rootPlacement = edge == DockPosition::Top
                        ? RootPlacement::BelowAnchorRect : RootPlacement::AboveAnchorRect;
                }
                if (configure) configure(options);
                if (controlHwnd_) options.zOrderOwner = controlHwnd_;
            }, shellRequest, prepareSubmenu);
    };
    if (merged)
    {
        UINT itemCommand = 0;
        bool tracked = false;
        ShowStatusBarContextMenu(snowdesktop::StatusBarAction::Menu, barOwner,
            {screenPoint.x, screenPoint.y, screenPoint.x + 1, screenPoint.y + 1}, monitor,
            [this] { return !exitRequested_; }, {},
            [&](HMENU child, const StatusBarMenuCommandHandler& keepBarOpen) {
                tracked = true;
                const HMENU settings = AppendBarSettingsSubmenu(menu, child, surface);
                const UINT choice = show(settings, keepBarOpen);
                if (!applyDockMenu && choice && settings && DockSettingsContainsCommand(settings, choice))
                    return choice;
                itemCommand = choice;
                return 0u;
            }, &applyDockMenu);
        return tracked || exitRequested_ ? itemCommand : show(nullptr, {});
    }
    const HMENU settings = AppendBarSettingsSubmenu(menu, CreateDockContextMenu(false, monitor), surface);
    const UINT command = show(settings, [&](UINT choice, auto& items) {
        return KeepDockContextMenuCommand(choice, items, monitor);
    });
    if (!applyDockMenu && command && settings && DockSettingsContainsCommand(settings, command))
        applyDockMenu = [this, command, owner, monitor] {
            ExecuteDockContextMenuCommand(command, IsWindow(owner) ? owner : controlHwnd_, monitor);
        };
    return command;
}

void DesktopApp::ShowDockContextMenu(POINT screenPoint, bool powerUserMenu)
{
    POINT clientPoint = screenPoint;
    DockContainer* dock = hwnd_ && ScreenToClient(hwnd_, &clientPoint)
        ? GetDockContainerAtPoint(clientPoint) : nullptr;
    std::optional<snowdesktop::dock_running_drag::PinPosition> separatorPosition;
    std::wstring separatorId;
    if (dock)
    {
        if (const auto* entry = dock->EntryAtPoint(clientPoint);
            entry && entry->GetEntryType() == DockEntryType::Separator)
            separatorId = entry->GetReference();
        else if (const auto index = dock->GetSeparatorInsertIndex(clientPoint))
        {
            const auto section = dock->GetSectionAtPoint(clientPoint);
            const auto range = snowdesktop::dock_drop_model::SectionRange(dockEntries_, section, DockDropServices());
            auto& position = separatorPosition.emplace(snowdesktop::dock_running_drag::Area::Fixed, *index);
            position.section = section;
            if (*index < range.end) position.before = dockEntries_[*index];
            if (*index > range.begin) position.after = dockEntries_[*index - 1];
        }
    }
    const bool merged = dock && dock->IsMergedWithStatusBar();
    if (merged && statusBar_ && !separatorPosition && separatorId.empty())
    {
        const HMONITOR monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
        if (const HWND owner = statusBar_->InteractionWindow(monitor))
        {
            // Both parts of the merged strip share the same activation hold.
            ActivateStatusBar(snowdesktop::StatusBarAction::Menu, owner,
                RECT{screenPoint.x, screenPoint.y, screenPoint.x + 1, screenPoint.y + 1});
        }
        return;
    }
    PrepareMenuIconsForPoint(screenPoint);
    const HMONITOR monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
    HMENU menu = merged ? CreatePopupMenu() : CreateDockContextMenu(false, monitor);
    if (!menu) { ClearMenuIcons(); return; }
    const bool horizontalDivider = dock && dock->GetInsertionStyle() == BarStyle::HBar;
    if (!merged && (separatorPosition || !separatorId.empty())) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (separatorPosition)
    {
        AppendMenuW(menu, MF_STRING, kDockAddSeparator, _LW("app.dock.add_separator"));
        SetMenuItemIcon(menu, kDockAddSeparator,
            horizontalDivider ? L"\uEB59" : L"\uEB60", MenuIconFont::FluentRegular); // split_horizontal/vertical_20_regular
    }
    if (!separatorId.empty())
    {
        AppendMenuW(menu, MF_STRING, kDockRemoveSeparator, _LW("app.dock.remove_separator"));
        SetMenuItemIcon(menu, kDockRemoveSeparator,
            horizontalDivider ? L"\uEC10" : L"\uEC0C", MenuIconFont::FluentRegular); // table_delete_row/column_20_regular
    }
    if (powerUserMenu)
    {
        const HMENU root = snowdesktop::power_user_menu::Create(menu,
            [this](HMENU parent, UINT_PTR command, const wchar_t* glyph) {
                SetMenuItemIcon(parent, command, glyph, MenuIconFont::FluentRegular);
            });
        if (!root) { DestroyMenu(menu); ClearMenuIcons(); return; }
        menu = root;
    }
    RestoreInteractionInputFocus();
    std::function<void()> applyWidget;
    const UINT command = merged ? ShowDockItemContextMenu(menu, screenPoint, hwnd_, applyWidget)
        : ShowBarWidgetContextMenu(menu, screenPoint, hwnd_, AddWidgetSurface::Dock, monitor, true,
        [&](UINT choice, auto& items) { return KeepDockContextMenuCommand(choice, items, monitor); },
        applyWidget, nullptr, [this](auto& options) {
            // Scope changes can remove the Dock window over which the menu opened.
            if (controlHwnd_) options.zOrderOwner = controlHwnd_;
        });
    DestroyMenu(menu);
    ClearMenuIcons();
    if (!merged) RestoreDesktopWindowLayer();
    if (command != kContextDockDetailedSettings)
        RestoreInteractionInputFocus();
    if (command == kDockAddSeparator || command == kDockRemoveSeparator)
    {
        if (!generalSettings_.dockEnabled || dragSession_.HasContext() || dragDropController_.IsTransportActive()) return;
        if (command == kDockAddSeparator && separatorPosition)
        {
            GUID id{};
            wchar_t text[40]{};
            if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, 40)) return;
            const auto section = *separatorPosition->section;
            const auto range = snowdesktop::dock_drop_model::SectionRange(dockEntries_, section, DockDropServices());
            const size_t index = separatorPosition->Resolve(dockEntries_, DockMainEntryCount(), range.end);
            DockEntry separator{DockEntryType::Separator, text};
            separator.freeOrderSection = section;
            snowdesktop::dock_drop_model::InsertInSection(dockEntries_, index, range, std::move(separator));
        }
        else if (!std::erase_if(dockEntries_, [&](const auto& entry) {
            return entry.type == DockEntryType::Separator && entry.reference == separatorId;
        })) return;
        ClearDockPressedState();
        InvalidateDockContainers();
        InvalidateDragStaticScene();
        UpdateFloatingDockWindowBounds(false);
        InvalidateDockRects();
        RequestLayoutSave();
        return;
    }
    if (applyWidget) { applyWidget(); return; }
    if (!powerUserMenu || !snowdesktop::power_user_menu::Execute(command, ShellLaunchOwnerHwnd(hwnd_)))
        ExecuteDockContextMenuCommand(command, hwnd_, monitor);
}

bool DesktopApp::ApplyDockVisibilityMenuCommand(UINT command,
    std::vector<snowdesktop::modern_menu::Item>& items, HMONITOR monitor)
{
    if (command >= kDockRunningAreaScope && command <= kDockRunningAreaCurrent)
    {
        ExecuteDockContextMenuCommand(command, hwnd_, monitor);
        snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command == kDockRunningAreaAll) item.checked = !dockSettings_.runningAreaCurrentMonitorOnly;
            if (item.command == kDockRunningAreaCurrent) item.checked = dockSettings_.runningAreaCurrentMonitorOnly;
        });
        return true;
    }
    bool DockLayoutSettings::* layoutFlag = nullptr;
    bool DockSettings::* sharedFlag = nullptr;
    const char* enabledLabel = "app.interact.on";
    const char* disabledLabel = "app.interact.off";
    UINT action = command;
    const auto role = BarRoleForMonitor(monitor);
    switch (command)
    {
    case kDockStartButton:
    case kDockQuickSearchButton:
        layoutFlag = command == kDockStartButton ? &DockLayoutSettings::showWindowsButton :
            &DockLayoutSettings::showQuickSearchButton;
        enabledLabel = "app.interact.shown";
        disabledLabel = "app.interact.hidden";
        break;
    case kDockShowWindowTitles:
        sharedFlag = &DockSettings::showWindowTitles;
        break;
    case kDockWindowTitleScope:
        sharedFlag = &DockSettings::windowTitlesOnlyMultiple;
        enabledLabel = "settings.dock.windowTitles.multiple";
        disabledLabel = "settings.dock.windowTitles.all";
        break;
    case kContextDockShowFrequentItems:
        if (role != BarMonitorRole::First) return false;
        layoutFlag = &DockLayoutSettings::showFrequentItems;
        break;
    case kContextDockKeepWhenHiddenOn:
    case kContextDockKeepWhenHiddenOff:
        if (role != BarMonitorRole::First) return false;
        layoutFlag = &DockLayoutSettings::keepWhenDesktopHidden;
        // Use the live value for repeated toggles and keep the menu row's identity stable.
        action = dockSettings_.keepWhenDesktopHidden ? kContextDockKeepWhenHiddenOff : kContextDockKeepWhenHiddenOn;
        break;
    case kDockRunningArea:
        if (role == BarMonitorRole::First || DockLayoutForMonitor(monitor).showRunningArea) return false;
        layoutFlag = &DockLayoutSettings::showRunningArea;
        enabledLabel = "app.interact.shown";
        disabledLabel = "app.interact.hidden";
        break;
    default:
        return false;
    }

    ExecuteDockContextMenuCommand(action, hwnd_, monitor);
    const bool value = layoutFlag ? DockLayoutForMonitor(monitor).*layoutFlag : dockSettings_.*sharedFlag;
    const auto* label = _LW(value ? enabledLabel : disabledLabel);
    snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
        if (item.command != command) return;
        const auto tab = item.label.find(L'\t');
        if (tab == std::wstring::npos) item.label = label;
        else item.label.replace(tab + 1, std::wstring::npos, label);
        if (command == kContextDockShowFrequentItems)
            item.glyph = value ? snowdesktop::menu_fluent_glyphs::kShowFrequent :
                snowdesktop::menu_fluent_glyphs::kHideFrequent;
    });
    return true;
}

void DesktopApp::ExecuteDockContextMenuCommand(UINT command, HWND owner, HMONITOR monitor)
{
    if (command >= kMergedCenterWidthScaleFirst &&
        command < kMergedCenterWidthScaleFirst + std::size(kDockScalePercent))
    {
        if (!settingsController_) return;
        auto dock = settingsController_->Snapshot()->values.dock;
        const int scale = kDockScalePercent[command - kMergedCenterWidthScaleFirst];
        if (dock.mergedCenterWidthScalePercent == scale) return;
        dock.mergedCenterWidthScalePercent = scale;
        settingsController_->UpdateDock(std::move(dock), snowdesktop::SettingsUpdateMode::Commit);
        const auto result = settingsController_->FlushPending();
        if (!result.Succeeded())
            snowdesktop::operation_feedback::ShowMessageBox(owner, result.message.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR);
        return;
    }
    if (command >= kDockRunningAreaScope && command <= kDockRunningAreaCurrent)
    {
        if (!settingsController_) return;
        auto dock = settingsController_->Snapshot()->values.dock;
        const bool currentOnly = command == kDockRunningAreaScope
            ? !dock.runningAreaCurrentMonitorOnly : command == kDockRunningAreaCurrent;
        if (dock.runningAreaCurrentMonitorOnly == currentOnly) return;
        dock.runningAreaCurrentMonitorOnly = currentOnly;
        settingsController_->UpdateDock(std::move(dock), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
        const auto result = settingsController_->FlushPending();
        if (!result.Succeeded())
            snowdesktop::operation_feedback::ShowMessageBox(owner, result.message.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR);
        return;
    }
    bool DockSettings::* setting = nullptr;
    switch (command)
    {
    case kDockStartIconBorder: setting = &DockSettings::startIconBorder; break;
    case kDockSearchIconBorder: setting = &DockSettings::quickSearchIconBorder; break;
    case kContextDockRecycleBinIconBorder: setting = &DockSettings::recycleBinIconBorder; break;
    case kDockFreeItemOrder: setting = &DockSettings::freeItemOrder; break;
    case kDockShowWindowTitles: setting = &DockSettings::showWindowTitles; break;
    case kDockWindowTitleScope: setting = &DockSettings::windowTitlesOnlyMultiple; break;
    case kDockMinimizeWindowsIntoApplicationIcon: setting = &DockSettings::minimizeWindowsIntoApplicationIcon; break;
    }
    if (setting)
    {
        if (!settingsController_) return;
        auto updated = settingsController_->Snapshot()->values.dock;
        updated.*setting = !(updated.*setting);
        settingsController_->UpdateDock(std::move(updated), snowdesktop::SettingsUpdateMode::Commit);
        const auto result = settingsController_->FlushPending();
        if (!result.Succeeded())
            snowdesktop::operation_feedback::ShowMessageBox(owner, result.message.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR);
        return;
    }
    if (command >= kDockStartBeautify && command <= kDockSearchInherit)
    {
        const std::wstring target = command <= kDockStartInherit ? L"control:start" : L"control:search";
        if (command == kDockStartBeautify || command == kDockSearchBeautify) OpenIconAppearance(target);
        else { snowdesktop::IconAppearanceRequest request; request.action = "inherit"; request.target = target; (void)EditIconAppearance(request); }
        return;
    }
    if (command == kDockStartIcon || command == kDockSearchIcon)
    {
        OpenIconOverrideLibrary(command == kDockStartIcon ? L"control:start" : L"control:search");
        return;
    }
    if(command==kDockStartRestoreIcon||command==kDockSearchRestoreIcon)
    {
        SetIconOverride(command==kDockStartRestoreIcon?L"control:start":L"control:search",{});
        return;
    }
    if (command >= kDesktopStyleFirst && command < kDesktopStyleFirst + std::size(kDesktopStyles))
    {
        if (!settingsController_) return;
        const auto index = command - kDesktopStyleFirst;
        const std::wstring preset = kDesktopStyles[index];
        // The status-bar interaction window can disappear when the layout is
        // switched. Keep dialogs owned by the stable desktop host instead.
        const HWND dialogOwner = hwnd_;
        snowdesktop::SettingsHostActions::Request request;
        request.action = snowdesktop::SettingsHostActions::Action::ApplyDesktopStylePreset;
        request.value = preset;
        request.desktopStyleMonitorCount = barMonitorRoles_.size();
        if (request.desktopStyleMonitorCount > 1 && CanEditBarMonitorOverrides())
            request.desktopStyleMonitorRole = BarMonitorRole::First;
        const auto settings = settingsController_->Snapshot();
        const auto clickedRole = BarRoleForMonitor(monitor);
        if (clickedRole != BarMonitorRole::First)
        {
            const bool independent = request.desktopStyleMonitorRole || snowdesktop::HasDesktopStyleMonitorOverrides(settings->values.general, settings->values.dock);
            const wchar_t* shared = _LW(independent ? "app.dock.first_screen" : "settings.bar.monitorOverrides.applyShared");
            if (BarMonitorOverrideAvailable())
            {
                const auto target = ConfirmBarMonitorOverride(monitor, clickedRole, true, _LW(kDesktopStyleLabels[index]), true, shared);
                if (target == BarMonitorEditTarget::Cancel) return;
                if (target == BarMonitorEditTarget::Independent) request.desktopStyleMonitorRole = clickedRole;
            }
            else if (!ConfirmBarMenuAction(dialogOwner, _LW("settings.desktopStyle.applyLayout"), _LW(kDesktopStyleLabels[index]),
                shared, _LW("settings.dialog.cancel"))) return;
        }
        const auto role = snowdesktop::DesktopStyleMonitorTarget(settings->values.general, settings->values.dock,
            request.desktopStyleMonitorRole);
        if (preset == L"native" && snowdesktop::DesktopStyleDockVisible(settings->values.general,
            settings->values.dock, role, request.desktopStyleMonitorCount))
        {
            if (!ConfirmBarMenuAction(dialogOwner, _LW("settings.dock.disableConfirm.title"),
                _LW("settings.dock.disableConfirm.description"), _LW("settings.desktopStyle.applyLayout"),
                _LW("settings.dialog.cancel"))) return;
            request.boolValue = true;
        }
        auto result = settingsController_->InvokeHostAction(request);
        if (result.Succeeded()) result = settingsController_->FlushPending();
        if (!result.Succeeded())
        { snowdesktop::operation_feedback::ShowMessageBox(dialogOwner, result.message.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR); return; }
        const auto applied = settingsController_->Snapshot();
        auto recommended = applied->values.dock;
        if (snowdesktop::ApplyScopedDesktopStyleAnimations(preset, applied->values.general, recommended,
            request.desktopStyleMonitorRole) && recommended != applied->values.dock)
        {
            const auto description = std::wstring(_LW("settings.desktopStyle.animationPrompt.description")) + L"\n\n" + _LW(kDesktopStyleAnimations[index]);
            if (ConfirmBarMenuAction(dialogOwner, _LW("settings.desktopStyle.animationPrompt.title"), description.c_str(),
                _LW("settings.desktopStyle.applyAnimations"), _LW("settings.desktopStyle.animationPrompt.keep")))
            {
                request.action = snowdesktop::SettingsHostActions::Action::ApplyDesktopStyleAnimations;
                result = settingsController_->InvokeHostAction(request);
                if (result.Succeeded()) result = settingsController_->FlushPending();
                if (!result.Succeeded()) snowdesktop::operation_feedback::ShowMessageBox(dialogOwner, result.message.c_str(), L"SnowDesktop", MB_OK | MB_ICONERROR);
            }
        }
        return;
    }
    const auto role = BarRoleForMonitor(monitor);
    if (role != BarMonitorRole::First && settingsController_)
    {
        const auto layout = DockLayoutForMonitor(monitor);
        const auto& stored = role == BarMonitorRole::Last ? dockSettings_.lastMonitorOverride : dockSettings_.otherMonitorOverride;
        using Target = BarMonitorEditTarget;
        const auto commit = [&](DockSettings dock) {
            settingsController_->UpdateDock(std::move(dock), snowdesktop::SettingsUpdateMode::PreviewAndCommit);
            (void)settingsController_->FlushPending();
        };
        const auto choose = [&](const wchar_t* setting, bool inherited, auto editOverride, auto editShared) {
            const auto target = ConfirmBarMonitorOverride(monitor, role, inherited, setting);
            if (target == Target::Cancel) return;
            auto dock = settingsController_->Snapshot()->values.dock;
            if (target == Target::Shared) editShared(dock);
            else editOverride(role == BarMonitorRole::Last ? dock.lastMonitorOverride : dock.otherMonitorOverride);
            commit(std::move(dock));
        };
        const auto set = [&](const wchar_t* setting, auto member, auto sharedMember, auto value) {
            choose(setting, !(stored.*member).has_value(),
                [member, value](DockMonitorOverride& row) { row.*member = value; },
                [sharedMember, value](DockSettings& dock) { dock.*sharedMember = value; });
        };
        if (command >= kContextDockPositionBottom && command <= kContextDockPositionRight)
        {
            const auto position = static_cast<DockPosition>(command - kContextDockPositionBottom);
            if (layout.position != position) set(_LW("app.dock.position"), &DockMonitorOverride::position, &DockLayoutSettings::position, position);
            return;
        }
        if (command == kDockMultiIsland || command == kDockSingleIsland)
        {
            const bool single = command == kDockSingleIsland;
            const bool changeAttachment = layout.edgeAttached;
            const bool changeIslandMode = layout.singleIsland != single;
            if (changeAttachment || changeIslandMode)
            {
                const auto setIslandMode = [=](auto& row) {
                    if (changeAttachment) row.edgeAttached = false;
                    if (changeIslandMode) row.singleIsland = single;
                };
                const bool inherited = (!changeAttachment || !stored.edgeAttached) &&
                    (!changeIslandMode || !stored.singleIsland);
                choose(_LW("settings.dock.islandMode"), inherited, setIslandMode, setIslandMode);
            }
            return;
        }
        const bool chooseAlignment = command == kDockEdgeSpread || command == kDockEdgeCenter;
        if (chooseAlignment || command == kContextDockLayoutIsland || command == kContextDockLayoutEdge)
        {
            const bool attached = chooseAlignment || command == kContextDockLayoutEdge;
            const bool centered = command == kDockEdgeCenter;
            if (layout.edgeAttached != attached || (chooseAlignment && layout.edgeCentered != centered))
            {
                const auto setStyle = [attached, chooseAlignment, centered](auto& row) {
                    row.edgeAttached = attached;
                    if (chooseAlignment) row.edgeCentered = centered;
                };
                choose(_LW("app.dock.layout"), !stored.edgeAttached || (chooseAlignment && !stored.edgeCentered),
                    setStyle, setStyle);
            }
            return;
        }
        if (command >= kDockScaleFirst && command < kDockScaleFirst + std::size(kDockScalePercent))
        {
            const auto scale = ClampDockScale(kDockScalePercent[command - kDockScaleFirst] / 100.f);
            if (layout.thicknessScale != scale) set(_LW("app.settings.dock_thickness"), &DockMonitorOverride::thicknessScale, &DockLayoutSettings::thicknessScale, scale);
            return;
        }
        switch (command)
        {
        case kDockDisplayModeFirst:
        case kDockDisplayModeFirst + 1:
        case kDockDisplayModeFirst + 2:
        {
            const auto mode = static_cast<snowdesktop::BarDisplayMode>(command - kDockDisplayModeFirst);
            const auto edit = [mode](auto& value) { snowdesktop::SetBarDisplayMode(value, mode); };
            if (mode != snowdesktop::GetBarDisplayMode(layout))
                choose(_LW("settings.bars.dockMode"), !stored.reserveScreenSpace && !stored.showOnlyWhenSummoned, edit, edit);
            return;
        }
        case kDockReserveDesktop:
            if (!layout.showOnlyWhenSummoned)
                set(_LW("settings.dock.allowDesktopContentOverlap"), &DockMonitorOverride::allowDesktopContentOverlap,
                    &DockLayoutSettings::allowDesktopContentOverlap, !layout.allowDesktopContentOverlap);
            return;
        case kContextDockShowFrequentItems:
            set(_LW("app.dock.show_frequent_items"), &DockMonitorOverride::showFrequentItems, &DockLayoutSettings::showFrequentItems, !layout.showFrequentItems);
            return;
        case kContextDockKeepWhenHiddenOn:
        case kContextDockKeepWhenHiddenOff:
            set(_LW("app.dock.keep_when_hidden"), &DockMonitorOverride::keepWhenDesktopHidden, &DockLayoutSettings::keepWhenDesktopHidden, !layout.keepWhenDesktopHidden);
            return;
        case kDockRunningArea:
        {
            if (layout.showRunningArea && ConfirmBarMonitorOverride(monitor, role, false,
                _LW("settings.dock.showRunningArea"), false) != Target::Independent) return;
            auto dock = settingsController_->Snapshot()->values.dock;
            auto& row = role == BarMonitorRole::Last ? dock.lastMonitorOverride : dock.otherMonitorOverride;
            row.showRunningArea = layout.showRunningArea ? std::optional{false} : std::nullopt;
            commit(std::move(dock));
            return;
        }
        default: break;
        }
    }

    DockSettings updated = dockSettings_;
    bool layoutChanged = false;
    switch (command)
    {
    case kContextDockPositionBottom:
    case kContextDockPositionTop:
    case kContextDockPositionLeft:
    case kContextDockPositionRight:
        updated.position = static_cast<DockPosition>(
            command - kContextDockPositionBottom);
        layoutChanged = updated.position != dockSettings_.position;
        break;
    case kContextDockLayoutIsland:
    case kDockMultiIsland:
    case kDockSingleIsland:
        updated.edgeAttached = false;
        if (command != kContextDockLayoutIsland) updated.singleIsland = command == kDockSingleIsland;
        layoutChanged = updated.edgeAttached != dockSettings_.edgeAttached || updated.singleIsland != dockSettings_.singleIsland;
        break;
    case kContextDockLayoutEdge:
    case kDockEdgeSpread:
    case kDockEdgeCenter:
        updated.edgeAttached = true;
        if (command != kContextDockLayoutEdge) updated.edgeCentered = command == kDockEdgeCenter;
        layoutChanged = updated.edgeAttached != dockSettings_.edgeAttached ||
            updated.edgeCentered != dockSettings_.edgeCentered;
        break;
    case kContextDockShowFrequentItems:
        updated.showFrequentItems = !updated.showFrequentItems;
        layoutChanged = true;
        break;
    case kContextDockSingleClickLaunch:
        updated.singleClickLaunchItems = !updated.singleClickLaunchItems;
        break;
    case kDockStartButton:
        updated.showWindowsButton = !updated.showWindowsButton;
        layoutChanged = true;
        break;
    case kDockQuickSearchButton:
        updated.showQuickSearchButton = !updated.showQuickSearchButton;
        layoutChanged = true;
        break;
    case kDockReserveDesktop:
        if (updated.showOnlyWhenSummoned) return;
        updated.allowDesktopContentOverlap = !updated.allowDesktopContentOverlap;
        layoutChanged = true;
        break;
    case kDockDisplayModeFirst:
    case kDockDisplayModeFirst + 1:
    case kDockDisplayModeFirst + 2:
    {
        const auto mode = static_cast<snowdesktop::BarDisplayMode>(command - kDockDisplayModeFirst);
        if (snowdesktop::GetBarDisplayMode(updated) == mode) return;
        snowdesktop::SetBarDisplayMode(updated, mode);
        layoutChanged = true;
        break;
    }
    case kContextDockKeepWhenHiddenOn:
        updated.keepWhenDesktopHidden = true;
        break;
    case kContextDockKeepWhenHiddenOff:
        updated.keepWhenDesktopHidden = false;
        break;
    case kContextDockDetailedSettings:
        if (settingsController_)
        {
            (void)settingsController_->SynchronizeGeneral(generalSettings_);
            (void)settingsController_->SynchronizeDock(dockSettings_);
        }
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(snowdesktop::SettingsPage::Dock));
        return;
    case kDockStatusBarSettingsCommand:
        ShowSettingsWindow(snowdesktop::SettingsRoute::ForPage(
            snowdesktop::SettingsPage::StatusBar));
        return;
    case kDockTaskManagerCommand:
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", L"taskmgr.exe",
                nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            MessageBeep(MB_ICONWARNING);
        return;
    default:
        if (command >= kDockRevealGestureFirst && command < kDockRevealGestureFirst + 2)
        {
            updated.edgeRevealGesture = static_cast<int>(command - kDockRevealGestureFirst);
            layoutChanged = updated.edgeRevealGesture != dockSettings_.edgeRevealGesture;
        }
        else if (command >= kDockScaleFirst && command < kDockScaleFirst + std::size(kDockScalePercent))
        {
            updated.thicknessScale = ClampDockScale(kDockScalePercent[command - kDockScaleFirst] / 100.f);
            layoutChanged = updated.thicknessScale != dockSettings_.thicknessScale;
        }
        else if (command >= kMergedDockScaleFirst && command < kMergedDockScaleFirst + 3)
        {
            updated.mergedIconScale = ClampMergedDockIconScale(kDockScalePercent[command - kMergedDockScaleFirst] / 100.f);
            layoutChanged = updated.mergedIconScale != dockSettings_.mergedIconScale;
        }
        else if (command >= kMergedBarHeightFirst && command < kMergedBarHeightFirst + std::size(kMergedBarHeights))
        {
            updated.mergedBarHeight = kMergedBarHeights[command - kMergedBarHeightFirst];
            layoutChanged = updated.mergedBarHeight != dockSettings_.mergedBarHeight;
        }
        else return;
        break;
    }

    dockSettings_ = updated;
    SaveDockSettings(GetDockSettingsPath().c_str(), dockSettings_);
    if (settingsController_)
        (void)settingsController_->SynchronizeDock(dockSettings_);
    if (layoutChanged)
    {
        ApplyFloatingDockHotkey();
        UpdateLayoutWorkArea();
        LayoutItems();
        InvalidateDragStaticScene();
    }
    // Visibility preferences also belong to layout backups, even when the
    // current geometry does not change.
    SaveLayoutSlots();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
}

void DesktopApp::ShowDockRunningAppContextMenu(
    POINT screenPoint, size_t runningIndex)
{
    if (runningIndex >=
        dockUnpinnedRunningApps_.size())
        return;

    const DockRunningAppInfo running =
        dockUnpinnedRunningApps_[runningIndex];
    if (!running.presence.Interactive() || running.minimizedThumbnail) return;
    const bool explorer = snowdesktop::shortcut_application_rules::
        IsExplorerExecutable(running.executablePath) &&
        snowdesktop::dock_explorer_pin::IsFolderWindow(running.window);
    DockAppIdentity identity;
    identity.executablePath =
        running.executablePath;
    identity.appUserModelId =
        running.appUserModelId;
    identity.kind =
        !identity.appUserModelId.empty()
        ? DockAppIdentityKind::Applications
        : DockAppIdentityKind::Executable;
    if (identity.kind ==
            DockAppIdentityKind::Executable &&
        identity.executablePath.empty())
        return;
    shellVisualWork_.Cancel(L"dock-running-menu:");

    struct CatalogApplication
    {
        QuickNavigationAppEntry entry;
        snowdesktop::dock_running_app_pin::ApplicationIdentity identity;
        std::wstring folderPath;
        std::shared_ptr<CatalogApplication> currentFolder;
        std::vector<snowdesktop::dock_explorer_pin::FolderPinSource> pinSources;
        bool folderAlreadyPinned = false;
    };

    auto readPinSources = [this] {
        std::vector<snowdesktop::dock_explorer_pin::FolderPinSource> sources;
        for (const auto& entry : dockEntries_)
        {
            if (entry.type == DockEntryType::FolderMapping)
            {
                const auto index = FindWidgetIndexById(entry.reference);
                if (index < widgets_.size())
                    sources.push_back({widgets_[index].sourceFolderPath, L"M:" + entry.reference});
            }
            else if (entry.type == DockEntryType::DesktopItem && !IsRecycleBinDockEntry(entry))
            {
                const auto index = FindItemIndexByKey(entry.reference);
                if (index < items_.size())
                    sources.push_back({items_[index].parsingName,
                        L"I:" + entry.reference + L"\n" + snowdesktop::shell_icon_request::Stamp(items_[index])});
                else sources.push_back({entry.reference, L"I:" + entry.reference});
            }
        }
        return sources;
    };

    // Own the target across the native menu loop: application indexing and
    // desktop refresh may replace their vectors while the menu is open.
    auto showMenu = [this, running, identity, screenPoint, explorer, readPinSources](
        std::shared_ptr<CatalogApplication> application) {
        const auto findRunning = [&] {
            return std::ranges::find_if(dockUnpinnedRunningApps_, [&](const auto& current) {
                return current.identityKey == running.identityKey &&
                    current.presence.Interactive() && !current.minimizedThumbnail;
            });
        };
        if (!hwnd_ || !IsWindow(hwnd_) ||
            (explorer && !snowdesktop::dock_explorer_pin::IsFolderWindow(running.window)) ||
            findRunning() == dockUnpinnedRunningApps_.end() || dragSession_.HasContext() ||
            dragDropController_.IsTransportActive())
            return;

        if (explorer && application && readPinSources() != application->pinSources)
        {
            // A pin changed while Shell was reading. Rebuild from a new snapshot
            // rather than expose a stale duplicate action.
            const auto current = findRunning();
            if (current != dockUnpinnedRunningApps_.end())
                ShowDockRunningAppContextMenu(screenPoint,
                    static_cast<size_t>(current - dockUnpinnedRunningApps_.begin()));
            return;
        }

        std::wstring matchingDesktopKey;
        // Explorer folder launchers can share its EXE/AUMID. Always create
        // the explicit default launcher rather than move an unrelated link.
        if (!explorer)
            if (const auto itemIndex = FindDesktopItemForDockRunningApp(running);
                itemIndex && *itemIndex < items_.size())
                matchingDesktopKey = items_[*itemIndex].layoutKey;

        PrepareMenuIconsForPoint(screenPoint);

        HMENU menu = CreatePopupMenu();
        if (!menu)
            return;
        AppendMenuW(menu, MF_STRING, kContextOpenCommand, _LW("app.dock.open_new"));
        SetMenuItemIcon(menu, kContextOpenCommand, L"\uF08E");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (explorer && (!application || !application->folderAlreadyPinned))
        {
            const bool hasFolder = application && application->currentFolder;
            std::wstring label = _LW("app.dock.pin_current_folder_to_files");
            if (hasFolder)
            {
                std::wstring name;
                for (const auto ch : application->currentFolder->entry.name)
                {
                    name += ch;
                    if (ch == L'&') name += ch;
                }
                label += L" (" + name + L")";
            }
            AppendMenuW(menu, MF_STRING | (hasFolder ? 0 : MF_GRAYED),
                kContextDockPinCurrentFolder, label.c_str());
            SetMenuItemIcon(menu, kContextDockPinCurrentFolder,
                snowdesktop::menu_fluent_glyphs::kPin, MenuIconFont::FluentRegular);
        }
        if (!matchingDesktopKey.empty() || application)
        {
            AppendMenuW(
                menu, MF_STRING,
                kContextDockPinMoveToDock,
                explorer ? _LW("app.dock.pin_explorer_to_fixed")
                         : _LW("app.dock.pin_move_to_dock"));
            if (!matchingDesktopKey.empty())
                AppendMenuW(
                    menu, MF_STRING,
                    kContextDockCreateMapping,
                    _LW("app.dock.create_mapping"));
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            SetMenuItemIcon(
                menu, kContextDockPinMoveToDock,
                snowdesktop::menu_fluent_glyphs::kPin,
                MenuIconFont::FluentRegular);
            if (!matchingDesktopKey.empty())
                SetMenuItemIcon(
                    menu, kContextDockCreateMapping,
                    snowdesktop::menu_fluent_glyphs::kLinkAdd,
                    MenuIconFont::FluentRegular);
        }
        QuickNavigationFavorite quickNavigationFavorite;
        if (!matchingDesktopKey.empty())
        {
            const size_t itemIndex =
                FindItemIndexByKey(matchingDesktopKey);
            quickNavigationFavorite =
                CreateQuickNavigationFavoriteFromDesktopItem(
                    itemIndex);
        }
        else if (application)
        {
            quickNavigationFavorite =
                CreateQuickNavigationFavoriteFromApp(
                    application->entry);
        }
        else
        {
            quickNavigationFavorite =
                CreateQuickNavigationFavoriteFromPath(
                    running.executablePath,
                    running.title.empty()
                        ? FileNameFromPath(
                            running.executablePath)
                        : running.title);
        }
        AppendQuickNavigationFavoriteMenuItem(
            menu, quickNavigationFavorite);
        AppendMenuW(
            menu, MF_STRING,
            kContextDockCloseApplication,
            _LW("app.dock.close_application"));
        SetMenuItemIcon(
            menu, kContextDockCloseApplication,
            L"");

        DismissDockWindowPreviewUntilLeave();
        RestoreInteractionInputFocus();
        std::function<void()> applyDockMenu;
        const UINT command = ShowDockItemContextMenu(menu, screenPoint, hwnd_, applyDockMenu);
        DestroyMenu(menu);
        ClearMenuIcons();
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        if (!hwnd_ || !IsWindow(hwnd_) || dragSession_.HasContext() ||
            dragDropController_.IsTransportActive())
            return;
        if (applyDockMenu) { applyDockMenu(); return; }
        if (command == kContextOpenCommand)
        {
            const auto current = findRunning();
            if (current == dockUnpinnedRunningApps_.end()) return;
            const auto path = DockRunningApplicationLaunchPath(*current);
            if (path.empty()) return;
            if (quickNavigation_->open) CloseQuickNavigation(false);
            DismissDockWindowPreviewUntilLeave();
            LaunchPathWithShortcutPolicy(nullptr, path);
            return;
        }
        if (command == kContextFavoriteQuickNavigationCommand)
        {
            if (!ToggleQuickNavigationFavorite(
                    quickNavigationFavorite))
                MessageBeep(MB_ICONWARNING);
            return;
        }

        auto adoptRunning = [this, runningKey = running.identityKey](size_t itemIndex) {
            AdoptDockRunningPresentation(runningKey, itemIndex);
        };
        // The native menu pumps messages. Prefer a desktop source that appeared
        // while it was open, rather than creating a second shortcut for that app.
        if (command == kContextDockPinMoveToDock && !explorer)
            if (const auto itemIndex = FindDesktopItemForDockRunningApp(running);
                itemIndex && *itemIndex < items_.size())
                matchingDesktopKey = items_[*itemIndex].layoutKey;

        if ((command == kContextDockPinMoveToDock ||
                command == kContextDockCreateMapping) &&
            !matchingDesktopKey.empty())
        {
            const size_t itemIndex =
                FindItemIndexByKey(matchingDesktopKey);
            POINT clientPoint = screenPoint;
            if (itemIndex < items_.size() &&
                ScreenToClient(hwnd_, &clientPoint))
            {
                if (DockContainer* dock =
                        GetDockContainerAtPoint(clientPoint))
                {
                    DesktopIcon source(
                        &items_[itemIndex], nullptr, this);
                    const int mods =
                        command == kContextDockCreateMapping
                        ? MK_CONTROL : 0;
                    CommitDockDrop(
                        { &source }, nullptr, dock,
                        dock->GetInsertIndexAtPoint(clientPoint),
                        mods);
                    if (std::any_of(dockEntries_.begin(), dockEntries_.end(),
                            [&](const auto& entry) {
                                return entry.type == DockEntryType::DesktopItem &&
                                    entry.reference == ToUpperInvariant(matchingDesktopKey);
                            }))
                        adoptRunning(itemIndex);
                    SaveLayoutSlots();
                    ApplyPageMapping();
                    LayoutItems();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            return;
        }

        auto pinApplication = [this, screenPoint, runningKey = running.identityKey](
            const std::shared_ptr<CatalogApplication>& target) {
            POINT clientPoint = screenPoint;
            if (!hwnd_ || !ScreenToClient(hwnd_, &clientPoint)) return;
            DockContainer* dock = GetDockContainerAtPoint(clientPoint);
            if (!dock) return;
            DockRunningPinTarget pinTarget;
            pinTarget.entry.name = target->entry.name;
            pinTarget.entry.parsingName = target->entry.parsingName;
            pinTarget.entry.absolutePidl.reset(ILCloneFull(target->entry.absolutePidl.get()));
            pinTarget.identity.executablePath = target->identity.executablePath;
            pinTarget.identity.appUserModelId = target->identity.appUserModelId;
            pinTarget.folderPath = target->folderPath;
            const auto section = pinTarget.folderPath.empty() ? DockEntrySection::Fixed : DockEntrySection::Files;
            if (!PinDockRunningTarget(runningKey, pinTarget, dock->GetInsertIndexAtPoint(clientPoint), section))
                MessageBeep(MB_ICONWARNING);
        };
        if (command == kContextDockPinCurrentFolder)
        {
            if (!explorer || !application || !application->currentFolder ||
                application->folderAlreadyPinned) return;
            const auto folder = application->currentFolder;
            const auto sources = readPinSources();
            shellVisualWork_.Submit(L"dock-folder-pin:" + running.identityKey,
                [folder, sources] {
                    return snowdesktop::dock_explorer_pin::AlreadyPinnedFolder(folder->folderPath, sources);
                }, [this, folder, sources, readPinSources, pinApplication](bool duplicate) {
                    // Check again after the native menu pumps messages. If the
                    // Dock changed during this read, leave it untouched.
                    if (duplicate || !hwnd_ || !IsWindow(hwnd_) || exitRequested_ ||
                        readPinSources() != sources) return;
                    pinApplication(folder);
                }, hwnd_, kBackgroundShellReadyMessage);
            return;
        }
        if (command == kContextDockPinMoveToDock && application)
        {
            pinApplication(application);
            return;
        }

        if (command ==
            kContextDockCloseApplication)
            CloseDockApplicationWindows(identity);
    };

    // Desktop sources retain both existing actions without waiting for Shell
    // providers. Catalog-only sources get one action that creates a new link.
    if (!explorer && FindDesktopItemForDockRunningApp(running))
    {
        showMenu(nullptr);
        return;
    }

    auto applications = std::make_shared<std::vector<QuickNavigationAppEntry>>();
    if (!explorer && quickNavigation_->appsIndexed)
    {
        for (const auto& entry : quickNavigation_->appEntries)
        {
            QuickNavigationAppEntry copy;
            copy.name = entry.name;
            copy.parsingName = entry.parsingName;
            copy.absolutePidl.reset(ILCloneFull(entry.absolutePidl.get()));
            if (copy.absolutePidl.get()) applications->push_back(std::move(copy));
        }
    }
    const bool indexed = quickNavigation_->appsIndexed;
    const std::wstring explorerName = _LW("app.dock.explorer_name");
    const auto pinSources = readPinSources();
    const bool submitted = shellVisualWork_.Submit(
        L"dock-running-menu:" + running.identityKey,
        [applications, indexed, running, explorer, explorerName, pinSources] {
            if (explorer)
            {
                auto application = std::make_shared<CatalogApplication>();
                const auto path = snowdesktop::dock_explorer_pin::ExecutablePath();
                PIDLIST_ABSOLUTE target = nullptr;
                if (path.empty() || FAILED(SHParseDisplayName(path.c_str(), nullptr,
                        &target, 0, nullptr)) || !target)
                    return std::shared_ptr<CatalogApplication>{};
                application->entry.absolutePidl.reset(target);
                application->entry.name = explorerName;
                application->entry.parsingName = path;
                application->identity.executablePath = NormalizeDockExecutablePath(path);
                application->pinSources = pinSources;
                if (const auto folder = snowdesktop::dock_explorer_pin::ReadCurrentFolder(running.window))
                {
                    target = nullptr;
                    if (SUCCEEDED(SHParseDisplayName(folder->path.c_str(), nullptr,
                            &target, 0, nullptr)) && target)
                    {
                        auto current = std::make_shared<CatalogApplication>();
                        current->entry.absolutePidl.reset(target);
                        current->entry.name = folder->name;
                        current->entry.parsingName = folder->path;
                        current->folderPath = folder->path;
                        application->folderAlreadyPinned = snowdesktop::dock_explorer_pin::
                            AlreadyPinnedFolder(folder->path, pinSources);
                        application->currentFolder = std::move(current);
                    }
                }
                return application;
            }
            if (!indexed)
            {
                HIMAGELIST systemImageList = nullptr;
                *applications = BuildQuickNavigationAppIndex(
                    nullptr, systemImageList, 32);
            }
            std::vector<snowdesktop::dock_running_app_pin::ApplicationIdentity>
                identities;
            identities.reserve(applications->size());
            for (const auto& entry : *applications)
            {
                auto app = snowdesktop::dock_running_app_pin::ReadApplicationIdentity(
                    entry.absolutePidl.get());
                app.appUserModelId = ToUpperInvariant(app.appUserModelId);
                app.executablePath = NormalizeDockExecutablePath(app.executablePath);
                if (app.appUserModelId.empty())
                {
                    const auto target = snowdesktop::logical_slot_picker_rules::
                        NormalizeApplicationLaunchTarget(entry.parsingName);
                    constexpr std::wstring_view appsFolderMarker = L"APPSFOLDER\\";
                    const auto marker = ToUpperInvariant(target).find(appsFolderMarker);
                    if (marker != std::wstring::npos)
                        app.appUserModelId = ToUpperInvariant(
                            target.substr(marker + appsFolderMarker.size()));
                }
                identities.push_back(std::move(app));
            }
            const auto match = snowdesktop::dock_running_app_pin::FindApplication(
                identities, running.executablePath, running.appUserModelId,
                running.ancestorExecutablePaths);
            if (!match) return std::shared_ptr<CatalogApplication>{};
            auto application = std::make_shared<CatalogApplication>();
            application->entry = std::move((*applications)[*match]);
            application->identity = std::move(identities[*match]);
            return application;
        }, [showMenu, screenPoint, foreground = snowdesktop::private_pointer::ForegroundWindow()](
            std::shared_ptr<CatalogApplication> application) {
            POINT cursor{};
            // A slow Shell provider must not open an obsolete context menu
            // after the user has moved to another target or another window.
            if (snowdesktop::private_pointer::ForegroundWindow() != foreground || !snowdesktop::private_pointer::CursorPosition(&cursor) ||
                std::abs(cursor.x - screenPoint.x) > GetSystemMetrics(SM_CXDRAG) ||
                std::abs(cursor.y - screenPoint.y) > GetSystemMetrics(SM_CYDRAG))
                return;
            showMenu(std::move(application));
        }, hwnd_, kBackgroundShellReadyMessage);
    if (!submitted) showMenu(nullptr);
}

/**
 * @brief 连续显示行列调整菜单。
 * @details 标准 Win32 菜单执行命令后会结束。这里在每次调整完成后立即按
 *          最新行列数重建菜单，方便用户连续增加或减少行列。
 */
