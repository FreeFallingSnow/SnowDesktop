#include "ui/input/private_pointer.h"
#include "ui/render/app_font.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "ui/input/text_input_window.h"
#include "desktop/desktop_source.h"
#include "layout/logical_slot_picker_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "shell/shell_call_diagnostics.h"

#include "ui/menu/menu_fluent_glyphs.h"
#include "shell/shortcut_application_rules.h"
#include "shell/shortcut_category_target.h"
#include "quick_navigation_helpers.h"
#include "navigation/quick_navigation_rules.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <shlobj.h>
#include <utility>

namespace shellCalls = snowdesktop::shell_call_diagnostics;

// Quick-navigation rename, click handling, shortcuts and context menus.

namespace
{
bool ItemDragExceededThreshold(POINT start, POINT point)
{
    return std::abs(point.x - start.x) >= std::max(1, GetSystemMetrics(SM_CXDRAG)) ||
        std::abs(point.y - start.y) >= std::max(1, GetSystemMetrics(SM_CYDRAG));
}

}

void DesktopApp::BeginQuickNavigationItemRename(
    const std::wstring& name, const std::wstring& filePath, bool isDirectory)
{
    if (renameInputWindow_ || name.empty() ||
        !quickNavigation_->open ||
        !quickNavigation_->hwnd ||
        !IsWindow(quickNavigation_->hwnd) ||
        IsRectEmptyRect(
            quickNavigation_->renameItemRect))
        return;

    const RECT itemRect =
        quickNavigation_->renameItemRect;
    const RECT iconRect =
        GetQuickNavItemIconRect(itemRect);
    const float fontSize = quickNavigation_->itemTextFormat
        ? quickNavigation_->itemTextFormat->GetFontSize() : static_cast<float>(QuickNavScale(13));
    const int textHeight = QuickNavScale(kQuickNavigationTextHeight);
    RECT editRect = QuickNavigationItemTextRect(itemRect, iconRect, QuickNavScale(4),
        std::max(1, QuickNavScale(2)), textHeight);
    InflateRect(&editRect, std::max(1, QuickNavScale(4)), 0);
    if (IsRectEmptyRect(editRect))
        return;

    renameCommitPending_ = false;
    renameController_.
        SetQuickNavigationPresentation(true);
    // The no-redirection DComp host cannot reliably display GDI child
    // controls. Match the search box: use an owned popup positioned over the
    // item's name area so the editor remains visually inside the panel.
    renameInputWindow_ = CreateWindowExW(
            WS_EX_TOOLWINDOW |
            WS_EX_TOPMOST,
        snowdesktop::text_input::WindowClass(), name.c_str(),
        snowdesktop::rename_edit_layout::EditStyle(false, true),
        editRect.left + virtualLeft_,
        editRect.top + virtualTop_,
        editRect.right - editRect.left,
        editRect.bottom - editRect.top,
        quickNavigation_->hwnd, nullptr,
        instance_, nullptr);
    if (!renameInputWindow_)
    {
        renameController_.Reset();
        return;
    }

    if (renameFont_)
        DeleteObject(renameFont_);
    renameFont_ = CreateFontW(
        -std::max(1, static_cast<int>(std::lround(fontSize))),
        0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        snowdesktop::app_fonts::GdiFamily().c_str());
    SendMessageW(
        renameInputWindow_, WM_SETFONT,
        reinterpret_cast<WPARAM>(
            renameFont_
                ? renameFont_
                : GetStockObject(
                    DEFAULT_GUI_FONT)),
        TRUE);
    SendMessageW(
        renameInputWindow_, EM_SETMARGINS,
        EC_LEFTMARGIN | EC_RIGHTMARGIN,
        MAKELPARAM(
            std::max(1, QuickNavScale(4)),
            std::max(1, QuickNavScale(4))));
    SetWindowSubclass(
        renameInputWindow_,
        &DesktopApp::RenameEditSubclassProc,
        1,
        reinterpret_cast<DWORD_PTR>(this));
    snowdesktop::text_input::SetAccessibleName(renameInputWindow_, _LW("app.menu.rename"));
    renameEditLayout_.Begin(renameInputWindow_);
    SetWindowPos(renameInputWindow_, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);

    SendMessageW(
        renameInputWindow_, EM_SETSEL,
        0, RenameInitialSelectionEnd(name, filePath, isDirectory));
    snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
    InvalidateQuickNavigationWindow();
}

void DesktopApp::
BeginQuickNavigationDesktopItemRename(
    size_t itemIndex)
{
    if (itemIndex >= items_.size() ||
        !items_[itemIndex].
            desktopIconClsid.empty())
        return;

    wchar_t path[MAX_PATH]{};
    if (!SHGetPathFromIDListW(
            items_[itemIndex].
                absolutePidl.get(),
            path))
        return;
    const DWORD attributes =
        GetFileAttributesW(path);
    const bool isDirectory =
        attributes !=
            INVALID_FILE_ATTRIBUTES &&
        (attributes &
            FILE_ATTRIBUTE_DIRECTORY) != 0;

    renameController_.BeginDesktopItem(itemIndex);
    BeginQuickNavigationItemRename(
        items_[itemIndex].name,
        path,
        isDirectory);
    if (!renameController_.
            IsQuickNavigationPresentation())
        renameController_.Reset();
}

void DesktopApp::
BeginQuickNavigationFolderEntryRename(
    size_t widgetIndex, size_t entryIndex)
{
    if (widgetIndex >= widgets_.size() ||
        widgets_[widgetIndex].type !=
            DesktopWidgetType::FolderMapping ||
        entryIndex >=
            widgets_[widgetIndex].
                folderEntries.size())
        return;

    const FolderEntry& entry =
        widgets_[widgetIndex].
            folderEntries[entryIndex];
    renameController_.BeginFolderEntry(
        widgetIndex, entryIndex);
    BeginQuickNavigationItemRename(
        entry.DisplayName(), entry.fullPath, entry.isDirectory);
    if (!renameController_.
            IsQuickNavigationPresentation())
    {
        renameController_.Reset();
    }
}

/**
 * @brief 切换快捷导航面板的打开/关闭状态
 */
void DesktopApp::ToggleQuickNavigation()
{
    if (quickNavigation_->open)
        CloseQuickNavigation();
    else
        OpenQuickNavigation(
            QuickNavigationInvocationSource::Hotkey);
}

