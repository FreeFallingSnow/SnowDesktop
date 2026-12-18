#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "ui/menu/modern_menu_input.h"
#include "desktop/desktop_icon_settings.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "settings/animation_settings.h"
#include "common/utils.h"
#include "shell/shell_item_visibility.h"
#include "desktop/desktop_item_reference_migration.h"
#include "icons/large_icon_assets.h"
#include "layout/collection_popup_layout.h"
#include "layout/list_detail_rules.h"
#include "steam/steam_entitlement.h"
#include "app/input/widget_search_context_menu.h"
#include "icons/large_icon_steam.h"
#include "icons/large_icon_preset_rules.h"
#include "icons/large_icon_edit_rules.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/right_click_contract.h"
#include "ui/menu/modern_menu_appearance_rules.h"
#include "app/shell/shell_item_action_rules.h"
#include "shell/shell_context_menu_invoke.h"
#include "shell/shell_context_menu_site.h"
#include "shell/shell_start_pin.h"
#include "shell/namespace_menu_actions.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "app/shell/shell_icon_request.h"

namespace
{
constexpr UINT kContextConvertFolderMapping = 41438;
constexpr UINT kContextRemoveDockMapping = 41439;
constexpr UINT kContextNamespaceActionFirst = 42000;
constexpr UINT kContextFilePreview = 42100;
}

// Desktop-item and Shell-backed context menus.

bool DesktopApp::IsAdministratorRunnablePath(
    const std::wstring& path) const
{
    if (path.empty())
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return false;
    const wchar_t* extension = PathFindExtensionW(path.c_str());
    if (!extension)
        return false;
    std::wstring normalizedExtension(extension);
    CharLowerBuffW(
        normalizedExtension.data(),
        static_cast<DWORD>(normalizedExtension.size()));
    return
        snowdesktop::shell_item_action_rules::
            IsAdministratorRunnableExtension(normalizedExtension);
}

bool DesktopApp::RunPathAsAdministrator(
    const std::wstring& path)
{
    if (!IsAdministratorRunnablePath(path))
        return false;

    // ShellExecuteEx(runas) can wait for the consent UI or a third-party
    // shortcut handler. Keep that wait off the rendering/input thread while
    // using a dedicated queue so a pending prompt cannot delay ordinary Open.
    // The independent input proxy remains activatable after a quick panel or
    // menu closes. Never activate the Explorer-owned desktop render child.
    return shellElevationWorker_.Enqueue(
        ShellLaunchOwnerHwnd(),
        path);
}

bool DesktopApp::RunPathAsAdministratorAfterMenu(
    const std::wstring& path)
{
    if (!IsAdministratorRunnablePath(path))
        return false;

    // The elevation worker can race the tail of the menu's input handler.
    // Defer one UI turn so Windows has retired the active menu before the
    // worker requests foreground access for the consent broker.
    return uiAnimationScheduler_.ScheduleOnce(
        1,
        [this, path](snowdesktop::UiScheduleToken) {
            const HWND owner = ShellLaunchOwnerHwnd();
            if (owner)
                FocusKeyboardWindow(owner, true, L"Administrator launch owner");
            RunPathAsAdministrator(path);
        }) != 0;
}

void DesktopApp::ShowPathProperties(
    const std::wstring& path)
{
    if (path.empty())
        return;
    SHObjectProperties(
        ShellDialogOwnerHwnd(), SHOP_FILEPATH,
        path.c_str(), nullptr);
}

