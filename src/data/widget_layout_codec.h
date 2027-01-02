#pragma once

#include "common/constants.h"
#include "common/types.h"
#include "data/layout_storage.h"
#include "widget_layout_fields.h"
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
    const Fields fields{widget.type};
    if (fields.HasActiveMember()) widget.activeCategoryId = decode(saved.activeCategory);
    if (fields.HasItemOrder())
    {
        widget.itemKeys.clear();
        widget.itemKeys.reserve(saved.items.size());
        for (const auto& key : saved.items) widget.itemKeys.push_back(decode(key));
    }
    if (fields.OwnsItems())
        for (const auto& missing : saved.missingItems)
            widget.missingItems.push_back({normalizeKey(decode(missing.key)),
                static_cast<size_t>(missing.index), missing.missingSince});
    if (fields.HasChildren())
    {
        widget.childWidgetIds.clear();
        widget.childWidgetIds.reserve(saved.childWidgets.size());
        for (const auto& child : saved.childWidgets) widget.childWidgetIds.push_back(decode(child));
    }
}

inline void RestoreSort(const layout_storage::WidgetRecord& saved, DesktopWidget& widget)
{
    if (widget.type == DesktopWidgetType::FolderMapping)
    {
        widget.folderSortMode = snowdesktop::folder_sort_rules::NormalizeMode(saved.folderSortMode);
        widget.folderSortAscending = saved.folderSortAscending;
    }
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
    const Fields fields{w.type};
    const auto text = [&](const char* key, const std::wstring& value) {
        if (!value.empty()) file << ", \"" << key << "\": \"" << escape(value) << "\"";
    };
    const auto flag = [&](const char* key, bool value, bool defaultValue = false) {
        if (value != defaultValue) file << ", \"" << key << "\": " << (value ? "true" : "false");
    };
    const auto strings = [&](const char* key, const std::vector<std::wstring>& values) {
        if (values.empty()) return;
        file << ", \"" << key << "\": [";
        for (size_t i = 0; i < values.size(); ++i)
        {
            if (i) file << ", ";
            file << "\"" << escape(values[i]) << "\"";
        }
        file << "]";
    };

    // An empty page denotes no desktop placement in the existing layout format.
    const GridCell gridCell = fields.CanPlaceOnBar() && w.barPlacement.ReplacesDesktop() ? GridCell{} : w.gridCell;
    file << "    { \"id\": \"" << escape(w.id)
         << "\", \"type\": \"" << escape(TypeName(w.type))
         << "\", \"page\": \"" << escape(gridCell.pageId)
         << "\", \"x\": " << gridCell.column
         << ", \"y\": " << gridCell.row
         << ", \"w\": " << std::max(1, w.gridSpan.columns)
         << ", \"h\": " << std::max(1, w.gridSpan.rows);
    file << ", \"titleMode\": \"" << (w.customTitle.empty() ? "auto" : "custom") << "\"";
    text("customTitle", w.customTitle);
    if (fields.Folder())
    {
        if (w.customTitle.empty()) text("title", w.title);
        text("sourceFolderPath", w.FolderSourceAddress());
        text("sourceDesktopItemKey", w.sourceDesktopItemKey);
    }
    if (fields.Lua())
    {
        text("packageId", w.packageId);
        text("packageSourceProvider", w.packageSourceProvider);
        text("packageSourceExternalItemId", w.packageSourceExternalItemId);
        text("packageSourceUrl", w.packageSourceUrl);
    }
    flag("showOnHoverOnly", w.showOnHoverOnly);
    flag("positionLocked", w.positionLocked);
    flag("keepWhenDesktopHidden", w.keepWhenDesktopHidden);
    if (w.HasCollectionRenderer()) file << ", \"collectionRendererId\": \"" << escape(w.collectionRendererId) << "\"";
    if (fields.Storage())
    {
        if (!w.dockIconAssetId.empty()) file << ", \"dockIconAssetId\": \"" << w.dockIconAssetId << "\"";
        // Older documents inherit the software view when a native option is absent.
        flag("nativeStorageHoverOnly", w.nativeStorageHoverOnly, w.showOnHoverOnly);
        flag("nativeStorageCollapsed", w.nativeStorageCollapsed, w.titleBarCollapsed);
        flag("nativeStorageExpandOnHover", w.nativeStorageExpandOnHover, w.titleBarExpandOnHover);
    }
    if (gridCell.pageId == kDockPageId && fields.Storage() && !w.dockReturnCell.pageId.empty())
        file << ", \"dockReturnPage\": \"" << escape(w.dockReturnCell.pageId)
             << "\", \"dockReturnColumn\": " << w.dockReturnCell.column
             << ", \"dockReturnRow\": " << w.dockReturnCell.row;
    const bool storage = fields.Storage() && w.nativeStorageSpan.columns > 0;
    if (storage || (fields.CanPlaceOnBar() && w.barPlacement.Native()))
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
    if (fields.Lua() && !w.barPlacement.choice.empty())
        file << ", \"barChoice\": \"" << escape(std::wstring(w.barPlacement.choice.begin(), w.barPlacement.choice.end())) << "\"";
    if (fields.CanPlaceOnBar() && w.barPlacement.OnBar())
    {
        file << ", \"barPosition\": " << static_cast<int>(w.barPlacement.position)
             << ", \"barOrder\": " << w.barPlacement.order
             << ", \"barVisibility\": " << w.barPlacement.visibility;
        if (fields.Lua())
        {
            flag("barShortcut", w.barPlacement.shortcut);
            flag("barDockPrimary", w.barPlacement.dockPrimary && w.barPlacement.OnStatus() && !w.barPlacement.shortcut);
        }
    }
    if (fields.Storage())
    {
        flag("listMode", w.listMode);
        file << ", \"listColumns\": " << snowdesktop::list_detail_rules::ListColumns(w);
        flag("detailShowModified", w.detailShowModified);
        flag("detailShowType", w.detailShowType);
        flag("detailShowSize", w.detailShowSize);
        file << ", \"detailModifiedPosition\": " << w.detailModifiedPosition
             << ", \"detailTypePosition\": " << w.detailTypePosition
             << ", \"detailSizePosition\": " << w.detailSizePosition
             << ", \"contentSortColumn\": \"" << snowdesktop::list_detail_rules::ToString(w.contentSortColumn) << "\"";
        flag("contentSortAscending", w.contentSortAscending, true);
        flag("privacyMode", w.privacyMode);
        flag("singleCellIconMode", w.singleCellIconMode);
        flag("titleBarCollapsed", w.titleBarCollapsed);
        flag("titleBarExpandOnHover", w.titleBarExpandOnHover);
        flag("showTitle", w.showTitle, true);
        if (w.scrollOffset > 0) file << ", \"scrollOffset\": " << w.scrollOffset;
    }
    if (fields.Collection())
    {
        text("demoIconCategory", w.demoIconCategory);
        flag("scrollContainerMode", w.scrollContainerMode);
        flag("largeFolderTitleless", w.largeFolderTitleless);
        flag("bottomBarHover", w.bottomBarHover, true);
    }
    if (fields.DesktopFiles())
    {
        flag("autoCollect", w.autoCollect);
        strings("autoCollectCategoryIds", w.autoCollectCategoryIds);
    }
    if (fields.Folder())
    {
        file << ", \"folderSortMode\": " << snowdesktop::folder_sort_rules::NormalizeMode(w.folderSortMode);
        flag("folderSortAscending", w.folderSortAscending, true);
    }
    if (fields.HasFanPopup()) flag("fanPopup", w.fanPopup);
    if (fields.HasFileView())
    {
        flag("dateHeaders", w.dateHeaders);
        flag("showFileCategories", w.showFileCategories);
    }
    if (fields.HasTabs())
    {
        flag("showSearchBox", w.showSearchBox);
        if (w.tabScrollOffset > 0) file << ", \"tabScrollOffset\": " << w.tabScrollOffset;
    }
    if (fields.HasActiveMember()) text("activeCategory", w.activeCategoryId);
    if (fields.HasCategories()) strings("categoryTabOrder", w.categoryTabOrder);
    if (fields.Group()) flag("dissolveWhenSingle", w.dissolveWhenSingle);
    if (fields.HasChildren()) strings("childWidgets", w.childWidgetIds);
    if (fields.HasItemOrder()) strings("items", w.itemKeys);
    if (fields.OwnsItems() && !w.missingItems.empty())
    {
        std::vector<snowdesktop::layout_storage::MissingItemRecord> missing;
        for (const auto& entry : w.missingItems)
            missing.push_back({encode(entry.key), static_cast<int>(entry.index), entry.missingSince});
        file << ", \"missingItems\": " << snowdesktop::layout_storage::SerializeMissingItems(missing);
    }
    file << " }";
}
}