bool DesktopApp::ActivateQuickNavigationTab(size_t tab)
{
    const auto indices = GetQuickNavigationCollectionIndices();
    if (tab >= 2 && tab - 2 >= indices.size())
        return false;
    CancelQuickNavigationTabHover();
    quickNavigation_->activeWidgetIndex = tab == 0 ? static_cast<size_t>(-1) :
        tab == 1 ? static_cast<size_t>(-2) : indices[tab - 2];
    UpdateQuickNavTabWidths();
    quickNavigation_->scrollOffset = 0;
    quickNavigation_->initialJumpOpen = false;
    ResetQuickNavigationKeyboardTarget();
    InvalidateQuickNavigationWindow();
    return true;
}

std::optional<snowdesktop::quick_navigation::ItemTarget>
DesktopApp::GetQuickNavigationItemAtPoint(POINT point) const
{
    using ItemTarget = snowdesktop::quick_navigation::ItemTarget;
    using Kind = ItemTarget::Kind;
    const auto& navigation = *quickNavigation_;
    if (!navigation.open || navigation.initialJumpOpen || navigation.menu != QuickNavigationMenu::None)
        return std::nullopt;

    const RECT content = GetQuickNavigationContentRect(navigation.rect);
    if (!PtInRect(&content, point))
        return std::nullopt;

    const auto appTarget = [&](const QuickNavigationAppEntry& entry, std::optional<size_t> favorite = {}) {
        QuickNavigationEntry preview;
        preview.kind = QuickNavigationEntry::Kind::ApplicationFavorite;
        preview.itemIndex = static_cast<size_t>(&entry - navigation.appEntries.data());
        preview.name = entry.name;
        preview.path = entry.parsingName;
        return ItemTarget{Kind::Application, entry.name, entry.parsingName, favorite,
            Pidl(entry.absolutePidl.get() ? ILCloneFull(entry.absolutePidl.get()) : nullptr),
            std::move(preview)};
    };
    const auto fileTarget = [](const QuickNavigationEverythingEntry& entry) {
        QuickNavigationEntry preview;
        preview.kind = QuickNavigationEntry::Kind::PathFavorite;
        preview.name = entry.name;
        preview.path = entry.path;
        preview.isDirectory = entry.isDirectory;
        return ItemTarget{Kind::ShellItem, entry.path, entry.path, {}, {}, std::move(preview)};
    };
    const auto itemTarget = [&](const QuickNavigationEntry& entry) {
        if (entry.kind == QuickNavigationEntry::Kind::ApplicationFavorite)
        {
            if (const auto* app = FindQuickNavigationAppEntryByParsingName(entry.path))
                return appTarget(*app, entry.favoriteIndex);
        }
        if (entry.kind == QuickNavigationEntry::Kind::DesktopItem && entry.itemIndex < items_.size())
        {
            const auto& item = items_[entry.itemIndex];
            return ItemTarget{Kind::ShellItem, item.layoutKey, entry.path, entry.favoriteIndex,
                Pidl(item.absolutePidl.get() ? ILCloneFull(item.absolutePidl.get()) : nullptr), entry};
        }
        return ItemTarget{Kind::ShellItem, entry.path, entry.path, entry.favoriteIndex, {}, entry};
    };

    if (UseQuickNavigationList())
    {
        using RowKind = QuickNavigationListRow::Kind;
        LONG top = content.top - navigation.scrollOffset;
        for (const auto& row : BuildQuickNavigationListRows())
        {
            const LONG bottom = top + QuickNavigationListRowHeight(row);
            const RECT bounds = QuickNavigationResultRowRect(
                MakeRect(content.left, top, content.right, bottom), QuickNavScale(2));
            top = bottom;
            if (!row.enabled || !PtInRect(&bounds, point))
                continue;

            if (row.kind == RowKind::Item)
            {
                const auto model = BuildQuickNavigationContentModel();
                if (row.index < model.entries.size())
                    return itemTarget(model.entries[row.index]);
                return std::nullopt;
            }
            if (row.kind == RowKind::App)
            {
                if (row.index >= navigation.appResultIndices.size())
                    return std::nullopt;
                const size_t appIndex = navigation.appResultIndices[row.index];
                if (appIndex < navigation.appEntries.size())
                    return appTarget(navigation.appEntries[appIndex]);
                return std::nullopt;
            }
            if (row.kind == RowKind::Everything && row.index < navigation.everythingResults.size())
                return fileTarget(navigation.everythingResults[row.index]);

            const auto identity = std::to_wstring(static_cast<int>(row.kind)) + L"\n" +
                row.title + L"\n" + row.detail + L"\n" + row.value;
            return ItemTarget{Kind::Action, identity, {}};
        }
        return std::nullopt;
    }

    const QuickNavigationAppEntry* appEntry = nullptr;
    if (TryGetQuickNavigationAppEntryAtPoint(point, appEntry) && appEntry)
        return appTarget(*appEntry);

    QuickNavigationEverythingEntry everything;
    if (TryGetQuickNavigationEverythingEntryAtPoint(point, everything))
        return fileTarget(everything);

    const auto model = BuildQuickNavigationContentModel();
    const auto rects = GetQuickNavigationItemRects(navigation.rect, model);
    for (size_t i = 0; i < model.entries.size(); ++i)
    {
        if (PtInRect(&rects[i], point))
            return itemTarget(model.entries[i]);
    }
    return std::nullopt;
}

std::optional<size_t> DesktopApp::GetQuickNavigationFavoriteDropTarget(
    const RECT& overlay, const QuickNavigationContentModel& model,
    const std::vector<RECT>& rects, POINT point) const
{
    const RECT content = GetQuickNavigationContentRect(overlay);
    const auto section = std::ranges::find_if(model.sections,
        &QuickNavigationSection::favoriteSection);
    if (section == model.sections.end() || !PtInRect(&content, point))
        return std::nullopt;

    const int gap = std::max(0, GetQuickNavigationGap(overlay));
    const size_t end = section->firstEntryIndex + section->entryCount;
    for (size_t i = section->firstEntryIndex; i < end; ++i)
    {
        RECT target = rects[i];
        target.left -= gap / 2;
        target.right = i + 1 == end ? content.right : target.right + gap - gap / 2;
        if (PtInRect(&target, point))
            return i;
    }
    return std::nullopt;
}

