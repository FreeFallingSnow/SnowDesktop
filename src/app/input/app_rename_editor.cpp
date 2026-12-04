#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "ui/render/app_font.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "diagnostics/diagnostic_log.h"
#include "ui/input/text_input_window.h"
#include "dock/dock_rename_layout.h"
#include "ui/render/file_search_result_row.h"

// Native rename editor creation.

namespace
{
constexpr wchar_t kTouchRenameFocusStamp[] = L"SnowDesktop.TouchRenameFocusStamp";
constexpr ULONG_PTR kTouchRenameHandoffUsed = 1;
constexpr UINT_PTR kTouchRenameRefocusTimer = 0x524E414D;
constexpr UINT kTouchRenameRefocusDelayMs = 40;
constexpr DWORD kTouchRenameHandoffMs = 150;

bool RenameInputUnchanged(ULONG_PTR stamp)
{
    LASTINPUTINFO input{sizeof(input)};
    return stamp > kTouchRenameHandoffUsed && GetLastInputInfo(&input) &&
        input.dwTime == static_cast<DWORD>(stamp);
}
}

void DesktopApp::BeginNewItemRename(const std::optional<NewItemRename>& request)
{
    if (!request || renameController_.IsActive() || HasActiveContextMenuSession() ||
        luaInlineEdit_ || quickNavigation_->open) return;
    const HWND foreground = snowdesktop::private_pointer::ForegroundWindow();
    if (foreground && foreground != floatingDockInputHwnd_ &&
        !IsDesktopInteractionSurfaceWindow(foreground) &&
        !IsShellDesktopForegroundWindow(foreground)) return;

    using Surface = NewItemTarget::Surface;
    const auto& target = request->target;
    const auto folderIndex = [&](const DesktopWidget& folder) {
        const auto found = std::find_if(folder.folderEntries.begin(), folder.folderEntries.end(),
            [&](const auto& entry) { return _wcsicmp(entry.fullPath.c_str(), request->path.c_str()) == 0; });
        return static_cast<size_t>(found - folder.folderEntries.begin());
    };
    const auto revealAll = [](ScrollingItemWidget& view) {
        view.ClearSearchText();
        view.SetSearchFocused(false);
        view.GetWidgetData()->activeCategoryId = L"all";
        view.InvalidateSlots();
    };
    if (target.surface == Surface::FolderPopup)
    {
        if (!dockFolderPopupOpen_ || dockFolderPopupSourceId_ != target.sourceId ||
            !IsCollectionPopupInteractive()) return;
        const size_t member = folderIndex(dockFolderPopupWidget_);
        if (member >= dockFolderPopupWidget_.folderEntries.size()) return;
        if (auto* mapping = dynamic_cast<FolderMapping*>(GetCategorizedPopupView()))
        {
            const auto& visible = mapping->GetVisibleEntryIndices();
            if (std::find(visible.begin(), visible.end(), member) == visible.end())
            {
                revealAll(*mapping);
                mapping->InvalidateFilterCache();
                RefreshOpenCollectionPopupGeometry();
            }
        }
        BeginRenameDockFolderPopupEntry(member);
        return;
    }

    size_t itemIndex = items_.size();
    if (target.surface != Surface::FolderMapping)
    {
        const auto item = std::find_if(items_.begin(), items_.end(), [&](const auto& candidate) {
            return _wcsicmp(candidate.parsingName.c_str(), request->path.c_str()) == 0;
        });
        if (item == items_.end()) return;
        itemIndex = static_cast<size_t>(item - items_.begin());
        if (target.surface == Surface::Desktop &&
            (IsItemInAnyWidget(*item) || IsRectEmptyRect(item->bounds))) return;
    }

    if (target.surface != Surface::Desktop)
    {
        const size_t sourceIndex = FindWidgetIndexById(target.sourceId);
        const size_t ownerIndex = ResolveRenameVisibilityWidgetIndex(sourceIndex);
        if (ownerIndex >= widgets_.size()) return;
        auto& source = widgets_[sourceIndex];
        auto& owner = widgets_[ownerIndex];
        const bool inPopup = !dockFolderPopupOpen_ && popupWidgetIndex_ == ownerIndex &&
            IsCollectionPopupInteractive();
        ScrollingItemWidget* view = inPopup ? GetCategorizedPopupView() : nullptr;
        if (!view)
            for (const auto& container : containers_)
                if (auto* candidate = dynamic_cast<ScrollingItemWidget*>(container.get());
                    candidate && candidate->GetWidgetData() == &owner && !IsRectEmptyRect(owner.bounds))
                {
                    view = candidate;
                    break;
                }
        if (!view) return;
        auto* group = dynamic_cast<FileGroup*>(view);
        if (group)
        {
            if (group->GetActiveSourceId() != source.id) return;
            group->ClearSearchText();
            group->SetSearchFocused(false);
            view = group->GetActiveSourceContainer();
            if (!view) return;
        }
        if (auto* mapping = dynamic_cast<FolderMapping*>(view))
        {
            const size_t member = folderIndex(source);
            if (member >= source.folderEntries.size()) return;
            const auto& filtered = mapping->GetVisibleEntryIndices();
            if (std::find(filtered.begin(), filtered.end(), member) == filtered.end())
            {
                revealAll(*mapping);
                mapping->InvalidateFilterCache();
            }
            const auto& visible = mapping->GetVisibleEntryIndices();
            const auto position = std::find(visible.begin(), visible.end(), member);
            if (position == visible.end()) return;
            const int visibleIndex = static_cast<int>(position - visible.begin());
            if (group) group->InvalidateHostedView();
            ScrollWidgetToMember(ownerIndex, visibleIndex);
            BeginRenameFolderEntry(sourceIndex, member);
            return;
        }
        auto* categories = dynamic_cast<FileCategories*>(view);
        if (!categories) return;
        if (inPopup && !group) ShowAllCollectionPopupItems();
        const auto key = ToUpperInvariant(items_[itemIndex].layoutKey);
        const auto& filtered = categories->GetSearchResultKeys();
        if (std::find(filtered.begin(), filtered.end(), key) == filtered.end()) revealAll(*categories);
        const auto& keys = categories->GetSearchResultKeys();
        const auto position = std::find(keys.begin(), keys.end(), key);
        if (position == keys.end()) return;
        const auto visibleIndex = static_cast<size_t>(position - keys.begin());
        if (group) group->InvalidateHostedView();
        if (inPopup && !group)
        {
            RefreshOpenCollectionPopupGeometry();
            const auto itemRect = GetCollectionPopupItemRect(popupRect_, visibleIndex);
            const auto content = GetCollectionPopupContentRect(popupRect_);
            if (itemRect.top < content.top) popupScrollOffset_ -= content.top - itemRect.top;
            else if (itemRect.bottom > content.bottom) popupScrollOffset_ += itemRect.bottom - content.bottom;
            popupScrollOffset_ = std::clamp(popupScrollOffset_, 0,
                GetCollectionPopupMaxScrollOffset(owner, popupRect_));
        }
        else
            ScrollWidgetToMember(ownerIndex, static_cast<int>(visibleIndex));
    }

    SelectOnly(static_cast<int>(itemIndex));
    if (dockFolderPopupOpen_)
        for (auto& entry : dockFolderPopupWidget_.folderEntries) entry.selected = false;
    BeginRenameSelected();
}

