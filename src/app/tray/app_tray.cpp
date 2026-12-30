#include "ui/render/choice_dialog.h"
#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "ui/input/private_pointer.h"
#include "app/menus/tray_context_menu_placement.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "desktop_icon_visibility_menu.h"
#include "desktop/desktop_icon_settings.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "diagnostics/window_order_log.h"
#include "dock/dock_settings.h"
#include "platform/operation_feedback.h"
#include "settings/general_settings.h"
#include "settings/settings_controller.h"
#include "shell/shell_item_visibility.h"
#include "system/panel/system_panel.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"

#include "desktop/desktop_namespace_registry.h"
#include <algorithm>
#include <optional>
#include <unordered_map>

// ── Tray ────────────────────────────────────────────────────

namespace
{
constexpr UINT kTrayArrangeNativeDesktop = 40015;
constexpr UINT kTrayArrangeNativeDesktopByRows = 40016;
constexpr UINT kTrayArrangeNativeDesktopByColumns = 40017;
constexpr UINT kTrayArrangeNativeDesktopStartNewLine = 40018;
constexpr UINT kTrayClearNativeDesktopLayout = 40019;
constexpr UINT kTrayArrangeNativeDesktopSplitRows = 40020;
constexpr UINT kMoveOverflowToPrimary = 52000;

constexpr wchar_t kArrangeStartNewLineGlyph[] = L"\uE132"; // arrow_wrap_20_regular

struct NativeArrangeMode
{
    UINT command;
    const char* labelKey;
    const wchar_t* glyph;
    bool byRows;
    bool splitRows;

    bool IsSelected(const GeneralSettings& settings) const
    {
        return byRows == settings.nativeDesktopArrangeByRows &&
            (!byRows || splitRows == settings.nativeDesktopArrangeSplitRows);
    }
};

constexpr NativeArrangeMode kNativeArrangeModes[]{
    {kTrayArrangeNativeDesktopByRows, L10N_KEY("app.interact.arrange_native_desktop_by_rows"),
        L"\uEC5B", true, false}, // table_stack_below_20_regular
    {kTrayArrangeNativeDesktopSplitRows, L10N_KEY("app.interact.arrange_native_desktop_split_rows"),
        L"\uF7C5", true, true}, // text_column_two_20_regular
    {kTrayArrangeNativeDesktopByColumns, L10N_KEY("app.interact.arrange_native_desktop_by_columns"),
        L"\uEC63", false, false}, // table_stack_right_20_regular
};

const wchar_t* NativeDesktopNewLineLabel(bool byRows)
{
    return _LW(byRows ? "app.interact.arrange_native_desktop_new_row"
                      : "app.interact.arrange_native_desktop_new_column");
}

thread_local HWND desktopIconRefreshMenu = nullptr;

struct DesktopIconRefreshMenuScope
{
    HWND previous = desktopIconRefreshMenu;
    ~DesktopIconRefreshMenuScope() { desktopIconRefreshMenu = previous; }
};

bool CaptureTraySurfaceAtPoint(POINT screenPoint, RECT& surfaceRect)
{
    HWND window = WindowFromPoint(screenPoint);
    if (!window)
        return false;
    HWND root = GetAncestor(window, GA_ROOT);
    if (!root || !IsWindowVisible(root) ||
        !GetWindowRect(root, &surfaceRect))
        return false;
    return PtInRect(&surfaceRect, screenPoint) != FALSE;
}

} // namespace

bool snowdesktop::tray_context_menu::AllowsDesktopIconRefresh(HWND activeMenu) noexcept
{
    return activeMenu && activeMenu == desktopIconRefreshMenu;
}

/**
 * @brief 添加系统托盘图标
 * @param force 是否强制重新添加
 */
void DesktopApp::AddTrayIcon(bool force)
{
    HWND owner = controlHwnd_ ? controlHwnd_ : hwnd_;
    trayIconController_.Add(owner, force);
}

/**
 * @brief 移除系统托盘图标
 */
void DesktopApp::RemoveTrayIcon()
{
    trayIconController_.Remove(hwnd_);
}

/**
 * @brief 显示系统托盘气泡通知
 * @param title 通知标题
 * @param message 通知内容
 */
void DesktopApp::ShowBalloonNotification(const std::wstring& title, const std::wstring& message)
{
    HWND owner = controlHwnd_ ? controlHwnd_ : hwnd_;
    trayIconController_.ShowBalloon(
        owner, {}, title, message);
}