bool DesktopApp::BeginQuickNavigationItemPress(POINT point)
{
    auto item = GetQuickNavigationItemAtPoint(point);
    if (!item)
        return false;

    auto& navigation = *quickNavigation_;
    std::optional<QuickNavigationFavorite> favorite;
    if (item->favoriteIndex)
        favorite = navigationSettings_.favorites[*item->favoriteIndex];
    navigation.itemPress.emplace(std::move(*item), std::move(favorite), point);
    navigation.lastMousePoint = point;
    snowdesktop::private_pointer::SetPointerCapture(navigation.hwnd);
    return true;
}

bool DesktopApp::UpdateQuickNavigationItemPress(POINT point, bool primaryHeld)
{
    auto& navigation = *quickNavigation_;
    if (!navigation.itemPress)
        return false;

    auto& press = *navigation.itemPress;
    const bool wasDragging = press.dragging;
    press.dragging = wasDragging || ItemDragExceededThreshold(press.start, point);
    if (!press.dragging)
        return true;

    const bool outsidePanel = !PtInRect(&navigation.rect, point);
    const bool canExport = (press.item.shellId.get() || !press.item.path.empty()) &&
        !IsLuaLogicalSlotPickerOpen() && !snowdesktop::private_pointer::Active();
    if (!wasDragging && !outsidePanel && canExport)
        ShowOperationHint(OperationHint::QuickNavigationDrag, _LW("app.nav.drag_out_hint"),
            {point.x + virtualLeft_, point.y + virtualTop_});
    if (outsidePanel && primaryHeld && !press.exportAttempted && canExport)
    {
        const int primaryButton = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
        if (GetAsyncKeyState(primaryButton) & 0x8000)
        {
            press.exportAttempted = true;
            const bool application = press.item.kind ==
                snowdesktop::quick_navigation::ItemTarget::Kind::Application;
            const auto path = application
                ? snowdesktop::logical_slot_picker_rules::NormalizeApplicationLaunchTarget(press.item.path)
                : press.item.path;
            Pidl shellId = std::move(press.item.shellId);
            const int iconSize = QuickNavScale(navigationSettings_.layout.iconSize);
            const auto data = CreateShellItemDragData(path, shellId.get(), iconSize);
            if (data && navigation.itemPress && navigation.open &&
                (GetAsyncKeyState(primaryButton) & 0x8000))
            {
                const DWORD allowed = application ? DROPEFFECT_LINK : (DROPEFFECT_COPY | DROPEFFECT_LINK);
                RunQuickNavigationExternalDrag(data.Get(), allowed);
                return true;
            }
        }
    }

    const auto target = HitTestQuickNavigationPointerTarget(point);
    const bool targetChanged = navigation.pointerTarget != target;
    navigation.pointerTarget = target;
    if (!navigation.itemPress)
        return true;
    auto& activePress = *navigation.itemPress;
    const RECT content = GetQuickNavigationContentRect(navigation.rect);
    const RECT& previewArea = activePress.favorite ? content : navigation.rect;
    const bool previewVisible = !activePress.item.preview.name.empty() && PtInRect(&previewArea, point);
    const bool clearPreview = activePress.previewVisible && !previewVisible;
    activePress.previewVisible = previewVisible;
    if (!wasDragging || targetChanged || previewVisible || clearPreview)
        InvalidateQuickNavigationWindow(true);
    return true;
}

void DesktopApp::RunQuickNavigationExternalDrag(IDataObject* data, DWORD allowed)
{
    auto& navigation = *quickNavigation_;
    const HWND panel = navigation.hwnd;
    navigation.itemPress.reset();
    navigation.externalItemDragActive = true;
    if (navigation.searchEdit)
        ShowWindow(navigation.searchEdit, SW_HIDE);
    navigation.backdropCompositor.HidePopupWindowPair(panel);

    POINT cursor{};
    (void)GetCursorPos(&cursor);
    ShowOperationHint(OperationHint::QuickNavigationDrag, _LW("app.nav.external_drag_cancel"), cursor);

    DWORD effect = DROPEFFECT_NONE;
    const HRESULT result = SHDoDragDrop(hwnd_, data, nullptr, allowed, &effect);
    ClearOperationHint(OperationHint::QuickNavigationDrag);
    if (result == DRAGDROP_S_DROP && (effect & allowed) && navigation.hwnd == panel)
        CloseQuickNavigation(false);
    navigation.externalItemDragActive = false;
    if (!navigation.open || navigation.hwnd != panel)
        return;

    navigation.lastMousePoint = {LONG_MIN, LONG_MIN};
    PositionQuickNavigationWindow();
    if (navigation.searchEdit)
    {
        ShowWindow(navigation.searchEdit, SW_SHOWNOACTIVATE);
        (void)FocusKeyboardWindow(
            navigation.searchEdit, true, L"Quick navigation search edit", true);
    }
    InvalidateQuickNavigationWindow(true);
}

bool DesktopApp::EndQuickNavigationItemPress(POINT point)
{
    auto& navigation = *quickNavigation_;
    auto press = std::exchange(navigation.itemPress, std::nullopt);
    if (!press)
        return false;
    ClearOperationHint(OperationHint::QuickNavigationDrag);

    if (snowdesktop::private_pointer::Capture() == navigation.hwnd)
        snowdesktop::private_pointer::ReleasePointerCapture();
    navigation.lastMousePoint = point;
    InvalidateQuickNavigationWindow();

    if (press->dragging || ItemDragExceededThreshold(press->start, point))
    {
        if (!press->favorite || !navigation.open || navigation.initialJumpOpen ||
            navigation.menu != QuickNavigationMenu::None)
            return true;
        const size_t source = *press->item.favoriteIndex;
        const auto& favorites = navigationSettings_.favorites;
        if (source >= favorites.size() || favorites[source] != *press->favorite)
            return true;
        const auto model = BuildQuickNavigationContentModel();
        const auto rects = GetQuickNavigationItemRects(navigation.rect, model);
        const auto target = GetQuickNavigationFavoriteDropTarget(navigation.rect, model, rects, point);
        if (!target)
            return true;
        const size_t destination = *model.entries[*target].favoriteIndex;
        if (source != destination && !ReorderQuickNavigationFavorite(source, destination))
            MessageBeep(MB_ICONWARNING);
    }
    else
    {
        const auto item = GetQuickNavigationItemAtPoint(point);
        if (item && item->Matches(press->item))
            HandleQuickNavigationClick(point);
    }
    return true;
}

