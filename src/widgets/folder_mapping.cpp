/**
 * @file folder_mapping.cpp
 * @brief 映射文件夹组件实现
 *
 * 该组件用于在桌面网格中显示磁盘上的映射文件夹内容，
 * 支持图标模式与列表模式切换，以及打开文件夹按钮。
 * 提供文件夹条目在桌面网格中的布局、绘制、
 * 拖放排序和滚动等功能。
 */

#include "core/widget.h"
#include "folder_member_order.h"
#include "layout/file_date_category.h"
#include "layout/folder_mapping_rules.h"
#include "core/slot.h"
#include "core/item.h"
#include "common/types.h"
#include "app/app.h"
#include "app/shell/shell_refresh_snapshot.h"
#include "layout/folder_preview_header_layout.h"
#include "layout/collection_popup_layout.h"
#include "layout/category_collection_rules.h"
#include "layout/list_detail_rules.h"
#include "common/utils.h"
#include "collection_group_rules.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "core/drop_model.h"
#include "drag_drop/library_location_drop.h"
#include "navigation/search_match.h"
#include "widget_chrome_rules.h"
#include "widget/preview/widget_preview_scene.h"
#include "settings/category_settings.h"
#include "widget/runtime/widget_item_layout.h"
#include "storage_title_bar_layout.h"
#include <algorithm>
#include <iterator>
#include <utility>
#include <shlobj.h>
#include <shlwapi.h>
#include <unordered_set>
#include "common/l10n.h"

static RECT FolderMappingItemRect(FolderMapping* widget, size_t linearIndex);

static std::wstring FolderEntryCategoryId(
    const FolderEntry& entry, const CategorySettings& settings)
{
    if (entry.isDirectory)
        return IsCategoryRuleEnabled(settings, L"folders") ? L"folders" : L"others";
    std::wstring categoryId =
        CategoryIdForItemType(settings, ToUpperInvariant(PathFindExtensionW(entry.name.c_str())), entry.shortcutTarget);
    return categoryId.empty() ? (entry.isApplicationShortcut && IsCategoryRuleEnabled(settings, L"programs") ? L"programs" : L"others") : categoryId;
}

static const std::vector<std::wstring>& FolderEntryDateGroupOrder()
{
    static const std::vector<std::wstring> order = {
        L"today", L"yesterday", L"this_week", L"last_week",
        L"this_month", L"last_month", L"this_year", L"older",
    };
    return order;
}

static std::wstring FolderEntryDateGroupLabel(const std::wstring& id)
{
    if (id == L"today") return _LW("widget.categories.today");
    if (id == L"yesterday") return _LW("widget.categories.yesterday");
    if (id == L"this_week") return _LW("widget.categories.this_week");
    if (id == L"last_week") return _LW("widget.categories.last_week");
    if (id == L"this_month") return _LW("widget.categories.this_month");
    if (id == L"last_month") return _LW("widget.categories.last_month");
    if (id == L"this_year") return _LW("widget.categories.this_year");
    return _LW("widget.categories.earlier");
}

static std::wstring FolderEntryDateGroupId(const FolderEntry& entry)
{
    FILETIME localFileTime{};
    SYSTEMTIME fileTime{}, nowTime{};
    if (!FileTimeToLocalFileTime(&entry.lastWriteTime, &localFileTime) ||
        !FileTimeToSystemTime(&localFileTime, &fileTime))
        return L"older";
    GetLocalTime(&nowTime);

    return snowdesktop::file_date_category::ForLocalDate(fileTime, nowTime, true);
}

static size_t FolderEntryDateGroupRank(const FolderEntry& entry)
{
    const auto& order = FolderEntryDateGroupOrder();
    auto it = std::find(order.begin(), order.end(), FolderEntryDateGroupId(entry));
    return it == order.end()
        ? order.size()
        : static_cast<size_t>(std::distance(order.begin(), it));
}

RECT FolderMapping::GetSearchBoxRect() const
{
    if (app_ && app_->folderPreview_ && data_ == &app_->dockFolderPopupWidget_)
    {
        const RECT popup = app_->folderPreview_->inlineBounds.value_or(app_->popupRect_);
        const auto* motion = app_->GetCollectionPopupResizeTransition();
        return app_->GetFolderPreviewNavigationRow(motion ? motion->Panel(popup) : popup).searchBox;
    }
    return GetCategorizedSearchBoxRect(
        data_ && app_ && data_->showSearchBox);
}

RECT FolderMapping::GetLibraryTabsRect() const
{
    if (!data_ || !data_->libraryLocations || data_->libraryLocations->members.empty()) return {};
    RECT preceding = GetSearchBoxRect();
    if (IsRectEmpty(&preceding) && app_ && app_->folderPreview_ &&
        data_ == &app_->dockFolderPopupWidget_)
    {
        const auto panel = app_->folderPreview_->inlineBounds.value_or(app_->popupRect_);
        const auto* motion = app_->GetCollectionPopupResizeTransition();
        preceding = app_->GetFolderPreviewNavigationRow(motion ? motion->Panel(panel) : panel).bounds;
    }
    return GetCategorizedTabsRect(true, &preceding, false);
}

static RECT FolderMappingTabSegment(RECT row, LONG left, int width, int inset)
{
    RECT segment{left, row.top, left + width, row.bottom};
    InflateRect(&segment, -inset, -inset);
    return segment;
}

static RECT ClipFolderMappingTab(RECT row, RECT segment)
{
    RECT visible{};
    IntersectRect(&visible, &row, &segment);
    return visible;
}

std::vector<std::wstring> FolderMapping::LibraryMemberOrder() const
{
    if (!data_ || !data_->libraryLocations) return {};
    if (libraryTabPress_ && libraryTabPress_->dragging &&
        libraryTabPress_->address == data_->FolderSourceAddress())
        return libraryTabPress_->order;
    std::vector<std::wstring> paths;
    paths.reserve(data_->libraryLocations->members.size());
    for (const auto& member : data_->libraryLocations->members)
        paths.push_back(member.path);
    const auto key = snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress());
    return snowdesktop::category_collection_rules::ResolveTabOrder(paths,
        app_->folderPreviewViews_.LibraryOrder(key));
}

FolderMapping::LibraryTabs FolderMapping::GetLibraryTabs(const std::vector<std::wstring>* order) const
{
    LibraryTabs result;
    result.bounds = GetLibraryTabsRect();
    if (IsRectEmpty(&result.bounds)) return result;
    const auto address = snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress());
    const auto paths = order ? *order : LibraryMemberOrder();
    for (const auto& path : paths)
    {
        const auto& members = data_->libraryLocations->members;
        const auto member = std::ranges::find(members, path, &snowdesktop::item_location::LibraryMember::path);
        if (member == members.end()) continue;
        auto label = app_->folderPreviewViews_.LibraryTabName(address, snowdesktop::shell_refresh::FolderKey(path));
        if (label.empty()) label = member->displayName.empty() ? path : member->displayName;
        result.tabs.push_back({path, std::move(label)});
    }
    std::vector<std::wstring> labels;
    labels.reserve(result.tabs.size());
    for (const auto& tab : result.tabs) labels.push_back(tab.label);
    const int viewport = result.bounds.right - result.bounds.left;
    const auto widths = BuildCategorizedTabWidths(labels, viewport);
    for (int width : widths) result.totalWidth += width;
    LONG left = result.bounds.left - std::clamp(libraryTabScroll_, 0, std::max(0, result.totalWidth - viewport));
    for (size_t i = 0; i < result.tabs.size(); ++i)
    {
        auto& tab = result.tabs[i];
        tab.layout = FolderMappingTabSegment(result.bounds, left, widths[i], Cu(2.0f));
        tab.visible = ClipFolderMappingTab(result.bounds, tab.layout);
        left += widths[i];
    }
    return result;
}

std::optional<std::wstring> FolderMapping::LibraryLocationAt(POINT point) const
{
    const auto bounds = GetLibraryTabsRect();
    if (!PtInRect(&bounds, point)) return std::nullopt;
    const auto layout = GetLibraryTabs();
    for (const auto& tab : layout.tabs)
        if (PtInRect(&tab.visible, point)) return tab.path;
    return std::nullopt;
}

bool FolderMapping::BindDirectoryDrop(RECT bounds, std::wstring_view member, Slot*& slot, HitRegion& region)
{
    slot = nullptr;
    region = HitRegion::Blocked;
    if (!data_ || IsRectEmpty(&bounds)) return true;
    const bool external = app_->dragDropController_.IsExternalDragActive();
    const auto sourcePaths = external ? app_->externalFileDropPaths_ : app_->dragSession_.SourceList().FilePaths();
    if (sourcePaths.empty() && !(external && app_->externalLuaFileDropAvailable_)) return true;

    const auto directory = member.empty() ? data_->sourceFolderPath : LibraryDestination(member);
    if (directory.empty() || app_->IsSelfContainedFolderDrop(sourcePaths, directory)) return true;
    const void* identity = data_;
    size_t index = 0;
    if (!member.empty())
    {
        const auto& members = data_->libraryLocations->members;
        const auto destination = std::ranges::find(members, member, &snowdesktop::item_location::LibraryMember::path);
        if (destination == members.end()) return true;
        index = static_cast<size_t>(destination - members.begin());
        identity = &*destination;
    }
    slot = app_->popupDragTarget_.BindHandoff(this, bounds, index,
        SlotFeedbackRole::Popup, identity, [&]() -> std::unique_ptr<Item> {
            if (member.empty()) return std::make_unique<ExternalFileItem>(directory);
            return std::make_unique<snowdesktop::LibraryLocationDropItem>(snowdesktop::LibraryLocationDrop{
                data_->id, data_->FolderSourceAddress(), std::wstring(member), directory});
        });
    region = HitRegion::Handoff;
    return true;
}