void DesktopApp::BeginRenameFolderEntry(size_t widgetIndex, size_t memberIndex)
{
    if (renameController_.IsActive() ||
        widgetIndex >= widgets_.size() ||
        widgets_[widgetIndex].type != DesktopWidgetType::FolderMapping ||
        memberIndex >= widgets_[widgetIndex].folderEntries.size())
        return;

    ClearSelection();
    widgets_[widgetIndex].folderEntries[memberIndex].selected = true;
    renameCommitPending_ = false;
    renameController_.BeginFolderEntry(
        widgetIndex, memberIndex);

    const size_t owner = ResolveRenameVisibilityWidgetIndex(widgetIndex);
    BeginFolderEntryRenameEditor(widgets_[widgetIndex].folderEntries[memberIndex],
        GetFolderEntryRenameRect(widgetIndex, memberIndex), owner,
        owner < widgets_.size() && widgets_[owner].listMode);
}

void DesktopApp::BeginRenameSearchResult(const std::wstring& path)
{
    if (renameController_.IsActive() || path.empty()) return;
    for (const auto& container : containers_)
    {
        auto* view = dynamic_cast<ScrollingItemWidget*>(container.get());
        if (!view || !view->UsesFolderSearch()) continue;
        const RECT viewport = view->GetContentViewportRect();
        for (const auto& slot : view->GetSlots())
        {
            const auto* item = slot->GetItem();
            const RECT bounds = slot->GetBounds();
            if (!item || !item->IsSelected() || item->GetPath() != path ||
                !RectsIntersect(bounds, viewport)) continue;
            FolderEntry entry;
            entry.fullPath = path;
            entry.name = PathFindFileNameW(path.c_str());
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) return;
            entry.isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            RECT rect = view->SingleColumn() ? view->GetListItemTextRect(bounds)
                : GetItemRenameRect(bounds, ResolveItemTitleLines(view->GetWidgetData()));
            if (item->IsSearchResult())
            {
                namespace row = snowdesktop::file_search_result_row;
                rect = row::Resolve(bounds, {view->Cu(28.0f), view->Cu(12.0f), view->Cu(10.0f),
                    view->Cu(6.0f), view->Cu(19.0f), view->Cu(5.0f), view->Cu(118.0f),
                    view->Cu(156.0f), view->Cu(8.0f)}, false).name;
            }
            IntersectRect(&rect, &rect, &viewport);
            renameCommitPending_ = false;
            renameController_.BeginSearchResult(path);
            BeginFolderEntryRenameEditor(entry, rect,
                FindWidgetIndexById(view->GetWidgetData()->id), item->IsSearchResult() || view->SingleColumn());
            return;
        }
    }
}