bool DesktopApp::CancelQuickNavigationItemPress()
{
    auto& navigation = *quickNavigation_;
    if (!navigation.itemPress)
        return false;
    ClearOperationHint(OperationHint::QuickNavigationDrag);
    navigation.itemPress.reset();
    if (snowdesktop::private_pointer::Capture() == navigation.hwnd)
        snowdesktop::private_pointer::ReleasePointerCapture();
    InvalidateQuickNavigationWindow(true);
    return true;
}

/**
 * @brief 处理快捷导航面板内的点击事件
 * @param point 点击坐标（客户端坐标）
 * @return 是否已处理
 */
bool DesktopApp::HandleQuickNavigationClick(POINT point)
{
    if (!quickNavigation_->open)
        return false;
    CancelQuickNavigationTabHover();
    ResetQuickNavigationKeyboardTarget();

    RECT overlay = quickNavigation_->rect;
    if (!PtInRect(&overlay, point))
    {
        if (DockContainer* dock =
                GetDockContainerAtPoint(point);
            dock && dock->IsSearchPoint(point))
        {
            PersistentDockHost* requestedDockHost =
                FindPersistentDockHost(dock);
            RECT screenPanel = quickNavigation_->rect;
            OffsetRect(&screenPanel, virtualLeft_, virtualTop_);
            const POINT screenPoint{point.x + virtualLeft_, point.y + virtualTop_};
            const bool sameScreen = MonitorFromRect(&screenPanel, MONITOR_DEFAULTTONEAREST) ==
                MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
            if (snowdesktop::quick_navigation_rules::ResolveDockSearchPressAction(true, sameScreen, requestedDockHost != nullptr) ==
                snowdesktop::quick_navigation_rules::DockSearchPressAction::Relocate)
            {
                OpenQuickNavigation(
                    QuickNavigationInvocationSource::DockSearch);
                return true;
            }
            CloseQuickNavigation();
            return true; // Consume the toggle so Dock routing cannot reopen it.
        }
        CloseQuickNavigation();
        // Outside dismissal is a notification, not ownership of the press.
        // The same click must still be routed to the Dock/desktop target.
        return false;
    }

    if (DismissQuickNavigationMenuAtPoint(point)) return true;
    if (HandleQuickNavigationToolbarClick(point)) return true;
    if (UseQuickNavigationList() || quickNavigation_->menu != QuickNavigationMenu::None)
        return HandleQuickNavigationListClick(point);
    std::vector<size_t> collectionIndices = GetQuickNavigationCollectionIndices();
    const bool searching = !GetQuickNavigationEffectiveSearchText().empty();
    if (!searching)
    {
        if (TrySetQuickNavigationViewModeAtPoint(
                point))
            return true;

        if (const auto tab = GetQuickNavigationTabAtPoint(point))
            return ActivateQuickNavigationTab(*tab);
    }

    RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return true;

    if (HandleQuickNavigationInitialJumpClick(
            point))
        return true;

    if (!searching)
    {
        const QuickNavigationContentModel model =
            BuildQuickNavigationContentModel();
        for (size_t sectionIndex = 0;
            sectionIndex < model.sections.size();
            ++sectionIndex)
        {
            const RECT add = GetQuickNavigationSectionAddRect(
                overlay, sectionIndex, model);
            if (!PtInRect(&add, point))
                continue;
            ShowQuickNavigationFavoriteAddMenu({
                point.x + virtualLeft_,
                point.y + virtualTop_});
            return true;
        }
    }

    if (!searching &&
        GetQuickNavigationViewMode() ==
            QuickNavigationDesktopViewMode::Initial)
    {
        const QuickNavigationContentModel model =
            BuildQuickNavigationContentModel();
        for (size_t sectionIndex = 0;
            sectionIndex < model.sections.size();
            ++sectionIndex)
        {
            const RECT header =
                GetQuickNavigationSectionHeaderRect(
                    overlay, sectionIndex,
                    model);
            if (!PtInRect(&header, point))
                continue;
            const std::wstring& label =
                model.sections[sectionIndex].label;
            if (label.size() == 1)
            {
                quickNavigation_->initialJumpSelection =
                    snowdesktop::
                        quick_navigation_rules::
                            InitialJumpBucketIndex(
                                label.front());
                quickNavigation_->initialJumpOpen =
                    true;
                ResetQuickNavigationKeyboardTarget();
                InvalidateQuickNavigationWindow();
            }
            return true;
        }
    }

    if (!quickNavigation_->everythingSearchAvailable && searching)
    {
        std::vector<QuickNavigationEntry> entries = GetQuickNavigationEntries();
        bool onNotice = false;
        if (entries.empty() && quickNavigation_->appResultIndices.empty() &&
            quickNavigation_->everythingResults.empty())
        {
            onNotice = true;
        }
        else
        {
            const int columns = GetQuickNavigationColumnCount(overlay);
            const int desktopRows = entries.empty() ? 0 :
                (static_cast<int>(entries.size()) + columns - 1) / columns;
            const int headerH = QuickNavScale(28);
            const int gap = QuickNavScale(8);
            const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
            const size_t visibleAppCount = GetQuickNavigationVisibleAppResultCount();
            const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
                QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
            const int appSectionHeight = quickNavigation_->appResultIndices.empty()
                ? 0
                : headerH + gap + static_cast<int>(visibleAppCount) * rowH +
                    (HasQuickNavigationAppExpandButton() ? rowH : 0) + gap;
            const int listHeaderTop = content.top +
                QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap)
                + appSectionHeight - quickNavigation_->scrollOffset;
            RECT noticeHeader = MakeRect(
                content.left + QuickNavScale(8),
                listHeaderTop,
                content.right - QuickNavScale(12),
                listHeaderTop + headerH);
            onNotice = PtInRect(&noticeHeader, point);
        }
        if (onNotice)
        {
            if (!quickNavigation_->appsIndexed)
            {
                StartQuickNavigationAppIndexing();
                InvalidateQuickNavigationWindow();
                return true;
            }

            const QuickNavigationAppEntry* everythingApp =
                FindQuickNavigationEverythingAppEntry();
            if (everythingApp)
            {
                CloseQuickNavigationThenLaunchApp(
                    *everythingApp);
            }
            else
            {
                CloseQuickNavigationThen(
                    []() {
                        ShellExecuteW(nullptr, L"open",
                            L"https://www.voidtools.com/zh-cn/downloads/",
                            nullptr, nullptr, SW_SHOWNORMAL);
                    });
            }
            return true;
        }
    }

    if (TryExpandQuickNavigationAppsAtPoint(point))
        return true;

    if (TryLoadMoreQuickNavigationEverythingResultsAtPoint(point))
        return true;

    const QuickNavigationAppEntry* appEntry = nullptr;
    if (TryGetQuickNavigationAppEntryAtPoint(point, appEntry) &&
        appEntry && appEntry->absolutePidl.get())
    {
        if (IsLuaLogicalSlotPickerOpen())
        {
            const auto candidate =
                BuildLuaLogicalSlotPickerCandidate(*appEntry);
            if (candidate)
                CommitLuaLogicalSlotPickerCandidate(*candidate);
            else
                MessageBeep(MB_ICONWARNING);
            return true;
        }
        CloseQuickNavigationThenLaunchApp(*appEntry);
        return true;
    }

    QuickNavigationEverythingEntry everythingEntry;
    if (TryGetQuickNavigationEverythingEntryAtPoint(point, everythingEntry) &&
        !everythingEntry.path.empty())
    {
        if (IsLuaLogicalSlotPickerOpen())
        {
            const auto candidate =
                BuildLuaLogicalSlotPickerCandidate(everythingEntry);
            if (candidate)
                CommitLuaLogicalSlotPickerCandidate(*candidate);
            else
                MessageBeep(MB_ICONWARNING);
            return true;
        }
        const std::wstring launchPath =
            everythingEntry.path;
        CloseQuickNavigationThenLaunch(
            [this, launchPath]() {
                LaunchPathWithShortcutPolicy(
                    nullptr, launchPath);
            });
        return true;
    }

    std::vector<QuickNavigationEntry> entries = GetQuickNavigationEntries();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        RECT itemRect = GetQuickNavigationItemRect(overlay, i);
        RECT clipped = itemRect;
        clipped.top = std::max(clipped.top, content.top);
        clipped.bottom = std::min(clipped.bottom, content.bottom);
        if (clipped.bottom <= clipped.top || !PtInRect(&clipped, point)) continue;

        const QuickNavigationEntry entry = std::move(entries[i]);
        if (IsLuaLogicalSlotPickerOpen())
        {
            const auto candidate =
                BuildLuaLogicalSlotPickerCandidate(entry);
            if (candidate)
                CommitLuaLogicalSlotPickerCandidate(*candidate);
            else
                MessageBeep(MB_ICONWARNING);
            return true;
        }
        if (entry.kind == QuickNavigationEntry::Kind::DesktopItem &&
            entry.itemIndex != static_cast<size_t>(-1) && entry.itemIndex < items_.size())
        {
            const auto key = items_[entry.itemIndex].layoutKey;
            CloseQuickNavigationThenLaunch(
                [this, key]() {
                    const auto currentIndex = FindItemIndexByKey(key);
                    if (currentIndex < items_.size())
                        LaunchDesktopItem(currentIndex, true);
                });
        }
        else if (entry.kind == QuickNavigationEntry::Kind::FolderEntry && !entry.path.empty())
        {
            const std::wstring launchPath = entry.path;
            CloseQuickNavigationThenLaunch(
                [this, launchPath]() {
                    LaunchPathWithShortcutPolicy(
                        nullptr, launchPath);
                });
        }
        else if (entry.kind == QuickNavigationEntry::Kind::PathFavorite &&
            !entry.path.empty())
        {
            const std::wstring launchPath = entry.path;
            CloseQuickNavigationThenLaunch(
                [this, launchPath]() {
                    LaunchPathWithShortcutPolicy(
                        nullptr, launchPath);
                });
        }
        else if (entry.kind ==
            QuickNavigationEntry::Kind::ApplicationFavorite)
        {
            const auto* favoriteAppEntry =
                FindQuickNavigationAppEntryByParsingName(entry.path);
            if (favoriteAppEntry)
                CloseQuickNavigationThenLaunchApp(*favoriteAppEntry);
        }
        return true;
    }

    return true;
}