bool FolderMapping::HitTestLibraryLocationDrop(POINT point, Slot*& slot, HitRegion& region)
{
    const auto bounds = GetLibraryTabsRect();
    if (!PtInRect(&bounds, point)) return false;
    const auto layout = GetLibraryTabs();
    for (const auto& tab : layout.tabs)
        if (PtInRect(&tab.visible, point))
            return BindDirectoryDrop(tab.visible, tab.path, slot, region);
    slot = nullptr;
    region = HitRegion::Blocked;
    return true;
}

HitRegion FolderMapping::HitTestDrag(POINT point, Slot*& slot)
{
    HitRegion region{};
    if (HitTestLibraryLocationDrop(point, slot, region)) return region;
    return ScrollingItemWidget::HitTestDrag(point, slot);
}

std::wstring FolderMapping::LibraryDestination(std::wstring_view location) const
{
    if (!data_ || !data_->libraryLocations) return {};
    const auto& tabs = data_->libraryLocations->members;
    const auto member = std::ranges::find(tabs, location, &snowdesktop::item_location::LibraryMember::path);
    if (member == tabs.end()) return {};
    if (member->path == data_->sourceFolderPath)
        return data_->libraryFolderAvailable.value_or(member->available) ? member->path : std::wstring{};
    const auto cached = data_->inactiveLibraryFolders.find(snowdesktop::shell_refresh::FolderKey(member->path));
    const bool available = cached == data_->inactiveLibraryFolders.end() ? member->available
        : cached->second.available.value_or(member->available);
    return available ? member->path : std::wstring{};
}

bool FolderMapping::SelectLibraryLocation(std::wstring_view location)
{
    libraryDragPreview_.reset();
    return ChangeLibraryLocation(location, true);
}

bool FolderMapping::ChangeLibraryLocation(std::wstring_view location, bool save)
{
    if (!data_ || !data_->libraryLocations || location.empty()) return false;
    const std::wstring path(location);
    const bool changed = data_->sourceFolderPath != path;
    if (!app_->BindLibraryContentFolder(*data_, path, save)) return false;
    if (changed)
    {
        InvalidateFilterCache();
    }
    return true;
}

bool FolderMapping::PreviewLibraryLocation(std::wstring_view location)
{
    if (!data_ || !data_->libraryLocations || data_->activeLibraryLocation == location) return false;
    if (!libraryDragPreview_)
        libraryDragPreview_ = LibraryDragPreview{data_->FolderSourceAddress(), data_->sourceFolderPath,
            data_ == &app_->dockFolderPopupWidget_ ? app_->popupScrollOffset_ : data_->scrollOffset,
            GetFolderSearchScrollOffset()};
    if (!ChangeLibraryLocation(location, false)) return false;
    app_->InvalidateWidgetControls(*this);
    return true;
}

bool FolderMapping::RestoreLibraryLocationAfterDrag()
{
    if (!libraryDragPreview_) return false;
    const auto previous = std::exchange(libraryDragPreview_, std::nullopt);
    if (!data_ || data_->FolderSourceAddress() != previous->address ||
        !ChangeLibraryLocation(previous->location, false)) return false;
    data_->scrollOffset = previous->scroll;
    if (data_ == &app_->dockFolderPopupWidget_) app_->popupScrollOffset_ = previous->scroll;
    if (IsSearchActive()) SetFolderSearchScrollOffset(previous->searchScroll);
    app_->InvalidateWidgetControls(*this);
    return true;
}

void FolderMapping::KeepLibraryLocationAfterDrag()
{
    if (libraryDragPreview_ && data_ && data_->FolderSourceAddress() == libraryDragPreview_->address)
        SelectLibraryLocation(data_->activeLibraryLocation);
}

void FolderMapping::AcceptLibraryLocationDrop(DesktopApp& app, const snowdesktop::LibraryLocationDrop& drop)
{
    const auto select = [&](FolderMapping& view) {
        const auto* widget = view.GetWidgetData();
        return widget && widget->id == drop.viewId && widget->FolderSourceAddress() == drop.address &&
            view.SelectLibraryLocation(drop.location);
    };
    if (app.dockFolderPopupContainer_ && select(*app.dockFolderPopupContainer_))
    {
        app.InvalidateWidgetControls(*app.dockFolderPopupContainer_);
        return;
    }
    for (const auto& container : app.containers_)
    {
        if (auto* group = dynamic_cast<FileGroup*>(container.get()); group && group->WithHostedLibraryView(select))
        {
            group->InvalidateHostedView();
            app.InvalidateWidgetControls(*group);
            return;
        }
        if (auto* view = dynamic_cast<FolderMapping*>(container.get()); view && select(*view))
        {
            app.InvalidateWidgetControls(*view);
            return;
        }
    }
}

void FolderMapping::DrawLibraryTabs(ID2D1DeviceContext* context)
{
    const auto layout = GetLibraryTabs();
    if (IsRectEmpty(&layout.bounds)) return;
    const int scroll = snowdesktop::collection_group_rules::ClampIndependentTabScroll(
        libraryTabScroll_, layout.totalWidth, layout.bounds.right - layout.bounds.left);
    const snowdesktop::ScrollContentClip clip(context, libraryTabFadeCache_, layout.bounds, scroll,
        layout.totalWidth, static_cast<float>(Cu(16.0f)), snowdesktop::ScrollContentAxis::Horizontal);
    for (const auto& tab : layout.tabs)
    {
        if (IsRectEmpty(&tab.visible)) continue;
        const bool hovered = IsPreviewInteractive() && PtInRect(&tab.visible, GetRenderPointer());
        DrawCategorizedTab(context, tab.visible, tab.layout, tab.label,
            data_->activeLibraryLocation == tab.path, hovered,
            snowdesktop::widget_chrome_rules::UsesCategorizedControlAccentOutline(
                app_->keyboardNavVisualFocus_, focusedLibraryLocation_ == tab.path));
    }
}

bool FolderMapping::BeginLibraryTabPress(POINT point)
{
    auto location = LibraryLocationAt(point);
    if (!location || !data_) return false;
    if (!SelectLibraryLocation(*location)) return false;
    ClearLibraryTabFocus();
    const auto order = LibraryMemberOrder();
    libraryTabPress_ = LibraryTabPress{data_->FolderSourceAddress(), std::move(*location), point, order, order};
    return true;
}

bool FolderMapping::UpdateLibraryTabDrag(POINT point)
{
    if (!libraryTabPress_ || !data_) return false;
    auto& press = *libraryTabPress_;
    const RECT bounds = GetLibraryTabsRect();
    press.inside = press.address == data_->FolderSourceAddress() && PtInRect(&bounds, point);
    if (!press.dragging)
    {
        if (std::abs(point.x - press.point.x) < GetSystemMetrics(SM_CXDRAG) &&
            std::abs(point.y - press.point.y) < GetSystemMetrics(SM_CYDRAG)) return false;
        press.dragging = true;
    }
    if (!press.inside || press.path.empty()) return false;
    // A displaced label must not change the drag trigger under the pointer.
    const auto original = GetLibraryTabs(&press.originalOrder);
    const auto target = std::ranges::find_if(original.tabs,
        [&](const auto& tab) { return PtInRect(&tab.visible, point); });
    if (target == original.tabs.end()) return false;
    auto order = press.originalOrder;
    snowdesktop::category_collection_rules::MoveTab(order, press.path, target->path);
    if (order == press.order) return false;
    press.order = std::move(order);
    return true;
}

void FolderMapping::EndLibraryTabPress(bool commit)
{
    if (!libraryTabPress_) return;
    auto press = std::exchange(libraryTabPress_, std::nullopt);
    if (!commit || !press->inside || !data_ || data_->FolderSourceAddress() != press->address) return;
    if (press->dragging)
    {
        if (press->path.empty()) return;
        const auto current = LibraryMemberOrder();
        if (std::find(current.begin(), current.end(), press->path) == current.end()) return;
        auto order = snowdesktop::category_collection_rules::ResolveTabOrder(current, press->order);
        if (order != current) SaveLibraryMemberOrder(std::move(order));
        EnsureLibraryTabVisible(press->path);
    }
}

bool FolderMapping::SaveLibraryMemberOrder(std::vector<std::wstring> order)
{
    const auto key = snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress());
    if (!app_->folderPreviewViews_.SetLibraryOrder(key, std::move(order)))
    {
        MessageBeep(MB_ICONWARNING);
        return false;
    }
    app_->InvalidateLibraryTabViews(key);
    return true;
}

void FolderMapping::EnsureLibraryTabVisible(std::wstring_view location)
{
    const auto layout = GetLibraryTabs();
    const auto target = std::ranges::find_if(layout.tabs, [&](const auto& tab) { return tab.path == location; });
    if (target == layout.tabs.end()) return;
    const int viewport = layout.bounds.right - layout.bounds.left;
    if (target->layout.left < layout.bounds.left)
        libraryTabScroll_ -= layout.bounds.left - target->layout.left;
    else if (target->layout.right > layout.bounds.right)
        libraryTabScroll_ += target->layout.right - layout.bounds.right;
    libraryTabScroll_ = std::clamp(libraryTabScroll_, 0, std::max(0, layout.totalWidth - viewport));
}

