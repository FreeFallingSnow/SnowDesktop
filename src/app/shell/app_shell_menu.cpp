#include "ui/input/private_pointer.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "app/layout/new_item_placement.h"
#include "desktop/desktop_content_directory.h"
#include "dock/dock_window_rules.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/floating_dock_layer_rules.h"
#include "dock/dock_window_transition.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include "common/utils.h"
#include "diagnostics/crashlog.h"
#include "app/dock/persistent_dock_host.h"
#include "desktop/desktop_hover_rules.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "app/popup/reserved_layer_repair.h"
#include "app/dock/dock_platform_helpers.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "app/dock/dock_input_diagnostics.h"
#include "shell/shell_context_menu_invoke.h"
#include "shell/shell_context_menu_site.h"
#include "shell/shell_start_pin.h"
#include "desktop/desktop_membership_recovery.h"
#include "shell/shell_new_item_capture.h"
#include "shell/shell_new_menu.h"
#include "shell/shell_popup_menu_tracker.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/menu/modern_menu_appearance_rules.h"

#include <optional>

// Shell New menu, desktop host restoration and protected-icon handling.

DesktopApp::ShellPopupMenuLayerGuard::
ShellPopupMenuLayerGuard(DesktopApp& app)
    : app_(app),
      active_(!app.ShouldKeepFloatingPopupTopmostForShellMenu())
{
    if (active_)
        app_.BeginShellPopupMenuLayer();
}

DesktopApp::ShellPopupMenuLayerGuard::
~ShellPopupMenuLayerGuard()
{
    if (active_)
        app_.EndShellPopupMenuLayer();
}

UINT DesktopApp::TrackShellPopupMenuWithDesktopPump(
    HMENU menu,
    UINT flags,
    POINT screenPoint,
    HWND owner)
{
    if (!menu || !owner || !IsWindow(owner))
        return 0;

    // Resolve from the same current preference as the custom menu. New/other
    // Shell menus can also reach this entry without first preparing menu icons.
    const bool lightTheme = snowdesktop::modern_menu::appearance_rules::IsLightThemeForCurrentWindows(
        static_cast<snowdesktop::modern_menu::Appearance>(
            std::clamp(CurrentPersonalization().contextMenuStyle, 0, snowdesktop::modern_menu::kMaximumAppearance)));

    HWND dockOwner = nullptr;
    for (const auto& host : persistentDockHosts_)
    {
        if (!host || !host->active || !host->container || !host->hwnd ||
            !IsWindow(host->hwnd) || !IsWindowVisible(host->hwnd) ||
            !IsDockContainerInteractionVisible(host->container)) continue;
        RECT inputBounds = host->container->GetInteractiveBounds();
        OffsetRect(&inputBounds, virtualLeft_, virtualTop_);
        const bool mergedBarSource = host->container->IsMergedWithStatusBar() &&
            statusBar_ && owner == statusBar_->InteractionWindow(host->monitor);
        if (owner == host->hwnd || mergedBarSource || PtInRect(&inputBounds, screenPoint))
        { dockOwner = host->hwnd; break; }
    }

    // The native menu loop must share the Shell context menu's STA. Keep
    // widget and composition deadlines running through the existing modal
    // animation pump instead of moving TrackPopupMenuEx to another thread.
    snowdesktop::UiAnimationScheduler::MessagePumpScope pump(
        uiAnimationScheduler_, [this]() {
            FlushPendingCompositionCommit();
            FlushPendingQuickNavigationCompositionCommit();
        });
    if (!pump.IsAvailable())
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, L"Shell menu animation pump unavailable", DiagnosticLogLevel::Warning);

    shellPopupTrackerCancelRequested_.store(false, std::memory_order_release);
    const UINT command = snowdesktop::shell_popup_menu_tracker::Track(
        menu, flags, screenPoint, owner,
        ShouldKeepFloatingPopupTopmostForShellMenu(),
        shellPopupTrackerOwnerHwnd_, shellPopupTrackerCancelRequested_, lightTheme, dockOwner);
    shellPopupTrackerCancelRequested_.store(false, std::memory_order_release);
    return command;
}

BOOL DesktopApp::InvokeShellMenuCommand(
    IContextMenu* menu, CMINVOKECOMMANDINFOEX& invoke,
    snowdesktop::ShellContextMenuSite* site)
{
    if (!menu)
        return FALSE;

    // The tracker has already destroyed its foreground window. The tray
    // control is hidden and NOACTIVATE; reuse the persistent input proxy so
    // elevation/extension dialogs have an activatable owner that outlives
    // InvokeCommand, including verbs that open a modeless window.
    const HWND owner = inputHwnd_ && IsWindow(inputHwnd_)
        ? inputHwnd_ : ShellDialogOwnerHwnd();
    invoke.hwnd = owner;
    if (site)
        site->SetInvocationOwner(owner);

    snowdesktop::UiAnimationScheduler::MessagePumpScope pump(
        uiAnimationScheduler_, [this]() {
            FlushPendingCompositionCommit();
            FlushPendingQuickNavigationCompositionCommit();
        });
    if (!pump.IsAvailable())
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, L"Shell invocation animation pump unavailable", DiagnosticLogLevel::Warning);

    const bool foregroundReady = FocusKeyboardWindow(
        owner, true, L"Shell command owner");
    wchar_t message[224]{};
    swprintf_s(message,
        L"Shell command begin owner=%p foregroundReady=%d animationPump=%d verb=%p",
        owner, foregroundReady, pump.IsAvailable(), invoke.lpVerb);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, message);
    const BOOL result = SafeInvokeCommand(
        menu, reinterpret_cast<LPCMINVOKECOMMANDINFO>(&invoke));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, L"Shell command returned");
    return result;
}