bool DesktopApp::HandleQuickNavigationRightClick(POINT point, POINT screenPoint)
{
    if (!quickNavigation_->open)
        return false;
    if (IsLuaLogicalSlotPickerOpen())
        return true;
    if (DismissQuickNavigationMenuAtPoint(point)) return true;
    if (quickNavigation_->menu != QuickNavigationMenu::None) return true;
    if (UseQuickNavigationList()) return HandleQuickNavigationListClick(point, true, screenPoint);

    const QuickNavigationAppEntry* appEntry = nullptr;
    if (TryGetQuickNavigationAppEntryAtPoint(point, appEntry) && appEntry)
    {
        ShowQuickNavigationAppContextMenu(*appEntry, screenPoint);
        return true;
    }

    QuickNavigationEverythingEntry entry;
    if (TryGetQuickNavigationEverythingEntryAtPoint(point, entry))
    {
        ShowQuickNavigationEverythingContextMenu(entry, screenPoint);
        return true;
    }

    const RECT overlay = quickNavigation_->rect;
    const RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return false;

    std::vector<QuickNavigationEntry> entries =
        GetQuickNavigationEntries();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        RECT itemRect =
            GetQuickNavigationItemRect(overlay, i);
        RECT clipped = itemRect;
        clipped.top =
            std::max(clipped.top, content.top);
        clipped.bottom =
            std::min(clipped.bottom, content.bottom);
        if (clipped.bottom <= clipped.top ||
            !PtInRect(&clipped, point))
            continue;

        const QuickNavigationEntry selectedEntry =
            std::move(entries[i]);
        quickNavigation_->renameItemRect =
            itemRect;

        if (selectedEntry.kind ==
                QuickNavigationEntry::Kind::DesktopItem &&
            selectedEntry.itemIndex < items_.size())
        {
            SelectOnly(static_cast<int>(
                selectedEntry.itemIndex));
            InvalidateRect(hwnd_, nullptr, FALSE);
            ShowItemContextMenu(
                    screenPoint,
                    static_cast<int>(
                        selectedEntry.itemIndex),
                    false, true);
            return true;
        }

        if (selectedEntry.kind ==
                QuickNavigationEntry::Kind::FolderEntry &&
            selectedEntry.widgetIndex < widgets_.size() &&
            selectedEntry.folderEntryIndex <
                widgets_[selectedEntry.widgetIndex].
                    folderEntries.size())
        {
            ClearSelection();
            widgets_[selectedEntry.widgetIndex].
                folderEntries[
                    selectedEntry.folderEntryIndex].
                selected = true;
            InvalidateRect(hwnd_, nullptr, FALSE);
            ShowFolderEntryContextMenu(
                screenPoint,
                selectedEntry.widgetIndex,
                selectedEntry.folderEntryIndex,
                true);
            return true;
        }

        if (selectedEntry.kind ==
            QuickNavigationEntry::Kind::PathFavorite)
        {
            QuickNavigationEverythingEntry favoriteEntry;
            favoriteEntry.name = selectedEntry.name;
            favoriteEntry.path = selectedEntry.path;
            favoriteEntry.isDirectory = selectedEntry.isDirectory;
            favoriteEntry.systemIconIndex =
                GetQuickNavigationEverythingIconIndex(
                    favoriteEntry.path,
                    favoriteEntry.isDirectory);
            ShowQuickNavigationEverythingContextMenu(
                favoriteEntry, screenPoint);
            return true;
        }

        if (selectedEntry.kind ==
            QuickNavigationEntry::Kind::ApplicationFavorite)
        {
            const auto* favoriteAppEntry =
                FindQuickNavigationAppEntryByParsingName(
                    selectedEntry.path);
            if (favoriteAppEntry)
                ShowQuickNavigationAppContextMenu(
                    *favoriteAppEntry, screenPoint);
            return true;
        }
        return true;
    }

    return false;
}