bool FolderMapping::FocusLibraryTabs(bool fromFiles)
{
    if (IsRectEmptyRect(GetLibraryTabsRect())) return false;
    SetSearchFocused(false);
    focusedLibraryCategory_.reset();
    focusedLibraryLocation_ = data_->activeLibraryLocation;
    const auto& categories = GetVisibleCategoryIds();
    if (fromFiles && data_->showFileCategories && !IsSearchActive() && !categories.empty())
    {
        focusedLibraryLocation_.reset();
        focusedLibraryCategory_ = CachedActiveCategoryId();
        const auto current = std::ranges::find(categories, *focusedLibraryCategory_);
        EnsureCategoryTabVisible(static_cast<size_t>(current - categories.begin()));
    }
    else EnsureLibraryTabVisible(*focusedLibraryLocation_);
    app_->InvalidateWidgetControls(*this);
    return true;
}

void FolderMapping::ClearLibraryTabFocus()
{
    if (!HasLibraryTabFocus()) return;
    focusedLibraryLocation_.reset();
    focusedLibraryCategory_.reset();
    app_->InvalidateWidgetControls(*this);
}

bool FolderMapping::OpenLibraryTabContextMenu(POINT point, POINT screenPoint, const std::wstring& ownerId)
{
    const auto layout = GetLibraryTabs();
    for (const auto& tab : layout.tabs)
        if (PtInRect(&tab.visible, point))
        {
            app_->ShowLibraryTabContextMenu(screenPoint, tab.visible,
                snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress()),
                tab.path, tab.label, ownerId);
            return true;
        }
    return false;
}

bool FolderMapping::HandleLibraryTabKey(WPARAM key, bool shift, bool repeated, const std::wstring& ownerId)
{
    if (!HasLibraryTabFocus()) return false;
    const auto layout = GetLibraryTabs();
    if (layout.tabs.empty())
    {
        ClearLibraryTabFocus();
        return false;
    }
    const auto& categories = GetVisibleCategoryIds();
    const bool visibleCategories = data_->showFileCategories && !IsSearchActive() && !categories.empty();
    if (key == VK_DOWN || key == VK_UP || key == VK_TAB)
    {
        const bool backward = key == VK_UP || (key == VK_TAB && shift);
        if (focusedLibraryCategory_ && backward)
            return FocusLibraryTabs();
        if (focusedLibraryLocation_ && !backward && visibleCategories)
        {
            focusedLibraryLocation_.reset();
            focusedLibraryCategory_ = CachedActiveCategoryId();
            const auto next = std::ranges::find(categories, *focusedLibraryCategory_);
            EnsureCategoryTabVisible(static_cast<size_t>(next - categories.begin()));
            app_->InvalidateWidgetControls(*this);
            return true;
        }
        if (backward)
        {
            ClearLibraryTabFocus();
            if (IsRectEmptyRect(GetSearchBoxRect())) return false;
            app_->PrepareWidgetSearchFocus(*this, false);
            app_->UpdateHostInputImePosition();
            return true;
        }
        if (GetSlotCount() == 0) return true;
        ClearLibraryTabFocus();
        if (data_ == &app_->dockFolderPopupWidget_)
            return app_->SelectDockFolderPopupKeyboardItem(0);
        if (auto* item = GetMemberItem(0))
        {
            item->SetSelected(true);
            app_->SyncKeyboardNavFromSelection();
            app_->InvalidateWidgetControls(*this);
        }
        return true;
    }
    if (focusedLibraryCategory_)
    {
        if (!visibleCategories) return FocusLibraryTabs();
        const auto current = std::ranges::find(categories, *focusedLibraryCategory_);
        size_t category = current == categories.end() ? 0 : static_cast<size_t>(current - categories.begin());
        switch (key)
        {
        case VK_LEFT: if (category > 0) --category; break;
        case VK_RIGHT: if (category + 1 < categories.size()) ++category; break;
        case VK_RETURN:
        case VK_SPACE: break;
        default: return false;
        }
        focusedLibraryCategory_ = categories[category];
        if (!repeated || (key != VK_RETURN && key != VK_SPACE))
        {
            data_->activeCategoryId = *focusedLibraryCategory_;
            data_->scrollOffset = 0;
            if (data_ == &app_->dockFolderPopupWidget_) app_->popupScrollOffset_ = 0;
            InvalidateFilterCache();
            EnsureCategoryTabVisible(category);
            app_->InvalidateWidgetControls(*this);
        }
        return true;
    }
    const auto focused = std::ranges::find(layout.tabs, *focusedLibraryLocation_, &LibraryTab::path);
    size_t index = focused == layout.tabs.end() ? 0 : static_cast<size_t>(focused - layout.tabs.begin());
    switch (key)
    {
    case VK_LEFT: if (index > 0) --index; break;
    case VK_RIGHT: if (index + 1 < layout.tabs.size()) ++index; break;
    case VK_HOME: index = 0; break;
    case VK_END: index = layout.tabs.size() - 1; break;
    case VK_RETURN:
    case VK_SPACE:
        return true;
    case VK_F2:
        if (!repeated)
            app_->BeginLibraryTabRename(snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress()),
                layout.tabs[index].path, layout.tabs[index].label, layout.tabs[index].visible, ownerId);
        return true;
    case VK_F10:
    case VK_APPS:
        if (key == VK_F10 && !shift) return false;
        if (repeated) return true;
        {
            const auto& tab = layout.tabs[index];
            if (IsRectEmpty(&tab.visible)) return true;
            POINT anchor{tab.visible.left, tab.visible.bottom};
            ClientToScreen(app_->hwnd_, &anchor);
            app_->ShowLibraryTabContextMenu(anchor, tab.visible,
                snowdesktop::shell_refresh::FolderKey(data_->FolderSourceAddress()), tab.path, tab.label, ownerId);
        }
        return true;
    default:
        return false;
    }
    focusedLibraryLocation_ = layout.tabs[index].path;
    const bool changed = data_->activeLibraryLocation != *focusedLibraryLocation_ &&
        SelectLibraryLocation(*focusedLibraryLocation_);
    EnsureLibraryTabVisible(*focusedLibraryLocation_);
    app_->InvalidateWidgetControls(*this);
    if (changed && data_ == &app_->dockFolderPopupWidget_) app_->RefreshDockFolderPopupGeometry();
    return true;
}

static RECT FolderMappingTabsRect(const FolderMapping* widget, bool reserveWhileLoading = false)
{
    const auto* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data || (data->folderEntries.empty() && !reserveWhileLoading)) return {};
    auto locations = widget->GetLibraryTabsRect();
    if (!IsRectEmpty(&locations)) locations.bottom -= widget->Cu(2.0f);
    return widget->GetCategorizedTabsRect(
        data->showFileCategories && !widget->IsSearchActive(),
        IsRectEmpty(&locations) ? nullptr : &locations);
}

RECT FolderMapping::GetContentViewportRect() const
{
    namespace popup = snowdesktop::collection_popup_layout;
    const bool hostedPopup = IsPopupHosted() && !IsInlinePreview();
    const bool topTitleBar = UsesTopTitleBar();
    RECT body = hostedPopup ? popup::ResolveHostedContentRect(GetBodyRect(), GetCellScale())
        : snowdesktop::storage_title_bar::InsetContent(
        GetBodyRect(), topTitleBar, Cu(4.0f), Cu(8.0f), Cu(4.0f));
    LONG contentBottom = GetScrollContentBottom();
    // The top-title inline frame already ends at the host's content boundary.
    if (!(IsInlinePreview() && topTitleBar))
        contentBottom = std::min<LONG>(body.bottom + Cu(4.0f), contentBottom);
    body.bottom = std::max(body.top, contentBottom);
    if (IsRectEmptyRect(body)) return {};
    bool reserveTabs = hostedPopup && data_ && data_->libraryLocations &&
        !data_->libraryLocations->members.empty();
    if (!reserveTabs && hostedPopup && app_ && data_ && data_->folderEntries.empty() &&
        data_->showFileCategories && !IsSearchActive())
    {
        // Measure the same tab row before an asynchronous listing can draw its labels.
        if (data_ == &app_->dockFolderPopupWidget_)
            reserveTabs = !app_->folderPreview_ && app_->dockFolderPopupLoading_;
        else if (!GetPreviewScene() && !data_->sourceFolderPath.empty())
        {
            const auto key = snowdesktop::shell_refresh::FolderKey(data_->sourceFolderPath);
            reserveTabs = app_->initialShellReadPending_ || app_->folderReadsPending_.contains(key) ||
                app_->folderReadDelivery_.Contains(key) || app_->folderReadRetries_.Contains(key);
        }
    }
    RECT tabs = FolderMappingTabsRect(this, reserveTabs);
    if (IsRectEmpty(&tabs)) tabs = GetLibraryTabsRect();
    const RECT search = GetSearchBoxRect();
    body.top = static_cast<LONG>(
        snowdesktop::collection_group_rules::ResolveCategorizedContentTop(
            body.top, body.bottom,
            !IsRectEmptyRect(tabs), tabs.bottom,
            !IsRectEmptyRect(search), search.bottom,
            GetCategorizedTabRowOffset(), Cu(GetCategorizedTabRowPitch()),
            hostedPopup ? Cu(popup::kControlGapCu) - Cu(popup::kTabSegmentInsetCu) : Cu(8.0f),
            Cu(hostedPopup ? popup::kControlGapCu : 4.0f)));
    return ApplyDetailsHeaderToViewport(body);
}