void DesktopApp::BeginFolderEntryRenameEditor(
    const FolderEntry& entry, RECT rect, size_t owner, bool listMode)
{
    if (IsRectEmptyRect(rect))
    {
        renameController_.Reset();
        return;
    }
    const float renameScale = GetGridCuScaleForBounds(gridPages_, rect);
    const int renameMargin = std::max(1, static_cast<int>(std::round(6.0f * renameScale)));
    InflateRect(&rect, renameMargin, 0);
    RECT screenRect = rect;
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screenRect), 2);

    const DWORD style = snowdesktop::rename_edit_layout::EditStyle(listMode, !listMode);
    renameInputWindow_ = CreateWindowExW( WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
        (snowdesktop::private_pointer::Active() ? WS_EX_NOACTIVATE : 0),
        snowdesktop::text_input::WindowClass(), entry.DisplayName().c_str(), style,
        screenRect.left, screenRect.top,
        screenRect.right - screenRect.left, screenRect.bottom - screenRect.top,
        hwnd_, nullptr, instance_, nullptr);

    if (!renameInputWindow_)
    {
        renameController_.Reset();
        return;
    }

    if (renameFont_) DeleteObject(renameFont_);
    renameFont_ = CreateFontW(-std::max(1, static_cast<int>(std::round(
        ScaleWidgetFontCu(itemFontSizeCu_, renameScale)))),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
    SendMessageW(renameInputWindow_, WM_SETFONT,
        reinterpret_cast<WPARAM>(renameFont_ ? renameFont_ : GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    SendMessageW(renameInputWindow_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
        MAKELPARAM(renameMargin, renameMargin));
    SetWindowSubclass(renameInputWindow_, &DesktopApp::RenameEditSubclassProc, 1,
        reinterpret_cast<DWORD_PTR>(this));
    snowdesktop::text_input::SetAccessibleName(renameInputWindow_, _LW("app.menu.rename"));
    snowdesktop::text_input::SetPadding(renameInputWindow_,
        static_cast<float>(renameMargin), 4.0f * renameScale);
    renameEditLayout_.Begin(renameInputWindow_);
    SetWindowPos(renameInputWindow_, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW |
            (snowdesktop::private_pointer::Active() ? SWP_NOACTIVATE : 0));
    SendMessageW(renameInputWindow_, EM_SETSEL, 0,
        RenameInitialSelectionEnd(
            entry.DisplayName(),
            entry.fullPath,
            entry.isDirectory));
    snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
    const size_t visibilityWidgetIndex = owner;
    if (visibilityWidgetIndex < widgets_.size())
    {
        interactionPinnedWidgetId_ =
            widgets_[visibilityWidgetIndex].id;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool DesktopApp::BeginDockAnchoredRename(
    const std::wstring& text, RECT anchorClient,
    int selectionEnd)
{
    RECT anchorScreen = anchorClient;
    MapWindowPoints(hwnd_, nullptr,
        reinterpret_cast<POINT*>(&anchorScreen), 2);
    const POINT anchorCenter{
        (anchorScreen.left + anchorScreen.right) / 2,
        (anchorScreen.top + anchorScreen.bottom) / 2
    };
    const HMONITOR monitor = MonitorFromPoint(
        anchorCenter, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (!GetMonitorInfoW(monitor, &monitorInfo))
    {
        monitorInfo.rcWork = {
            virtualLeft_, virtualTop_,
            virtualLeft_ + virtualWidth_,
            virtualTop_ + virtualHeight_
        };
    }

    UINT dpiX = 96;
    UINT dpiY = 96;
    if (FAILED(GetDpiForMonitor(
            monitor, MDT_EFFECTIVE_DPI,
            &dpiX, &dpiY)))
        dpiX = 96;
    const int desiredWidth =
        std::max(150, MulDiv(180, static_cast<int>(dpiX), 96));
    const int desiredHeight =
        std::max(26, MulDiv(30, static_cast<int>(dpiX), 96));
    const int gap =
        std::max(3, MulDiv(6, static_cast<int>(dpiX), 96));
    const int monitorMargin =
        std::max(3, MulDiv(5, static_cast<int>(dpiX), 96));
    const RECT screenRect =
        snowdesktop::dock_rename_layout::
            CalculateAdjacentEditRect(
                anchorScreen, monitorInfo.rcWork,
                DockLayoutForMonitor(monitor).position,
                desiredWidth, desiredHeight,
                gap, monitorMargin);

    renameInputWindow_ = CreateWindowExW(
         WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
            (snowdesktop::private_pointer::Active() ? WS_EX_NOACTIVATE : 0),
        snowdesktop::text_input::WindowClass(), text.c_str(),
        snowdesktop::rename_edit_layout::EditStyle(),
        screenRect.left, screenRect.top,
        screenRect.right - screenRect.left,
        screenRect.bottom - screenRect.top,
        hwnd_, nullptr, instance_, nullptr);
    if (!renameInputWindow_)
        return false;

    if (renameFont_)
        DeleteObject(renameFont_);
    const int fontHeight = std::max(
        12, MulDiv(
            static_cast<int>(std::round(itemFontSizeCu_)),
            static_cast<int>(dpiX), 96));
    renameFont_ = CreateFontW(
        -fontHeight, 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
    SendMessageW(renameInputWindow_, WM_SETFONT,
        reinterpret_cast<WPARAM>(
            renameFont_ ? renameFont_
                : GetStockObject(DEFAULT_GUI_FONT)),
        TRUE);
    const int editMargin = std::max(
        3, MulDiv(5, static_cast<int>(dpiX), 96));
    SendMessageW(renameInputWindow_, EM_SETMARGINS,
        EC_LEFTMARGIN | EC_RIGHTMARGIN,
        MAKELPARAM(editMargin, editMargin));
    SetWindowSubclass(renameInputWindow_,
        &DesktopApp::RenameEditSubclassProc, 1,
        reinterpret_cast<DWORD_PTR>(this));
    using snowdesktop::rename_edit_layout::HeightAnchor;
    const auto heightAnchor = DockLayoutForMonitor(monitor).position == DockPosition::Bottom
        ? HeightAnchor::Bottom
        : DockLayoutForMonitor(monitor).position == DockPosition::Top
            ? HeightAnchor::Top : HeightAnchor::Center;
    snowdesktop::text_input::SetAccessibleName(renameInputWindow_, _LW("app.menu.rename"));
    renameEditLayout_.Begin(renameInputWindow_, heightAnchor);
    SetWindowPos(renameInputWindow_, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW |
            (snowdesktop::private_pointer::Active() ? SWP_NOACTIVATE : 0));
    SendMessageW(renameInputWindow_, EM_SETSEL,
        0, selectionEnd);
    snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
    return true;
}



void DesktopApp::
BeginRenameDockFolderPopupEntry(
    size_t memberIndex)
{
    if (renameController_.IsActive() ||
        !dockFolderPopupOpen_ ||
        memberIndex >=
            dockFolderPopupWidget_.
                folderEntries.size())
        return;

    if (dockFolderPopupContainer_ && dockFolderPopupContainer_->PopupResizeTransition())
    {
        dockFolderPopupContainer_->SetPopupResizeTransition({});
        RefreshDockFolderPopupGeometry();
    }
    ShowAllCollectionPopupItems();
    // memberIndex addresses the source folder; geometry addresses the
    // filtered visible order. A hidden entry has no rename anchor.
    const size_t visibleCount = GetPopupItemCount(dockFolderPopupWidget_);
    size_t visibleIndex = 0;
    while (visibleIndex < visibleCount &&
        GetPopupFolderEntryIndex(dockFolderPopupWidget_, visibleIndex) != memberIndex)
        ++visibleIndex;
    if (visibleIndex == visibleCount) return;

    ClearSelection();
    for (auto& entry :
         dockFolderPopupWidget_.folderEntries)
        entry.selected = false;
    FolderEntry& entry =
        dockFolderPopupWidget_.
            folderEntries[memberIndex];
    entry.selected = true;
    renameCommitPending_ = false;
    renameController_.BeginDockFolderEntry(
        memberIndex);

    const RECT popup =
        GetCollectionPopupRect(
            dockFolderPopupWidget_);
    RECT itemRect = GetCollectionPopupItemRect(popup, visibleIndex);
    if (!UsesCollectionPopupFan(dockFolderPopupWidget_))
    {
        const RECT content = GetCollectionPopupContentRect(popup);
        if (itemRect.top < content.top)
            popupScrollOffset_ -= content.top - itemRect.top;
        else if (itemRect.bottom > content.bottom)
            popupScrollOffset_ += itemRect.bottom - content.bottom;
        popupScrollOffset_ = std::clamp(popupScrollOffset_, 0,
            GetCollectionPopupMaxScrollOffset(dockFolderPopupWidget_, popup));
        itemRect = GetCollectionPopupItemRect(popup, visibleIndex);
    }
    RECT rect =
        UsesCollectionPopupList(dockFolderPopupWidget_)
            ? GetCollectionPopupItemTextRect(itemRect)
            : GetItemRenameRect(itemRect, ResolveItemTitleLines(&dockFolderPopupWidget_));
    if (IsRectEmptyRect(rect))
    {
        renameController_.Reset();
        return;
    }
    const float renameScale = GetGridCuScaleForBounds(gridPages_, itemRect);
    const int renameMargin = std::max(1, static_cast<int>(std::round(6.0f * renameScale)));
    InflateRect(&rect, renameMargin, 0);
    RECT screenRect = rect;
    MapWindowPoints(
        hwnd_, nullptr,
        reinterpret_cast<POINT*>(
            &screenRect), 2);

    const DWORD style = snowdesktop::rename_edit_layout::EditStyle(
        UsesCollectionPopupList(dockFolderPopupWidget_),
        !UsesCollectionPopupList(dockFolderPopupWidget_));
    const HWND owner = IsCollectionPopupHostedByFloatingWindow() &&
        floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_) ? floatingPopupHwnd_ : hwnd_;
    renameInputWindow_ = CreateWindowExW(
            WS_EX_TOOLWINDOW |
            WS_EX_TOPMOST |
            (snowdesktop::private_pointer::Active() ? WS_EX_NOACTIVATE : 0),
        snowdesktop::text_input::WindowClass(), entry.DisplayName().c_str(),
        style,
        screenRect.left,
        screenRect.top,
        screenRect.right -
            screenRect.left,
        screenRect.bottom -
            screenRect.top,
        owner, nullptr, instance_, nullptr);
    if (!renameInputWindow_)
    {
        renameController_.Reset();
        return;
    }

    if (renameFont_)
        DeleteObject(renameFont_);
    renameFont_ = CreateFontW(
        -std::max(
            1, static_cast<int>(
                std::round(
                    ScaleWidgetFontCu(
                        itemFontSizeCu_, renameScale)))),
        0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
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
        EC_LEFTMARGIN |
            EC_RIGHTMARGIN,
        MAKELPARAM(
            renameMargin,
            renameMargin));
    SetWindowSubclass(
        renameInputWindow_,
        &DesktopApp::
            RenameEditSubclassProc,
        1,
        reinterpret_cast<DWORD_PTR>(
            this));
    snowdesktop::text_input::SetAccessibleName(renameInputWindow_, _LW("app.menu.rename"));
    snowdesktop::text_input::SetPadding(renameInputWindow_,
        static_cast<float>(renameMargin), 4.0f * renameScale);
    renameEditLayout_.Begin(renameInputWindow_);
    SetWindowPos(renameInputWindow_, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW |
            (snowdesktop::private_pointer::Active() ? SWP_NOACTIVATE : 0));
    SendMessageW(
        renameInputWindow_, EM_SETSEL, 0,
        RenameInitialSelectionEnd(
            entry.DisplayName(),
            entry.fullPath,
            entry.isDirectory));
    snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
    InvalidateCollectionPopupContent();
    InvalidateFloatingPopupWindow(false);
}

LRESULT CALLBACK DesktopApp::RenameEditSubclassProc(
    HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData)
{
    (void)subclassId;
    if (!snowdesktop::private_pointer::MessageAllowed(hwnd, message, wParam, lParam)) return 0;
    const auto forwardToEditor = [&]() {
        const snowdesktop::private_pointer::ForwardScope forward(hwnd, message);
        return DefSubclassProc(hwnd, message, wParam, lParam);
    };
    auto* app = reinterpret_cast<DesktopApp*>(refData);
    if (!app) return forwardToEditor();

    switch (message)
    {
    case WM_SETFOCUS:
        if (!GetPropW(hwnd, kTouchRenameFocusStamp))
        {
            ULONG_PTR stamp = kTouchRenameHandoffUsed;
            LASTINPUTINFO input{sizeof(input)};
            if (!snowdesktop::private_pointer::Active() &&
                !app->renameController_.IsQuickNavigationPresentation() &&
                snowdesktop::touch_input::RecentlyPressed() && GetLastInputInfo(&input))
            {
                stamp = (static_cast<ULONG_PTR>(GetTickCount()) << 32) | input.dwTime;
            }
            SetPropW(hwnd, kTouchRenameFocusStamp, reinterpret_cast<HANDLE>(stamp));
        }
        break;
    case WM_TIMER:
        if (wParam == kTouchRenameRefocusTimer)
        {
            KillTimer(hwnd, kTouchRenameRefocusTimer);
            const auto stamp = reinterpret_cast<ULONG_PTR>(GetPropW(hwnd, kTouchRenameFocusStamp));
            SetPropW(hwnd, kTouchRenameFocusStamp, reinterpret_cast<HANDLE>(kTouchRenameHandoffUsed));
            if (stamp <= kTouchRenameHandoffUsed || app->renameInputWindow_ != hwnd ||
                snowdesktop::private_pointer::FocusWindow() == hwnd)
                return 0;
            if (RenameInputUnchanged(stamp))
                (void)app->FocusKeyboardWindow(hwnd, true, L"Touch rename editor");
            else
                app->CommitRename(false);
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        if (app->renameController_.BlocksScrolling())
            return 0;
        break;
    case WM_ACTIVATE:
        if (snowdesktop::text_input::HasEditingMenu(hwnd))
            break;
        if (app->renameController_.
                IsQuickNavigationPresentation() &&
            LOWORD(wParam) == WA_INACTIVE)
        {
            const HWND activatedWindow =
                reinterpret_cast<HWND>(lParam);
            const bool remainsInQuickNavigation =
                activatedWindow ==
                    app->quickNavigation_->hwnd ||
                activatedWindow ==
                    app->quickNavigation_->searchEdit ||
                app->quickNavigation_->backdropCompositor.
                    IsBackdropWindow(
                        activatedWindow);
            if (!remainsInQuickNavigation)
            {
                app->CommitRename(false);
                app->CloseQuickNavigation();
                return 0;
            }
        }
        break;
    case WM_KEYDOWN:
        if (snowdesktop::text_input::IsComposing(hwnd))
            break;
        if (wParam == VK_RETURN || wParam == VK_ESCAPE)
        {
            const bool returnFocusToPopupInput = app->IsCollectionPopupInteractive() &&
                !app->renameController_.IsQuickNavigationPresentation();
            app->CommitRename(wParam == VK_ESCAPE);
            // The editor is an owned window. Destroying it can move focus
            // to the popup host instead of the keyboard input proxy.
            if (returnFocusToPopupInput && app->IsCollectionPopupInteractive())
                app->RestoreInteractionInputFocus();
            return 0;
        }
        break;
    case WM_KILLFOCUS:
    {
        if (snowdesktop::text_input::HasEditingMenu(hwnd))
            return 0;
        const auto stamp = reinterpret_cast<ULONG_PTR>(GetPropW(hwnd, kTouchRenameFocusStamp));
        const DWORD age = GetTickCount() - static_cast<DWORD>(stamp >> 32);
        // A touch menu may have finished selecting its command while
        // User32 is still restoring the old foreground. Only retry focus
        // for that same input, never following a new outside click.
        if (age <= kTouchRenameHandoffMs && RenameInputUnchanged(stamp) &&
            SetTimer(hwnd, kTouchRenameRefocusTimer, kTouchRenameRefocusDelayMs, nullptr))
        {
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Menus,
                L"Rename input trace: retained editor during touch focus handoff",
                DiagnosticLogLevel::Debug);
            return forwardToEditor();
        }
        snowdesktop::text_input::CompleteComposition(hwnd);
        if (!app->renameCommitPending_)
        {
            app->renameCommitPending_ = true;
            if (!PostMessageW(app->hwnd_, kCommitRenameMessage, FALSE,
                    static_cast<LPARAM>(
                        app->renameController_.SessionId())))
            {
                app->renameCommitPending_ = false;
                app->CommitRename(false);
            }
        }
        return 0;
    }
    }
    return forwardToEditor();
}

/** @brief 将 Lua 内联编辑框当前内容实时写回小部件存储。 */