std::vector<snowdesktop::modern_menu::Item> DesktopApp::BuildShellNewMenuItems(
    HMENU menu, IContextMenu* context)
{
    for (int index = 0; index < GetMenuItemCount(menu); ++index)
    {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_FTYPE;
        if (!GetMenuItemInfoW(menu, index, TRUE, &item) || (item.fType & MFT_SEPARATOR)) continue;
        if (item.hSubMenu) BuildShellNewMenuItems(item.hSubMenu, context);
        char verb[128]{};
        if (context && item.wID >= snowdesktop::ShellNewMenu::FirstCommand &&
            item.wID <= snowdesktop::ShellNewMenu::LastCommand)
            context->GetCommandString(item.wID - snowdesktop::ShellNewMenu::FirstCommand,
                GCS_VERBA, nullptr, verb, sizeof(verb));
        SetMenuItemIcon(menu, item.hSubMenu ? reinterpret_cast<UINT_PTR>(item.hSubMenu) : item.wID,
            lstrcmpiA(verb, "NewFolder") == 0 ? snowdesktop::menu_fluent_glyphs::kDesktopFiles :
                (lstrcmpiA(verb, "NewLink") == 0 ? snowdesktop::menu_fluent_glyphs::kLinkAdd : L"\uF394"),
            MenuIconFont::FluentRegular);
    }
    return BuildModernMenuItems(menu);
}

std::wstring DesktopApp::NewDesktopFileDirectory(const DesktopWidget* widget) const
{
    if (!widget || !UsesWidgetContentStorage(*widget))
        return snowdesktop::desktop_source::Directory();

    // Create directly in the component's physical location so Explorer never
    // exposes the item on the desktop while the component's edit is active.
    return snowdesktop::desktop_content_directory::PrepareDirectory(
        generalSettings_.dockContentStorageDirectory);
}

void DesktopApp::InvokeNewMenuCommand(IContextMenu* context, UINT command,
    const std::wstring& targetDir)
{
    if (!context || command < snowdesktop::ShellNewMenu::FirstCommand ||
        command > snowdesktop::ShellNewMenu::LastCommand) return;
    CMINVOKECOMMANDINFOEX invoke{};
    invoke.cbSize = sizeof(invoke);
    invoke.fMask = CMIC_MASK_UNICODE;
    invoke.hwnd = ShellDialogOwnerHwnd();
    invoke.lpVerb = MAKEINTRESOURCEA(command - snowdesktop::ShellNewMenu::FirstCommand);
    invoke.lpVerbW = MAKEINTRESOURCEW(command - snowdesktop::ShellNewMenu::FirstCommand);
    std::string invocationDirectoryA;
    snowdesktop::SetShellInvocationDirectory(invoke, targetDir, invocationDirectoryA);
    invoke.nShow = SW_SHOWNORMAL;
    InvokeShellMenuCommand(context, invoke);
}

void DesktopApp::AppendShellNewSubmenu(HMENU menu, const std::wstring& targetDir,
    bool enabled)
{
    HMENU placeholder = CreatePopupMenu();
    if (!placeholder) return;
    AppendMenuW(placeholder, MF_STRING | MF_GRAYED, 0,
        _LW("settings.contextMenu.loading"));
    MENUITEMINFOW item{sizeof(item)};
    item.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_STRING | MIIM_STATE;
    item.wID = kContextNewMenu;
    item.hSubMenu = placeholder;
    item.dwTypeData = const_cast<wchar_t*>(_LW("app.menu.new"));
    item.fState = enabled && !targetDir.empty() ? MFS_ENABLED : MFS_DISABLED;
    if (!InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &item))
        DestroyMenu(placeholder);
}

HRESULT DesktopApp::InitializeShellNewMenu(snowdesktop::ShellNewMenu& menu,
    const std::wstring& targetDir, const std::optional<NewItemTarget>& target)
{
    const auto attachCapture = [&](IContextMenu* context) -> HRESULT
    {
        if (!target) return S_OK;
        size_t insertIndex = 0;
        if (target->surface == NewItemTarget::Surface::FileCategories)
        {
            const size_t index = FindWidgetIndexById(target->sourceId);
            if (index >= widgets_.size() ||
                widgets_[index].type != DesktopWidgetType::FileCategories) return E_INVALIDARG;
            insertIndex = widgets_[index].itemKeys.size();
        }
        auto capture = std::make_shared<snowdesktop::ShellNewItemCapture>(
            targetDir, hwnd_, kShellChangeMessage);
        const HRESULT hr = snowdesktop::AttachShellNewItemCapture(context, capture);
        if (FAILED(hr))
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Shell, L"New-menu item ownership site unavailable", DiagnosticLogLevel::Warning);
            MessageBeep(MB_ICONWARNING);
            return hr;
        }
        pendingNewItemCaptures_.push_back({*target, std::move(capture), insertIndex});
        return S_OK;
    };
    return menu.Initialize(targetDir, attachCapture);
}

bool DesktopApp::HasPendingDesktopNewItems() const
{
    return std::any_of(pendingNewItemCaptures_.begin(), pendingNewItemCaptures_.end(), [](const auto& pending) {
        return (pending.target.surface == NewItemTarget::Surface::Desktop ||
            pending.target.surface == NewItemTarget::Surface::FileCategories) && pending.capture->HasPendingPaths();
    });
}

std::unordered_set<std::wstring> DesktopApp::PendingDesktopNewItemPaths() const
{
    std::unordered_set<std::wstring> paths;
    for (const auto& pending : pendingNewItemCaptures_)
        if (pending.target.surface == NewItemTarget::Surface::Desktop)
            pending.capture->ForEachUnplacedPath([&](const auto& path) { paths.insert(ToUpperInvariant(path)); });
    return paths;
}