void FolderMapping::EnsureCategorySnapshot() const
{
    if (!data_ || !app_) return;

    if (categorySnapshotValid_ && snowdesktop::folder_mapping_rules::PathsMatch(
            data_->folderEntries, categorySnapshotPaths_,
            [](const auto& entry) -> const std::wstring& { return entry.fullPath; }))
        return;

    categorySnapshotPaths_.clear();
    categorySnapshotPaths_.reserve(data_->folderEntries.size());
    for (const auto& entry : data_->folderEntries)
        categorySnapshotPaths_.push_back(entry.fullPath);
    entryIndicesByCategory_.clear();
    visibleCategoryIds_.clear();
    visibleEntryIndices_.clear();
    visibleEntriesCategory_.clear();
    visibleEntriesSearch_.clear();
    visibleEntriesDateHeaders_ = false;
    dateLayoutCache_.clear();
    dateLayoutSource_.clear();

    auto& allEntries = entryIndicesByCategory_[L"all"];
    allEntries.reserve(data_->folderEntries.size());
    for (size_t i = 0; i < data_->folderEntries.size(); ++i)
    {
        const auto& entry = data_->folderEntries[i];
        allEntries.push_back(i);
        entryIndicesByCategory_[FolderEntryCategoryId(
            entry, app_->GetCategorySettings())].push_back(i);
    }

    for (const auto& categoryId : GetCategoryTabOrder())
    {
        auto it = entryIndicesByCategory_.find(categoryId);
        if (it != entryIndicesByCategory_.end() && !it->second.empty())
            visibleCategoryIds_.push_back(categoryId);
    }
    categorySnapshotValid_ = true;
}

void FolderMapping::InvalidateFilterCache()
{
    categorySnapshotValid_ = false;
    categorySnapshotPaths_.clear();
    entryIndicesByCategory_.clear();
    visibleCategoryIds_.clear();
    visibleEntryIndices_.clear();
    visibleEntriesCategory_.clear();
    visibleEntriesSearch_.clear();
    visibleEntriesDateHeaders_ = false;
    dateLayoutCache_.clear();
    dateLayoutSource_.clear();
    InvalidateSlots();
}

std::wstring FolderMapping::CachedActiveCategoryId() const
{
    if (!data_) return L"";
    EnsureCategorySnapshot();
    if (data_->showFileCategories &&
        std::find(visibleCategoryIds_.begin(), visibleCategoryIds_.end(),
            data_->activeCategoryId) != visibleCategoryIds_.end())
        return data_->activeCategoryId;
    return visibleCategoryIds_.empty() ? L"" : visibleCategoryIds_.front();
}

bool FolderMapping::RevealAllForMemberDrop(const DragSourceList& sources, bool fileBacked)
{
    if (!data_ || !app_ || !data_->showFileCategories || IsSearchActive()) return false;
    const auto category = CachedActiveCategoryId();
    if (category.empty() || category == L"all") return false;

    // The only in-memory move into a mapping comes from the same folder.
    if (!fileBacked && std::all_of(sources.entries.begin(), sources.entries.end(), [&](const auto& entry) {
        return entry.memberIndex < data_->folderEntries.size() &&
            FolderEntryCategoryId(data_->folderEntries[entry.memberIndex], app_->GetCategorySettings()) == category;
    })) return false;

    data_->activeCategoryId = L"all";
    data_->scrollOffset = 0;
    InvalidateSlots();
    EnsureCategoryTabVisible(
        std::find(visibleCategoryIds_.begin(), visibleCategoryIds_.end(), L"all") - visibleCategoryIds_.begin());
    return true;
}

const std::vector<size_t>& FolderMapping::GetVisibleEntryIndices() const
{
    static const std::vector<size_t> empty;
    if (!data_ || !app_) return empty;
    EnsureCategorySnapshot();

    const std::wstring categoryId =
        SearchAllCategories() && IsSearchActive()
            ? L"all"
            : (data_->showFileCategories
                ? CachedActiveCategoryId()
                : L"all");
    const std::wstring query = data_->showSearchBox ? searchText_ : L"";
    if (categoryId == visibleEntriesCategory_ &&
        query == visibleEntriesSearch_ &&
        data_->dateHeaders == visibleEntriesDateHeaders_)
        return visibleEntryIndices_;

    visibleEntryIndices_.clear();
    visibleEntriesCategory_ = categoryId;
    visibleEntriesSearch_ = query;
    visibleEntriesDateHeaders_ = data_->dateHeaders;

    auto it = entryIndicesByCategory_.find(categoryId.empty() ? L"all" : categoryId);
    if (it == entryIndicesByCategory_.end())
        return visibleEntryIndices_;
    for (size_t entryIndex : it->second)
    {
        if (entryIndex >= data_->folderEntries.size()) continue;
        if (query.empty() ||
            NameMatchesQuery(data_->folderEntries[entryIndex].name, query))
            visibleEntryIndices_.push_back(entryIndex);
    }
    if (data_->dateHeaders && query.empty())
    {
        if (data_->contentSortColumn ==
            snowdesktop::list_detail_rules::Column::None)
        {
            std::stable_sort(visibleEntryIndices_.begin(),
                visibleEntryIndices_.end(), [this](size_t lhs, size_t rhs) {
                    return _wcsicmp(
                        data_->folderEntries[lhs].DisplayName().c_str(),
                        data_->folderEntries[rhs].DisplayName().c_str()) < 0;
                });
        }
        const bool reverseGroups =
            data_->contentSortColumn ==
                snowdesktop::list_detail_rules::Column::Modified &&
            data_->contentSortAscending;
        std::stable_sort(visibleEntryIndices_.begin(), visibleEntryIndices_.end(),
            [this, reverseGroups](size_t lhs, size_t rhs)
            {
                if (lhs >= data_->folderEntries.size() ||
                    rhs >= data_->folderEntries.size())
                    return lhs < rhs;
                const FolderEntry& left = data_->folderEntries[lhs];
                const FolderEntry& right = data_->folderEntries[rhs];
                size_t leftRank = FolderEntryDateGroupRank(left);
                size_t rightRank = FolderEntryDateGroupRank(right);
                if (leftRank != rightRank)
                    return reverseGroups
                        ? leftRank > rightRank
                        : leftRank < rightRank;
                return false;
            });
    }
    return visibleEntryIndices_;
}

const std::vector<std::wstring>&
FolderMapping::GetVisibleCategoryIds() const
{
    static const std::vector<std::wstring> empty;
    if (!data_ || !app_) return empty;
    EnsureCategorySnapshot();
    return visibleCategoryIds_;
}

size_t FolderMapping::CategoryEntryCount(const std::wstring& categoryId) const
{
    EnsureCategorySnapshot();
    const auto entries = entryIndicesByCategory_.find(categoryId);
    return entries == entryIndicesByCategory_.end() ? 0 : entries->second.size();
}

const CategorySettings& FolderMapping::GetCategorySettingsForDisplay() const
{
    return app_->GetCategorySettings();
}

static std::wstring FolderMappingTabDisplayText(
    FolderMapping* widget, const std::wstring& categoryId)
{
    if (!widget || !widget->GetApp()) return categoryId;
    widget->GetVisibleEntryIndices();
    const CategorySettings& settings =
        widget->GetCategorySettingsForDisplay();
    std::wstring label =
        GetCategoryLabel(settings, categoryId);
    if (!widget->ShowCategoryTabItemCounts())
        return label;
    return label + L" " + std::to_wstring(widget->CategoryEntryCount(categoryId));
}

static std::vector<int> FolderMappingTabWidths(
    FolderMapping* widget, int availableWidth)
{
    if (!widget) return {};
    widget->GetVisibleEntryIndices();
    DesktopWidget* data = widget->GetWidgetData();
    if (!data) return {};

    const CategorySettings& settings =
        widget->GetCategorySettingsForDisplay();
    std::vector<std::wstring> labels;
    for (const auto& categoryId : widget->GetVisibleCategoryIds())
    {
        std::wstring label = GetCategoryLabel(settings, categoryId);
        if (widget->ShowCategoryTabItemCounts())
            label += L" " + std::to_wstring(widget->CategoryEntryCount(categoryId));
        labels.push_back(std::move(label));
    }
    return widget->BuildCategorizedTabWidths(
        labels, availableWidth);
}

static int FolderMappingTabTotalWidth(const std::vector<int>& widths)
{
    int total = 0;
    for (int width : widths)
        total += width;
    return total;
}

static RECT FolderMappingTabLayoutRect(
    FolderMapping* widget, size_t index)
{
    if (!widget) return {};
    widget->GetVisibleEntryIndices();
    DesktopWidget* data = widget->GetWidgetData();
    if (!data) return {};

    const auto& categories = widget->GetVisibleCategoryIds();
    if (index >= categories.size()) return {};

    RECT tabsRect = FolderMappingTabsRect(widget);
    if (IsRectEmptyRect(tabsRect)) return {};
    std::vector<int> widths =
        FolderMappingTabWidths(widget, tabsRect.right - tabsRect.left);
    if (index >= widths.size()) return {};
    int maxScroll = std::max(0,
        FolderMappingTabTotalWidth(widths) -
        static_cast<int>(tabsRect.right - tabsRect.left));
    int startX = tabsRect.left -
        std::clamp(data->tabScrollOffset, 0, maxScroll);
    for (size_t i = 0; i < index; ++i)
        startX += widths[i];
    return FolderMappingTabSegment(tabsRect, startX, widths[index], widget->Cu(2.0f));
}

