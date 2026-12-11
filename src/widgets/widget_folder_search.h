#pragma once

#include "common/types.h"
#include "navigation/quick_navigation_search_async.h"
#include <memory>
#include <unordered_map>
#include <vector>

class Item;
class DesktopApp;
class ScrollingItemWidget;

namespace snowdesktop
{
std::shared_ptr<Item> CaptureSearchDragItem(const Item& item, DesktopApp* app, bool searchResult = true);
bool IsLibraryFolderSearch(const ScrollingItemWidget* view);
Item* HitFolderSearchItem(ScrollingItemWidget& view, POINT point);
inline UINT WidgetFolderSearchReadyMessage()
{
    static const UINT message = RegisterWindowMessageW(L"SnowDesktop.WidgetFolderSearchReady");
    return message;
}
struct WidgetFolderSearchState
{
    struct Source
    {
        std::wstring id;
        std::wstring title;
        std::wstring libraryMember;
        std::vector<std::wstring> roots;
    };
    struct Row
    {
        std::wstring sourceId;
        std::wstring desktopKey;
        size_t folderIndex = 0;
        std::shared_ptr<FolderEntry> recursive;
        bool indexed = false;
        std::wstring libraryMember;
    };
    struct Section
    {
        std::wstring title;
        size_t first = 0;
        size_t count = 0;
        size_t total = 0;
        std::wstring key;
        bool recursive = false;
    };
    std::wstring identity;
    std::wstring sourceIdentity;
    std::wstring modelIdentity;
    std::wstring query;
    std::vector<Source> sources;
    std::vector<Row> rows;
    std::vector<Row> allRows;
    std::vector<Section> sections;
    std::unordered_map<std::wstring, size_t> visibleLimits;
    std::vector<EverythingSearchResult> results;
    std::unique_ptr<QuickNavigationEverythingSearchAsync> worker;
    // Inject only the external SDK boundary in native integration tests.
    QuickNavigationEverythingSearchAsync::SearchFunction search;
    std::uint64_t generation = 0;
    int scrollOffset = 0;
    bool hasLibrarySources = false;
    bool available = false;
    bool pending = false;
    bool refreshRequested = false;

    bool UsesResultRows() const { return hasLibrarySources || available || pending; }
};
}