std::optional<DesktopApp::NewItemRename> DesktopApp::ApplyPendingNewItems(
    std::unordered_set<std::wstring>* desktopSlots,
    const std::unordered_set<std::wstring>* desktopPaths)
{
    using Surface = NewItemTarget::Surface;
    using snowdesktop::pending_drop::MatchesExactPath;
    std::optional<NewItemRename> rename;
    bool membershipChanged = false;
    std::erase_if(pendingNewItemCaptures_, [&](auto& pending) {
        const auto& target = pending.target;
        const bool desktopTarget = target.surface == Surface::Desktop || target.surface == Surface::FileCategories;
        return pending.capture->Consume([&](const auto& path, bool needsPlacement, bool edit) {
            if (desktopTarget != (desktopSlots != nullptr)) return false;
            if (target.surface == Surface::FolderPopup || target.surface == Surface::FolderMapping)
            {
                const DesktopWidget* folder = nullptr;
                if (target.surface == Surface::FolderPopup)
                {
                    if (dockFolderPopupOpen_ && target.sourceId == dockFolderPopupSourceId_)
                    {
                        if (edit && dockFolderPopupContainer_ && dockFolderPopupContainer_->PopupResizeTransition())
                            return false;
                        folder = &dockFolderPopupWidget_;
                    }
                }
                else if (const size_t index = FindWidgetIndexById(target.sourceId);
                    index < widgets_.size() && widgets_[index].type == DesktopWidgetType::FolderMapping)
                    folder = &widgets_[index];
                if (!folder) return true;
                if (std::none_of(folder->folderEntries.begin(), folder->folderEntries.end(), [&](const auto& entry) {
                        return MatchesExactPath(entry.fullPath, path);
                    })) return false;
            }
            else if (needsPlacement && target.surface == Surface::FileCategories)
            {
                using snowdesktop::new_item_placement::Result;
                const auto result = snowdesktop::new_item_placement::Apply(
                    widgets_, items_, target.sourceId, path, pending.insertIndex, ToUpperInvariant);
                if (result == Result::Pending) return false;
                if (result == Result::Discarded) return true;
                ++pending.insertIndex;
                membershipChanged = true;
            }
            else if (needsPlacement)
            {
                if (!desktopPaths || !desktopPaths->contains(ToUpperInvariant(path))) return false;
                const auto item = std::find_if(items_.begin(), items_.end(), [&](const auto& candidate) {
                    return MatchesExactPath(candidate.parsingName, path);
                });
                if (item == items_.end()) return false;
                if (IsItemInAnyWidget(*item))
                {
                    const std::vector<std::wstring> keys{ToUpperInvariant(item->layoutKey)};
                    for (auto& widget : widgets_)
                        if (widget.type == DesktopWidgetType::FileCategories)
                            snowdesktop::desktop_membership_recovery::Forget(widget, keys);
                    membershipChanged = true;
                }
                if (const auto* page = FindGridPage(gridPages_, target.cell.pageId))
                    snowdesktop::new_item_placement::PlaceOnPage(*item, target.cell, *page, *desktopSlots);
                else if (savedPageColumns_.contains(target.cell.pageId) && savedPageRows_.contains(target.cell.pageId))
                {
                    GridPage savedPage;
                    savedPage.id = target.cell.pageId;
                    savedPage.columns = savedPageColumns_.at(savedPage.id);
                    savedPage.rows = savedPageRows_.at(savedPage.id);
                    snowdesktop::new_item_placement::PlaceOnPage(*item, target.cell, savedPage, *desktopSlots);
                }
            }
            if (edit) rename = NewItemRename{target, path};
            return true;
        });
    });
    if (membershipChanged) RefreshCollectedKeysCache();
    return rename;
}

void DesktopApp::PrepareShellNewSubmenu(
    std::unique_ptr<snowdesktop::ShellNewMenu>& menu,
    const std::wstring& targetDir,
    std::vector<snowdesktop::modern_menu::Item>& children,
    const std::optional<NewItemTarget>& target)
{
    if (menu) return;
    menu = std::make_unique<snowdesktop::ShellNewMenu>();
    if (FAILED(InitializeShellNewMenu(*menu, targetDir, target)))
    {
        children = {snowdesktop::modern_menu::Item{}};
        children.front().label = _LW("settings.contextMenu.failed");
        children.front().enabled = false;
    }
    else if (menu->CanDraw())
        children = BuildShellNewMenuItems(menu->Menu(), menu->Context());
    else
    {
        // Owner-drawn third-party entries retain the native menu handoff.
        children = {snowdesktop::modern_menu::Item{}};
        children.front().command = kContextNewMenu;
        children.front().label = _LW("app.menu.more_options");
        children.front().glyph = snowdesktop::menu_fluent_glyphs::kMoreOptions;
    }
}