static RECT FolderMappingTabRect(
    FolderMapping* widget, size_t index)
{
    return ClipFolderMappingTab(FolderMappingTabsRect(widget), FolderMappingTabLayoutRect(widget, index));
}

void FolderMapping::SetInlinePreviewFrame(const RECT& frame)
{
    if (!inlinePreview_) InvalidateSlots();
    inlinePreview_ = true;
    SetPopupFrame(&frame);
}

void FolderMapping::ApplyMarqueeSelection(const RECT& contentRect)
{
    if (UsesFolderSearch()) { ApplyFolderSearchMarquee(contentRect); return; }
    if (!data_)
        return;

    for (auto& entry : data_->folderEntries)
        entry.selected = false;

    const auto& visibleEntries = GetVisibleEntryIndices();
    const int scroll = GetScrollOffset();
    const auto& pending = PendingFileLayout();
    for (size_t i = 0; i < visibleEntries.size(); ++i)
    {
        const auto position = pending.Member(i);
        if (!position) continue;
        RECT itemRect = FolderMappingItemRect(this, *position);
        OffsetRect(&itemRect, 0, scroll);
        size_t entryIndex = visibleEntries[i];
        if (entryIndex < data_->folderEntries.size())
            data_->folderEntries[entryIndex].selected =
                RectsIntersect(itemRect, contentRect);
    }
}

/**
 * @brief 获取映射文件夹图标模式下每个单元格的高度
 * @param widget FolderMapping 组件指针
 * @return 单元格高度（像素），失败时返回最小单元格高度 kMinCellHeight
 */
static snowdesktop::widget_item_layout::Layout FolderMappingLocalLayout(
    FolderMapping* widget)
{
    if (!widget || !widget->GetApp() || !widget->GetWidgetData())
        return {};
    DesktopWidget* data = widget->GetWidgetData();
    const RECT content = widget->GetContentViewportRect();
    const auto metrics = widget->GetItemVisualMetrics();
    const auto spacing = widget->GetScrollingIconSpacing();
    if (data->listMode)
        return snowdesktop::widget_item_layout::ResolveList(
            content,
            std::max(widget->GetListRowHeight(),
                metrics.minimumListHeight), widget->GetListSpacing(), snowdesktop::list_detail_rules::ListColumns(*data));
    return snowdesktop::widget_item_layout::ResolveGrid(
        content, widget->IsPopupHosted() && !widget->IsInlinePreview()
            ? snowdesktop::collection_popup_layout::ResolveGridColumnCount(
                content.right - content.left, metrics.minimumGridWidth)
            : std::max(1, data->ViewSpan().columns), 0,
        metrics.minimumGridWidth, metrics.minimumGridHeight,
        spacing);
}

void FolderMapping::EnsureDateLayout() const
{
    if (!data_ || !data_->dateHeaders || IsSearchActive())
    {
        dateLayoutCache_.clear();
        dateLayoutSource_.clear();
        return;
    }

    const auto& members = GetVisibleEntryIndices();
    const auto& pending = PendingFileLayout();
    const auto itemLayout = FolderMappingLocalLayout(
        const_cast<FolderMapping*>(this));
    const int currentItemHeight = itemLayout.vertical.cell +
        itemLayout.vertical.gap;
    if (dateLayoutSource_ == members && dateLayoutHidden_ == pending.hidden &&
        std::equal(dateLayoutBoundaries_.begin(), dateLayoutBoundaries_.end(), pending.gaps.begin(), pending.gaps.end(),
            [](size_t index, const auto& gap) { return index == gap.boundary; }) &&
        dateLayoutListMode_ == data_->listMode &&
        dateLayoutItemHeight_ == currentItemHeight &&
        itemLayout.horizontal.count == dateLayoutColumns_ &&
        !dateLayoutCache_.empty())
        return;

    dateLayoutCache_.clear();
    dateLayoutSource_ = members;
    dateLayoutHidden_ = pending.hidden;
    dateLayoutBoundaries_.clear();
    for (const auto& gap : pending.gaps) dateLayoutBoundaries_.push_back(gap.boundary);
    std::vector<size_t> projected;
    const bool shifted = !pending.hidden.empty() || !pending.gaps.empty();
    if (shifted)
    {
        projected.resize(pending.Count(members.size()), data_->folderEntries.size());
        for (size_t i = 0; i < members.size(); ++i)
            if (const auto position = pending.Member(i)) projected[*position] = members[i];
        for (const auto& gap : pending.gaps)
            if (!members.empty()) projected[gap.position] = members[std::min(gap.boundary, members.size() - 1)];
    }
    const auto& visibleEntries = shifted ? projected : members;
    dateLayoutListMode_ = data_->listMode;
    dateLayoutItemHeight_ = currentItemHeight;
    dateLayoutColumns_ = itemLayout.horizontal.count;
    if (visibleEntries.empty()) return;

    const int headerHeight = data_->listMode ? Cu(28.0f) : Cu(36.0f);
    LONG y = 0;
    size_t groupStart = 0;
    std::wstring previousGroup;
    for (size_t i = 0; i <= visibleEntries.size(); ++i)
    {
        std::wstring currentGroup;
        if (i < visibleEntries.size() &&
            visibleEntries[i] < data_->folderEntries.size())
            currentGroup =
                FolderEntryDateGroupId(data_->folderEntries[visibleEntries[i]]);

        if (i == visibleEntries.size() ||
            (i > groupStart && currentGroup != previousGroup))
        {
            size_t groupCount = i - groupStart;
            if (groupCount > 0)
            {
                DateLayoutSegment header;
                header.isHeader = true;
                header.label = FolderEntryDateGroupLabel(previousGroup);
                header.y = y;
                header.height = headerHeight;
                dateLayoutCache_.push_back(header);
                y += headerHeight;

                DateLayoutSegment items;
                items.firstItemIndex = groupStart;
                items.itemCount = groupCount;
                items.y = y;
                items.height = static_cast<LONG>(
                    snowdesktop::widget_item_layout::ContentHeight(
                        itemLayout, groupCount));
                dateLayoutCache_.push_back(items);
                y += items.height;
            }
            groupStart = i;
        }
        if (i < visibleEntries.size())
            previousGroup = currentGroup;
    }
}

/**
 * @brief 计算映射文件夹所有条目占用的总内容高度
 * @param widget    FolderMapping 组件指针
 * @param itemCount 条目数量
 * @return 总内容高度（像素）。列表模式下每行 38 像素；
 *         图标模式下按列数计算行数乘以单元格高度并计入自适应间距
 */
static int FolderMappingContentHeight(FolderMapping* widget, size_t itemCount)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data) return 0;
    if (data->dateHeaders && !widget->IsSearchActive())
    {
        widget->EnsureDateLayout();
        const auto& segments = widget->GetDateLayoutCache();
        return segments.empty()
            ? 0
            : static_cast<int>(segments.back().y + segments.back().height);
    }
    return snowdesktop::widget_item_layout::ContentHeight(
        FolderMappingLocalLayout(widget), widget->PendingFileLayout().Count(itemCount));
}

/**
 * @brief 计算映射文件夹在垂直方向上的最大滚动偏移量
 * @param widget FolderMapping 组件指针
 * @return 最大滚动偏移量（像素），确保内容底部能够滚动到可视区域底部
 */
static int FolderMappingMaxScrollOffset(FolderMapping* widget)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data) return 0;
    const RECT content = widget->GetContentViewportRect();
    int contentHeight = std::max<int>(1, content.bottom - content.top);
    return std::max(0, FolderMappingContentHeight(
        widget, widget->GetVisibleEntryIndices().size()) -
        contentHeight);
}

/**
 * @brief 根据线性索引计算文件夹条目的绘制矩形区域
 * @param widget      FolderMapping 组件指针
 * @param linearIndex 条目在线性列表中的序号
 * @return 条目所占的 RECT。列表模式下为单行水平条；
 *         图标模式下按网格列数计算行列位置
 */
static RECT FolderMappingItemRect(FolderMapping* widget, size_t linearIndex)
{
    DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
    if (!data) return {};
    const RECT content = widget->GetContentViewportRect();
    const auto layout = FolderMappingLocalLayout(widget);
    int scroll = widget->GetScrollOffset();
    if (data->dateHeaders && !widget->IsSearchActive())
    {
        widget->EnsureDateLayout();
        const auto& segments = widget->GetDateLayoutCache();
        const FolderMapping::DateLayoutSegment* itemSegment = nullptr;
        for (const auto& segment : segments)
        {
            if (segment.isHeader) continue;
            if (linearIndex >= segment.firstItemIndex &&
                linearIndex < segment.firstItemIndex + segment.itemCount)
            {
                itemSegment = &segment;
                break;
            }
        }
        if (!itemSegment && linearIndex >= widget->PendingFileLayout().Count(widget->GetVisibleEntryIndices().size()))
        {
            for (auto it = segments.rbegin(); it != segments.rend(); ++it)
            {
                if (!it->isHeader)
                {
                    itemSegment = &*it;
                    break;
                }
            }
        }
        if (itemSegment)
        {
            size_t localIndex = linearIndex - itemSegment->firstItemIndex;
            RECT rect = snowdesktop::widget_item_layout::ItemRect(
                layout, localIndex, scroll);
            OffsetRect(&rect, 0, itemSegment->y);
            return rect;
        }
    }
    (void)content;
    return snowdesktop::widget_item_layout::ItemRect(
        layout, linearIndex, scroll);
}