bool DesktopApp::CopyTextToClipboard(const std::wstring& text)
{
    const HWND owner = quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd
        : hwnd_;
    return WriteClipboardText(owner, text);
}

std::wstring DesktopApp::SanitizeShortcutFileStem(const std::wstring& name)
{
    std::wstring stem = name;
    for (auto& ch : stem)
    {
        if (ch < 32 || wcschr(L"<>:\"/\\|?*", ch))
            ch = L'_';
    }
    while (!stem.empty() && (stem.back() == L'.' || stem.back() == L' '))
        stem.pop_back();
    while (!stem.empty() && stem.front() == L' ')
        stem.erase(stem.begin());
    if (stem.empty())
        stem = _LW("widget.shortcut");
    if (stem.size() > 80)
        stem.resize(80);
    return stem;
}

bool DesktopApp::IsApplicationsShellLinkTarget(
    IShellLinkW* shellLink,
    const std::wstring& shortcutPath)
{
    if (!shellLink)
        return false;

    namespace shortcutRules =
        snowdesktop::shortcut_application_rules;

    auto readProperty = [](
        IPropertyStore* propertyStore,
        REFPROPERTYKEY propertyKey) -> std::wstring
    {
        if (!propertyStore)
            return {};
        PROPVARIANT value{};
        PropVariantInit(&value);
        std::wstring result;
        if (SUCCEEDED(shellCalls::Call(IsEqualPropertyKey(propertyKey, PKEY_AppUserModel_ID)
                                           ? L"Classify.PropertyStore.AppUserModelId"
                                           : L"Classify.PropertyStore.TargetParsingPath",
                                       [&] {
                                           return propertyStore->GetValue(propertyKey, &value);
                                       })) &&
            value.vt == VT_LPWSTR && value.pwszVal)
            result = value.pwszVal;
        PropVariantClear(&value);
        return result;
    };

    std::wstring appUserModelId;
    std::wstring targetParsingPath;
    ComPtr<IPropertyStore> propertyStore;
    if (SUCCEEDED(shellCalls::Call(L"Classify.QueryPropertyStore",
                                   [&] {
                                       return shellLink->QueryInterface(
                                           IID_PPV_ARGS(&propertyStore));
                                   })) &&
        propertyStore)
    {
        appUserModelId = readProperty(
            propertyStore.Get(), PKEY_AppUserModel_ID);
        targetParsingPath = readProperty(
            propertyStore.Get(), PKEY_Link_TargetParsingPath);
    }

    if (!shortcutPath.empty() &&
        (appUserModelId.empty() || targetParsingPath.empty()))
    {
        ComPtr<IShellItem2> shortcutItem;
        if (SUCCEEDED(shellCalls::Call(L"Classify.SHCreateItemFromParsingName",
                                       [&] {
                                           return SHCreateItemFromParsingName(
                                               shortcutPath.c_str(), nullptr,
                                               IID_PPV_ARGS(&shortcutItem));
                                       })) &&
            shortcutItem)
        {
            PWSTR value = nullptr;
            if (appUserModelId.empty() &&
                SUCCEEDED(shellCalls::Call(L"Classify.ShellItem.GetString.AppUserModelId",
                                           [&] {
                                               return shortcutItem->GetString(PKEY_AppUserModel_ID,
                                                                              &value);
                                           })) &&
                value)
                appUserModelId = value;
            if (value)
            {
                CoTaskMemFree(value);
                value = nullptr;
            }
            if (targetParsingPath.empty() &&
                SUCCEEDED(shellCalls::Call(L"Classify.ShellItem.GetString.TargetParsingPath",
                                           [&] {
                                               return shortcutItem->GetString(
                                                   PKEY_Link_TargetParsingPath, &value);
                                           })) &&
                value)
                targetParsingPath = value;
            if (value)
                CoTaskMemFree(value);
        }
    }

    wchar_t resolvedPath[32768]{};
    shellCalls::Call(L"Classify.GetPath", [&] {
        return shellLink->GetPath(resolvedPath, static_cast<int>(std::size(resolvedPath)), nullptr,
                                  0);
    });
    wchar_t arguments[32768]{};
    shellCalls::Call(L"Classify.GetArguments", [&] {
        return shellLink->GetArguments(arguments, static_cast<int>(std::size(arguments)));
    });

    PIDLIST_ABSOLUTE rawPidl = nullptr;
    Pidl targetPidl;
    bool applicationsPidlTarget = false;
    if (SUCCEEDED(shellCalls::Call(L"Classify.GetIDList",
                                   [&] {
                                       return shellLink->GetIDList(&rawPidl);
                                   })) &&
        rawPidl)
    {
        targetPidl.reset(rawPidl);
        const SIGDN names[] = {
            SIGDN_DESKTOPABSOLUTEPARSING,
            SIGDN_PARENTRELATIVEPARSING,
            SIGDN_NORMALDISPLAY,
        };
        for (SIGDN nameKind : names)
        {
            PWSTR parsingName = nullptr;
            if (SUCCEEDED(shellCalls::Call(L"Classify.SHGetNameFromIDList",
                                           [&] {
                                               return SHGetNameFromIDList(targetPidl.get(),
                                                                          nameKind, &parsingName);
                                           })) &&
                parsingName)
            {
                applicationsPidlTarget =
                    shortcutRules::LooksLikeApplicationsParsingName(
                        parsingName);
            }
            if (parsingName)
                CoTaskMemFree(parsingName);
            if (applicationsPidlTarget)
                break;
        }

        if (!applicationsPidlTarget)
        {
            SHFILEINFOW info{};
            if (shellCalls::Call(L"Classify.SHGetFileInfo.TypeName",
                                 [&] {
                                     return SHGetFileInfoW(
                                         reinterpret_cast<LPCWSTR>(targetPidl.get()), 0, &info,
                                         sizeof(info), SHGFI_PIDL | SHGFI_TYPENAME);
                                 }) &&
                info.szTypeName[0])
            {
                const std::wstring typeName =
                    ToUpperInvariant(info.szTypeName);
                applicationsPidlTarget =
                    typeName == L"APPLICATION" ||
                    typeName == L"APPLICATIONS" ||
                    typeName == ToUpperInvariant(
                        _LW("app.nav.app_label")) ||
                    typeName == ToUpperInvariant(
                        _LW("app.interact.app_title"));
            }
        }
    }

    return shortcutRules::IsApplicationsShellLinkTarget(
        resolvedPath, arguments, appUserModelId,
        targetParsingPath, applicationsPidlTarget) ||
        (!resolvedPath[0] && snowdesktop::category_collection_rules::
            HasApplicationsShellLinkPidlTarget(shellLink));
}