void DesktopApp::ShowNewMenuAndInvoke(POINT screenPoint, const std::wstring& targetDir,
    bool folderOnly, const std::optional<NewItemTarget>& target)
{
    snowdesktop::ShellNewMenu newMenu;
    if (FAILED(InitializeShellNewMenu(newMenu, targetDir, target))) return;

    UINT cmd = 0;
    if (folderOnly)
    {
        // Resolve the canonical Shell verb, never a localized label or a
        // position that a third-party New-menu extension can reorder.
        cmd = newMenu.FolderCommand();
        if (!cmd) MessageBeep(MB_ICONWARNING);
    }
    else if (newMenu.CanDraw())
    {
        PrepareMenuIconsForPoint(screenPoint);
        BuildShellNewMenuItems(newMenu.Menu(), newMenu.Context());
        cmd = ShowModernMenu(newMenu.Menu(), screenPoint, hwnd_);
        ClearMenuIcons();
    }
    else
    {
        // Preserve the established native boundary for unreadable/owner-drawn
        // third-party entries rather than inventing labels or commands.
        newMenu.Context()->QueryInterface(IID_PPV_ARGS(newMenuContextMenu_.GetAddressOf()));
        const HWND menuOwner = ShellDialogOwnerHwnd();
        snowdesktop::private_pointer::SetInputForeground(menuOwner);
        ShellPopupMenuLayerGuard shellMenuLayer(*this);
        cmd = TrackShellPopupMenuWithDesktopPump(
            newMenu.Menu(),
            TPM_RETURNCMD | TPM_LEFTALIGN | TPM_LEFTBUTTON,
            screenPoint, menuOwner);
    }
    newMenuContextMenu_.Reset();

    if (newMenu.Contains(cmd))
        InvokeNewMenuCommand(newMenu.Context(), cmd, targetDir);
    RestoreDesktopWindowLayer();
    if (!renameController_.IsActive()) RestoreInteractionInputFocus();
}

/**
 * @brief 通过 Shell IContextMenu 显示桌面的系统背景右键菜单。
 *        使用 desktopFolder_->CreateViewObject 获取桌面文件夹的
 *        IContextMenu 接口，显示系统提供的背景菜单（如显示设置、个性化等）。
 * @param screenPoint 菜单弹出的屏幕坐标。
 */
void DesktopApp::ShowDesktopBackgroundContextMenu(POINT screenPoint)
{
    snowdesktop::shell_extensions::Request request;
    request.paths = {snowdesktop::DesktopShellInvocationDirectory()};
    request.background = true;
    request.context = snowdesktop::debug_profile::Enabled()
        ? snowdesktop::shell_extensions::Context::FolderBackground : snowdesktop::shell_extensions::Context::Desktop;
    ShowIsolatedShellMenu(std::move(request), screenPoint);
}

/**
 * @brief 恢复桌面窗口的 Z 序层次位置。
 *        菜单弹出后可能改变窗口 Z 序，此方法将窗口恢复到正确的位置。
 *        有父窗口时置顶（HWND_TOP），无父窗口时置底（HWND_BOTTOM）。
 */
void DesktopApp::RestoreDesktopWindowLayer()
{
    BeginDesktopInteractionTrace(L"restore-layer");
    ApplyFloatingDockLayerPolicy();
    ApplyFloatingPopupLayerPolicy();
    if (!hwnd_ || !IsWindow(hwnd_))
        return;
    POINT origin{ virtualLeft_, virtualTop_ };
    HWND parent = GetParent(hwnd_);
    if (parent)
    {
        ScreenToClient(parent, &origin);
        SetWindowPos(hwnd_, HWND_TOP, origin.x, origin.y, virtualWidth_, virtualHeight_, SWP_NOACTIVATE);
    }
    else
    {
        SetWindowPos(hwnd_, HWND_BOTTOM, virtualLeft_, virtualTop_, virtualWidth_, virtualHeight_, SWP_NOACTIVATE);
    }
    TraceDesktopInteraction(L"restore-layer-done", hwnd_, 0, 0, 0, true);
}

void DesktopApp::ApplyFloatingDockLayerPolicy()
{
    for (const auto& host : persistentDockHosts_)
        if (host)
            ApplyFloatingDockLayerPolicy(*host);
}