/**
 * @brief 获取指定索引位置的槽位条目对象
 * @param idx 条目索引
 * @return 指向 Item 的指针，若索引无效则返回 nullptr
 *
 * 创建 FolderEntryIcon 作为条目图标并缓存到 slotItemCache_ 中，
 * 确保在槽位重建期间对象生命周期有效。
 */
Item* FolderMapping::GetSlotItem(size_t idx) const
{
    if (UsesFolderSearch()) return FolderSearchItem(idx, false);
    if (!data_ || idx >= data_->folderEntries.size()) return nullptr;
    if (auto* scene = GetPreviewScene())
    {
        FolderEntry* sample = scene->FindFolderEntry(
            data_->folderEntries[idx].fullPath);
        if (!sample) return nullptr;
        auto icon = std::make_unique<FolderEntryIcon>(
            sample,
            const_cast<FolderMapping*>(this), app_);
        Item* result = icon.get();
        slotItemCache_.push_back(std::move(icon));
        return result;
    }
    auto icon = std::make_unique<FolderEntryIcon>(&data_->folderEntries[idx],
        const_cast<FolderMapping*>(this), app_);
    Item* result = icon.get();
    slotItemCache_.push_back(std::move(icon));
    return result;
}

/**
 * @brief 构建当前可见的槽位列表
 * @return 槽位独占指针的向量
 *
 * 遍历所有文件夹条目（及可选的末尾空槽位），计算每个条目
 * 在内容区域中的矩形位置，跳过完全不可见的条目以优化性能。
 */
std::vector<std::unique_ptr<Slot>> FolderMapping::BuildSlots()
{
    if (!IsSingleCellPresentation() && UsesFolderSearch()) return BuildFolderSearchSlots();
    if (IsSingleCellPresentation()) return {};
    slotItemCache_.clear();

    std::vector<std::unique_ptr<Slot>> slots;
    if (!data_ || !app_) return slots;

    const auto& visibleEntries = GetVisibleEntryIndices();
    size_t total = IncludeTrailingEmptySlot()
        ? visibleEntries.size() + 1
        : visibleEntries.size();

    const RECT content = GetContentViewportRect();
    const int visibleHeight = std::max<int>(
        1, content.bottom - content.top);
    const int scroll = GetScrollOffset();

    std::vector<size_t> visibleSlotIndices;
    const auto localLayout = FolderMappingLocalLayout(this);
    if (data_->dateHeaders && !IsSearchActive())
    {
        EnsureDateLayout();
        const LONG visibleTop = scroll;
        const LONG visibleBottom = scroll + visibleHeight;
        for (const auto& segment : dateLayoutCache_)
        {
            if (segment.isHeader ||
                segment.y + segment.height <= visibleTop ||
                segment.y >= visibleBottom)
                continue;

            const auto localRange = snowdesktop::widget_item_layout::
                VisibleRange(localLayout, segment.itemCount,
                    scroll - static_cast<int>(segment.y), visibleHeight);
            const auto range = PendingFileLayout().ModelRange(
                {segment.firstItemIndex + localRange.first, segment.firstItemIndex + localRange.second},
                visibleEntries.size());
            for (size_t index = range.first; index < range.second; ++index)
                visibleSlotIndices.push_back(index);
        }
        std::sort(visibleSlotIndices.begin(), visibleSlotIndices.end());
        visibleSlotIndices.erase(std::unique(visibleSlotIndices.begin(), visibleSlotIndices.end()), visibleSlotIndices.end());

        if (IncludeTrailingEmptySlot() && total > 0)
        {
            RECT trailing = FolderMappingItemRect(
                this, total - 1);
            if (trailing.bottom > content.top &&
                trailing.top < content.bottom)
                visibleSlotIndices.push_back(total - 1);
        }
    }
    else if (total > 0)
    {
        const auto& pending = PendingFileLayout();
        const auto range = pending.ModelRange(snowdesktop::widget_item_layout::VisibleRange(
            localLayout, pending.Count(total), scroll, visibleHeight), total);
        const size_t firstIndex = range.first;
        const size_t lastIndex = range.second;
        visibleSlotIndices.reserve(lastIndex - firstIndex);
        for (size_t idx = firstIndex; idx < lastIndex; ++idx)
            visibleSlotIndices.push_back(idx);
    }

    slots.reserve(visibleSlotIndices.size());
    for (size_t idx : visibleSlotIndices)
    {
        RECT cell = FolderMappingItemRect(this, idx);
        if (IsRectEmptyRect(cell)) continue;
        auto slot = std::make_unique<Slot>(this, cell, idx);
        Item* item = idx < visibleEntries.size()
            ? GetSlotItem(visibleEntries[idx])
            : nullptr;
        if (item) item->SetBounds(cell);
        slot->SetItem(item);
        slots.push_back(std::move(slot));
    }
    return slots;
}

/**
 * @brief 获取指定索引位置的拖拽源条目对象
 * @param idx 条目索引
 * @return 指向 Item 的指针，索引无效时返回 nullptr
 *
 * 与 GetSlotItem 类似，但条目缓存于 dragSourceCache_ 中，
 * 用于拖放操作期间保持条目对象的有效性。
 */
Item* FolderMapping::GetMemberItem(size_t idx) const
{
    if (UsesFolderSearch()) return FolderSearchItem(idx, true);
    if (!data_ || idx >= data_->folderEntries.size()) return nullptr;
    auto icon = std::make_unique<FolderEntryIcon>(&data_->folderEntries[idx],
        const_cast<FolderMapping*>(this), app_);
    Item* result = icon.get();
    dragSourceCache_.push_back(std::move(icon));
    return result;
}

/**
 * @brief 获取当前选中的条目索引列表
 * @return 选中条目的索引向量
 */
std::vector<size_t> FolderMapping::GetSelectedMemberIndices() const
{
    if (UsesFolderSearch()) return FolderSearchSelectedIndices();
    std::vector<size_t> result;
    if (!data_) return result;
    for (size_t i = 0; i < data_->folderEntries.size(); ++i)
        if (data_->folderEntries[i].selected) result.push_back(i);
    return result;
}

/**
 * @brief 重新排序文件夹条目
 * @param indices      需要移动的条目索引列表（逆序处理以保持索引正确）
 * @param insertBefore 目标插入位置（移动完成后会调整以补偿移除的索引）
 *
 * 将指定索引的条目从原位置移除，再按顺序插入到 insertBefore 指定的位置，
 * 并同步更新 data_->itemKeys 使其与新的条目顺序保持一致。
 */
void FolderMapping::ReorderMembers(const std::vector<size_t>& indices, size_t insertBefore)
{
    if (UsesFolderSearch()) return;
    if (!data_ || !snowdesktop::folder_member_order::Reorder(*data_, indices, insertBefore)) return;
    app_->SaveLibraryFolderOrder(*data_);
    InvalidateFilterCache();
}

size_t FolderMapping::GetDropInsertIndex(
    Slot* targetSlot, HitRegion region) const
{
    if (UsesFolderSearch())
    {
        if (targetSlot && targetSlot->GetItem())
        {
            const auto path = targetSlot->GetItem()->GetPath();
            const auto found = std::find_if(data_->folderEntries.begin(), data_->folderEntries.end(),
                [&](const auto& entry) { return _wcsicmp(entry.fullPath.c_str(), path.c_str()) == 0; });
            if (found != data_->folderEntries.end())
                return static_cast<size_t>(std::distance(data_->folderEntries.begin(), found)) + (region == HitRegion::SortAfter ? 1u : 0u);
        }
        return data_->folderEntries.size();
    }
    return WidgetContainer::GetDropInsertIndex(targetSlot, region);
}

/**
 * @brief 获取文件夹条目总数
 * @return 条目数量
 */
size_t FolderMapping::GetSlotCount() const
{
    if (UsesFolderSearch()) return FolderSearchCount();
    return data_ ? GetVisibleEntryIndices().size() : 0;
}

/**
 * @brief 获取每个条目的高度
 * @return 条目高度（像素）。列表模式下固定为 38 像素，
 *         图标模式下取当前单元格高度
 */
int FolderMapping::GetItemHeight() const
{
    return FolderMappingLocalLayout(
        const_cast<FolderMapping*>(this)).vertical.cell;
}

/**
 * @brief 获取每个条目的宽度
 * @return 条目宽度（像素）。列表模式下返回父类默认宽度；
 *         图标模式下按内容区域宽度除以列数计算
 */
int FolderMapping::GetItemWidth() const
{
    return FolderMappingLocalLayout(
        const_cast<FolderMapping*>(this)).horizontal.cell;
}

int FolderMapping::GetMemberColumnCount() const
{
    return FolderMappingLocalLayout(
        const_cast<FolderMapping*>(this)).horizontal.count;
}

/**
 * @brief 获取最大滚动偏移量
 * @return 最大滚动偏移值（像素），委托给 FolderMappingMaxScrollOffset
 */