/**
 * @brief 处理系统托盘回调消息
 * @param lParam 消息参数（含右键点击、双击等事件）
 */
void DesktopApp::OnTrayCallback(LPARAM lParam)
{
    switch (trayIconController_.ClassifyCallback(lParam))
    {
    case TrayCallbackAction::ShowContextMenu:
    {
        OnRightButtonDown(nullptr);
        POINT pt{};
        GetCursorPos(&pt);
        ShowTrayMenu(pt);
        break;
    }
    case TrayCallbackAction::ShowSettings:
        ShowSettingsWindow();
        break;
    case TrayCallbackAction::RestartApplication:
        (void)RequestRestart();
        break;
    default:
        break;
    }
}

/**
 * @brief 显示系统托盘右键菜单
 * @param screenPoint 屏幕坐标点
 */
void DesktopApp::ShowTrayMenu(POINT screenPoint)
{
    // Capture the anchor before SetForegroundWindow can close the flyout.
    // The virtual pointer has no shell tray surface. Using the unrelated
    // window under it as an exclusion rectangle can collapse the menu.
    const bool privateAnchor = snowdesktop::private_pointer::Active();
    const auto trayRow = !privateAnchor && systemPanel_
        ? systemPanel_->TrayRowAtPoint(screenPoint) : std::nullopt;
    RECT traySurface{};
    const bool hasTraySurface = !privateAnchor && !trayRow && CaptureTraySurfaceAtPoint(screenPoint, traySurface);
    PrepareMenuIconsForPoint(screenPoint);
    HMENU menu = CreatePopupMenu();
    if (!menu) { ClearMenuIcons(); return; }

    const auto statusLabel = [](const wchar_t* title,
                                const wchar_t* status) {
        std::wstring label = title;
        label += L"\t";
        label += status;
        return label;
    };
    const auto nativeArrangeOptionLabel = [&](const wchar_t* title, bool selected) {
        return statusLabel(title, _LW(selected ? "app.interact.on" : "app.interact.off"));
    };
    const auto canArrangeNativeLayout = [&] { return CanArrangeNativeDesktop() && !ExplorerRecoveryActive(); };
    const auto canClearNativeLayout = [&] { return canArrangeNativeLayout() && !nativeDesktopArrangeInFlight_; };

    std::vector<snowdesktop::DesktopNamespaceRegistration>
        namespaceRegistrations;
    struct VisibilityRow
    {
        std::wstring clsid;
        std::wstring title;
        bool visible;
    };
    std::unordered_map<UINT, VisibilityRow> visibilityRows;
    const auto visibilityLabel = [&](const VisibilityRow& row) {
        return statusLabel(row.title.c_str(), _LW(row.visible ? "app.interact.shown" : "app.interact.hidden"));
    };
    const auto addVisibility = [&](HMENU target, UINT command, std::wstring clsid, const std::wstring& title, bool visible) {
        VisibilityRow row{std::move(clsid), title, visible};
        if (AppendMenuW(target, MF_STRING, command, visibilityLabel(row).c_str()))
            visibilityRows.emplace(command, std::move(row));
    };
    HMENU iconMenu = CreatePopupMenu();
    HMENU nonSystemIconMenu = nullptr;
    if (iconMenu)
    {
        struct IS { UINT cmd; const wchar_t* clsid; const wchar_t* label; };
        const IS items[] = {
            { kTrayDesktopIconThisPC, kDesktopIconClsidThisPC, _LW("app.interact.computer") },
            { kTrayDesktopIconUserFiles, kDesktopIconClsidUserFiles, _LW("app.interact.user_files") },
            { kTrayDesktopIconNetwork, kDesktopIconClsidNetwork, _LW("app.interact.network") },
            { kTrayDesktopIconControlPanel, kDesktopIconClsidControlPanel, _LW("app.interact.control_panel") },
            { kTrayDesktopIconRecycleBin, kDesktopIconClsidRecycleBin, _LW("app.interact.recycle_bin") },
        };
        const auto stored = StoredDesktopIconKeys();
        for (const auto& s : items)
        {
            // Explorer hides these on our behalf. A visibility toggle would
            // duplicate the icon without returning it from its current owner.
            if (stored.contains(ToUpperInvariant(s.clsid)))
                AppendMenuW(iconMenu, MF_STRING | MF_GRAYED, s.cmd,
                    statusLabel(s.label, _LW("app.interact.desktop_icon_collected")).c_str());
            else
                addVisibility(iconMenu, s.cmd, ToUpperInvariant(s.clsid), s.label,
                    IsVisibleByDesktopIconSettings(s.clsid, settingsIconVisibility_));
        }

        // The menu only needs value metadata; PIDLs stay with the read cache.
        for (const auto& source : trayNamespaceRegistrations_)
        {
            snowdesktop::DesktopNamespaceRegistration entry;
            entry.clsid = source.clsid;
            entry.displayName = source.displayName;
            entry.targetPath = source.targetPath;
            entry.userScoped = source.userScoped;
            namespaceRegistrations.push_back(std::move(entry));
        }
        RefreshTrayNamespaceRegistrations();
        nonSystemIconMenu = CreatePopupMenu();
        UINT nextNamespaceCommand = kTrayDesktopNamespaceFirst;
        for (const auto& registration : namespaceRegistrations)
        {
            if (!nonSystemIconMenu || nextNamespaceCommand > kTrayDesktopNamespaceLast) break;
            if (snowdesktop::IsStandardDesktopIconClsid(registration.clsid)) continue;
            DWORD value = 0;
            auto clsid = ToUpperInvariant(registration.clsid);
            if (!TryReadDesktopIconRegistryValueAnyRoot(clsid, value)) continue;
            const auto cached = settingsIconVisibility_.find(clsid);
            addVisibility(nonSystemIconMenu, nextNamespaceCommand++, std::move(clsid), registration.displayName,
                cached == settingsIconVisibility_.end() ? value == 0 : cached->second);
        }
        if (nonSystemIconMenu && GetMenuItemCount(nonSystemIconMenu) > 0)
        {
            AppendMenuW(iconMenu, MF_SEPARATOR, 0, nullptr);
            if (!AppendMenuW(
                iconMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(
                    nonSystemIconMenu),
                _LW("app.interact.non_system_icons")))
            {
                DestroyMenu(nonSystemIconMenu);
                nonSystemIconMenu = nullptr;
            }
        }
        else if (nonSystemIconMenu)
        {
            DestroyMenu(nonSystemIconMenu);
            nonSystemIconMenu = nullptr;
        }
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(iconMenu), _LW("app.interact.desktop_icon_settings")))
        {
            DestroyMenu(iconMenu);
            iconMenu = nonSystemIconMenu = nullptr;
        }
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool nativeActive = !customDesktopVisible_;
    const bool offerNativeArrange = nativeActive && !generalSettings_.softwareDesktopEnabled;
    {
        const std::wstring modeLabel = statusLabel(
            _LW("app.interact.desktop_mode"),
            nativeActive ? _LW("app.interact.native_desktop")
                         : _LW("app.interact.software_desktop"));
        AppendMenuW(menu, MF_STRING, kTrayToggleDesktopMode,
            modeLabel.c_str());
    }
    std::vector<std::wstring> overflowIds;
    if (offerNativeArrange && widgetEngine_)
    {
        const bool canAdd = desktopItemsReady_ && !layoutReload_.Pending() && !ExplorerRecoveryActive() && !gameMode_.active;
        AppendBarAddWidgetMenu(menu);
        if (!canAdd) EnableMenuItem(menu, kContextBarAddWidgetMenu, MF_BYCOMMAND | MF_GRAYED);
        if (nativeWidgets_)
        {
            const auto overflow = nativeWidgets_->Overflow();
            HMENU entries = overflow.empty() ? nullptr : CreatePopupMenu();
            if (entries)
            {
                for (const auto& item : overflow)
                {
                    const auto owner = FindWidgetIndexById(item.id);
                    const bool storage = owner < widgets_.size() && SupportsStorageRenderer(widgets_[owner].type);
                    const auto index = storage ? owner : FindWidgetIndexById(item.contentId);
                    if (index >= widgets_.size()) continue;
                    const auto& active = widgets_[index];
                    const auto page = item.page;
                    const auto source = _LFW("app.grid.page_label", page ? std::to_wstring(page) : L"—");
                    const auto& title = active.title.empty() ? active.packageId : active.title;
                    const auto label = storage && active.nativeStorageHidden
                        ? _LFW("app.interact.restore_native_storage", title)
                        : _LFW("app.interact.move_widget_to_primary", source, title);
                    const auto commandId = kMoveOverflowToPrimary + static_cast<UINT>(overflowIds.size());
                    if (!AppendMenuW(entries, MF_STRING | (canAdd && item.canMove ? MF_ENABLED : MF_GRAYED),
                        commandId, label.c_str())) continue;
                    overflowIds.push_back(item.id);
                    SetMenuItemIcon(entries, commandId, snowdesktop::menu_fluent_glyphs::kWindowsDisplaySettings,
                        MenuIconFont::FluentRegular);
                }
                const auto id = reinterpret_cast<UINT_PTR>(entries);
                if (overflowIds.empty() || !AppendMenuW(menu, MF_POPUP, id, _LW("app.interact.overflow_widgets")))
                    DestroyMenu(entries);
                else SetMenuItemIcon(menu, id, snowdesktop::menu_fluent_glyphs::kBarDisplayScope,
                    MenuIconFont::FluentRegular);
            }
        }
    }
    if (offerNativeArrange)
    {
        const UINT arrangeAvailability = canArrangeNativeLayout() ? MF_ENABLED : MF_GRAYED;
        AppendMenuW(menu, MF_STRING | arrangeAvailability,
            kTrayArrangeNativeDesktop, _LW("app.interact.arrange_native_desktop"));
        SetMenuItemIcon(menu, kTrayArrangeNativeDesktop,
            snowdesktop::menu_fluent_glyphs::kSort, MenuIconFont::FluentRegular);

        if (HMENU advanced = CreatePopupMenu())
        {
            const bool byRows = generalSettings_.nativeDesktopArrangeByRows;
            const bool startNewLine = generalSettings_.nativeDesktopArrangeStartNewLine;
            const UINT clearAvailability = canClearNativeLayout() ? MF_ENABLED : MF_GRAYED;
            if (std::ranges::all_of(kNativeArrangeModes, [&](const auto& mode) {
                    return AppendMenuW(advanced, MF_STRING, mode.command,
                        nativeArrangeOptionLabel(_LW(mode.labelKey), mode.IsSelected(generalSettings_)).c_str());
                }) &&
                AppendMenuW(advanced, MF_SEPARATOR, 0, nullptr) &&
                AppendMenuW(advanced, MF_STRING, kTrayArrangeNativeDesktopStartNewLine,
                    nativeArrangeOptionLabel(NativeDesktopNewLineLabel(byRows), startNewLine).c_str()) &&
                AppendMenuW(advanced, MF_SEPARATOR, 0, nullptr) &&
                AppendMenuW(advanced, MF_STRING | clearAvailability, kTrayClearNativeDesktopLayout,
                    _LW("app.interact.clear_native_layout")) &&
                AppendMenuW(menu, MF_POPUP | arrangeAvailability, reinterpret_cast<UINT_PTR>(advanced),
                    _LW("app.interact.arrange_native_desktop_advanced")))
            {
                for (const auto& mode : kNativeArrangeModes)
                    SetMenuItemIcon(advanced, mode.command, mode.glyph, MenuIconFont::FluentRegular);
                SetMenuItemIcon(advanced, kTrayArrangeNativeDesktopStartNewLine,
                    kArrangeStartNewLineGlyph, MenuIconFont::FluentRegular);
                SetMenuItemIcon(advanced, kTrayClearNativeDesktopLayout, L"\uF2ED");
                SetMenuItemInlineAction(menu, kTrayArrangeNativeDesktop, kTrayArrangeNativeDesktop,
                    false, false, true, true);
                SetMenuItemInlineAction(menu, reinterpret_cast<UINT_PTR>(advanced), kTrayArrangeNativeDesktop,
                    true, false, true);
            }
            else
                DestroyMenu(advanced);
        }
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTraySettingsCommand, _LW("app.menu.settings"));
    AppendMenuW(menu, MF_STRING, kTrayRestartExplorerCommand, _LW("app.interact.restart_explorer_menu"));
    AppendMenuW(menu, MF_STRING, kTrayRestartCommand, _LW("app.interact.restart_app"));
    AppendMenuW(menu, MF_STRING, kTrayExitCommand, _LW("app.interact.exit_app"));

    if (iconMenu)
        SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(iconMenu), L"");
    if (nonSystemIconMenu)
    {
        SetMenuItemIcon(
            iconMenu,
            reinterpret_cast<UINT_PTR>(
                nonSystemIconMenu),
            L"");
    }
    SetMenuItemIcon(menu, kTrayToggleDesktopMode,
        nativeActive ? L"" : L"");
    SetMenuItemIcon(menu, kTraySettingsCommand, L"");
    SetMenuItemIcon(menu, kTrayRestartExplorerCommand, L"");
    SetMenuItemIcon(menu, kTrayRestartCommand, L"");
    SetMenuItemIcon(menu, kTrayExitCommand, L"");
    HWND menuOwner = controlHwnd_ ? controlHwnd_ : hwnd_;
    if (!snowdesktop::private_pointer::Active()) SetForegroundWindow(menuOwner);
    const DesktopIconRefreshMenuScope refreshMenuScope;
    const HWND previousNativeArrangeMenu = nativeDesktopArrangeMenu_;
    const auto keepOpen = [&](UINT choice, auto& items) {
        const auto mode = std::ranges::find(kNativeArrangeModes, choice, &NativeArrangeMode::command);
        if (mode != std::ranges::end(kNativeArrangeModes) ||
            choice == kTrayArrangeNativeDesktopStartNewLine)
        {
            if (!canArrangeNativeLayout()) return true;
            auto preferences = generalSettings_;
            if (choice == kTrayArrangeNativeDesktopStartNewLine)
                preferences.nativeDesktopArrangeStartNewLine = !preferences.nativeDesktopArrangeStartNewLine;
            else
            {
                preferences.nativeDesktopArrangeByRows = mode->byRows;
                preferences.nativeDesktopArrangeSplitRows = mode->splitRows;
            }
            if (preferences.nativeDesktopArrangeByRows == generalSettings_.nativeDesktopArrangeByRows &&
                preferences.nativeDesktopArrangeSplitRows == generalSettings_.nativeDesktopArrangeSplitRows &&
                preferences.nativeDesktopArrangeStartNewLine == generalSettings_.nativeDesktopArrangeStartNewLine)
                return true;
            if (settingsController_ && !settingsController_->SynchronizeGeneral(preferences))
            {
                MessageBeep(MB_ICONWARNING);
                return true;
            }
            if (!SaveGeneralSettings(GetGeneralSettingsPath().c_str(), preferences))
            {
                if (settingsController_) (void)settingsController_->SynchronizeGeneral(generalSettings_);
                MessageBeep(MB_ICONWARNING);
                return true;
            }
            generalSettings_.nativeDesktopArrangeByRows = preferences.nativeDesktopArrangeByRows;
            generalSettings_.nativeDesktopArrangeSplitRows = preferences.nativeDesktopArrangeSplitRows;
            generalSettings_.nativeDesktopArrangeStartNewLine = preferences.nativeDesktopArrangeStartNewLine;
            snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
                const auto itemMode = std::ranges::find(kNativeArrangeModes, item.command, &NativeArrangeMode::command);
                if (itemMode != std::ranges::end(kNativeArrangeModes))
                    item.label = nativeArrangeOptionLabel(_LW(itemMode->labelKey), itemMode->IsSelected(preferences));
                else if (item.command == kTrayArrangeNativeDesktopStartNewLine)
                    item.label = nativeArrangeOptionLabel(
                        NativeDesktopNewLineLabel(preferences.nativeDesktopArrangeByRows),
                        preferences.nativeDesktopArrangeStartNewLine);
            });
            nativeDesktopArrangeMenu_ = snowdesktop::modern_menu::ActiveRootWindow();
            ArrangeNativeDesktopFromSoftwareLayout(true);
            return true;
        }
        const auto found = visibilityRows.find(choice);
        if (found == visibilityRows.end()) return false;
        auto& row = found->second;
        if (StoredDesktopIconKeys().contains(row.clsid)) return true;
        const bool visible = IsVisibleByDesktopIconSettings(row.clsid, settingsIconVisibility_);
        if (!snowdesktop::shell_item_visibility::CommitDesktopIconVisibility(
                row.clsid, !visible, settingsIconVisibility_, WriteDesktopIconRegistryValue))
        {
            MessageBeep(MB_ICONWARNING);
            return true;
        }
        row.visible = !visible;
        snowdesktop::modern_menu::VisitItems(items, [&](auto& item) {
            if (item.command == choice) item.label = visibilityLabel(row);
        });
        desktopIconRefreshMenu = snowdesktop::modern_menu::ActiveRootWindow();
        RequestShellRefresh();
        return true;
    };
    const auto configure = [&](snowdesktop::modern_menu::Options& options) {
        if (trayRow)
        {
            const auto& anchor = *trayRow;
            snowdesktop::tray_context_menu::ConfigureTrayRowMenu(options, screenPoint, anchor.row);
            // Keep the existing Dock floor. If the panel overtakes it, the
            // menu loop must also restore the menu above that actual HWND.
            options.zOrderFloor = [dockFloor = options.zOrderFloor, panel = anchor.panel]() -> HWND {
                const HWND dock = dockFloor ? dockFloor() : nullptr;
                if (!IsWindowVisible(panel) || GetWindowThreadProcessId(panel, nullptr) != GetCurrentThreadId())
                    return dock;
                return dock && snowdesktop::popup_window_pair_z_order::IsAbove(dock, panel) ? dock : panel;
            };
            snowdesktop::diagnostics::window_order::ObserveTrayMenu(options.eventPump, anchor.panel);
        }
    };
    std::function<void()> applyWidget;
    const UINT command = offerNativeArrange && widgetEngine_
        ? ShowBarWidgetContextMenu(menu, screenPoint, menuOwner,
            (trayRow || privateAnchor) ? AddWidgetSurface::NativeDesktop : AddWidgetSurface::NativeTray,
            MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST), false, keepOpen, applyWidget,
            nullptr, configure, nullptr, {}, hasTraySurface ? &traySurface : nullptr)
        : ShowModernMenu(menu, screenPoint, menuOwner, false, !trayRow && !privateAnchor,
            hasTraySurface ? &traySurface : nullptr, keepOpen, {}, {}, nullptr, {}, false, 0, 0,
            {}, false, nullptr, configure);

    nativeDesktopArrangeMenu_ = previousNativeArrangeMenu;
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    if (offerNativeArrange && !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled)
    {
        if (applyWidget) return applyWidget();
        if (command >= kMoveOverflowToPrimary && command - kMoveOverflowToPrimary < overflowIds.size())
        {
            const auto index = FindWidgetIndexById(overflowIds[command - kMoveOverflowToPrimary]);
            if (nativeWidgets_ && index < widgets_.size() && desktopItemsReady_ && !layoutReload_.Pending())
                nativeWidgets_->MoveOverflowToPrimary(widgets_[index]);
            return;
        }
    }
    switch (command)
    {
    case kTrayToggleDesktopMode:
        SetSoftwareDesktopEnabled(!customDesktopVisible_, true);
        break;
    case kTrayArrangeNativeDesktop:
        if (canArrangeNativeLayout()) ArrangeNativeDesktopFromSoftwareLayout();
        break;
    case kTrayClearNativeDesktopLayout:
        if (canClearNativeLayout() &&
            snowdesktop::choice_dialog::Confirm(ShellDialogOwnerHwnd(), collectionPopupAppearance_,
                _LW("app.interact.clear_native_layout"), _LW("app.interact.clear_native_layout_confirm"),
                _LW("app.interact.clear_native_layout"), _LW("settings.dialog.cancel"),
                snowdesktop::choice_dialog::Tone::Destructive) &&
            canClearNativeLayout() && !RestartExplorerWithRecovery(true))
            snowdesktop::operation_feedback::ShowMessageBox(menuOwner,
                _LW("app.interact.clear_native_layout_failed"), L"SnowDesktop", MB_OK | MB_ICONWARNING);
        break;
    case kTraySettingsCommand:
        ShowSettingsWindow();
        break;
    case kTrayRestartCommand:
        (void)RequestRestart();
        break;
    case kTrayRestartExplorerCommand:
        if (!RestartExplorerWithRecovery())
            snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_ ? controlHwnd_ : hwnd_,
                _LW("app.interact.restart_explorer_fail"),
                L"SnowDesktop", MB_OK | MB_ICONWARNING);
        break;
    case kTrayExitCommand:
        RequestExit();
        break;
    }
}

void DesktopApp::RefreshTrayNamespaceRegistrations()
{
    shellModelWork_.Submit(L"tray-namespaces", [] {
        return snowdesktop::LoadDesktopNamespaceRegistrations();
    }, [this](auto registrations) {
        trayNamespaceRegistrations_ = std::move(registrations);
    }, hwnd_, kBackgroundShellReadyMessage);
}