void DesktopApp::ShowItemContextMenu(
    POINT screenPoint, int itemIndex, bool dockFrequentItem,
    bool keepQuickNavigationOpen,
    std::optional<RECT> dockRenameAnchor,
    std::optional<size_t> dockMappingEntryIndex,
    bool dockApplicationItem,
    std::optional<size_t> dockEntryIndex,
    std::optional<RendererRenameAnchor> rendererAnchor)
{
    if (itemIndex < 0 || static_cast<size_t>(itemIndex) >= items_.size()) return;
    if (!snowdesktop::private_pointer::Active())
        explorerIconVisibility_.CancelUnmodifiedLabelEdit(desktopWindows_.listView);
    if (!snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000))
    {
        ShowShellContextMenu(screenPoint, itemIndex, keepQuickNavigationOpen, dockRenameAnchor, dockMappingEntryIndex,
            rendererAnchor);
        return;
    }
    const std::wstring menuItemKey = items_[itemIndex].layoutKey;
    const std::wstring menuParsingPath = items_[itemIndex].parsingName;
    PrepareMenuIconsForPoint(screenPoint);

    const bool dockMapping =
        dockMappingEntryIndex &&
        *dockMappingEntryIndex < dockEntries_.size() &&
        snowdesktop::
            desktop_item_reference_migration::
                IsDockMapping(
                    dockEntries_[*dockMappingEntryIndex]) &&
        snowdesktop::
            desktop_item_reference_migration::
                KeysEqual(
                    dockEntries_[*dockMappingEntryIndex].
                        reference,
                    items_[static_cast<size_t>(
                        itemIndex)].layoutKey);
    const bool directDockFolder =
        dockEntryIndex &&
        *dockEntryIndex < dockEntries_.size() &&
        dockEntries_[*dockEntryIndex].type ==
            DockEntryType::DesktopItem &&
        IsFolderDockEntry(
            dockEntries_[*dockEntryIndex]);
    DockEntry* dockFolderEntry = directDockFolder
        ? &dockEntries_[*dockEntryIndex]
        : nullptr;
    const auto canToggleDockFolderFan = [&] {
        return dockFolderEntry && snowdesktop::collection_popup_layout::SupportsFanOnDock(
            DockLayoutForMonitor(MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST)).position);
    };

    int selectedCount = 0;
    size_t selectedFileCount = 0;
    size_t selectedNamespaceCount = 0;
    for (const auto& item : items_)
    {
        if (!item.selected)
            continue;
        ++selectedCount;
        if (!item.desktopIconClsid.empty())
            ++selectedNamespaceCount;
    }

    std::vector<std::wstring> selectedFilePaths;
    for (const auto& item : items_)
    {
        if (!item.selected)
            continue;
        wchar_t path[MAX_PATH]{};
        if (SHGetPathFromIDListW(item.absolutePidl.get(), path))
        {
            selectedFilePaths.emplace_back(path);
            if (item.desktopIconClsid.empty())
                ++selectedFileCount;
        }
    }

    bool canFile = !items_[itemIndex].desktopIconClsid.empty() ? false : true;
    std::wstring itemPath;
    if (canFile)
    {
        wchar_t path[MAX_PATH]{};
        if (!SHGetPathFromIDListW(items_[itemIndex].absolutePidl.get(), path))
            canFile = false;
        else
            itemPath = path;
    }
    const bool canReveal = selectedCount == 1 && canFile &&
        snowdesktop::item_location::CanReveal(itemPath);
    const bool canCopyPath =
        selectedCount > 0 &&
        selectedFilePaths.size() == static_cast<size_t>(selectedCount);
    const bool canRunAsAdministrator =
        selectedCount == 1 &&
        IsAdministratorRunnablePath(itemPath);
    const bool administratorLaunch =
        selectedCount == 1 &&
        snowdesktop::ShellLaunchWorker::
            PathRequestsAdministrator(itemPath);
    const bool canOpen =
        selectedCount == 1 && !administratorLaunch;
    const bool protectedDesktopIcon = selectedCount == 1 && IsProtectedDesktopIcon(items_[itemIndex]);
    const bool namespaceItem = selectedCount == 1 &&
        (!items_[itemIndex].desktopIconClsid.empty() || protectedDesktopIcon);
    // Query only built-in namespace verbs before displaying the custom popup.
    // Retain the selection and aggregate until its original token is invoked.
    Pidl namespaceSnapshot;
    ComPtr<IShellFolder> namespaceFolder;
    snowdesktop::ShellContextMenuSite namespaceSite;
    ComPtr<IContextMenu> namespaceContext;
    struct NativeMenuOwner { HMENU value = nullptr; ~NativeMenuOwner() { if (value) DestroyMenu(value); } } namespaceNative;
    std::vector<std::pair<UINT, snowdesktop::namespace_menu_actions::Command>> namespaceActions;
    if (namespaceItem && desktopFolder_)
    {
        const HWND owner = ShellDialogOwnerHwnd();
        namespaceFolder = desktopFolder_;
        if (items_[itemIndex].childPidl.get())
            namespaceSnapshot.reset(ILCloneFull(items_[itemIndex].childPidl.get()));
        PCUITEMID_CHILD child = reinterpret_cast<PCUITEMID_CHILD>(namespaceSnapshot.get());
        namespaceNative.value = CreatePopupMenu();
        if (child && namespaceNative.value)
        {
            const auto bindNamespace = [&](HWND bindOwner, IContextMenu** target) {
                return namespaceFolder->GetUIObjectOf(bindOwner, 1, &child, IID_IContextMenu,
                    nullptr, reinterpret_cast<void**>(target));
            };
            const std::wstring clsid = !items_[itemIndex].desktopIconClsid.empty()
                ? items_[itemIndex].desktopIconClsid : ExtractClsidText(items_[itemIndex].parsingName);
            constexpr UINT flags = CMF_NORMAL | CMF_SYNCCASCADEMENU;
            const HRESULT result = snowdesktop::namespace_menu_actions::CanQueryWithoutFileProviders(clsid)
                ? namespaceSite.BuildNamespaceMenu(owner, namespaceNative.value, 1, 0x7fff, flags,
                    bindNamespace, namespaceContext.GetAddressOf())
                : namespaceSite.BuildMenu(namespaceFolder.Get(), owner, namespaceNative.value, 1, 0x7fff, flags,
                    bindNamespace, namespaceContext.GetAddressOf());
            if (SUCCEEDED(result))
            {
                const wchar_t* verbs[] = {L"manage", L"empty", L"connectNetworkDrive", L"disconnectNetworkDrive", L"properties"};
                for (size_t i = 0; i < std::size(verbs); ++i)
                    if (auto action = snowdesktop::namespace_menu_actions::Find(namespaceContext.Get(), namespaceNative.value, verbs[i]))
                        namespaceActions.emplace_back(i == 4 ? kContextPropertiesCommand : kContextNamespaceActionFirst + static_cast<UINT>(i), std::move(*action));
            }
        }
    }
    const auto namespaceProperty = std::find_if(namespaceActions.begin(), namespaceActions.end(), [](const auto& entry) { return entry.first == kContextPropertiesCommand; });
    const bool canShowProperties = (selectedCount == 1 && canFile && !itemPath.empty()) ||
        (namespaceProperty != namespaceActions.end() && namespaceProperty->second.enabled);
    const auto removalAction =
        snowdesktop::shell_item_action_rules::
            ResolveRemovalAction(
                static_cast<size_t>(selectedCount),
                selectedFileCount,
                selectedNamespaceCount,
                dockMapping,
                protectedDesktopIcon);
    const bool canRemove = removalAction !=
        snowdesktop::shell_item_action_rules::
            RemovalAction::Disabled;
    const bool hidesDesktopNamespace = removalAction ==
        snowdesktop::shell_item_action_rules::
            RemovalAction::HideDesktopNamespace;
    const bool canCloseDockApplication =
        dockApplicationItem &&
        GetDockWindowVisualState(
            static_cast<size_t>(itemIndex)) !=
            DockWindowVisualState::Closed;

    const auto canConvertFolder = [&](size_t index, const std::wstring& path) {
        if (index >= items_.size() || path.empty()) return false;
        const auto& item = items_[index];
        const bool pinnedDock = dockEntryIndex && *dockEntryIndex < dockEntries_.size() &&
            dockEntries_[*dockEntryIndex].type == DockEntryType::DesktopItem &&
            snowdesktop::folder_mapping_visibility::EqualInsensitive(
                dockEntries_[*dockEntryIndex].reference, item.layoutKey);
        const DWORD attributes = item.isShortcut ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
        const bool folderTarget = item.isShortcut
            ? item.shortcutTarget.directory || snowdesktop::item_location::IsLibraryAddress(item.shortcutTarget.extension) ||
                snowdesktop::item_location::IsStoredLibraryShortcut(path)
            : (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) ||
                snowdesktop::item_location::IsLibraryAddress(path);
        return snowdesktop::folder_mapping_visibility::CanConvert(
            static_cast<size_t>(std::count_if(items_.begin(), items_.end(),
                [](const DesktopItem& candidate) { return candidate.selected; })),
            folderTarget, !item.desktopIconClsid.empty() || IsProtectedDesktopIcon(item),
            pinnedDock || (!dockFrequentItem && !dockApplicationItem && !dockMapping && !dockEntryIndex &&
                !keepQuickNavigationOpen && item.gridCell.pageId != kDockPageId &&
                !IsItemInAnyWidget(item)),
            snowdesktop::folder_mapping_visibility::HasMappingForItem(item, widgets_));
    };
    const bool canConvertFolderMapping = canFile &&
        canConvertFolder(static_cast<size_t>(itemIndex), itemPath);
    const std::wstring folderMappingSourceKey = items_[itemIndex].layoutKey;

    HMENU menu = CreatePopupMenu();
    HMENU detailsMenu = nullptr;
    const QuickNavigationFavorite quickNavigationFavorite =
        selectedCount == 1
        ? CreateQuickNavigationFavoriteFromDesktopItem(
            static_cast<size_t>(itemIndex))
        : QuickNavigationFavorite{};
    const auto largeIconKey = items_[itemIndex].layoutKey;
    std::vector<std::wstring> largeIconKeys{largeIconKey};
    for (const auto& item : items_)
        if (item.selected && item.layoutKey != largeIconKey) largeIconKeys.push_back(item.layoutKey);
    const auto allLargeIcons = [&](auto predicate) {
        for (const auto& key : largeIconKeys)
        {
            const auto index = FindItemIndexByKey(key);
            if (index >= items_.size() || !items_[index].largeIcon || IsItemInAnyWidget(items_[index]) ||
                items_[index].gridCell.pageId == kDockPageId || !predicate(*items_[index].largeIcon)) return false;
        }
        return true;
    };
    const auto largeIconToggleLabel = [&](const char* key, auto predicate) {
        const auto* status = allLargeIcons(predicate) ? _LW("app.interact.on")
            : allLargeIcons([&](const auto& config) { return !predicate(config); })
                ? _LW("app.interact.off") : _LW("largeIcon.mixed");
        return std::wstring(_LW(key)) + L"\t" + status;
    };
    const auto hoverOnly = [](const auto& config) { return config.showOnHoverOnly; };
    const auto keepWhenHidden = [](const auto& config) { return config.keepWhenDesktopHidden; };
    const bool desktopLargeIconMenu = !dockFrequentItem && !dockApplicationItem &&
        !dockMapping && !dockEntryIndex && !keepQuickNavigationOpen &&
        !IsItemInAnyWidget(items_[itemIndex]) && items_[itemIndex].gridCell.pageId != kDockPageId;
    const bool largeIconMenu = desktopLargeIconMenu &&
        allLargeIcons([](const auto&) { return true; });
    const bool createLargeIcons = desktopLargeIconMenu && !largeIconMenu &&
        std::all_of(largeIconKeys.begin(), largeIconKeys.end(), [&](const auto& key) {
            const auto index = FindItemIndexByKey(key);
            return index < items_.size() && !IsItemInAnyWidget(items_[index]) && items_[index].gridCell.pageId != kDockPageId;
        });
    const auto entitlement = steamEntitlementService_
        ? steamEntitlementService_->Current() : snowdesktop::steam_entitlement::Snapshot{};
    using snowdesktop::large_icon_edit_rules::EntryAccess;
    const auto largeIconAccess = snowdesktop::large_icon_edit_rules::ResolveEntryAccess(
        entitlement.bridgeAvailable, entitlement.registered);
    const auto customIconIdentity = items_[itemIndex].layoutKey;
    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const bool searchResultMenu =
        (keepQuickNavigationOpen && !GetQuickNavigationEffectiveSearchText().empty()) ||
        snowdesktop::widget_search_context_menu::IsSearchResultAtPoint(containers_, clientPoint);
    const auto iconPersonalization = !searchResultMenu && selectedCount == 1 && !items_[itemIndex].largeIcon ?
        AppendIconOverrideMenu(nullptr, customIconIdentity) : nullptr;
    if (iconPersonalization && dockEntryIndex && *dockEntryIndex < dockEntries_.size() &&
        IsRecycleBinDockEntry(dockEntries_[*dockEntryIndex]) &&
        !iconOverrides_.contains(ResolveIconTarget(customIconIdentity)) &&
        !ResolveIconAppearance(customIconIdentity).enabled)
    {
        const auto label = std::wstring(_LW("app.dock.add_icon_border")) + L"\t" +
            _LW(dockSettings_.recycleBinIconBorder ? "app.interact.on" : "app.interact.off");
        AppendMenuW(iconPersonalization, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(iconPersonalization, MF_STRING, kContextDockRecycleBinIconBorder, label.c_str());
        SetMenuItemIcon(iconPersonalization, kContextDockRecycleBinIconBorder,
            snowdesktop::menu_fluent_glyphs::kIconBorder, MenuIconFont::FluentRegular);
    }
    if (largeIconMenu)
    {
        if (items_[itemIndex].largeIcon && largeIconAccess == EntryAccess::Edit)
        {
            namespace presets = snowdesktop::large_icon_preset_rules;
            const bool hasEdge = std::all_of(largeIconKeys.begin(), largeIconKeys.end(), [&](const auto& key) {
                const auto runtime = largeIconRuntime_.find(key);
                return runtime != largeIconRuntime_.end() && runtime->second.asset && runtime->second.asset->hasEdgeColor;
            });
            const bool editable = CanEditLargeIcons();
            HMENU settings = CreatePopupMenu();
            HMENU backgrounds = CreatePopupMenu(), effects = CreatePopupMenu();
            for (size_t i = 0; i < presets::backgrounds.size(); ++i)
            {
                const auto option = presets::backgrounds[i];
                if (!allLargeIcons([&](const auto& c) { return presets::BackgroundVisible(option.value, hasEdge, c); })) continue;
                const auto id = kContextLargeIconBackgroundFirst + static_cast<UINT>(i);
                AppendMenuW(backgrounds, MF_STRING | (editable ? 0 : MF_GRAYED) |
                    (allLargeIcons([&](const auto& c) { return presets::Background(c) == option.value; }) ? MF_CHECKED : 0), id, _LW(option.label));
            }
            for (size_t i = 0; i < presets::effects.size(); ++i)
            {
                const auto option = presets::effects[i];
                const bool enabled = editable && allLargeIcons([&](const auto& c) { return option.value != 2 || !snowdesktop::IsLargeIconFill(c); });
                AppendMenuW(effects, MF_STRING | (enabled ? 0 : MF_GRAYED) |
                    (allLargeIcons([&](const auto& c) { return presets::Effect(c) == option.value; }) ? MF_CHECKED : 0),
                    kContextLargeIconEffectFirst + static_cast<UINT>(i), _LW(option.label));
            }
            AppendMenuW(settings, MF_POPUP | (editable ? 0 : MF_GRAYED), reinterpret_cast<UINT_PTR>(backgrounds), _LW("largeIcon.backgroundSettings"));
            AppendMenuW(settings, MF_POPUP | (editable ? 0 : MF_GRAYED), reinterpret_cast<UINT_PTR>(effects), _LW("largeIcon.effectsSection"));
            AppendMenuW(settings, MF_STRING | (editable ? 0 : MF_GRAYED),
                kContextLargeIconHoverOnly, largeIconToggleLabel("app.interact.hover_only", hoverOnly).c_str());
            AppendMenuW(settings, MF_STRING | (editable ? 0 : MF_GRAYED),
                kContextLargeIconKeepWhenHidden, largeIconToggleLabel("app.interact.keep_when_hidden", keepWhenHidden).c_str());
            SetMenuItemIcon(settings, kContextLargeIconHoverOnly, L"\uF06E");
            SetMenuItemIcon(settings, kContextLargeIconKeepWhenHidden, L"\uF108");
            AppendMenuW(settings, MF_STRING | (editable ? 0 : MF_GRAYED),
                kContextLargeIconPickSettings, _LW("largeIcon.pickSettings"));
            SetMenuItemIcon(settings, kContextLargeIconPickSettings, L"\uF1FB");
            AppendMenuW(settings, MF_STRING, kContextLargeIconSettings, _LW("largeIcon.detailedSettings"));
            SetMenuItemIcon(settings, reinterpret_cast<UINT_PTR>(backgrounds), L"\uF53F");
            SetMenuItemIcon(settings, reinterpret_cast<UINT_PTR>(effects), L"\uF0D0");
            SetMenuItemIcon(settings, kContextLargeIconSettings, L"\uF013");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(settings), _LW("largeIcon.settings"));
            SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(settings), L"\uF013");
        }
        else if (largeIconAccess != EntryAccess::Hidden)
            AppendMenuW(menu, MF_STRING, kContextLargeIconSettings, _LW("largeIcon.settings"));
        // Returning to ordinary icons must remain available without the Bridge.
        AppendMenuW(menu, MF_STRING, kContextLargeIconRestore, _LW("largeIcon.restore"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    else if (createLargeIcons && largeIconAccess != EntryAccess::Hidden)
    {
        AppendMenuW(iconPersonalization ? iconPersonalization : menu, MF_STRING,
            kContextLargeIconCreate, _LW(largeIconKeys.size() > 1 ? "largeIcon.createSelected" : "largeIcon.create"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, canOpen ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextOpenCommand, _LW("app.menu.open"));
    if (selectedCount == 1 && canOpen && canFile && !namespaceItem && !dockEntryIndex &&
        !dockFrequentItem && !dockApplicationItem)
    {
        if (const auto available = filePreview_.Current(); !available.providers.empty())
        {
            const DWORD attributes = GetFileAttributesW(itemPath.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            {
                const auto providerName = available.providers.front().kind == snowdesktop::file_preview::Kind::QuickLook
                    ? L"QuickLook" : L"PowerToys";
                const auto label = std::wstring(_LW("app.menu.preview")) + L'\t' + providerName;
                AppendMenuW(menu, MF_STRING, kContextFilePreview, label.c_str());
            }
        }
    }
    if (canOpen && !keepQuickNavigationOpen && !dockEntryIndex && !dockMappingEntryIndex &&
        !dockFrequentItem && !dockApplicationItem && !namespaceItem)
        AppendFolderPreviewOpenMenuItem(menu, clientPoint, menuParsingPath);
    if (canConvertFolderMapping)
        AppendMenuW(menu, MF_STRING, kContextConvertFolderMapping,
            _LW("app.menu.convert_folder_mapping"));
    if (!namespaceItem)
    {
        AppendMenuW(menu, canCopyPath ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextCopyPathCommand, _LW("app.menu.copy_path"));
        AppendMenuW(menu, canReveal ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextRevealLocationCommand, _LW("app.menu.open_file_location"));
    }
    AppendQuickNavigationFavoriteMenuItem(
        menu, quickNavigationFavorite);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (!namespaceItem)
    {
        AppendMenuW(menu,
            canRunAsAdministrator ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextRunAsAdministratorCommand,
            _LW("app.menu.run_as_administrator"));
    }
    AppendMenuW(menu,
        canShowProperties ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextPropertiesCommand, _LW("app.menu.properties"));
    if(iconPersonalization)
    {
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(iconPersonalization),_LW("iconLibrary.personalization"));
    }
    if (!searchResultMenu && selectedCount == 1 && canFile)
        AppendWebsiteIconMenu(menu, itemPath);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (!namespaceItem)
    {
        AppendMenuW(menu,
            selectedCount == 1 && canFile && !dockMapping
                ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextRenameCommand, _LW("app.menu.rename"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu,
            canFile && !dockMapping ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextCutCommand, _LW("app.menu.cut"));
        AppendMenuW(menu,
            canFile && !dockMapping ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextCopyCommand, _LW("app.menu.copy"));
    }
    if (!protectedDesktopIcon || dockMapping)
        AppendMenuW(menu,
            canRemove ? MF_STRING : MF_STRING | MF_GRAYED,
            dockMapping ? kContextRemoveDockMapping : kContextDeleteCommand,
            dockMapping
                ? _LW("app.dock.remove_mapping")
                : hidesDesktopNamespace
                ? _LW("app.menu.hide_desktop_icon")
                : _LW("app.settings.delete"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kContextMoreCommand, _LW("app.menu.more_options"));
    if (dockFolderEntry)
    {
        if (canToggleDockFolderFan())
        {
            std::wstring fanLabel = _LW("app.interact.popup_fan");
            fanLabel += L"\t";
            fanLabel += dockFolderEntry->fanPopup ? _LW("app.interact.on") : _LW("app.interact.off");
            AppendMenuW(menu, MF_STRING, kContextPopupFan, fanLabel.c_str());
        }
        auto optionLabel = [](const wchar_t* title, bool enabled) {
            return std::wstring(title) + L"\t" + (enabled ? _LW("app.interact.on") : _LW("app.interact.off"));
        };
        const auto searchLabel = optionLabel(_LW("app.interact.search_box"), dockFolderEntry->showSearchBox);
        const auto categoriesLabel = optionLabel(_LW("app.interact.file_categories"), dockFolderEntry->showFileCategories);
        AppendMenuW(menu, MF_STRING, kContextWidgetToggleSearchBox, searchLabel.c_str());
        AppendMenuW(menu, MF_STRING, kContextWidgetToggleFileCategories, categoriesLabel.c_str());
        const auto statusLabel = [](
            const wchar_t* title,
            const wchar_t* status) {
            std::wstring label = title;
            label += L"\t";
            label += status;
            return label;
        };
        const std::wstring displayTypeLabel =
            statusLabel(
                _LW("app.interact.display_type"),
                dockFolderEntry->listMode
                    ? _LW("app.interact.list_view_state")
                    : _LW("app.interact.icon_view_state"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(
            menu, MF_STRING,
            kContextWidgetToggleListMode,
            displayTypeLabel.c_str());

        HMENU columnsMenu = CreatePopupMenu();
        if (columnsMenu)
        {
            const int selected = snowdesktop::list_detail_rules::ListColumns(*dockFolderEntry);
            for (int columns = 1; columns <= 4; ++columns)
            {
                const UINT id = kContextWidgetListColumnsFirst + columns - 1;
                AppendMenuW(columnsMenu, MF_STRING | (columns == selected ? MF_CHECKED : 0),
                    id, std::to_wstring(columns).c_str());
            }
            AppendMenuW(menu, MF_POPUP | (dockFolderEntry->listMode ? 0 : MF_GRAYED),
                reinterpret_cast<UINT_PTR>(columnsMenu), _LW("app.interact.list_columns"));
            SetMenuItemIcon(menu, reinterpret_cast<UINT_PTR>(columnsMenu),
                snowdesktop::menu_fluent_glyphs::kContentLayout, MenuIconFont::FluentRegular);
        }
        detailsMenu = CreatePopupMenu();
        if (detailsMenu)
        {
            AppendMenuW(
                detailsMenu,
                MF_STRING | MF_CHECKED | MF_GRAYED,
                kContextWidgetDetailName,
                _LW("widget.details.name"));
            AppendMenuW(
                detailsMenu,
                MF_STRING |
                    (dockFolderEntry->detailShowModified
                        ? MF_CHECKED : 0),
                kContextWidgetDetailModified,
                _LW("widget.details.modified"));
            AppendMenuW(
                detailsMenu,
                MF_STRING |
                    (dockFolderEntry->detailShowType
                        ? MF_CHECKED : 0),
                kContextWidgetDetailType,
                _LW("widget.details.type"));
            AppendMenuW(
                detailsMenu,
                MF_STRING |
                    (dockFolderEntry->detailShowSize
                        ? MF_CHECKED : 0),
                kContextWidgetDetailSize,
                _LW("widget.details.size"));
            AppendMenuW(
                menu,
                MF_POPUP |
                    (dockFolderEntry->listMode
                        ? 0 : MF_GRAYED),
                reinterpret_cast<UINT_PTR>(
                    detailsMenu),
                _LW("app.interact.show_details"));
        }
    }
    if (dockFrequentItem)
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kContextDockRemoveFrequentItem,
            _LW("app.dock.remove_frequent"));
    }
    if (canCloseDockApplication)
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(
            menu, MF_STRING,
            kContextDockCloseApplication,
            _LW("app.dock.close_application"));
    }

    for (const auto& [id, action] : namespaceActions)
    {
        if (id == kContextPropertiesCommand) continue;
        // Keep commonly used system actions next to Open, before generic file commands.
        MENUITEMINFOW info{sizeof(info)}; info.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE;
        info.wID = id; info.dwTypeData = const_cast<wchar_t*>(action.label.c_str());
        info.fState = action.enabled ? MFS_ENABLED : MFS_GRAYED;
        InsertMenuItemW(menu, kContextPropertiesCommand, FALSE, &info);
        // Use the same Fluent size, optical weight and centering as the
        // surrounding rows; the legacy cogs/network glyphs use a wider solid font.
        const wchar_t* glyph = snowdesktop::menu_fluent_glyphs::kComputerManage;
        switch (id - kContextNamespaceActionFirst)
        {
        case 1: glyph = L"\uF34C"; break; // empty Recycle Bin
        case 2: glyph = snowdesktop::menu_fluent_glyphs::kNetworkConnect; break;
        case 3: glyph = snowdesktop::menu_fluent_glyphs::kNetworkDisconnect; break;
        }
        SetMenuItemIcon(menu, id, glyph, MenuIconFont::FluentRegular);
    }
    if (namespaceItem && namespaceProperty == namespaceActions.end()) DeleteMenu(menu, kContextPropertiesCommand, MF_BYCOMMAND);
    SetMenuItemIcon(menu, kContextOpenCommand, L"");
    SetMenuItemIcon(menu, kContextFilePreview, L"\uF06E");
    if (canConvertFolderMapping)
        SetMenuItemIcon(menu, kContextConvertFolderMapping,
            snowdesktop::menu_fluent_glyphs::kFolderMapping, MenuIconFont::FluentRegular);
    SetMenuItemIcon(iconPersonalization ? iconPersonalization : menu,
        kContextLargeIconCreate, L"\uF0B2");
    if(iconPersonalization)SetMenuItemIcon(menu,reinterpret_cast<UINT_PTR>(iconPersonalization),snowdesktop::menu_fluent_glyphs::kIconPersonalization,MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextLargeIconSettings, L"\uF013");
    SetMenuItemIcon(menu, kContextLargeIconRestore,
        snowdesktop::menu_fluent_glyphs::kCompactGrid, MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextRevealLocationCommand, L"");
    SetMenuItemIcon(menu, kContextCopyPathCommand,
        snowdesktop::menu_fluent_glyphs::kCopy,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextRunAsAdministratorCommand,
        snowdesktop::menu_fluent_glyphs::kShield,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextPropertiesCommand,
        snowdesktop::menu_fluent_glyphs::kInfo,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextRenameCommand, L"");
    SetMenuItemIcon(menu, kContextCutCommand, L"");
    SetMenuItemIcon(menu, kContextCopyCommand, L"");
    if (dockMapping)
        SetMenuItemIcon(menu, kContextRemoveDockMapping, L"\uE773", MenuIconFont::FluentRegular); // link_dismiss_20_regular
    else
        SetMenuItemIcon(menu, kContextDeleteCommand, L"");
    SetMenuItemQuickAction(menu, kContextRenameCommand);
    SetMenuItemQuickAction(menu, kContextCutCommand);
    SetMenuItemQuickAction(menu, kContextCopyCommand);
    if (!dockMapping)
        SetMenuItemQuickAction(menu, kContextDeleteCommand);
    else if (!IsRecycleBinDockEntry(dockEntries_[*dockMappingEntryIndex]))
        SetMenuItemQuickAction(menu, kContextRemoveDockMapping);
    SetMenuItemIcon(menu, kContextPopupFan,
        snowdesktop::menu_fluent_glyphs::kFanExpansion, MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kContextMoreCommand,
        snowdesktop::menu_fluent_glyphs::kMoreOptions,
        MenuIconFont::FluentRegular);
    if (dockFolderEntry)
    {
        SetMenuItemIcon(menu, kContextWidgetToggleFileCategories,
            snowdesktop::menu_fluent_glyphs::kCategoryBar, MenuIconFont::FluentRegular);
        SetMenuItemIcon(menu, kContextWidgetToggleSearchBox, L"\uF68F", MenuIconFont::FluentRegular);
        SetMenuItemIcon(
            menu,
            kContextWidgetToggleListMode,
            snowdesktop::menu_fluent_glyphs::
                kContentLayout,
            MenuIconFont::FluentRegular);
        if (detailsMenu)
        {
            SetMenuItemIcon(
                menu,
                reinterpret_cast<UINT_PTR>(
                    detailsMenu),
                L"\uF168",
                MenuIconFont::FluentRegular);
        }
    }
    if (dockFrequentItem)
        SetMenuItemIcon(menu, kContextDockRemoveFrequentItem, L"");
    if (canCloseDockApplication)
        SetMenuItemIcon(
            menu, kContextDockCloseApplication,
            L"");

    HWND menuOwner = keepQuickNavigationOpen &&
        quickNavigation_->hwnd &&
        IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd
        : hwnd_;
    snowdesktop::private_pointer::SetInputForeground(menuOwner);
    const bool placeOutsideDock = dockRenameAnchor.has_value() ||
        dockFrequentItem || dockApplicationItem;
    namespace presets = snowdesktop::large_icon_preset_rules;
    const auto applyLargeIconCommand = [&](UINT command) {

        const bool backgroundCommand = command >= kContextLargeIconBackgroundFirst && command < kContextLargeIconBackgroundFirst + presets::backgrounds.size();
        const bool effectCommand = command >= kContextLargeIconEffectFirst && command < kContextLargeIconEffectFirst + presets::effects.size();
        const bool visibilityCommand = command == kContextLargeIconHoverOnly || command == kContextLargeIconKeepWhenHidden;
        if (largeIconMenu && (backgroundCommand || effectCommand || visibilityCommand))
        {
            // The menu runs a nested loop: resolve identity and entitlement again at commit time.
            if (!CanEditLargeIcons()) { OpenLargeIconSettings(largeIconKeys); return; }
            std::vector<std::pair<size_t, std::optional<snowdesktop::LargeIconConfig>>> changes;
            const bool showOnHover = !allLargeIcons(hoverOnly);
            const bool keepOnDesktopHide = !allLargeIcons(keepWhenHidden);
            for (const auto& key : largeIconKeys)
            {
                const auto index = FindItemIndexByKey(key);
                if (index >= items_.size() || !items_[index].largeIcon) return;
                auto config = *items_[index].largeIcon;
                const auto runtime = largeIconRuntime_.find(key);
                const auto asset = runtime != largeIconRuntime_.end() ? runtime->second.asset : nullptr;
                if (visibilityCommand && CanEditLargeIcons())
                {
                    if (command == kContextLargeIconHoverOnly) config.showOnHoverOnly = showOnHover;
                    else config.keepWhenDesktopHidden = keepOnDesktopHide;
                }
                const bool changed = visibilityCommand ? CanEditLargeIcons() : backgroundCommand ? presets::ApplyBackground(config,
                    presets::backgrounds[command - kContextLargeIconBackgroundFirst].value, CanEditLargeIcons(),
                    asset && asset->hasEdgeColor, asset ? asset->accent : 0, asset ? asset->edgeColor : 0) :
                    presets::ApplyEffect(config, static_cast<int>(command - kContextLargeIconEffectFirst), CanEditLargeIcons());
                if (!changed) return;
                changes.emplace_back(index, std::move(config));
            }
            if (!SetLargeIconConfigs(changes))
                snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("largeIcon.saveFailed"), _LW("largeIcon.settings"), MB_OK | MB_ICONWARNING);
            else if (backgroundCommand && presets::backgrounds[command - kContextLargeIconBackgroundFirst].value == kAppearancePresetCustom)
                OpenLargeIconSettings(largeIconKeys);
        }
    };
    const auto changeLargeIcon = [&](UINT command, auto& currentItems) {
        const bool background = command >= kContextLargeIconBackgroundFirst && command < kContextLargeIconBackgroundFirst + presets::backgrounds.size();
        const bool effect = command >= kContextLargeIconEffectFirst && command < kContextLargeIconEffectFirst + presets::effects.size();
        const bool visibility = command == kContextLargeIconHoverOnly || command == kContextLargeIconKeepWhenHidden;
        if (!largeIconMenu || (!background && !effect && !visibility)) return false;
        // Custom opens a separate editor after the menu has relinquished focus.
        if (background && presets::backgrounds[command - kContextLargeIconBackgroundFirst].value == kAppearancePresetCustom) return false;
        applyLargeIconCommand(command);
        UpdateLargeIconHover();
        const auto index = FindItemIndexByKey(largeIconKey);
        if (index >= items_.size() || !items_[index].largeIcon) { snowdesktop::modern_menu::DismissActive(); return true; }
        const bool editable = CanEditLargeIcons();
        snowdesktop::modern_menu::VisitItems(currentItems, [&](auto& item) {
            if (item.command == kContextLargeIconHoverOnly)
            {
                item.label = largeIconToggleLabel("app.interact.hover_only", hoverOnly);
                item.enabled = editable;
            }
            if (item.command == kContextLargeIconKeepWhenHidden)
            {
                item.label = largeIconToggleLabel("app.interact.keep_when_hidden", keepWhenHidden);
                item.enabled = editable;
            }
            if (item.command >= kContextLargeIconBackgroundFirst && item.command < kContextLargeIconBackgroundFirst + presets::backgrounds.size())
            {
                item.checked = allLargeIcons([&](const auto& c) { return presets::Background(c) == presets::backgrounds[item.command - kContextLargeIconBackgroundFirst].value; });
                item.enabled = editable;
            }
            if (item.command >= kContextLargeIconEffectFirst && item.command < kContextLargeIconEffectFirst + presets::effects.size())
            {
                const int value = static_cast<int>(item.command - kContextLargeIconEffectFirst);
                item.checked = allLargeIcons([&](const auto& c) { return presets::Effect(c) == value; });
                item.enabled = editable && allLargeIcons([&](const auto& c) { return value != 2 || !snowdesktop::IsLargeIconFill(c); });
            }
        });
        return true;
    };
    snowdesktop::shell_extensions::Request shellRequest;
    if (canCopyPath) shellRequest.paths = selectedFilePaths;
    shellRequest.extended = !snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    UINT command = 0;
    std::function<void()> applyDockMenu;
    {
        LargeIconMenuScope titleScope(*this,
            largeIconMenu && items_[itemIndex].largeIcon ? largeIconKey : std::wstring{});
        if (dockApplicationItem || dockFrequentItem)
            command = ShowDockItemContextMenu(menu, screenPoint, menuOwner, applyDockMenu,
                changeLargeIcon, &shellRequest);
        else
            command = ShowModernMenu(
                menu, screenPoint, menuOwner, placeOutsideDock, false, nullptr, changeLargeIcon, {}, {}, &shellRequest);
    }
    const bool touchMenuCommand = snowdesktop::modern_menu::ConsumeTouchCommand(command);
    DestroyMenu(menu);
    ClearMenuIcons();
    if (applyDockMenu)
    {
        RestoreDesktopWindowLayer();
        RestoreInteractionInputFocus();
        applyDockMenu();
        return;
    }

    const auto applyDockFolderDisplayChange = [&]() {
        if (!dockFolderEntry || !dockEntryIndex)
            return;
        SaveLayoutSlots();
        const std::wstring sourceId =
            std::to_wstring(static_cast<int>(
                dockFolderEntry->type)) +
            L":" + ToUpperInvariant(
                dockFolderEntry->reference);
        if (!dockFolderPopupOpen_ ||
            dockFolderPopupSourceId_ != sourceId)
            return;

        if (command == kContextPopupFan)
        {
            ResetCollectionPopupFanScroll();
            popupFanShowAll_ = false;
            popupFanActionFocused_ = false;
        }
        if (dockFolderPopupWidget_.fanPopup != dockFolderEntry->fanPopup)
        {
            ResetCollectionPopupAnimationCache();
            popupAnimation_.ShowImmediately();
            popupAnimation_.Configure(
                snowdesktop::animation::RuntimePopupEffect() == snowdesktop::animation::Fade,
                snowdesktop::animation::RuntimeDurationScale(snowdesktop::animation::SpeedScene::Popup) * (dockFolderEntry->fanPopup ? 2.4 : 1.0), !dockFolderEntry->fanPopup);
        }
        dockFolderPopupWidget_.listMode =
            dockFolderEntry->listMode;
        dockFolderPopupWidget_.listColumns = dockFolderEntry->listColumns;
        dockFolderPopupWidget_.fanPopup = dockFolderEntry->fanPopup;
        dockFolderPopupWidget_.showSearchBox = dockFolderEntry->showSearchBox;
        dockFolderPopupWidget_.showFileCategories = dockFolderEntry->showFileCategories;
        dockFolderPopupWidget_.dateHeaders = dockFolderEntry->dateHeaders;
        dockFolderPopupWidget_.detailShowModified =
            dockFolderEntry->detailShowModified;
        dockFolderPopupWidget_.detailShowType =
            dockFolderEntry->detailShowType;
        dockFolderPopupWidget_.detailShowSize =
            dockFolderEntry->detailShowSize;
        dockFolderPopupWidget_.detailModifiedPosition =
            dockFolderEntry->detailModifiedPosition;
        dockFolderPopupWidget_.detailTypePosition =
            dockFolderEntry->detailTypePosition;
        dockFolderPopupWidget_.detailSizePosition =
            dockFolderEntry->detailSizePosition;
        dockFolderPopupWidget_.showDetails =
            snowdesktop::list_detail_rules::
                HasMetadataColumns(
                    dockFolderEntry->detailShowModified,
                    dockFolderEntry->detailShowType,
                    dockFolderEntry->detailShowSize);
        popupScrollOffset_ = 0;
        if (dockFolderPopupContainer_)
        {
            if (!dockFolderEntry->showSearchBox) dockFolderPopupContainer_->ClearSearchText();
            if (!dockFolderEntry->showFileCategories) dockFolderPopupContainer_->EndCategoryTabDrag(false);
            dockFolderPopupContainer_->InvalidateFilterCache();
        }
        InvalidateCollectionPopupContent();
        RefreshDockFolderPopupGeometry();
    };

    const auto nativeAction = std::find_if(namespaceActions.begin(), namespaceActions.end(), [command](const auto& entry) { return entry.first == command; });
    if (namespaceContext && nativeAction != namespaceActions.end())
    {
        if (nativeAction->second.enabled)
        {
            RestoreDesktopWindowLayer();
            CMINVOKECOMMANDINFOEX invoke{sizeof(invoke)};
            invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
            invoke.hwnd = ShellDialogOwnerHwnd(); invoke.nShow = SW_SHOWNORMAL; invoke.ptInvoke = screenPoint;
            invoke.lpVerb = MAKEINTRESOURCEA(nativeAction->second.offset);
            invoke.lpVerbW = MAKEINTRESOURCEW(nativeAction->second.offset);
            const auto directory = snowdesktop::DesktopShellInvocationDirectory(); std::string ansiDirectory;
            snowdesktop::SetShellInvocationDirectory(invoke, directory, ansiDirectory);
            // No no-confirmation flags: Windows owns its usual confirmation/UAC UI.
            InvokeShellMenuCommand(namespaceContext.Get(), invoke, &namespaceSite);
            RequestShellRefresh();
        }
        return;
    }
    applyLargeIconCommand(command);
    if (!searchResultMenu && ExecuteIconOverrideMenu(command, customIconIdentity)) return;
    switch (command)
    {
    case kContextDockRecycleBinIconBorder:
        ExecuteDockContextMenuCommand(command, menuOwner, MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST));
        return;
    case kContextConvertFolderMapping:
    {
        // The menu pumps messages. Re-resolve the source identity rather than
        // trusting an index retained across Shell notifications or another menu.
        const size_t sourceIndex = FindItemIndexByKey(folderMappingSourceKey);
        if (!canConvertFolderMapping || !canConvertFolder(sourceIndex, itemPath))
            break;
        const std::wstring sourceStamp = snowdesktop::shell_icon_request::Stamp(items_[sourceIndex]);
        const std::optional<DockEntry> pinnedEntry = dockEntryIndex && *dockEntryIndex < dockEntries_.size()
            ? std::optional<DockEntry>(dockEntries_[*dockEntryIndex]) : std::nullopt;
        // Resolve .lnk targets and verify filesystem availability on the Shell
        // worker. A slow provider must not block the desktop input thread.
        const bool submitted = shellVisualWork_.Submit(L"folder-convert:" + folderMappingSourceKey,
            [itemPath] { return snowdesktop::item_location::ResolveFolderTarget(itemPath); },
            [this, key = folderMappingSourceKey, itemPath, sourceStamp, pinnedEntry, screenPoint](
                snowdesktop::item_location::FolderTarget target) {
                const size_t index = FindItemIndexByKey(key);
                if (!hwnd_ || exitRequested_ || index >= items_.size() ||
                    !snowdesktop::folder_mapping_visibility::EqualInsensitive(items_[index].parsingName, itemPath) ||
                    snowdesktop::shell_icon_request::Stamp(items_[index]) != sourceStamp ||
                    snowdesktop::folder_mapping_visibility::HasMappingForItem(items_[index], widgets_)) return;
                if (!target) { MessageBeep(MB_ICONWARNING); return; }
                DesktopWidget widget;
                widget.id = MakeNewWidgetId();
                widget.type = DesktopWidgetType::FolderMapping;
                widget.title = items_[index].name;
                widget.showTitle = true;
                widget.sourceFolderPath = target.path;
                if (target.kind == snowdesktop::item_location::FolderTargetKind::Library)
                    widget.sourceLibraryAddress = target.path;
                widget.sourceDesktopItemKey = key;
                const std::wstring createdId = widget.id;
                if (pinnedEntry)
                {
                    auto entry = std::find_if(dockEntries_.begin(), dockEntries_.end(), [&](const DockEntry& current) {
                        return current.type == pinnedEntry->type && current.keepOnDesktop == pinnedEntry->keepOnDesktop &&
                            snowdesktop::folder_mapping_visibility::EqualInsensitive(current.reference, pinnedEntry->reference);
                    });
                    if (entry == dockEntries_.end()) return;
                    DockEntry replacement = *entry;
                    if (!snowdesktop::folder_mapping_visibility::ReplaceDockEntry(replacement, widget)) return;
                    ConfigureWidgetGridLimits(widget);
                    widget.gridSpan = {3, 3};
                    widgets_.push_back(std::move(widget));
                    *entry = std::move(replacement);
                    // Retire the direct-folder popup before rebuilding its source.
                    if (dockFolderPopupOpen_)
                    {
                        CloseCollectionPopup();
                        FinalizeCloseCollectionPopup();
                    }
                    EnsureNavTabOrder();
                    LayoutItems();
                    SaveLayoutSlots();
                    InvalidateDockShellMetadata();
                    InvalidateDockContainers();
                    InvalidateDragStaticScene();
                    InvalidateDockRects();
                }
                else
                {
                    if (IsItemInAnyWidget(items_[index]) || items_[index].gridCell.pageId == kDockPageId) return;
                    lastContextMenuScreenPoint_ = screenPoint;
                    widget.singleCellIconMode = true;
                    AddWidgetToGrid(std::move(widget), {1, 1});
                }
                const size_t createdIndex = FindWidgetIndexById(createdId);
                if (createdIndex < widgets_.size())
                {
                    EnumerateFolderMappingEntries(widgets_[createdIndex]);
                    ClearWidgetAddedHint();
                    ShowWidgetAddedHint();
                }
            }, hwnd_, kBackgroundShellReadyMessage);
        if (!submitted) MessageBeep(MB_ICONWARNING);
        break;
    }
    case kContextLargeIconCreate:
        if (createLargeIcons && largeIconAccess != EntryAccess::Hidden)
        {
            if (!CanEditLargeIcons()) { OpenLargeIconSettings(largeIconKeys); break; }
            if (largeIconKeys.size() == 1)
            {
                const auto index = FindItemIndexByKey(largeIconKey);
                if (index >= items_.size() || items_[index].largeIcon || IsItemInAnyWidget(items_[index]) ||
                    items_[index].gridCell.pageId == kDockPageId) break;
                auto config = MakeLargeIconDefaults(index);
                std::unordered_set<std::wstring> occupied;
                for (size_t i = 0; i < items_.size(); ++i)
                    if (i != index && !IsItemInAnyWidget(items_[i])) MarkGridArea(occupied, items_[i].gridCell, items_[i].gridSpan);
                for (const auto& widget : widgets_) if (!IsGroupedWidget(widget)) MarkGridArea(occupied, widget.gridCell, widget.gridSpan);
                if (!CanApplyLargeIconSettingsTo(items_[index]) ||
                    AreGridSlotsMarked(occupied, items_[index].gridCell, {config.columns, config.rows}))
                    BeginLargeIconPlacement(index, config);
                else if (!SetLargeIconConfig(index, config))
                    snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("largeIcon.saveFailed"), _LW("largeIcon.settings"), MB_OK | MB_ICONWARNING);
                break;
            }
            std::vector<std::pair<size_t, std::optional<snowdesktop::LargeIconConfig>>> changes;
            bool applicable = true;
            for (const auto& key : largeIconKeys)
            {
                const auto index = FindItemIndexByKey(key);
                if (index >= items_.size() || !CanApplyLargeIconSettingsTo(items_[index]))
                {
                    applicable = false;
                    break;
                }
                if (!items_[index].largeIcon) changes.emplace_back(index, MakeLargeIconDefaults(index));
            }
            if (!applicable || (!changes.empty() && !SetLargeIconConfigs(changes)))
                snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("largeIcon.saveFailed"), _LW("largeIcon.settings"), MB_OK | MB_ICONWARNING);
        }
        break;
    case kContextLargeIconPickSettings:
        if (largeIconMenu && largeIconAccess == EntryAccess::Edit)
        {
            if (CanEditLargeIcons()) BeginLargeIconSettingsPick(largeIconKeys);
            else OpenLargeIconSettings(largeIconKeys);
        }
        break;
    case kContextLargeIconSettings:
        if (largeIconMenu) OpenLargeIconSettings(largeIconKeys);
        break;
    case kContextLargeIconRestore:
        if (largeIconMenu)
        {
            std::vector<std::pair<size_t, std::optional<snowdesktop::LargeIconConfig>>> changes;
            for (const auto& key : largeIconKeys) changes.emplace_back(FindItemIndexByKey(key), std::nullopt);
            if (!SetLargeIconConfigs(changes)) snowdesktop::operation_feedback::ShowMessageBox(hwnd_, _LW("largeIcon.saveFailed"), _LW("largeIcon.settings"), MB_OK | MB_ICONWARNING);
        }
        break;
    case kContextFolderPreviewOpen:
        TryFolderPreviewDoubleClick(clientPoint, 0, menuParsingPath);
        return;
    case kContextFilePreview:
        TryOpenFilePreview(itemPath);
        return;
    case kContextOpenCommand:
    {
        if (!canOpen)
            break;
        if (selectedFilePaths.size() == 1 && IsDockCollectionPopup() && IsPointOccludedByOpenPopup(clientPoint) &&
            TryActivateDockCollectionTray(FindItemIndexByKey(menuItemKey), clientPoint, false)) break;
        for (size_t i = 0; i < items_.size(); ++i)
        {
            if (items_[i].selected)
                LaunchDesktopItem(i);
        }
        break;
    }
    case kContextRevealLocationCommand:
        snowdesktop::item_location::Reveal(hwnd_, itemPath);
        break;
    case kContextFavoriteQuickNavigationCommand:
        if (!ToggleQuickNavigationFavorite(
                quickNavigationFavorite))
            MessageBeep(MB_ICONWARNING);
        break;
    case kContextCopyPathCommand:
        CopyPathsToClipboard(selectedFilePaths);
        break;
    case kContextRunAsAdministratorCommand:
        if (canRunAsAdministrator)
        {
            if (keepQuickNavigationOpen)
            {
                CloseQuickNavigationThenRunAsAdministrator(itemPath);
            }
            else
            {
                RunPathAsAdministratorAfterMenu(itemPath);
            }
        }
        break;
    case kContextPropertiesCommand:
        if (canShowProperties)
            ShowPathProperties(itemPath);
        break;
    case kContextFetchWebsiteIconCommand:
        if (!searchResultMenu && selectedCount == 1 && canFile) FetchWebsiteIcon(itemPath);
        break;
    case kContextPopupFan:
        if (canToggleDockFolderFan())
        {
            dockFolderEntry->fanPopup = !dockFolderEntry->fanPopup;
            applyDockFolderDisplayChange();
        }
        break;
    case kContextWidgetListColumnsFirst:
    case kContextWidgetListColumnsFirst + 1:
    case kContextWidgetListColumnsFirst + 2:
    case kContextWidgetListColumnsLast:
    case kContextWidgetToggleListMode:
        if (dockFolderEntry)
        {
            if (command == kContextWidgetToggleListMode)
                dockFolderEntry->listMode = !dockFolderEntry->listMode;
            else
            {
                if (!dockFolderEntry->listMode) break;
                snowdesktop::list_detail_rules::SetListColumns(*dockFolderEntry,
                    static_cast<int>(command - kContextWidgetListColumnsFirst) + 1);
            }
            applyDockFolderDisplayChange();
        }
        break;
    case kContextWidgetToggleSearchBox:
    case kContextWidgetToggleFileCategories:
        if (dockFolderEntry)
        {
            if (command == kContextWidgetToggleSearchBox) dockFolderEntry->showSearchBox = !dockFolderEntry->showSearchBox;
            else dockFolderEntry->showFileCategories = !dockFolderEntry->showFileCategories;
            applyDockFolderDisplayChange();
        }
        break;
    case kContextWidgetDetailModified:
    case kContextWidgetDetailType:
    case kContextWidgetDetailSize:
        if (dockFolderEntry &&
            dockFolderEntry->listMode)
        {
            if (command ==
                    kContextWidgetDetailModified)
            {
                dockFolderEntry->detailShowModified =
                    !dockFolderEntry->
                        detailShowModified;
            }
            else if (command ==
                    kContextWidgetDetailType)
            {
                dockFolderEntry->detailShowType =
                    !dockFolderEntry->detailShowType;
            }
            else
            {
                dockFolderEntry->detailShowSize =
                    !dockFolderEntry->detailShowSize;
            }
            dockFolderEntry->listColumns = 1;
            const auto positions =
                snowdesktop::list_detail_rules::
                    NormalizePositions(
                        dockFolderEntry->
                            detailShowModified,
                        dockFolderEntry->
                            detailShowType,
                        dockFolderEntry->
                            detailShowSize,
                        {
                            dockFolderEntry->
                                detailModifiedPosition,
                            dockFolderEntry->
                                detailTypePosition,
                            dockFolderEntry->
                                detailSizePosition,
                        });
            dockFolderEntry->detailModifiedPosition =
                positions.modified;
            dockFolderEntry->detailTypePosition =
                positions.type;
            dockFolderEntry->detailSizePosition =
                positions.size;
            applyDockFolderDisplayChange();
        }
        break;
    case kContextRenameCommand:
    {
        RestoreDesktopWindowLayer();
        const auto beginRename = [this, menuItemKey, dockRenameAnchor, keepQuickNavigationOpen, rendererAnchor] {
            const auto index = FindItemIndexByKey(menuItemKey);
            if (exitRequested_ || reloading_ || renameController_.IsActive() ||
                HasActiveContextMenuSession() || index >= items_.size() ||
                (keepQuickNavigationOpen && !quickNavigation_->open))
                return;
            SelectOnly(static_cast<int>(index));
            if (keepQuickNavigationOpen)
                BeginQuickNavigationDesktopItemRename(index);
            else
                BeginRenameSelected(dockRenameAnchor, rendererAnchor);
            if (snowdesktop::right_click_contract::ShouldRestoreInteractionFocusAfterMenu(
                    keepQuickNavigationOpen, renameController_.IsActive()))
                RestoreInteractionInputFocus();
        };
        if (!touchMenuCommand || !uiAnimationScheduler_.ScheduleOnce(
                snowdesktop::modern_menu::kTouchCommandEditorDelayMs, [beginRename](auto) { beginRename(); }))
            beginRename();
        return;
    }
    case kContextCutCommand:
        CopyCutSelectedDesktopFiles(true);
        break;
    case kContextCopyCommand:
        CopyCutSelectedDesktopFiles(false, L"desktop_menu");
        break;
    case kContextRemoveDockMapping:
        if (dockMapping && removalAction ==
            snowdesktop::shell_item_action_rules::RemovalAction::RemoveDockMapping)
            RemoveDockMappingAt(*dockMappingEntryIndex);
        break;
    case kContextDeleteCommand:
    {
        if (removalAction ==
            snowdesktop::shell_item_action_rules::
                RemovalAction::HideDesktopNamespace)
        {
            const std::wstring clsid = ToUpperInvariant(
                items_[static_cast<size_t>(itemIndex)].
                    desktopIconClsid);
            if (!clsid.empty() &&
                snowdesktop::shell_item_visibility::CommitDesktopIconVisibility(
                    clsid, false, settingsIconVisibility_, WriteDesktopIconRegistryValue))
            {
                ReloadItems();
            }
            break;
        }
        if (removalAction !=
            snowdesktop::shell_item_action_rules::
                RemovalAction::DeleteFiles)
        {
            break;
        }
        QueueFileDeletion(GetSelectedDesktopFilePaths(), false);
        break;
    }
    case kContextMoreCommand:
        ShowShellContextMenu(
            screenPoint, itemIndex,
            keepQuickNavigationOpen,
            dockRenameAnchor,
            dockMapping
                ? dockMappingEntryIndex
                : std::nullopt, rendererAnchor);
        break;
    case kContextDockRemoveFrequentItem:
    {
        const DesktopItem& item = items_[static_cast<size_t>(itemIndex)];
        const std::wstring key = ToUpperInvariant(
            item.layoutKey.empty() ? item.parsingName : item.layoutKey);
        if (!key.empty() && dockUsageStats_.erase(key) > 0)
        {
            SaveDockUsageStats();
            InvalidateDockContainers();
            InvalidateDragStaticScene();
        }
        ClearSelection();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
        break;
    }
    case kContextDockCloseApplication:
        CloseDockApplicationWindows(
            ResolveDockAppIdentity(
                static_cast<size_t>(
                    itemIndex)));
        break;
    }
    RestoreDesktopWindowLayer();
    if (command != kContextMoreCommand &&
        snowdesktop::right_click_contract::
            ShouldRestoreInteractionFocusAfterMenu(
                keepQuickNavigationOpen,
                false))
        RestoreInteractionInputFocus();
}