int FolderMapping::GetMaxScrollOffset() const
{
    if (UsesFolderSearch()) return std::max(0, FolderSearchContentHeight() - GetVisibleContentHeight());
    return FolderMappingMaxScrollOffset(const_cast<FolderMapping*>(this));
}

/**
 * @brief 获取所有条目的总内容高度
 * @return 总高度（像素），委托给 FolderMappingContentHeight
 */
int FolderMapping::GetTotalContentHeight() const
{
    if (UsesFolderSearch()) return FolderSearchContentHeight();
    return FolderMappingContentHeight(const_cast<FolderMapping*>(this),
        data_ ? GetVisibleEntryIndices().size() : 0);
}

/**
 * @brief 获取内容区域的可视高度
 * @return 可视区域高度（像素），即内容裁剪矩形的高度
 */
int FolderMapping::GetVisibleContentHeight() const
{
    const RECT content = GetContentViewportRect();
    return std::max(1, (int)(content.bottom - content.top));
}

/**
 * @brief 绘制映射文件夹的内容区域
 * @param context D2D 设备上下文
 * @param body    组件主体矩形（未使用，内容区域由 GetContentViewportRect 决定）
 *
 * 当文件夹为空时显示居中提示文字"空文件夹"。
 * 非空时根据当前模式（图标/列表）分别绘制条目，
 * 图标模式下绘制 FolderEntryIcon，列表模式下绘制列表项。
 * 绘制前会设置裁剪区域以确保内容不溢出。
 */
void FolderMapping::DrawContent(ID2D1DeviceContext* context, RECT body)
{
    if (!data_ || !app_) return;
    if (UsesFolderSearch())
    {
        DrawSearchBox(context);
        DrawLibraryTabs(context);
        DrawFolderSearch(context);
        return;
    }
    (void)body;
    const bool preview = IsPreviewRendering();
    const bool privacyActive = IsPrivacyActive();
    const bool lt = UsesLightContentTheme();

    if (!app_->folderPreview_ || data_ != &app_->dockFolderPopupWidget_) DrawSearchBox(context);
    DrawLibraryTabs(context);
    const RECT content = GetContentViewportRect();
    DrawDetailsHeader(context, content);
    const bool locationUnavailable = data_->libraryLocations && !data_->activeLibraryLocation.empty() &&
        LibraryDestination(data_->activeLibraryLocation).empty();
    const bool locationLoading = data_->libraryLocations && !data_->activeLibraryLocation.empty() &&
        !data_->libraryFolderAvailable.has_value();

    if (data_->folderEntries.empty())
    {
        if (!PendingFileLayout().gaps.empty()) return;
        if (!preview && app_->initialShellReadPending_)
        {
            RECT empty = GetBodyRect();
            InflateRect(&empty, -Cu(12.0f), -Cu(12.0f));
            app_->DrawPlaceholderIcon(context, -1,
                snowdesktop::ResolveCenteredIconRect(empty,
                    std::min(Cu(40.0f), static_cast<int>(std::min(
                        empty.right - empty.left, empty.bottom - empty.top)))), MemberIconOpacity());
            return;
        }
        IDWriteTextFormat* centered = GetCuTextFormat(13.0f, false, true);
        IDWriteTextFormat* lightCentered = lt ? GetCuTextFormatWeight(13.0f, DWRITE_FONT_WEIGHT_LIGHT, true) : nullptr;
        app_->DrawD2DText(context, locationLoading ? _LW("widget.folder_mapping.loading")
            : locationUnavailable ? _LW("app.library.locationUnavailable")
            : _LW("widget.folder_mapping.empty"), content,
            (lt && lightCentered) ? lightCentered :
                (centered ? centered : app_->listItemTextFormat_.Get()),
            lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.88f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f),
            DWRITE_WORD_WRAPPING_WRAP);
        return;
    }

    EnsureCategorySnapshot();
    if (data_->showFileCategories)
    {
        const std::wstring activeCategory = CachedActiveCategoryId();
        RECT tabsRect = FolderMappingTabsRect(this);
        if (!IsRectEmptyRect(tabsRect))
        {
            const int totalWidth = FolderMappingTabTotalWidth(
                FolderMappingTabWidths(this, tabsRect.right - tabsRect.left));
            const int scroll = snowdesktop::collection_group_rules::ClampIndependentTabScroll(
                data_->tabScrollOffset, totalWidth, tabsRect.right - tabsRect.left);
            const snowdesktop::ScrollContentClip tabsClip(
                context, tabContentFadeCache_, tabsRect, scroll, totalWidth,
                static_cast<float>(Cu(16.0f)), snowdesktop::ScrollContentAxis::Horizontal);
            for (size_t i = 0; i < visibleCategoryIds_.size(); ++i)
            {
                RECT layoutTab =
                    FolderMappingTabLayoutRect(this, i);
                RECT tab = FolderMappingTabRect(this, i);
                if (IsRectEmptyRect(layoutTab) ||
                    IsRectEmptyRect(tab))
                    continue;
                bool active = visibleCategoryIds_[i] == activeCategory;
                bool hovered = IsPreviewInteractive() &&
                    PtInRect(&tab, GetRenderPointer()) != FALSE;
                DrawCategorizedTab(
                    context, tab, layoutTab,
                    FolderMappingTabDisplayText(this, visibleCategoryIds_[i]),
                    active, hovered,
                    snowdesktop::widget_chrome_rules::
                        UsesCategorizedControlAccentOutline(
                            app_->keyboardNavVisualFocus_,
                            (focusedLibraryCategory_ == visibleCategoryIds_[i]) ||
                            (app_->keyboardNavFileGroupCategoryTabs_ &&
                                app_->keyboardNavMemberIndex_ ==
                                    static_cast<int>(i) &&
                                app_->OwnsWidgetKeyboardNavigation(this))));
            }
        }
    }

    const auto& visibleEntries = GetVisibleEntryIndices();
    if (visibleEntries.empty())
    {
        if (!PendingFileLayout().gaps.empty()) return;
        IDWriteTextFormat* centered = GetCuTextFormat(13.0f, false, true);
        IDWriteTextFormat* lightCentered = lt
            ? GetCuTextFormatWeight(13.0f, DWRITE_FONT_WEIGHT_LIGHT, true)
            : nullptr;
        app_->DrawD2DText(context, locationUnavailable ? _LW("app.library.locationUnavailable")
            : _LW("widget.categories.no_results"), content,
            (lt && lightCentered) ? lightCentered :
                (centered ? centered : app_->listItemTextFormat_.Get()),
            lt ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.88f)
               : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f),
            DWRITE_WORD_WRAPPING_WRAP);
        return;
    }

    const auto drawDateHeaders = [&]
    {
        if (!data_->dateHeaders || IsSearchActive()) return;
        EnsureDateLayout();
        IDWriteTextFormat* headerFormat =
            GetCuTextFormat(13.0f, false, false);
        IDWriteTextFormat* lightHeaderFormat = lt
            ? GetCuTextFormatWeight(
                13.0f, DWRITE_FONT_WEIGHT_LIGHT, false)
            : nullptr;
        int scroll = GetScrollOffset();
        for (const auto& segment : dateLayoutCache_)
        {
            if (!segment.isHeader) continue;
            RECT headerRect = MakeRect(
                content.left,
                content.top + segment.y - scroll,
                content.right,
                content.top + segment.y + segment.height - scroll);
            if (headerRect.bottom <= content.top ||
                headerRect.top >= content.bottom) continue;
            // Keep full-row centering; the content clip handles viewport edges.
            RECT labelRect = headerRect;
            labelRect.left += Cu(8.0f);
            app_->DrawD2DText(context, segment.label, labelRect,
                (lt && lightHeaderFormat)
                    ? lightHeaderFormat
                    : (headerFormat
                        ? headerFormat
                        : app_->listItemTextFormat_.Get()),
                lt
                    ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.52f));
        }
    };
    DrawMemberCells(context, content, visibleEntries.size(), {data_->listMode, privacyActive, lt}, drawDateHeaders);
}

RECT FolderMapping::GetMemberLayoutRect(size_t index) const
{
    if (UsesFolderSearch()) return FolderSearchItemRect(index);
    return FolderMappingItemRect(
        const_cast<FolderMapping*>(this), index);
}

/**
 * @brief 绘制标题栏上的切换视图和打开文件夹按钮
 * @param context    D2D 设备上下文
 * @param handleRect 标题栏矩形
 * @param hovered    标题栏是否处于悬停状态（当前未使用）
 *
 * 在标题栏右侧绘制三个按钮：
 * - 日期按钮：开启或关闭按修改日期分组
 * - 切换按钮：在图标模式（网格）和列表模式之间切换
 * - 打开文件夹按钮：打开当前映射的磁盘文件夹
 * 按钮使用 Fluent System Icons Regular，并具有悬停高亮效果。
 */
static RECT FolderMappingFooterRect(const FolderMapping* widget, WidgetHit hit, RECT handle)
{
    const float scale = widget->GetBarScale();
    const int size = widget->Cu(14.f * scale), gap = widget->Cu(4.f * scale);
    const int index = hit == WidgetHit::OpenFolderBtn ? 0 : hit == WidgetHit::ListToggleBtn ? 1 : 2;
    const LONG right = handle.right - widget->GetTitleBarResizeReserve() - gap - index * (size + gap);
    return {right - size, handle.top + (handle.bottom - handle.top - size) / 2,
        right, handle.top + (handle.bottom - handle.top + size) / 2};
}