void DesktopApp::ApplyFloatingDockLayerPolicy(
    PersistentDockHost& host)
{
    if (!host.active || !host.hwnd ||
        !IsWindow(host.hwnd))
        return;
    if (host.revealPending || dockWindowTransitionLayerUpdateActive_)
        return;
    const bool wasTopmost =
        snowdesktop::popup_window_pair_z_order::IsTopmost(host.hwnd);
    dockWindowTransitionLayerUpdateActive_ = true;
    struct LayerUpdateScope final
    {
        DesktopApp& app; HWND window; bool wasTopmost;
        ~LayerUpdateScope()
        {
            app.dockWindowTransitionLayerUpdateActive_ = false;
            if (!wasTopmost && snowdesktop::popup_window_pair_z_order::IsTopmost(window))
                if (auto* current = app.FindPersistentDockHost(window))
                    app.RefreshFloatingDockPromotionInput(*current, true);
        }
    } layerUpdateScope{*this, host.hwnd, wasTopmost};
    const bool merged = host.container && host.container->IsMergedWithStatusBar();
    const auto releaseFullscreenLayerHide = [&] {
        if (!host.hiddenForFullscreenLayer) return;
        host.hiddenForFullscreenLayer = false;
        // An occluded session owns its reveal: the animated presentation
        // frame shows the pair, so this instant reveal must stay out of
        // its way until the session ends.
        if (desktopStartupPresentationPending_ || host.occludedFloatingPresentation ||
            !ShouldShowPersistentDockHost(host) ||
            IsWindowVisible(host.hwnd)) return;
        if (host.backdrop.IsAvailable())
            host.backdrop.ShowPopupWindowPair(host.hwnd);
        else
            SetWindowPos(host.hwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    };
    const bool desktopRestoreWasPending = host.desktopLayerRestorePending;
    host.topmostLayerExpected = false;
    host.desktopLayerRestorePending = false;
    host.desktopLayerRestoreRetryTick = GetTickCount64() +
        snowdesktop::floating_dock_rules::kDesktopLayerRestoreRetryMs;
    host.desktopLayerForegroundWindow = snowdesktop::private_pointer::ForegroundWindow();
    const auto applyTopmostLayer = [&](bool reserved) {
        host.topmostLayerExpected = true;
        const bool restack = reserved && host.frameReady && host.reservedLayerRestackPending;
        const bool deferRestack = restack && HasActiveContextMenuSession();
        const bool placed = snowdesktop::reserved_layer::PlaceTopmost(
            host.hwnd, &host.backdrop, restack && !deferRestack);
        if (restack && !deferRestack && placed) host.reservedLayerRestackPending = false;
        host.desktopLayerRestorePending = !placed || deferRestack;
    };
    // A delayed UI thread can outlive the Show Desktop handoff deadline.
    if (host.preparingShowDesktopAction &&
        (systemShowDesktopLayerGuardActive_ || ULongToHandle(host.preparingShowDesktopAction) !=
            GetPropW(controlHwnd_, snowdesktop::dock_minimize::kShowDesktopActionProperty)))
        host.preparingShowDesktopAction = 0;
    if (merged)
    {
        host.hiddenForFullscreenLayer = false;
        const bool raise = host.ShouldRaiseMergedBar();
        host.topmostLayerExpected = raise;
        host.mergedPresentation.topmost = raise;
        host.mergedPresentation.insertAfter = host.hwnd;
        // Position the center first. The bar then places both side controls
        // and its glass immediately below the center in the same band.
        if (raise)
            host.desktopLayerRestorePending = !snowdesktop::reserved_layer::PlaceTopmost(host.hwnd, nullptr);
        else
        {
            namespace layer = snowdesktop::floating_dock_rules;
            const HWND desktop = desktopWindows_.host ? GetAncestor(desktopWindows_.host, GA_ROOT) : GetShellWindow();
            const HWND bar = statusBar_ ? statusBar_->InteractionWindow(host.monitor) : nullptr;
            const HWND bottom = statusBar_ ? statusBar_->MergedPresentationBottomWindow(host.monitor) : nullptr;
            const auto owned = [this, bar, bottom](HWND window) {
                return window == bar || window == bottom ||
                    IsPersistentDockHostWindow(window) || IsPersistentDockBackdropWindow(window);
            };
            const auto application = [](HWND window) {
                return IsWindowVisible(window) && !IsIconic(window) && IsDockTaskWindow(window);
            };
            if (layer::IsDesktopLayerRestored(host.hwnd, desktop, application, owned))
                host.desktopLayerRestorePending = false;
            else
                host.desktopLayerRestorePending = !layer::RestoreDesktopLayer(host.hwnd, desktop, application, owned,
                    [&](HWND anchor) { return host.backdrop.SetPopupWindowPairZOrder(host.hwnd, anchor, false); },
                    GetAncestor(host.desktopLayerForegroundWindow, GA_ROOT));
        }
        if (statusBar_ && host.mergedPresentationActive)
            statusBar_->ApplyMergedDockPresentation(host.monitor, host.mergedPresentation);
        // Continue through the shared search/window-animation ordering below.
    }
    const HWND transitionWindow = dockWindowTransition_
        ? dockWindowTransition_->GetPresentationWindow() : nullptr;
    const HWND navigationWindow =
        quickNavigation_->invocationSource == QuickNavigationInvocationSource::DockSearch &&
        quickNavigation_->animation.IsAnimating()
            ? quickNavigation_->hwnd : nullptr;
    RECT dockBounds{};
    const bool hasDockBounds = GetWindowRect(host.hwnd, &dockBounds) != FALSE;
    const auto intersectsPresentation = [&dockBounds, hasDockBounds](HWND window) {
        RECT bounds{}, overlap{};
        return hasDockBounds && window && IsWindow(window) &&
            GetWindowRect(window, &bounds) &&
            IntersectRect(&overlap, &bounds, &dockBounds);
    };
    const bool intersectsTransition = intersectsPresentation(transitionWindow);
    const bool intersectsNavigation = intersectsPresentation(navigationWindow);
    const bool temporarilyFloating = IsPersistentDockHostEffectivelyFloating(host);
    const bool keepReservedLayer = !temporarilyFloating && host.ShouldKeepReservedFloatingLayer();
    const auto reservedFullscreen = keepReservedLayer ? RecheckFullscreenSource(host.monitor) : std::nullopt;
    const bool floating = temporarilyFloating || (keepReservedLayer && !reservedFullscreen);
    if ((intersectsTransition || intersectsNavigation) &&
        floating && ShouldShowPersistentDockHost(host) && IsWindowVisible(host.hwnd))
    {
        // Keep the presentation below a Dock already in the floating band.
        if (!merged) applyTopmostLayer(keepReservedLayer);
        if (!wasTopmost)
            snowdesktop::dock_taskbar_diagnostics::Record(
                L"dock-promoted-for-animation", host.hwnd);
        const HWND nextWindow = GetWindow(host.hwnd, GW_HWNDNEXT);
        HWND pairEnd = host.backdrop.IsBackdropWindow(nextWindow)
            ? nextWindow : host.hwnd;
        if (merged && statusBar_)
            if (const HWND stripBottom = statusBar_->MergedPresentationBottomWindow(host.monitor)) pairEnd = stripBottom;
        // An already-topmost pair deliberately does not raise itself above
        // menus on policy refresh. Lower the transition below its complete
        // pair instead of inserting it between the content and glass helper.
        if (intersectsTransition &&
            snowdesktop::popup_window_pair_z_order::IsTopmost(pairEnd) &&
            !snowdesktop::popup_window_pair_z_order::IsAbove(
                pairEnd, transitionWindow))
        {
            SetWindowPos(transitionWindow, pairEnd, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
                    SWP_NOOWNERZORDER);
        }
        if (intersectsNavigation &&
            snowdesktop::popup_window_pair_z_order::IsTopmost(pairEnd) &&
            !snowdesktop::popup_window_pair_z_order::IsAbove(pairEnd, navigationWindow))
        {
            // Quick Navigation has a separate glass HWND. Lower its complete
            // pair, only when necessary, so another Dock already above it is
            // never crossed while processing a later host. Reordering leaves
            // keyboard focus alone; the native edit is transparent in motion.
            quickNavigation_->backdropCompositor.SetPopupWindowPairZOrder(
                navigationWindow, pairEnd, true);
        }
        ApplyDragPreviewLayerPolicy();
        return;
    }
    if (merged) { ApplyDragPreviewLayerPolicy(); return; }
    // Retain the floating band until the last closing frame, without feeding
    // presentation visibility back into ShouldShowPersistentDockHost.
    const bool hostsCollectionPopup =
        popupAnchoredToDock_ && collectionPopupDockHost_ == &host &&
        (popupAnimation_.IsInteractive() || !popupAnimation_.IsHidden()) &&
        ShouldShowFloatingPopupWindow();
    const bool promoted = floating ||
        hostsCollectionPopup ||
        (host.mergedPresentationActive && host.mergedAnimation.IsClosing());
    const bool systemShowDesktopGuard =
        (systemShowDesktopLayerGuardActive_ || host.preparingShowDesktopAction != 0) &&
        ShouldShowPersistentDockHost(host);

    if (!promoted && !systemShowDesktopGuard)
    {
        namespace perf = snowdesktop::performance;
        perf::Scope layerCheck("dock", "desktop.layer.check");
        perf::Value("dock", "desktop.layer.pending_before", {}, desktopRestoreWasPending);
        if (wasTopmost)
            snowdesktop::dock_input_diagnostics::RecordLayer(L"policy-lower", host.hwnd, host.promoted);
        // A desktop-band Dock is still a top-level no-activate window. Place
        // it below ordinary applications and above Explorer's desktop host,
        // while preserving the same HWND and
        // compositor resources used by floating mode.
        const HWND desktopHost =
            desktopWindows_.host && IsWindow(desktopWindows_.host)
                ? desktopWindows_.host : nullptr;
        const auto fullscreen = keepReservedLayer ? reservedFullscreen : RecheckFullscreenSource(host.monitor);
        const HWND fullscreenWindow = fullscreen ? fullscreen->window : nullptr;
        const auto isTaskWindow = [](HWND window) {
            // Reject hidden/tool surfaces before the task-window query
            // reaches DWM; background windows cannot cover this Dock.
            return IsWindowVisible(window) && !IsIconic(window) &&
                snowdesktop::dock_window_rules::IsTaskWindowStyleEligible(
                    GetWindowLongPtrW(window, GWL_EXSTYLE), GetWindow(window, GW_OWNER) != nullptr) &&
                IsDockTaskWindow(window);
        };
        const auto isApplicationWindow = [fullscreenWindow, &isTaskWindow](HWND window) {
            return window == fullscreenWindow || isTaskWindow(window);
        };
        const auto isDockWindow = [this](HWND window) {
            return IsPersistentDockHostWindow(window) || IsPersistentDockBackdropWindow(window);
        };
        const HWND desktopRoot = desktopHost ? GetAncestor(desktopHost, GA_ROOT) : nullptr;
        // The desktop-layer contract permits other non-application windows
        // between the Dock and the lowest application. Requiring an exact
        // predecessor in that case needlessly restacks the backdrop against
        // an external HWND and can hide it during the fallback path.
        namespace layer = snowdesktop::floating_dock_rules;
        namespace pair = snowdesktop::popup_window_pair_z_order;
        const auto isPairIntact = [&] {
            if (!host.backdrop.IsAvailable()) return true;
            const HWND next = GetWindow(host.hwnd, GW_HWNDNEXT);
            RECT backdropBounds{};
            return host.backdrop.IsBackdropWindow(next) && !pair::IsTopmost(next) &&
                hasDockBounds && GetWindowRect(next, &backdropBounds) &&
                EqualRect(&dockBounds, &backdropBounds);
        };
        const auto belowFullscreen = [&](HWND window) {
            if (!fullscreenWindow) return true;
            if (!window || !IsWindow(window) || !IsWindow(fullscreenWindow)) return false;
            const bool fullscreenTopmost = pair::IsTopmost(fullscreenWindow);
            const bool windowTopmost = pair::IsTopmost(window);
            return fullscreenTopmost != windowTopmost ? fullscreenTopmost :
                layer::IsWindowAbove(fullscreenWindow, window);
        };
        const auto pairBelowFullscreen = [&] {
            if (!fullscreenWindow) return true;
            const HWND next = GetWindow(host.hwnd, GW_HWNDNEXT);
            return belowFullscreen(host.hwnd) && (!host.backdrop.IsAvailable() ||
                (host.backdrop.IsBackdropWindow(next) && belowFullscreen(next)));
        };
        const bool alreadyRestored = isPairIntact() && pairBelowFullscreen() &&
            layer::IsDesktopLayerRestored(
                host.hwnd, desktopRoot, isApplicationWindow, isDockWindow);
        perf::Value("dock", "desktop.layer.already_restored", {}, alreadyRestored);
        HWND lastAnchor = nullptr;
        bool placementAccepted = false;
        const auto placePair = [&](HWND anchor) {
            perf::Scope placement("dock", "desktop.layer.place");
            lastAnchor = anchor;
            placementAccepted = host.backdrop.SetPopupWindowPairZOrder(host.hwnd, anchor, false);
            perf::Value("dock", "desktop.layer.place.accepted", {}, placementAccepted);
            return placementAccepted;
        };
        const HWND ordinaryFullscreen = fullscreenWindow && !pair::IsTopmost(fullscreenWindow)
            ? fullscreenWindow : nullptr;
        bool placed = alreadyRestored || layer::RestoreDesktopLayer(
            host.hwnd, desktopRoot, isApplicationWindow, isDockWindow, placePair,
            ordinaryFullscreen ? ordinaryFullscreen : GetAncestor(host.desktopLayerForegroundWindow, GA_ROOT));
        // The application scan may race a native reorder. Put the pair behind
        // the actual fullscreen source, even if the desktop scan accepted it.
        if (ordinaryFullscreen && !pairBelowFullscreen() && lastAnchor != ordinaryFullscreen)
            placed = placePair(ordinaryFullscreen) && layer::IsDesktopLayerRestored(
                host.hwnd, desktopRoot, isApplicationWindow, isDockWindow);
        const HWND initialAnchor = lastAnchor;
        const bool initialPlacementAccepted = placementAccepted;
        HWND fallbackAnchor = nullptr;
        if (ordinaryFullscreen && desktopRoot && !pairBelowFullscreen())
        {
            // An ordinary window between Explorer and the game is also a
            // valid anchor. Keep the actual fullscreen window as the bound.
            HWND candidate = GetWindow(desktopRoot, GW_HWNDPREV);
            for (unsigned visited = 0; candidate && candidate != ordinaryFullscreen && visited < 4096;
                 ++visited, candidate = GetWindow(candidate, GW_HWNDPREV))
            {
                if (candidate == lastAnchor || isDockWindow(candidate) || pair::IsTopmost(candidate) ||
                    !IsWindowVisible(candidate) || IsIconic(candidate)) continue;
                if (!layer::IsWindowAbove(ordinaryFullscreen, candidate)) break;
                fallbackAnchor = candidate;
                placed = placePair(candidate) && layer::IsDesktopLayerRestored(
                    host.hwnd, desktopRoot, isApplicationWindow, isDockWindow);
                break;
            }
        }
        const bool pairIntact = !fullscreenWindow || isPairIntact();
        const bool belowSource = pairIntact && pairBelowFullscreen();
        const bool restored = placed && belowSource;
        const bool wasHiddenForLayer = host.hiddenForFullscreenLayer;
        if (fullscreenWindow && !belowSource)
        {
            host.hiddenForFullscreenLayer = true;
            if (!wasHiddenForLayer || IsWindowVisible(host.hwnd))
                host.backdrop.HidePopupWindowPair(host.hwnd);
        }
        else
            releaseFullscreenLayerHide();
        perf::Value("dock", "desktop.layer.restored", {}, restored);
        host.desktopLayerRestorePending = !restored;
        host.desktopLayerRestoreRetryTick = GetTickCount64() +
            snowdesktop::floating_dock_rules::kDesktopLayerRestoreRetryMs;
        host.desktopLayerForegroundWindow = snowdesktop::private_pointer::ForegroundWindow();
        if (fullscreenWindow && snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Dock))
        {
            const ULONGLONG now = GetTickCount64();
            if (fullscreenWindow != host.fullscreenLayerTraceSource ||
                wasHiddenForLayer != host.hiddenForFullscreenLayer ||
                (wasTopmost && !desktopRestoreWasPending) ||
                (restored && desktopRestoreWasPending) ||
                (!restored && now - host.fullscreenLayerTraceTick >= 5000))
            {
                host.fullscreenLayerTraceSource = fullscreenWindow;
                host.fullscreenLayerTraceTick = now;
                const HWND next = GetWindow(host.hwnd, GW_HWNDNEXT);
                const HWND glass = host.backdrop.IsBackdropWindow(next) ? next : nullptr;
                wchar_t message[640]{};
                swprintf_s(message, L"Dock fullscreen layer monitor=%p source=%p sourcePid=%lu "
                    L"sourceTopmost=%d sourceTask=%d foreground=%p dock=%p glassAdjacent=%p "
                    L"anchor=%p attempted=%d accepted=%d dockTopmost=%d glassTopmost=%d "
                    L"pairIntact=%d belowSource=%d restored=%d retry=%d "
                    L"initialAnchor=%p initialAccepted=%d fallbackAnchor=%p hiddenForLayer=%d visible=%d",
                    host.monitor, fullscreenWindow, fullscreen->process, pair::IsTopmost(fullscreenWindow),
                    isTaskWindow(fullscreenWindow), host.desktopLayerForegroundWindow, host.hwnd, glass,
                    lastAnchor, !alreadyRestored, placementAccepted, pair::IsTopmost(host.hwnd),
                    pair::IsTopmost(glass), pairIntact, belowSource, restored, !restored,
                    initialAnchor, initialPlacementAccepted, fallbackAnchor,
                    host.hiddenForFullscreenLayer, IsWindowVisible(host.hwnd));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message);
            }
        }
        else
        {
            host.fullscreenLayerTraceSource = nullptr;
            if (wasHiddenForLayer && snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Dock))
            {
                wchar_t message[224]{};
                swprintf_s(message, L"Dock fullscreen layer released monitor=%p dock=%p visible=%d restored=%d",
                    host.monitor, host.hwnd, IsWindowVisible(host.hwnd), restored);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message);
            }
        }
        if (wasTopmost && restored)
            snowdesktop::dock_taskbar_diagnostics::Record(
                L"dock-returned-to-desktop-band", host.hwnd);
        return;
    }

    const bool shouldBeTopmost = systemShowDesktopGuard ||
        snowdesktop::floating_dock_rules::
            ShouldFloatingDockBeTopmost(
                promoted,
                shellPopupMenuLayerDepth_);
    if (shouldBeTopmost)
        applyTopmostLayer(keepReservedLayer && !reservedFullscreen);
    else
        host.backdrop.SetPopupWindowPairZOrder(host.hwnd, HWND_NOTOPMOST, false);
    releaseFullscreenLayerHide();
    if (wasTopmost != snowdesktop::popup_window_pair_z_order::IsTopmost(host.hwnd))
        snowdesktop::dock_taskbar_diagnostics::Record(
            systemShowDesktopGuard ? L"dock-show-desktop-band" : L"dock-normal-layer-policy",
            host.hwnd);
    ApplyDragPreviewLayerPolicy();
}