/**
 * @brief 调用 Windows Shell 的 IContextMenu 显示系统右键菜单。
 *        收集所有选中项的 PIDL，通过 desktopFolder_->GetUIObjectOf
 *        获取 IContextMenu 接口，显示 Shell 提供的标准右键菜单。
 * @param screenPoint 菜单弹出的屏幕坐标。
 * @param itemIndex   当前右键点击的项索引（用于确定 PIDL 列表的锚点）。
 */
void DesktopApp::ShowIsolatedShellMenu(snowdesktop::shell_extensions::Request request, POINT point,
    const std::wstring& renameKey, bool keepQuickNavigationOpen, std::optional<RECT> renameAnchor,
    std::optional<size_t> dockMappingEntryIndex, snowdesktop::shell_extensions::NativeMenuSelection selection,
    std::optional<RendererRenameAnchor> rendererAnchor)
{
    const auto paths = request.paths;
    // Path-only adapters can also originate in Quick Navigation. Preserve the
    // actual source surface, including its edit/popup deactivation ownership.
    const POINT navigationPoint{point.x - virtualLeft_, point.y - virtualTop_};
    keepQuickNavigationOpen = keepQuickNavigationOpen ||
        (quickNavigation_->open && PtInRect(&quickNavigation_->rect, navigationPoint));
    const HWND menuOwner = keepQuickNavigationOpen && quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd : ShellDialogOwnerHwnd();
    DismissActiveContextMenuForPopupTransition();
    try
    {
        selection.lightTheme = snowdesktop::modern_menu::appearance_rules::IsLightThemeForCurrentWindows(
            static_cast<snowdesktop::modern_menu::Appearance>(std::clamp(CurrentPersonalization().contextMenuStyle, 0, snowdesktop::modern_menu::kMaximumAppearance)));
        request.extended = request.extended || (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
        auto session = std::make_shared<snowdesktop::shell_extensions::NativeMenuSession>(request, point, menuOwner, std::move(selection));
        nativeMenuSession_ = session;
        snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_APPSTARTING));
        nativeMenuPollToken_ = uiAnimationScheduler_.ScheduleInterval(16,
            [this, session, paths, renameKey, keepQuickNavigationOpen, renameAnchor, dockMappingEntryIndex,
                rendererAnchor, loading = true](snowdesktop::UiScheduleToken token) mutable {
            if (loading && !session->Preparing())
            { snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW)); loading = false; }
            const auto result = session->Poll();
            if (!result) return;
            uiAnimationScheduler_.Cancel(token);
            nativeMenuPollToken_ = 0;
            nativeMenuSession_.reset();
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
            if (!result->ok)
            {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus, L"Isolated native menu failed or timed out", DiagnosticLogLevel::Warning);
                if (controlHwnd_) PostMessageW(controlHwnd_, RegisterWindowMessageW(L"SnowDesktop.MenuUnavailable"), 0, 0);
                return;
            }
            if (result->verb == "rename" && paths.size() == 1)
            {
                // The helper's native loop has ended. Resolve the original
                // object again instead of trusting a selection cleared by focus.
                const size_t index = FindItemIndexByKey(renameKey);
                if (!renameKey.empty() && index < items_.size())
                {
                    SelectOnly(static_cast<int>(index));
                    if (keepQuickNavigationOpen) BeginQuickNavigationDesktopItemRename(index);
                    else BeginRenameSelected(renameAnchor, rendererAnchor);
                    return;
                }
                if (!rendererAnchor && dockFolderPopupOpen_)
                    for (size_t i = 0; i < dockFolderPopupWidget_.folderEntries.size(); ++i)
                        if (lstrcmpiW(dockFolderPopupWidget_.folderEntries[i].fullPath.c_str(), paths.front().c_str()) == 0)
                            { BeginRenameDockFolderPopupEntry(i); return; }
                for (size_t w = 0; w < widgets_.size(); ++w)
                {
                    if (rendererAnchor)
                    {
                        const auto owner = ResolveRenameVisibilityWidgetIndex(w);
                        if (owner >= widgets_.size() || widgets_[owner].id != rendererAnchor->ownerId) continue;
                    }
                    for (size_t i = 0; i < widgets_[w].folderEntries.size(); ++i)
                        if (lstrcmpiW(widgets_[w].folderEntries[i].fullPath.c_str(), paths.front().c_str()) == 0)
                            { BeginRenameFolderEntry(w, i, rendererAnchor); return; }
                }
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus, L"Native rename target no longer exists in its original surface", DiagnosticLogLevel::Warning);
            }
            else if (result->verb == "delete")
            {
                if (dockMappingEntryIndex)
                {
                    if (*dockMappingEntryIndex < dockEntries_.size() &&
                        snowdesktop::desktop_item_reference_migration::KeysEqual(dockEntries_[*dockMappingEntryIndex].reference, renameKey))
                        RemoveDockMappingAt(*dockMappingEntryIndex);
                    return;
                }
                QueueFileDeletion(paths, false);
            }
            else if (result->invoked) RequestShellRefresh();
        });
        if (!nativeMenuPollToken_)
        {
            nativeMenuSession_.reset();
            snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
        }
    }
    catch (...)
    {
        DismissActiveContextMenuForPopupTransition();
        snowdesktop::private_pointer::Cursor(LoadCursorW(nullptr, IDC_ARROW));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus, L"Cannot start isolated native menu", DiagnosticLogLevel::Warning);
        if (controlHwnd_) PostMessageW(controlHwnd_, RegisterWindowMessageW(L"SnowDesktop.MenuUnavailable"), 0, 0);
    }
}

