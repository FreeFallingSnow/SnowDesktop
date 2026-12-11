#include "ui/input/private_pointer.h"
#include "ui/menu/keyboard_context_menu.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "app/input/widget_search_context_menu.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/right_click_contract.h"
#include "shell/shell_context_menu_invoke.h"
#include "shell/shell_context_menu_site.h"

// Shell context-menu command routing.

bool DesktopApp::IsShellRenameCommand(IContextMenu* contextMenu, UINT commandOffset) const
{
    if (!contextMenu) return false;

    wchar_t verbW[128]{};
    if (SUCCEEDED(contextMenu->GetCommandString(commandOffset, GCS_VERBW, nullptr,
        reinterpret_cast<LPSTR>(verbW), static_cast<UINT>(_countof(verbW)))) &&
        lstrcmpiW(verbW, L"rename") == 0)
        return true;

    char verbA[128]{};
    if (SUCCEEDED(contextMenu->GetCommandString(commandOffset, GCS_VERBA, nullptr,
        verbA, static_cast<UINT>(_countof(verbA)))) &&
        lstrcmpiA(verbA, "rename") == 0)
        return true;

    return false;
}

void DesktopApp::ShowFolderEntryContextMenu(
    POINT screenPoint, size_t widgetIndex,
    size_t memberIndex,
    bool keepQuickNavigationOpen, std::optional<RendererRenameAnchor> rendererAnchor)
{
    const bool searchSelection = widgetIndex == static_cast<size_t>(-1) && memberIndex == static_cast<size_t>(-1);
    if (!searchSelection && (widgetIndex >= widgets_.size() ||
        widgets_[widgetIndex].type != DesktopWidgetType::FolderMapping ||
        memberIndex >= widgets_[widgetIndex].folderEntries.size()))
        return;

    const std::vector<std::wstring> selectedPaths =
        GetSelectedFolderEntryPaths();
    if (searchSelection && selectedPaths.empty()) return;
    PrepareMenuIconsForPoint(screenPoint);
    const std::wstring fullPath = searchSelection ? selectedPaths.front()
        : widgets_[widgetIndex].folderEntries[memberIndex].fullPath;
    const bool hasSelection = !selectedPaths.empty();
    const bool singleSelection = selectedPaths.size() == 1;
    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const bool searchResultMenu = searchSelection ||
        (keepQuickNavigationOpen && !GetQuickNavigationEffectiveSearchText().empty()) ||
        snowdesktop::widget_search_context_menu::IsSearchResultAtPoint(containers_, clientPoint);
    const bool canPersonalizeIcon = singleSelection && !searchResultMenu;
    bool administratorLaunchSelected = false;
    for (const auto& path : selectedPaths)
    {
        if (snowdesktop::ShellLaunchWorker::
                PathRequestsAdministrator(path))
        {
            administratorLaunchSelected = true;
            break;
        }
    }
    const bool canOpen =
        hasSelection && !administratorLaunchSelected;
    const bool canRunAsAdministrator =
        singleSelection &&
        IsAdministratorRunnablePath(selectedPaths.front());
    const bool canShowProperties = singleSelection;
    HWND menuOwner = keepQuickNavigationOpen &&
        quickNavigation_->hwnd &&
        IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd
        : hwnd_;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    auto quickNavigationFavorite = singleSelection
        ? CreateQuickNavigationFavoriteFromPath(
            fullPath,
            snowdesktop::shell_item_display_name::ForPath(
                fullPath,
                searchSelection
                    ? FileNameFromPath(fullPath)
                    : widgets_[widgetIndex].
                        folderEntries[memberIndex].
                        name,
                searchSelection ||
                    widgets_[widgetIndex].
                        folderEntries[memberIndex].
                        isDirectory))
        : QuickNavigationFavorite{};
    if (searchSelection ||
        (widgetIndex < widgets_.size() &&
            memberIndex <
                widgets_[widgetIndex].folderEntries.size()))
    {
        const DWORD attributes = searchSelection
            ? GetFileAttributesW(fullPath.c_str())
            : INVALID_FILE_ATTRIBUTES;
        const bool isDirectory = searchSelection
            ? attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
            : widgets_[widgetIndex].
                folderEntries[memberIndex].
                isDirectory;
        quickNavigationFavorite.type = isDirectory
            ? QuickNavigationFavoriteType::Folder
            : QuickNavigationFavoriteType::File;
    }

    AppendMenuW(menu,
        canOpen ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextOpenCommand, _LW("app.menu.open"));
    if (canOpen && singleSelection && !keepQuickNavigationOpen)
        AppendFolderPreviewOpenMenuItem(menu, clientPoint, fullPath);
    AppendMenuW(menu,
        hasSelection ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextCopyPathCommand,
        _LW("app.menu.copy_path"));
    AppendMenuW(menu,
        singleSelection &&
                snowdesktop::item_location::CanReveal(fullPath)
            ? MF_STRING
            : MF_STRING | MF_GRAYED,
        kContextRevealLocationCommand,
        _LW("app.menu.open_file_location"));
    AppendQuickNavigationFavoriteMenuItem(
        menu, quickNavigationFavorite);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu,
        canRunAsAdministrator ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextRunAsAdministratorCommand,
        _LW("app.menu.run_as_administrator"));
    AppendMenuW(menu,
        canShowProperties ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextPropertiesCommand,
        _LW("app.menu.properties"));
    if (canPersonalizeIcon) AppendWebsiteIconMenu(menu, fullPath);
    if (canPersonalizeIcon) AppendIconOverrideMenu(menu, fullPath);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu,
        singleSelection ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextRenameCommand, _LW("app.menu.rename"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu,
        hasSelection ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextCutCommand, _LW("app.menu.cut"));
    AppendMenuW(menu,
        hasSelection ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextCopyCommand, _LW("app.menu.copy"));
    AppendMenuW(menu,
        hasSelection ? MF_STRING : MF_STRING | MF_GRAYED,
        kContextDeleteCommand, _LW("app.settings.delete"));
    // A search selection can span different parents. Native folder extensions
    // require one parent; the host's path-based batch commands work across them.
    if (!searchSelection)
    {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu,
            hasSelection ? MF_STRING : MF_STRING | MF_GRAYED,
            kContextMoreCommand, _LW("app.menu.more_options"));
    }

    SetMenuItemIcon(menu, kContextOpenCommand, L"");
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
    SetMenuItemIcon(menu, kContextDeleteCommand, L"");
    SetMenuItemIcon(menu, kContextMoreCommand,
        snowdesktop::menu_fluent_glyphs::kMoreOptions,
        MenuIconFont::FluentRegular);
    SetMenuItemQuickAction(menu, kContextRenameCommand);
    SetMenuItemQuickAction(menu, kContextCutCommand);
    SetMenuItemQuickAction(menu, kContextCopyCommand);
    SetMenuItemQuickAction(menu, kContextDeleteCommand);

    snowdesktop::private_pointer::SetInputForeground(menuOwner);
    snowdesktop::shell_extensions::Request shellRequest;
    shellRequest.paths = selectedPaths;
    shellRequest.extended = !snowdesktop::modern_menu::KeyboardContextMenu::Pending() &&
        (snowdesktop::private_pointer::KeyState(VK_SHIFT) & 0x8000) != 0;
    UINT command = ShowModernMenu(
        menu, screenPoint, menuOwner, false, false, nullptr, {}, {}, {}, &shellRequest);
    DestroyMenu(menu);
    ClearMenuIcons();
    bool inlineEditorStarted = false;

    if (canPersonalizeIcon && ExecuteIconOverrideMenu(command, fullPath)) return;
    switch (command)
    {
    case kContextFolderPreviewOpen:
        TryFolderPreviewDoubleClick(clientPoint, 0, fullPath);
        return;
    case kContextOpenCommand:
        if (!canOpen)
            break;
        for (const auto& path : selectedPaths)
            LaunchPathWithShortcutPolicy(hwnd_, path);
        break;
    case kContextRevealLocationCommand:
        if (singleSelection)
            snowdesktop::item_location::Reveal(
                hwnd_, fullPath);
        break;
    case kContextCopyPathCommand:
        CopyPathsToClipboard(selectedPaths);
        break;
    case kContextFavoriteQuickNavigationCommand:
        if (!ToggleQuickNavigationFavorite(
                quickNavigationFavorite))
            MessageBeep(MB_ICONWARNING);
        break;
    case kContextRunAsAdministratorCommand:
        if (canRunAsAdministrator)
        {
            const std::wstring launchPath =
                selectedPaths.front();
            if (keepQuickNavigationOpen)
            {
                CloseQuickNavigationThenRunAsAdministrator(launchPath);
            }
            else
            {
                RunPathAsAdministratorAfterMenu(
                    launchPath);
            }
        }
        break;
    case kContextPropertiesCommand:
        if (canShowProperties)
            ShowPathProperties(selectedPaths.front());
        break;
    case kContextFetchWebsiteIconCommand:
        if (canPersonalizeIcon) FetchWebsiteIcon(selectedPaths.front());
        break;
    case kContextRenameCommand:
        if (singleSelection)
        {
            if (searchSelection)
                BeginRenameSearchResult(fullPath);
            else if (keepQuickNavigationOpen)
                BeginQuickNavigationFolderEntryRename(
                    widgetIndex, memberIndex);
            else
                BeginRenameFolderEntry(
                    widgetIndex, memberIndex, rendererAnchor);
            inlineEditorStarted = renameController_.IsActive();
        }
        break;
    case kContextCutCommand:
        CopyCutSelectedFolderEntries(true);
        break;
    case kContextCopyCommand:
        CopyCutSelectedFolderEntries(false, L"folder_entry_menu");
        break;
    case kContextDeleteCommand:
        DeleteSelectedFolderEntries(false);
        break;
    case kContextMoreCommand:
        if (hasSelection)
        {
            if (keepQuickNavigationOpen)
                SetQuickNavigationTopmost(false);
            ShowShellItemContextMenuForPaths(
                selectedPaths, screenPoint, rendererAnchor);
            if (keepQuickNavigationOpen)
                SetQuickNavigationTopmost(true);
        }
        break;
    default:
        break;
    }
    RestoreDesktopWindowLayer();
    if (snowdesktop::right_click_contract::
            ShouldRestoreInteractionFocusAfterMenu(
                keepQuickNavigationOpen,
                inlineEditorStarted))
        RestoreInteractionInputFocus();
}

/**
 * @brief 如果同名文件/文件夹已存在，自动添加递增序号生成唯一名称
 *
 * 例如 "test.txt" 已存在时返回 "test (2).txt"，依此类推。
 * @param folderPath  父文件夹路径
 * @param desiredName  期望的文件/文件夹名
 * @return 在 folderPath 中不存在的唯一名称
 */


bool DesktopApp::IsShellDeleteCommand(
    IContextMenu* contextMenu,
    UINT commandOffset) const
{
    if (!contextMenu) return false;

    wchar_t verbW[128]{};
    if (SUCCEEDED(contextMenu->GetCommandString(
            commandOffset, GCS_VERBW, nullptr,
            reinterpret_cast<LPSTR>(verbW),
            static_cast<UINT>(_countof(verbW)))) &&
        lstrcmpiW(verbW, L"delete") == 0)
    {
        return true;
    }

    char verbA[128]{};
    if (SUCCEEDED(contextMenu->GetCommandString(
            commandOffset, GCS_VERBA, nullptr,
            verbA,
            static_cast<UINT>(_countof(verbA)))) &&
        lstrcmpiA(verbA, "delete") == 0)
    {
        return true;
    }
    return false;
}