bool DesktopApp::ShouldKeepFloatingPopupTopmostForShellMenu() const
{
    const bool fullscreenDock = floatingDockHost_ && floatingDockHost_->active &&
        floatingDockHost_->promoted && floatingDockHost_->hwnd &&
        IsWindowVisible(floatingDockHost_->hwnd) && statusBar_ &&
        statusBar_->IsFullscreen(floatingDockHost_->monitor);
    // Demoting a fullscreen-summoned Dock also leaves its native Shell menu
    // behind a topmost fullscreen application. The tracker must join the same
    // band, just like a menu opened from the floating collection popup.
    return fullscreenDock || (IsCollectionPopupHostedByFloatingWindow() &&
        floatingPopupHwnd_ &&
        IsWindow(floatingPopupHwnd_) &&
        IsWindowVisible(floatingPopupHwnd_));
}

void DesktopApp::BeginShellPopupMenuLayer()
{
    dockTitleTooltip_.Hide();
    navHotEdgeTooltip_.Hide();
    luaWidgetTooltip_.Hide();
    ResetPageNotify();
    // Flush the frame that opened the native menu before its tracking thread
    // takes pointer capture. The desktop pump remains live for the session.
    FlushPendingCompositionCommit();
    FlushPendingQuickNavigationCompositionCommit();
    ++shellPopupMenuLayerDepth_;
    if (shellPopupMenuLayerDepth_ == 1)
    {
        if (shellHoverTraceActive_)
            FlushShellHoverTrace();
        BeginShellHoverTrace();
    }
    RecordShellHoverTrace(
        ShellHoverTraceEvent::MenuBegin);
    ApplyFloatingDockLayerPolicy();
    ApplyFloatingPopupLayerPolicy();
}

