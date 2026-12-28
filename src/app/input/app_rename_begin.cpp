#include "ui/input/private_pointer.h"
#include "ui/render/app_font.h"
#include "app/app.h"
#include "common/l10n.h"
#include "layout/collection_popup_layout.h"
#include "common/utils.h"
#include "ui/input/text_input_window.h"
#include "widget/view/widget_title_layout.h"
#include "icons/large_icon_shape_geometry.h"

// Rename command target selection and editor placement.

void DesktopApp::BeginRenameSelected(
    std::optional<RECT> dockRenameAnchor, std::optional<RendererRenameAnchor> rendererAnchor)
{
    CancelRenameClick();
    if (renameController_.IsActive()) return;
    if (ShowAllCollectionPopupItems([this, dockRenameAnchor, rendererAnchor] {
            BeginRenameSelected(dockRenameAnchor, rendererAnchor);
        })) return;
    renameCommitPending_ = false;

    if (IsCollectionPopupKeyboardTarget() &&
        dockFolderPopupOpen_ &&
        std::none_of(widgets_.begin(), widgets_.end(),
            [](const DesktopWidget& widget) { return widget.selected; }))
    {
        size_t selectedMember =
            static_cast<size_t>(-1);
        int selectedCount = 0;
        for (size_t i = 0;
            i < dockFolderPopupWidget_.
                folderEntries.size(); ++i)
        {
            if (!dockFolderPopupWidget_.
                    folderEntries[i].
                        selected)
                continue;
            selectedMember = i;
            ++selectedCount;
        }
        if (selectedCount == 1)
        {
            BeginRenameDockFolderPopupEntry(
                selectedMember);
            return;
        }
    }

    int selectedWidgetCount = 0;
    size_t selectedWidgetIndex = static_cast<size_t>(-1);
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (widgets_[i].selected)
        {
            ++selectedWidgetCount;
            selectedWidgetIndex = i;
        }
    }
    if (selectedWidgetCount == 1 && selectedWidgetIndex < widgets_.size())
    {
        if (widgets_[selectedWidgetIndex].type == DesktopWidgetType::LuaStack)
        {
            const auto* content = ResolveLuaWidgetContent(&widgets_[selectedWidgetIndex]);
            if (!content) return;
            selectedWidgetIndex = FindWidgetIndexById(content->id);
        }
        if (!CanRenameWidget(widgets_[selectedWidgetIndex])) return;

        size_t visibilityWidgetIndex =
            ResolveRenameVisibilityWidgetIndex(
                selectedWidgetIndex);
        renameController_.BeginWidget(
            selectedWidgetIndex);
        const bool popupTitleRename = IsCollectionPopupInteractive() &&
            ((!dockFolderPopupOpen_ && popupWidgetIndex_ == selectedWidgetIndex) ||
                (dockFolderPopupOpen_ && dockFolderPopupMappingWidgetId_ ==
                    widgets_[selectedWidgetIndex].id));
        if (dockRenameAnchor && !popupTitleRename)
        {
            if (!BeginAdjacentRename(
                    widgets_[selectedWidgetIndex].title,
                    *dockRenameAnchor, -1))
            {
                renameController_.Reset();
            }
            return;
        }

        RECT frame = widgets_[selectedWidgetIndex].bounds;
        if (!popupTitleRename && widgets_[selectedWidgetIndex].HasCollectionRenderer())
        {
            RECT topEdge = GetStandaloneWidgetFrameRect(widgets_[selectedWidgetIndex]);
            if (!IsRectEmptyRect(topEdge))
            {
                topEdge.bottom = topEdge.top + 1;
                if (!BeginAdjacentRename(widgets_[selectedWidgetIndex].title, topEdge, -1,
                        RenameAnchorSide::Above, widgets_[selectedWidgetIndex].id))
                    renameController_.Reset();
                return;
            }
        }
        RECT handle = frame;
        bool foundContainer = false;
        bool leftAligned = false;
        bool desktopIconTitle = false;
        float fontSize = ScaleWidgetFontCu(itemFontSizeCu_,
            GetGridCuScaleForBounds(gridPages_, frame));
        int fontWeight = FW_NORMAL;
        if (popupTitleRename)
        {
            // Dock collections have no visible desktop frame. Anchor their
            // editor to the same title rectangle that the popup renders.
            const auto& popupWidget = dockFolderPopupOpen_
                ? dockFolderPopupWidget_ : widgets_[selectedWidgetIndex];
            frame = GetCollectionPopupRect(popupWidget);
            const auto metrics = GetCollectionPopupLayoutMetrics(popupWidget);
            handle = snowdesktop::collection_popup_layout::ResolveTitleRect(
                frame, metrics, dockFolderPopupOpen_ && !folderPreview_
                    ? GetDockFolderPopupSortButtonRect(frame).left - metrics.controlGap
                    : (std::numeric_limits<LONG>::max)());
            fontSize = snowdesktop::collection_popup_layout::ResolveTitleFontSize(metrics.scale);
            fontWeight = FW_SEMIBOLD;
            leftAligned = true;
            foundContainer = true;
        }
        else if (IsGroupedCollection(
                widgets_[selectedWidgetIndex]))
        {
            const size_t groupIndex =
                FindCollectionGroupIndexForChild(
                    widgets_[selectedWidgetIndex].id);
            if (groupIndex < widgets_.size())
            {
                for (const auto& c : containers_)
                {
                    auto* group =
                        dynamic_cast<CollectionGroup*>(
                            c.get());
                    if (!group ||
                        group->GetWidgetData() !=
                            &widgets_[groupIndex])
                        continue;
                    frame = group->GetTabRectById(
                        widgets_[selectedWidgetIndex].id);
                    if (!IsRectEmptyRect(frame))
                    {
                        handle = frame;
                        foundContainer = true;
                        InflateRect(&handle, -group->Cu(7.0f), 0);
                        fontSize = group->FontCu(group->GetCategorizedTabFontSize());
                        fontWeight = FW_SEMIBOLD;
                    }
                    break;
                }
            }
        }
        else
        {
            const size_t groupIndex =
                FindFileGroupIndexForChild(
                    widgets_[selectedWidgetIndex].id);
            if (groupIndex < widgets_.size())
            {
                for (const auto& c : containers_)
                {
                    auto* group =
                        dynamic_cast<FileGroup*>(
                            c.get());
                    if (!group ||
                        group->GetWidgetData() !=
                            &widgets_[groupIndex])
                        continue;
                    frame = group->GetSourceTabRectById(
                        widgets_[selectedWidgetIndex].id);
                    if (!IsRectEmptyRect(frame))
                    {
                        handle = frame;
                        foundContainer = true;
                        InflateRect(&handle, -group->Cu(7.0f), 0);
                        fontSize = group->FontCu(group->GetCategorizedTabFontSize());
                        fontWeight = FW_SEMIBOLD;
                    }
                    break;
                }
            }
        }
        if (!foundContainer)
        {
            for (const auto& c : containers_)
            {
                auto* wc =
                    dynamic_cast<WidgetContainer*>(c.get());
                if (wc && wc->GetWidgetData() ==
                        &widgets_[selectedWidgetIndex])
                {
                    frame = wc->GetFrameRect();
                    handle = wc->GetTitleRect();
                    desktopIconTitle = wc->IsSingleCellIconMode();
                    leftAligned = !desktopIconTitle && !wc->UsesTopTitleBar();
                    const auto* collection = dynamic_cast<const Collection*>(wc);
                    if (collection && collection->HidesBottomBarTitle())
                    {
                        // The Show all cell or a titleless dense grid carries
                        // the collection name; an ordinary final cell keeps the
                        // standard bottom-bar rename position instead.
                        frame = collection->GetTitleCellRect();
                        handle = GetItemRenameRect(frame,
                            ResolveItemTitleLines(collection->GetWidgetData()));
                        desktopIconTitle = true;
                        leftAligned = false;
                        fontSize = GetItemVisualMetrics(frame,
                            ResolveItemTitleLines(collection->GetWidgetData())).fontSize;
                        fontWeight = FW_NORMAL;
                    }
                    else if (desktopIconTitle)
                    {
                        handle = GetItemRenameRect(frame);
                        fontWeight = FW_NORMAL;
                    }
                    else
                    {
                        fontSize = wc->FontCu(wc->GetBarHeight() *
                            (wc->UsesTopTitleBar() ? 18.0f / 34.0f : 0.542f));
                        fontWeight = wc->UsesTopTitleBar() ? FW_SEMIBOLD : GetItemFontWeight();
                    }
                    foundContainer = true;
                    break;
                }
            }
        }
        if (!foundContainer && widgets_[selectedWidgetIndex].type == DesktopWidgetType::LuaScript)
        {
            frame = GetStandaloneWidgetFrameRect(widgets_[selectedWidgetIndex]);
            handle = GetStandaloneWidgetMoveHandleRect(widgets_[selectedWidgetIndex]);
            const float scale = GetWidgetCellScale(widgets_[selectedWidgetIndex]);
            const float barHeight = CurrentPersonalization().barHeight;
            handle = snowdesktop::widget_title_layout::LuaTitleRect(handle,
                ScaleWidgetCu(4.0f, scale), ScaleWidgetCu(barHeight * 0.083f, scale),
                ScaleWidgetCu(barHeight * 1.17f, scale));
            fontSize = ScaleWidgetFontCu(barHeight * 0.542f, scale);
            fontWeight = GetItemFontWeight();
            leftAligned = true;
        }
        const float renameScale = GetGridCuScaleForBounds(gridPages_, frame);
        const int renameMargin = std::max(1, static_cast<int>(std::round(6.0f * renameScale)));
        RECT rect = handle;
        InflateRect(&rect, renameMargin, 0);
        RECT screenRect = rect;
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screenRect), 2);

        const DWORD editStyle = snowdesktop::rename_edit_layout::EditStyle(
            leftAligned, desktopIconTitle);
        renameInputWindow_ = CreateWindowExW(
             WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                (snowdesktop::private_pointer::Active() ? WS_EX_NOACTIVATE : 0),
            snowdesktop::text_input::WindowClass(),
            widgets_[selectedWidgetIndex].title.c_str(),
            editStyle,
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
            fontSize))),
            0, 0, 0, fontWeight, FALSE, FALSE, FALSE,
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
        SendMessageW(renameInputWindow_, EM_SETSEL, 0, -1);
        snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
        if (visibilityWidgetIndex < widgets_.size())
        {
            interactionPinnedWidgetId_ =
                widgets_[visibilityWidgetIndex].id;
            if (NativeStorageActive())
                (void)QueueDesktopWidgetComposition(interactionPinnedWidgetId_);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    size_t folderWidget = static_cast<size_t>(-1);
    size_t folderMember = static_cast<size_t>(-1);
    if (FindSingleSelectedFolderEntry(folderWidget, folderMember))
    {
        BeginRenameFolderEntry(folderWidget, folderMember, rendererAnchor);
        return;
    }

    int selectedCount = 0;
    int selectedIndex = -1;
    for (int i = 0; i < static_cast<int>(items_.size()); ++i)
    {
        if (items_[i].selected)
        {
            ++selectedCount;
            selectedIndex = i;
        }
    }
    if (selectedCount != 1 || selectedIndex < 0) return;
    if (!items_[selectedIndex].desktopIconClsid.empty()) return;

    wchar_t path[MAX_PATH]{};
    if (!SHGetPathFromIDListW(items_[selectedIndex].absolutePidl.get(), path)) return;
    DWORD fileAttributes = GetFileAttributesW(path);
    bool isDirectory = fileAttributes != INVALID_FILE_ATTRIBUTES &&
        (fileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    renameController_.BeginDesktopItem(
        static_cast<size_t>(selectedIndex));
    if (dockRenameAnchor || rendererAnchor)
    {
        if (!BeginAdjacentRename(
                items_[selectedIndex].name,
                rendererAnchor ? rendererAnchor->bounds : *dockRenameAnchor,
                RenameInitialSelectionEnd(
                    items_[selectedIndex].name,
                    path,
                    isDirectory), rendererAnchor ? RenameAnchorSide::Below : RenameAnchorSide::Dock,
                rendererAnchor ? rendererAnchor->ownerId : std::wstring{}))
        {
            renameController_.Reset();
        }
        return;
    }
    size_t visibilityWidgetIndex =
        RenameController::InvalidIndex;
    RECT itemBounds = GetVisibleCollectionItemBounds(
        renameController_.Index(),
        &visibilityWidgetIndex);
    if (IsRectEmptyRect(itemBounds))
        itemBounds = items_[selectedIndex].bounds;
    if (IsRectEmptyRect(itemBounds))
    {
        renameController_.Reset();
        return;
    }
    const bool popupRename =
        !dockFolderPopupOpen_ &&
        popupWidgetIndex_ < widgets_.size() &&
        IsCollectionPopupInteractive();
    bool leftAlignedRename = popupRename &&
        UsesCollectionPopupList(widgets_[popupWidgetIndex_]);
    const DesktopWidget* titleWidget = popupRename ? &widgets_[popupWidgetIndex_] :
        visibilityWidgetIndex < widgets_.size() ? &widgets_[visibilityWidgetIndex] : nullptr;
    RECT textRect = leftAlignedRename
        ? GetCollectionPopupItemTextRect(
            itemBounds)
        : GetItemRenameRect(itemBounds, ResolveItemTitleLines(titleWidget, popupRename));
    if (!popupRename)
    {
        for (const auto& container : containers_)
        {
            auto* list = dynamic_cast<ScrollingItemWidget*>(container.get());
            if (!list || !list->SingleColumn()) continue;
            for (const auto& slot : list->GetSlots())
            {
                const auto* icon = dynamic_cast<const DesktopIcon*>(slot->GetItem());
                if (icon && icon->GetDesktopItem() == &items_[selectedIndex])
                {
                    textRect = list->GetListItemTextRect(slot->GetBounds());
                    leftAlignedRename = true;
                    break;
                }
            }
            if (leftAlignedRename) break;
        }
    }
    const float renameScale = GetGridCuScaleForBounds(gridPages_, itemBounds);
    const int renameMargin = std::max(1, static_cast<int>(std::round(6.0f * renameScale)));
    if (!popupRename && items_[selectedIndex].largeIcon && !IsItemInAnyWidget(items_[selectedIndex]))
    {
        const auto frame = snowdesktop::large_icon_shape::Frame(
            EffectiveLargeIconConfig(items_[selectedIndex]), GetLargeIconFrameRect(items_[selectedIndex]));
        const LONG height = std::max<LONG>(1, textRect.bottom - textRect.top);
        const LONG gap = std::max(1L, static_cast<LONG>(std::round(2.f * renameScale)));
        // The outer horizontal margin below restores the exact card width.
        // The editor's existing work-area fitting keeps screen-edge edits visible.
        textRect = {frame.left + renameMargin, frame.bottom + gap,
            std::max(frame.left + renameMargin + 1, frame.right - renameMargin), frame.bottom + gap + height};
        leftAlignedRename = false;
    }
    InflateRect(&textRect, renameMargin, 0);
    RECT screenRect = textRect;
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screenRect), 2);

    const DWORD renameStyle =
        snowdesktop::rename_edit_layout::EditStyle(leftAlignedRename, !leftAlignedRename);
    renameInputWindow_ = CreateWindowExW(
         WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
            (snowdesktop::private_pointer::Active() ? WS_EX_NOACTIVATE : 0),
        snowdesktop::text_input::WindowClass(),
        items_[selectedIndex].name.c_str(),
        renameStyle,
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
        RenameInitialSelectionEnd(items_[selectedIndex].name, path, isDirectory));
    snowdesktop::private_pointer::SetInputFocus(renameInputWindow_);
    if (visibilityWidgetIndex < widgets_.size())
    {
        interactionPinnedWidgetId_ =
            widgets_[visibilityWidgetIndex].id;
        if (NativeStorageActive())
            (void)QueueDesktopWidgetComposition(interactionPinnedWidgetId_);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (popupRename)
    {
        InvalidateCollectionPopupContent();
        InvalidateFloatingPopupWindow(false);
    }
}
