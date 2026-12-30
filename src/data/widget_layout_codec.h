#pragma once

#include "common/constants.h"
#include "common/types.h"
#include "data/layout_storage.h"
#include "layout/folder_sort_rules.h"
#include "layout/list_detail_rules.h"
#include <ostream>

namespace snowdesktop::widget_layout_codec
{
template<class Decode>
inline void RestorePlacement(const layout_storage::WidgetRecord& saved,
    DesktopWidget& widget, Decode decode)
{
    widget.gridSpan = {std::max(1, saved.width), std::max(1, saved.height)};
    const auto barPosition = static_cast<WidgetBarPosition>(saved.barPosition);
    const bool dock = IsDockWidgetPosition(barPosition);
    // Dock stack members carry a choice even though only their shell is placed.
    if (widget.type == DesktopWidgetType::LuaScript && saved.barChoice.size() <= 96 &&
        saved.barChoice.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos)
        widget.barPlacement.choice = saved.barChoice;
    if ((widget.type == DesktopWidgetType::LuaScript &&
            saved.barPosition > static_cast<int>(WidgetBarPosition::Desktop) &&
            saved.barPosition <= static_cast<int>(WidgetBarPosition::StatusMixed)) ||
        (widget.type == DesktopWidgetType::LuaStack && dock))
    {
        widget.barPlacement.position = barPosition;
        widget.barPlacement.order = std::max(0, saved.barOrder);
        if (saved.barVisibility >= 1 && saved.barVisibility <= kAllBarMonitorRoles)
            widget.barPlacement.visibility = saved.barVisibility;
        widget.barPlacement.shortcut = saved.barShortcut && widget.type == DesktopWidgetType::LuaScript;
        widget.barPlacement.nativeShortcut = widget.barPlacement.shortcut && !saved.nativeDisplay.empty();
        widget.barPlacement.dockPrimary = saved.barDockPrimary && !dock && !saved.barShortcut;
    }
    // Before these flags were split, both views used the software values.
    // Restore even a parked card whose native span has not been assigned yet.
    if (SupportsStorageRenderer(widget.type))
    {
        widget.nativeStorageHoverOnly = saved.nativeStorageHoverOnly.value_or(saved.showOnHoverOnly);
        widget.nativeStorageCollapsed = saved.nativeStorageCollapsed.value_or(saved.titleBarCollapsed);
        widget.nativeStorageExpandOnHover = saved.nativeStorageExpandOnHover.value_or(saved.titleBarExpandOnHover);
    }
    const bool storage = SupportsStorageRenderer(widget.type) && saved.nativeWidth > 0 && saved.nativeHeight > 0;
    if (storage || ((widget.type == DesktopWidgetType::LuaScript || widget.type == DesktopWidgetType::LuaStack) &&
        (barPosition == WidgetBarPosition::NativeDesktop || widget.barPlacement.nativeShortcut)))
    {
        if (storage)
        {
            widget.nativeStorageSpan = {std::min(saved.nativeWidth, 65535), std::min(saved.nativeHeight, 65535)};
            widget.nativeStorageLocked = saved.nativeStorageLocked;
            widget.nativeStorageHidden = saved.nativeStorageHidden;
        }
        else
        {
            widget.barPlacement.position = barPosition;
            widget.gridSpan = {std::clamp(saved.width, 1, 65535), std::clamp(saved.height, 1, 65535)};
        }
        widget.nativePlacement = {decode(saved.nativeDisplay), decode(saved.nativeGroup),
            std::clamp(saved.nativeAnchorX, -32, 10032), std::clamp(saved.nativeAnchorY, -32, 10032),
            std::clamp(saved.nativeX, 0, 65535), std::clamp(saved.nativeY, 0, 65535),
            std::clamp(saved.nativeFitAxis, 0, 2)};
    }
    widget.gridCell = widget.barPlacement.ReplacesDesktop()
        ? GridCell{} : GridCell{decode(saved.page), saved.column, saved.row};
    if (widget.gridCell.pageId == kDockPageId && SupportsStorageRenderer(widget.type) &&
        !saved.dockReturnPage.empty() && saved.dockReturnColumn >= 0 && saved.dockReturnColumn < 65536 &&
        saved.dockReturnRow >= 0 && saved.dockReturnRow < 65536)
        widget.dockReturnCell = {decode(saved.dockReturnPage), saved.dockReturnColumn, saved.dockReturnRow};
}

template<class Decode, class NormalizeKey>
inline void RestoreMembers(const layout_storage::WidgetRecord& saved,
    DesktopWidget& widget, Decode decode, NormalizeKey normalizeKey)
{
    widget.activeCategoryId = decode(saved.activeCategory);
    widget.itemKeys.clear();
    widget.itemKeys.reserve(saved.items.size());
    for (const auto& key : saved.items) widget.itemKeys.push_back(decode(key));
    if (widget.type != DesktopWidgetType::FolderMapping)
        for (const auto& missing : saved.missingItems)
            widget.missingItems.push_back({normalizeKey(decode(missing.key)),
                static_cast<size_t>(missing.index), missing.missingSince});
    widget.childWidgetIds.clear();
    widget.childWidgetIds.reserve(saved.childWidgets.size());
    for (const auto& child : saved.childWidgets) widget.childWidgetIds.push_back(decode(child));
}

inline void RestoreSort(const layout_storage::WidgetRecord& saved, DesktopWidget& widget)
{
    widget.folderSortMode = snowdesktop::folder_sort_rules::NormalizeMode(
        saved.folderSortMode);
    widget.folderSortAscending = saved.folderSortAscending;
    widget.contentSortColumn =
        snowdesktop::list_detail_rules::FromString(
            saved.contentSortColumn);
    widget.contentSortAscending = saved.contentSortAscending;
    if (widget.contentSortColumn ==
            snowdesktop::list_detail_rules::Column::None &&
        widget.type == DesktopWidgetType::FolderMapping &&
        widget.folderSortMode >=
            snowdesktop::folder_sort_rules::kName)
    {
        widget.contentSortColumn = snowdesktop::list_detail_rules::
            FromLegacyFolderSortMode(widget.folderSortMode);
        widget.contentSortAscending = widget.folderSortAscending;
    }
}

template<class NormalizeKey>
inline DesktopWidgetType TypeFromName(const std::wstring& type, NormalizeKey normalizeKey)
{
    std::wstring n = normalizeKey(type);
    if (n == L"FILECATEGORIES" || n == L"FILE_CATEGORIES") return DesktopWidgetType::FileCategories;
    if (n == L"FOLDERMAPPING" || n == L"FOLDER_MAPPING") return DesktopWidgetType::FolderMapping;
    if (n == L"COLLECTIONGROUP" || n == L"COLLECTION_GROUP") return DesktopWidgetType::CollectionGroup;
    if (n == L"FILEGROUP" || n == L"FILE_GROUP") return DesktopWidgetType::FileGroup;
    if (n == L"LUA" || n == L"LUASCRIPT" || n == L"LUA_SCRIPT") return DesktopWidgetType::LuaScript;
    if (n == L"LUASTACK" || n == L"LUA_STACK") return DesktopWidgetType::LuaStack;
    if (n == L"GUIDE") return DesktopWidgetType::Guide;
    if (n == L"COLLECTION") return DesktopWidgetType::Collection;
    return DesktopWidgetType::Collection;
}

inline std::wstring TypeName(DesktopWidgetType type)
{
    switch (type)
    {
    case DesktopWidgetType::CollectionGroup: return L"collectionGroup";
    case DesktopWidgetType::FileGroup: return L"fileGroup";
    case DesktopWidgetType::FileCategories: return L"fileCategories";
    case DesktopWidgetType::FolderMapping: return L"folderMapping";
    case DesktopWidgetType::LuaScript: return L"lua";
    case DesktopWidgetType::Guide: return L"guide";
    case DesktopWidgetType::LuaStack: return L"luaStack";
    case DesktopWidgetType::Collection:
    default: return L"collection";
    }
}

// The host's widget writer, including view state, stable identity, members,
// folder ordering and group children. UTF conversion stays at the caller.
template<class Escape, class Encode>
inline void Write(std::ostream& file, const DesktopWidget& w, Escape escape, Encode encode)
{
    const bool hasCustomTitle = !w.customTitle.empty();
    // An empty page denotes no desktop placement in the existing layout format.
    const GridCell gridCell = w.barPlacement.ReplacesDesktop() ? GridCell{} : w.gridCell;
    file << "    { \"id\": \"" << escape(w.id)
         << "\", \"type\": \"" << escape(TypeName(w.type))
         << "\", \"title\": \"" << escape(w.title)
         << "\", \"titleMode\": \"" << (hasCustomTitle ? "custom" : "auto")
         << "\", \"customTitle\": \"" << escape(w.customTitle)
         << "\", \"demoIconCategory\": \""
         << escape(w.demoIconCategory)
         << "\", \"dockIconAssetId\": \"" << w.dockIconAssetId
         << "\", \"sourceFolderPath\": \"" << escape(w.FolderSourceAddress())
         << "\", \"sourceDesktopItemKey\": \"" << escape(w.sourceDesktopItemKey)
         << "\", \"packageId\": \"" << escape(w.packageId)
         << "\", \"packageSourceProvider\": \""
         << escape(w.packageSourceProvider)
         << "\", \"packageSourceExternalItemId\": \""
         << escape(w.packageSourceExternalItemId)
         << "\", \"packageSourceUrl\": \""
         << escape(w.packageSourceUrl)
         << "\", \"activeCategory\": \"" << escape(w.activeCategoryId)
         << "\", \"page\": \"" << escape(gridCell.pageId)
         << "\", \"x\": " << gridCell.column
         << ", \"y\": " << gridCell.row
         << ", \"w\": " << std::max(1, w.gridSpan.columns)
         << ", \"h\": " << std::max(1, w.gridSpan.rows);
    if (w.collectionRenderer) file << ", \"collectionRenderer\": true";
    if (w.HasCollectionRenderer()) file << ", \"collectionRendererId\": \"" << escape(w.collectionRendererId) << "\"";
    if (SupportsStorageRenderer(w.type))
        file << ", \"nativeStorageHoverOnly\": " << (w.nativeStorageHoverOnly ? "true" : "false")
             << ", \"nativeStorageCollapsed\": " << (w.nativeStorageCollapsed ? "true" : "false")
             << ", \"nativeStorageExpandOnHover\": " << (w.nativeStorageExpandOnHover ? "true" : "false");
    if (gridCell.pageId == kDockPageId && SupportsStorageRenderer(w.type) && !w.dockReturnCell.pageId.empty())
        file << ", \"dockReturnPage\": \"" << escape(w.dockReturnCell.pageId)
             << "\", \"dockReturnColumn\": " << w.dockReturnCell.column
             << ", \"dockReturnRow\": " << w.dockReturnCell.row;
    const bool storage = SupportsStorageRenderer(w.type) && w.nativeStorageSpan.columns > 0;
    if (storage || w.barPlacement.Native())
    {
        const auto& p = w.nativePlacement;
        if (storage)
            file << ", \"nativeWidth\": " << w.nativeStorageSpan.columns
                 << ", \"nativeHeight\": " << w.nativeStorageSpan.rows
                 << ", \"nativeStorageLocked\": " << (w.nativeStorageLocked ? "true" : "false")
                 << ", \"nativeStorageHidden\": " << (w.nativeStorageHidden ? "true" : "false");
        else if (!w.barPlacement.OnBar())
            file << ", \"barPosition\": " << static_cast<int>(w.barPlacement.position);
        file << ", \"nativeDisplay\": \"" << escape(p.display)
             << "\", \"nativeGroup\": \"" << escape(p.group)
             << "\", \"nativeAnchorX\": " << p.anchorX << ", \"nativeAnchorY\": " << p.anchorY
             << ", \"nativeX\": " << p.x << ", \"nativeY\": " << p.y
             << ", \"nativeFitAxis\": " << p.fitAxis;
    }
    if (w.type == DesktopWidgetType::LuaScript && !w.barPlacement.choice.empty())
        file << ", \"barChoice\": \"" << escape(std::wstring(w.barPlacement.choice.begin(), w.barPlacement.choice.end())) << "\"";
    if (w.barPlacement.dockPrimary && w.barPlacement.OnStatus()) file << ", \"barDockPrimary\": true";
    if (w.barPlacement.OnBar())
        file << ", \"barPosition\": " << static_cast<int>(w.barPlacement.position)
             << ", \"barOrder\": " << w.barPlacement.order
             << ", \"barVisibility\": " << w.barPlacement.visibility
             << ", \"barShortcut\": " << (w.barPlacement.shortcut ? "true" : "false");
    file << ", \"autoCollect\": " << (w.autoCollect ? "true" : "false")
         << ", \"dissolveWhenSingle\": " << (w.dissolveWhenSingle ? "true" : "false")
         << ", \"listMode\": " << (w.listMode ? "true" : "false")
         << ", \"listColumns\": " << snowdesktop::list_detail_rules::ListColumns(w)
         << ", \"fanPopup\": " << (w.fanPopup ? "true" : "false")
         << ", \"showDetails\": "
         << (snowdesktop::list_detail_rules::HasMetadataColumns(
                w.detailShowModified,
                w.detailShowType,
                w.detailShowSize)
                ? "true" : "false")
         << ", \"detailShowModified\": "
         << (w.detailShowModified ? "true" : "false")
         << ", \"detailShowType\": "
         << (w.detailShowType ? "true" : "false")
         << ", \"detailShowSize\": "
         << (w.detailShowSize ? "true" : "false")
         << ", \"detailModifiedPosition\": "
         << w.detailModifiedPosition
         << ", \"detailTypePosition\": "
         << w.detailTypePosition
         << ", \"detailSizePosition\": "
         << w.detailSizePosition
         << ", \"contentSortColumn\": \""
         << snowdesktop::list_detail_rules::ToString(
                w.contentSortColumn)
         << "\", \"contentSortAscending\": "
         << (w.contentSortAscending ? "true" : "false")
         << ", \"dateHeaders\": " << (w.dateHeaders ? "true" : "false")
         << ", \"showFileCategories\": " << (w.showFileCategories ? "true" : "false")
         << ", \"showSearchBox\": " << (w.showSearchBox ? "true" : "false")
         << ", \"showOnHoverOnly\": " << (w.showOnHoverOnly ? "true" : "false")
         << ", \"privacyMode\": " << (w.privacyMode ? "true" : "false")
         << ", \"positionLocked\": " << (w.positionLocked ? "true" : "false")
         << ", \"singleCellIconMode\": " << (w.singleCellIconMode ? "true" : "false")
         << ", \"scrollContainerMode\": " << (w.scrollContainerMode ? "true" : "false")
         << ", \"titleBarCollapsed\": " << (w.titleBarCollapsed ? "true" : "false")
         << ", \"titleBarExpandOnHover\": " << (w.titleBarExpandOnHover ? "true" : "false")
         << ", \"largeFolderTitleless\": "
         << (w.largeFolderTitleless ? "true" : "false")
         << ", \"keepWhenDesktopHidden\": "
         << (w.keepWhenDesktopHidden ? "true" : "false")
         << ", \"showTitle\": " << (w.showTitle ? "true" : "false")
         << ", \"bottomBarHover\": " << (w.bottomBarHover ? "true" : "false")
         << ", \"userRenamed\": " << (hasCustomTitle ? "true" : "false")
         << ", \"scrollOffset\": " << std::max(0, w.scrollOffset)
         << ", \"tabScrollOffset\": " << std::max(0, w.tabScrollOffset)
         << ", \"folderSortMode\": "
         << snowdesktop::folder_sort_rules::
                NormalizeMode(w.folderSortMode)
         << ", \"folderSortAscending\": "
         << (w.folderSortAscending ? "true" : "false")
         << ", \"autoCollectCategoryIds\": [";
    for (size_t j = 0; j < w.autoCollectCategoryIds.size(); ++j)
    {
        if (j) file << ",";
        file << "\"" << escape(w.autoCollectCategoryIds[j]) << "\"";
    }
    file << "], \"categoryTabOrder\": [";
    for (size_t j = 0; j < w.categoryTabOrder.size(); ++j)
    {
        if (j) file << ",";
        file << "\"" << escape(w.categoryTabOrder[j]) << "\"";
    }
    file << "], \"items\": [";
    for (size_t j = 0; j < w.itemKeys.size(); ++j)
    {
        file << "\"" << escape(w.itemKeys[j]) << "\"";
        if (j + 1 != w.itemKeys.size()) file << ", ";
    }
    file << "]";
    if (!w.missingItems.empty() && w.type != DesktopWidgetType::FolderMapping)
    {
        std::vector<snowdesktop::layout_storage::MissingItemRecord> missing;
        for (const auto& entry : w.missingItems)
            missing.push_back({encode(entry.key), static_cast<int>(entry.index), entry.missingSince});
        file << ", \"missingItems\": " << snowdesktop::layout_storage::SerializeMissingItems(missing);
    }
    file << ", \"childWidgets\": [";
    for (size_t j = 0; j < w.childWidgetIds.size(); ++j)
    {
        file << "\"" << escape(w.childWidgetIds[j]) << "\"";
        if (j + 1 != w.childWidgetIds.size()) file << ", ";
    }
    file << "] }";
}
}