void DesktopApp::ShowShellContextMenu(
    POINT screenPoint, int itemIndex, bool keepQuickNavigationOpen,
    std::optional<RECT> dockRenameAnchor, std::optional<size_t> dockMappingEntryIndex,
    std::optional<RendererRenameAnchor> rendererAnchor)
{
    if (itemIndex < 0 || static_cast<size_t>(itemIndex) >= items_.size() || !desktopFolder_) return;
    std::vector<PCUITEMID_CHILD> children;
    snowdesktop::shell_extensions::Request request;
    const auto append = [&](const DesktopItem& item) {
        children.push_back(item.childPidl.get());
        PWSTR name = nullptr;
        if (FAILED(SHGetNameFromIDList(item.absolutePidl.get(), SIGDN_FILESYSPATH, &name)))
            SHGetNameFromIDList(item.absolutePidl.get(), SIGDN_DESKTOPABSOLUTEPARSING, &name);
        request.paths.emplace_back(name ? name : L"");
        CoTaskMemFree(name);
    };
    for (const auto& item : items_) if (item.selected) append(item);
    if (children.empty()) append(items_[itemIndex]);
    const std::wstring key = items_[itemIndex].layoutKey;
    try
    {
        auto selection = snowdesktop::shell_extensions::NativeMenuSelection::Capture(
            desktopFolder_.Get(), static_cast<UINT>(children.size()), children.data());
        ShowIsolatedShellMenu(std::move(request), screenPoint, key, keepQuickNavigationOpen,
            dockRenameAnchor, dockMappingEntryIndex, std::move(selection), rendererAnchor);
    }
    catch (...)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus, L"Cannot capture the native Shell selection", DiagnosticLogLevel::Warning);
        if (controlHwnd_) PostMessageW(controlHwnd_, RegisterWindowMessageW(L"SnowDesktop.MenuUnavailable"), 0, 0);
    }
}

/**
 * @brief 显示 Windows 的"新建"子菜单并创建对应类型的文件。
 *        通过 CLSID_NewMenu 获取系统"新建"菜单的 IContextMenu 接口，
 *        使用 IShellExtInit 初始化到目标目录，弹出子菜单。
 *        用户选择后调用 InvokeCommand 创建对应类型的文件。
 * @param screenPoint 菜单弹出的屏幕坐标。
 * @param targetDir   新建文件的目标目录路径。
 */