void DesktopApp::EndShellPopupMenuLayer()
{
    RecordShellHoverTrace(
        ShellHoverTraceEvent::MenuEnd);
    if (shellPopupMenuLayerDepth_ > 0)
        --shellPopupMenuLayerDepth_;
    else
        shellPopupMenuLayerDepth_ = 0;
    if (shellPopupMenuLayerDepth_ == 0)
        shellHoverTraceMenuEndTick_ = GetTickCount64();
    ApplyFloatingDockLayerPolicy();
    ApplyFloatingPopupLayerPolicy();
    // A verb may have activated an external dialog or application. Restore
    // Dock keyboard ownership only while the foreground still belongs to us.
    DWORD foregroundProcess = 0;
    if (const HWND foreground = snowdesktop::private_pointer::ForegroundWindow())
        GetWindowThreadProcessId(foreground, &foregroundProcess);
    if (foregroundProcess == GetCurrentProcessId())
        RefocusFloatingDockKeyboardSession();
    if (shellPopupMenuLayerDepth_ == 0)
    {
        ReconcileDesktopHoverState(
            snowdesktop::desktop_hover_rules::
                ShellPopupCloseReconcileMode());
    }
    FlushPendingCompositionCommit();
    FlushPendingQuickNavigationCompositionCommit();
}