bool DesktopApp::CreateDesktopShortcutForShellLink(const std::wstring& displayName,
    PIDLIST_ABSOLUTE targetPidl, const std::wstring& targetPath, const std::wstring& workingDirectory)
{
    if (!targetPidl && targetPath.empty())
        return false;

    wchar_t desktopPath[MAX_PATH]{};
    if (!snowdesktop::desktop_source::CopyDirectory(desktopPath))
        return false;

    std::wstring stem = SanitizeShortcutFileStem(displayName);
    if (stem.empty() && !targetPath.empty())
    {
        stem = SanitizeShortcutFileStem(
            std::filesystem::path(targetPath).stem().wstring());
    }

    std::wstring shortcutPath;
    for (int i = 1; i < 1000; ++i)
    {
        std::wstring fileName = i == 1
            ? stem + L".lnk"
            : stem + L" (" + std::to_wstring(i) + L").lnk";
        const auto candidate = std::filesystem::path(desktopPath) / fileName;
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            shortcutPath = candidate.wstring();
            break;
        }
    }
    if (shortcutPath.empty())
    {
        shortcutPath = (std::filesystem::path(desktopPath) /
            (stem + L" (1000).lnk")).wstring();
    }

    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
        IID_IShellLinkW, reinterpret_cast<void**>(shellLink.GetAddressOf()))) || !shellLink)
        return false;

    HRESULT setTargetHr = targetPidl
        ? shellLink->SetIDList(targetPidl)
        : shellLink->SetPath(targetPath.c_str());
    if (FAILED(setTargetHr))
        return false;

    if (!workingDirectory.empty() &&
        FAILED(shellLink->SetWorkingDirectory(workingDirectory.c_str())))
        return false;

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) ||
        FAILED(persistFile->Save(shortcutPath.c_str(), TRUE)))
        return false;

    ReloadItems();
    return true;
}

bool DesktopApp::CreateDesktopShortcutForApp(const QuickNavigationAppEntry& entry)
{
    if (!entry.absolutePidl.get())
        return false;
    return CreateDesktopShortcutForShellLink(entry.name, entry.absolutePidl.get(), L"", L"");
}

bool DesktopApp::CreateDesktopShortcutForPath(
    const std::wstring& path, bool isDirectory, const std::wstring& displayName)
{
    if (path.empty())
        return false;

    std::wstring workingDirectory;
    if (isDirectory)
    {
        workingDirectory = path;
    }
    else
    {
        workingDirectory = std::filesystem::path(path).parent_path().wstring();
    }

    std::wstring stem = displayName;
    if (stem.empty())
    {
        stem = std::filesystem::path(path).stem().wstring();
    }
    return CreateDesktopShortcutForShellLink(stem, nullptr, path, workingDirectory);
}

void DesktopApp::CloseQuickNavigationThenRunAsAdministrator(const std::wstring& path)
{
    if (!IsAdministratorRunnablePath(path))
        return;

    CloseQuickNavigationThenLaunch([this, path]() {
        snowdesktop::ShellLaunchWorker::ExecuteRunAsAdministrator(ShellLaunchOwnerHwnd(), path, nullptr);
    });
}