void FolderMapping::CollectControlRegions(std::vector<WidgetControlRegion>& regions) const
{
    ScrollingItemWidget::CollectControlRegions(regions);
    if (!data_) return;
    const auto handle = GetMoveHandleRect();
    AddControlRegion(regions, L"view", L"List view", FolderMappingFooterRect(this, WidgetHit::ListToggleBtn, handle), WidgetHit::ListToggleBtn, "button", data_->listMode);
    AddControlRegion(regions, L"date-headers", L"Date headers", FolderMappingFooterRect(this, WidgetHit::DateHeaderToggleBtn, handle), WidgetHit::DateHeaderToggleBtn, "button", data_->dateHeaders);
    AddControlRegion(regions, L"open-folder", L"Open source folder", FolderMappingFooterRect(this, WidgetHit::OpenFolderBtn, handle), WidgetHit::OpenFolderBtn);
    for (const auto& tab : GetLibraryTabs().tabs)
        AddControlRegion(regions, L"library-location/" + (tab.path.empty() ? L"all" : tab.path),
            tab.label, tab.visible, WidgetHit::LibraryLocationTab, "tab", {}, tab.path == data_->activeLibraryLocation);
    const auto& categories = GetVisibleCategoryIds();
    for (size_t index = 0; index < categories.size(); ++index)
        AddControlRegion(regions, L"category/" + categories[index], FolderMappingTabDisplayText(const_cast<FolderMapping*>(this), categories[index]),
            FolderMappingTabRect(const_cast<FolderMapping*>(this), index), WidgetHit::CategoryTab, "tab", {}, categories[index] == CachedActiveCategoryId());
}

void FolderMapping::DrawButtons(ID2D1DeviceContext* context, RECT handleRect, bool hovered)
{
    if (!data_ || !app_) return;
    const bool lt = UsesLightContentTheme();

    const float bs = GetBarScale();
    const auto toggleBtn = FolderMappingFooterRect(this, WidgetHit::ListToggleBtn, handleRect);
    const auto dateBtn = FolderMappingFooterRect(this, WidgetHit::DateHeaderToggleBtn, handleRect);
    const auto openBtn = FolderMappingFooterRect(this, WidgetHit::OpenFolderBtn, handleRect);
    const auto* content = app_->GetInlineFolderPreviewData(*data_);
    if (!content) content = data_;

    IDWriteTextFormat* fluentFormat =
        GetCuFluentTextFormat(14.0f * bs);

    auto drawFluentButton = [&](RECT rect, const std::wstring& glyph, bool active) {
        bool hot = IsPreviewInteractive() &&
            PtInRect(&rect, GetRenderPointer()) != FALSE;
        app_->DrawD2DText(context, glyph, rect,
            fluentFormat ? fluentFormat :
                (app_->fluentIconTextFormat_
                    ? app_->fluentIconTextFormat_.Get()
                    : app_->listItemTextFormat_.Get()),
            lt
                ? (active
                    ? (hot ? D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.85f)
                           : D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.50f))
                    : (hot ? D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.45f)
                           : D2D1::ColorF(0.10f, 0.12f, 0.16f, 0.25f)))
                : (active
                    ? (hot ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f)
                           : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.60f))
                    : (hot ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.50f)
                           : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.28f))));
    };

    drawFluentButton(dateBtn,
        snowdesktop::menu_fluent_glyphs::kDateHeader,
        content->dateHeaders);
    drawFluentButton(toggleBtn,
        content->listMode ? L"\uF462" : L"\uF4ED", true);
    drawFluentButton(openBtn, L"\uF42E", true);
    (void)hovered;
}

/**
 * @brief 测试鼠标点击位置命中了哪个组件区域
 * @param pt 鼠标点击坐标
 * @return 命中类型。若命中了标题栏，进一步判断是否命中
 *         视图切换按钮或打开文件夹按钮
 */
std::wstring FolderMapping::CategoryIdAtPoint(POINT pt) const
{
    if (!data_ || !data_->showFileCategories) return L"";
    EnsureCategorySnapshot();
    for (size_t i = 0; i < visibleCategoryIds_.size(); ++i)
    {
        RECT tab = FolderMappingTabRect(const_cast<FolderMapping*>(this), i);
        if (PtInRect(&tab, pt))
            return visibleCategoryIds_[i];
    }
    return L"";
}

bool FolderMapping::TryScrollTabs(POINT pt, int delta, bool* changed)
{
    if (changed) *changed = false;
    const auto scrollRow = [&](RECT row, int totalWidth, int& offset) {
        const int viewport = row.right - row.left;
        if (totalWidth <= viewport) return false;
        const int previous = offset;
        offset = snowdesktop::collection_group_rules::ClampIndependentTabScroll(offset - delta / 2, totalWidth, viewport);
        if (changed) *changed = previous != offset;
        return true;
    };
    if (const RECT bounds = GetLibraryTabsRect(); PtInRect(&bounds, pt))
        return scrollRow(bounds, GetLibraryTabs().totalWidth, libraryTabScroll_);
    if (!data_ || !app_ || !data_->showFileCategories) return false;
    RECT tabs = FolderMappingTabsRect(this);
    if (IsRectEmptyRect(tabs) || !PtInRect(&tabs, pt)) return false;
    return scrollRow(tabs, FolderMappingTabTotalWidth(FolderMappingTabWidths(this, tabs.right - tabs.left)),
        data_->tabScrollOffset);
}

void FolderMapping::EnsureCategoryTabVisible(
    size_t index)
{
    if (!data_ || !data_->showFileCategories)
        return;
    EnsureCategorySnapshot();
    RECT tabs = FolderMappingTabsRect(this);
    if (IsRectEmptyRect(tabs) ||
        index >= visibleCategoryIds_.size())
        return;
    const int viewport = tabs.right - tabs.left;
    const auto widths =
        FolderMappingTabWidths(this, viewport);
    LONG rawLeft = tabs.left;
    for (size_t i = 0; i < index; ++i)
        rawLeft += widths[i];
    const LONG rawRight = rawLeft + widths[index];
    if (rawLeft - data_->tabScrollOffset < tabs.left)
        data_->tabScrollOffset =
            std::max<int>(0, rawLeft - tabs.left);
    else if (rawRight - data_->tabScrollOffset > tabs.right)
        data_->tabScrollOffset =
            std::max<int>(0, rawRight - tabs.right);
    data_->tabScrollOffset = std::clamp(
        data_->tabScrollOffset, 0,
        std::max(0,
            FolderMappingTabTotalWidth(widths) - viewport));
}

WidgetHit FolderMapping::HitTestWidget(POINT pt) const
{
    WidgetHit base = WidgetContainer::HitTestWidget(pt);
    if (IsSingleCellDesktopPoint(pt)) return base;
    if (base == WidgetHit::None || !data_) return base;

    if (LibraryLocationAt(pt))
        return WidgetHit::LibraryLocationTab;
    if (!CategoryIdAtPoint(pt).empty())
        return WidgetHit::CategoryTab;
    if (FolderSearchMoreAtPoint(pt) != static_cast<size_t>(-1)) return WidgetHit::SearchMoreBtn;
    RECT searchRect = GetSearchBoxRect();
    if (!IsRectEmptyRect(searchRect) && PtInRect(&searchRect, pt))
        return WidgetHit::SearchBox;
    const WidgetHit details = HitTestDetailsHeader(
        pt, GetContentViewportRect());
    if (details != WidgetHit::None) return details;
    if (base != WidgetHit::MoveHandle) return base;

    const auto handle = GetMoveHandleRect();
    const auto toggleBtn = FolderMappingFooterRect(this, WidgetHit::ListToggleBtn, handle);
    const auto dateBtn = FolderMappingFooterRect(this, WidgetHit::DateHeaderToggleBtn, handle);
    const auto openBtn = FolderMappingFooterRect(this, WidgetHit::OpenFolderBtn, handle);
    if (PtInRect(&dateBtn, pt)) return WidgetHit::DateHeaderToggleBtn;
    if (PtInRect(&toggleBtn, pt)) return WidgetHit::ListToggleBtn;
    if (PtInRect(&openBtn, pt)) return WidgetHit::OpenFolderBtn;
    return base;
}

/**
 * @brief 获取当前选中的所有条目对象
 * @return 选中条目的 Item 指针向量
 *
 * 遍历完整过滤结果，收集所有被选中（entry.selected == true）的条目，
 * 创建对应的 FolderEntryIcon 并缓存到 dragSourceCache_ 中
 * 以支持拖放操作。
 */
std::vector<Item*> FolderMapping::GetSelectedItems() const
{
    if (UsesFolderSearch()) return FolderSearchSelectedItems();
    dragSourceCache_.clear();
    std::vector<Item*> result;
    if (!data_) return result;

    const auto& visible = GetVisibleEntryIndices();
    for (size_t visualIndex = 0; visualIndex < visible.size(); ++visualIndex)
    {
        const size_t sourceIndex = visible[visualIndex];
        if (sourceIndex >= data_->folderEntries.size()) continue;
        auto* entry = &data_->folderEntries[sourceIndex];
        if (!entry->selected) continue;

        auto icon = std::make_unique<FolderEntryIcon>(entry, const_cast<FolderMapping*>(this), app_);
        icon->SetBounds(GetMemberLayoutRect(visualIndex));
        result.push_back(icon.get());
        dragSourceCache_.push_back(std::move(icon));
    }
    return result;
}