/**
 * @brief 判断指定桌面项是否为受保护的系统图标。
 *        通过比较 CLSID 判断是否为此电脑、用户文件、网络、
 *        控制面板或回收站等系统图标。
 * @param item 要检查的桌面项。
 * @return 如果是受保护的系统图标返回 true，否则返回 false。
 */
bool DesktopApp::IsProtectedDesktopIcon(const DesktopItem& item) const
{
    std::wstring clsid = !item.desktopIconClsid.empty()
        ? item.desktopIconClsid
        : ExtractClsidText(item.parsingName);
    return clsid == kDesktopIconClsidThisPC ||
        clsid == kDesktopIconClsidUserFiles ||
        clsid == kDesktopIconClsidNetwork ||
        clsid == kDesktopIconClsidControlPanel ||
        clsid == kDesktopIconClsidRecycleBin;
}

/**
 * @brief 对指定的文件夹路径显示 Shell 右键菜单。
 *        解析路径的 PIDL，绑定到 IShellFolder，通过 CreateViewObject
 *        获取 IContextMenu 接口后弹出系统右键菜单。
 * @param folderPath  目标文件夹的路径。
 * @param screenPoint 菜单弹出的屏幕坐标。
 */
void DesktopApp::ShowShellContextMenuForPath(const std::wstring& folderPath, POINT screenPoint)
{
    snowdesktop::shell_extensions::Request request;
    request.paths = {folderPath}; request.background = true;
    request.context = snowdesktop::shell_extensions::Context::FolderBackground;
    ShowIsolatedShellMenu(std::move(request), screenPoint);
}

void DesktopApp::ShowShellItemContextMenuForPaths(
    const std::vector<std::wstring>& itemPaths, POINT screenPoint,
    std::optional<RendererRenameAnchor> rendererAnchor)
{
    snowdesktop::shell_extensions::Request request;
    request.paths = itemPaths;
    ShowIsolatedShellMenu(std::move(request), screenPoint, {}, false, {}, {}, {}, rendererAnchor);
}