void DesktopApp::ShowQuickNavigationAppContextMenu(
    const QuickNavigationAppEntry& entry, POINT screenPoint)
{
    if (!entry.absolutePidl.get())
        return;
    PrepareMenuIconsForPoint(screenPoint);

    enum : UINT
    {
        kAppOpen = 1,
        kAppCreateShortcut = 2,
        kAppReveal = 3,
        kAppRunAsAdministrator = 4,
    };

    const bool administratorLaunch =
        snowdesktop::ShellLaunchWorker::
            PathRequestsAdministrator(entry.parsingName);

    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;

    AppendMenuW(menu,
        administratorLaunch ? MF_STRING | MF_GRAYED : MF_STRING,
        kAppOpen, _LW("app.nav.open"));
    if (administratorLaunch)
    {
        AppendMenuW(menu, MF_STRING, kAppRunAsAdministrator,
            _LW("app.menu.run_as_administrator"));
    }
    AppendMenuW(menu,
        snowdesktop::item_location::CanReveal(entry.parsingName)
            ? MF_STRING
            : MF_STRING | MF_GRAYED,
        kAppReveal, _LW("app.menu.open_file_location"));
    AppendMenuW(menu, MF_STRING, kAppCreateShortcut, _LW("app.nav.send_to_desktop"));
    const auto favorite =
        CreateQuickNavigationFavoriteFromApp(entry);
    AppendQuickNavigationFavoriteMenuItem(menu, favorite);

    SetMenuItemIcon(menu, kAppOpen, L"");
    SetMenuItemIcon(menu, kAppRunAsAdministrator,
        snowdesktop::menu_fluent_glyphs::kShield,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kAppReveal, L"");
    SetMenuItemIcon(menu, kAppCreateShortcut, L"");
    HWND owner = quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd
        : hwnd_;
    snowdesktop::private_pointer::SetInputForeground(owner);
    const UINT command = ShowModernMenu(menu, screenPoint, owner);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    switch (command)
    {
    case kAppOpen:
    {
        if (!administratorLaunch)
            CloseQuickNavigationThenLaunchApp(entry);
        break;
    }
    case kAppRunAsAdministrator:
        if (administratorLaunch)
            CloseQuickNavigationThenRunAsAdministrator(entry.parsingName);
        break;
    case kAppCreateShortcut:
        ShowOperationHint(OperationHint::ActionResult, CreateDesktopShortcutForApp(entry)
            ? _LW("app.overlay.shortcut_created") : _LW("app.overlay.shortcut_create_failed"), screenPoint);
        break;
    case kAppReveal:
        snowdesktop::item_location::Reveal(
            hwnd_, entry.parsingName);
        break;
    case kContextFavoriteQuickNavigationCommand:
        if (!ToggleQuickNavigationFavorite(favorite))
            MessageBeep(MB_ICONWARNING);
        break;
    default:
        break;
    }
}

void DesktopApp::ShowQuickNavigationEverythingContextMenu(
    const QuickNavigationEverythingEntry& selectedEntry, POINT screenPoint)
{
    // ShowModernMenu dispatches search completions, which can replace the
    // result vector. Own the action target before entering that message loop.
    const QuickNavigationEverythingEntry entry = selectedEntry;
    if (entry.path.empty())
        return;
    PrepareMenuIconsForPoint(screenPoint);

    enum : UINT
    {
        kEverythingOpen = 1,
        kEverythingReveal = 2,
        kEverythingCopyPath = 3,
        kEverythingCreateShortcut = 4,
        kEverythingRunAsAdministrator = 5,
    };

    const bool administratorLaunch =
        snowdesktop::ShellLaunchWorker::
            PathRequestsAdministrator(entry.path);

    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;

    AppendMenuW(menu,
        administratorLaunch ? MF_STRING | MF_GRAYED : MF_STRING,
        kEverythingOpen, _LW("app.nav.open"));
    if (administratorLaunch)
    {
        AppendMenuW(menu, MF_STRING, kEverythingRunAsAdministrator,
            _LW("app.menu.run_as_administrator"));
    }
    AppendMenuW(menu,
        snowdesktop::item_location::CanReveal(entry.path)
            ? MF_STRING
            : MF_STRING | MF_GRAYED,
        kEverythingReveal,
        _LW("app.menu.open_file_location"));
    AppendMenuW(menu, MF_STRING, kEverythingCreateShortcut, _LW("app.nav.send_to_desktop"));
    AppendMenuW(menu, MF_STRING, kEverythingCopyPath, _LW("app.nav.copy_path"));
    auto favorite =
        CreateQuickNavigationFavoriteFromPath(entry.path, entry.name);
    favorite.type = entry.isDirectory
        ? QuickNavigationFavoriteType::Folder
        : QuickNavigationFavoriteType::File;
    AppendQuickNavigationFavoriteMenuItem(menu, favorite);

    SetMenuItemIcon(menu, kEverythingOpen, L"");
    SetMenuItemIcon(menu, kEverythingRunAsAdministrator,
        snowdesktop::menu_fluent_glyphs::kShield,
        MenuIconFont::FluentRegular);
    SetMenuItemIcon(menu, kEverythingReveal, L"");
    SetMenuItemIcon(menu, kEverythingCreateShortcut, L"");
    SetMenuItemIcon(menu, kEverythingCopyPath, L"");
    HWND owner = quickNavigation_->hwnd && IsWindow(quickNavigation_->hwnd)
        ? quickNavigation_->hwnd
        : hwnd_;
    snowdesktop::private_pointer::SetInputForeground(owner);
    const UINT command = ShowModernMenu(menu, screenPoint, owner);
    DestroyMenu(menu);
    ClearMenuIcons();
    RestoreDesktopWindowLayer();

    switch (command)
    {
    case kEverythingOpen:
    {
        if (administratorLaunch)
            break;
        const std::wstring launchPath = entry.path;
        CloseQuickNavigationThenLaunch(
            [this, launchPath]() {
                LaunchPathWithShortcutPolicy(nullptr, launchPath);
            });
        break;
    }
    case kEverythingRunAsAdministrator:
        if (administratorLaunch)
            CloseQuickNavigationThenRunAsAdministrator(entry.path);
        break;
    case kEverythingReveal:
        snowdesktop::item_location::Reveal(
            hwnd_, entry.path);
        break;
    case kEverythingCopyPath:
        ShowOperationHint(OperationHint::ActionResult, CopyTextToClipboard(entry.path)
            ? _LW("app.overlay.path_copied") : _LW("quickNav.copyFailed"), screenPoint);
        break;
    case kEverythingCreateShortcut:
        ShowOperationHint(OperationHint::ActionResult, CreateDesktopShortcutForPath(entry.path, entry.isDirectory,
            entry.name.empty() ? FileNameFromPath(entry.path) : entry.name)
            ? _LW("app.overlay.shortcut_created") : _LW("app.overlay.shortcut_create_failed"), screenPoint);
        break;
    case kContextFavoriteQuickNavigationCommand:
        if (!ToggleQuickNavigationFavorite(favorite))
            MessageBeep(MB_ICONWARNING);
        break;
    default:
        break;
    }
}

/**
 * @brief 创建/重建快捷导航 DirectWrite 文本格式（DPI 变化时调用）。
 */
