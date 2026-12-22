#include "core/widget.h"
#include "widget_folder_search.h"
#include "app/app.h"
#include "app/shell/icon_load_task.h"
#include "app/shell/shell_refresh_snapshot.h"
#include "shell/shell_item_visibility.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "navigation/search_match.h"
#include "widget/runtime/widget_item_layout.h"
#include "layout/category_collection_rules.h"
#include "layout/collection_popup_layout.h"
#include "layout/list_detail_rules.h"
#include "layout/folder_sort_rules.h"
#include "ui/render/file_search_result_row.h"
#include <unordered_set>
#include <shlwapi.h>

namespace
{
using State = snowdesktop::WidgetFolderSearchState;

std::wstring RootPath(std::wstring path)
{
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (!path.empty() && path.back() != L'\\') path += L'\\';
    return path;
}

bool Inside(const std::wstring& path, const std::wstring& root)
{
    const auto prefix = RootPath(root);
    return path.size() > prefix.size() &&
        _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) == 0;
}

// Keep the backing entry alive even if a later search replaces the view while
// an item is held by an OLE drag or a popup.
class SearchFolderIcon : public FolderEntryIcon
{
public:
    SearchFolderIcon(std::shared_ptr<FolderEntry> entry,
        Container* owner, DesktopApp* app,
        SearchItemSource source, std::function<const FolderEntry*()> iconEntry = {}, bool searchResult = true)
        : SearchFolderIcon(entry.get(), owner, app, source)
    {
        entry_ = std::move(entry);
        iconEntry_ = std::move(iconEntry);
        searchResult_ = searchResult;
    }
    SearchFolderIcon(FolderEntry* entry, Container* owner, DesktopApp* app, SearchItemSource source)
        : FolderEntryIcon(entry, owner, app), sourceId_(source.widgetId), libraryMember_(source.libraryMember) {}
    bool IsSearchResult() const override { return searchResult_; }
    SearchItemSource GetSearchItemSource() const override { return {sourceId_, libraryMember_}; }
    const FolderEntry* GetIconEntry() const override
    {
        if (iconEntry_)
            if (const auto* entry = iconEntry_()) return entry;
        return GetFolderEntry();
    }
private:
    std::shared_ptr<FolderEntry> entry_;
    std::function<const FolderEntry*()> iconEntry_;
    std::wstring sourceId_, libraryMember_;
    bool searchResult_ = false;
};

class SearchDesktopIcon final : public DesktopIcon
{
public:
    SearchDesktopIcon(DesktopItem* item, Container* owner, DesktopApp* app, const std::wstring& source)
        : DesktopIcon(item, owner, app), source_(source) {}
    SearchItemSource GetSearchItemSource() const override { return {source_, {}}; }
private:
    std::wstring source_;
};

const std::vector<FolderEntry>* LibrarySearchEntries(const DesktopWidget& source,
    const std::wstring& memberPath)
{
    if (PathsEqualInsensitive(memberPath, source.sourceFolderPath)) return &source.folderEntries;
    const auto cached = source.inactiveLibraryFolders.find(snowdesktop::shell_refresh::FolderKey(memberPath));
    return cached != source.inactiveLibraryFolders.end() ? &cached->second.entries : nullptr;
}

void CopyLibrarySearchMetadata(FolderEntry& result, const FolderEntry& source)
{
    result.name = source.name;
    result.displayName = source.displayName;
    result.fullPath = source.fullPath;
    result.typeName = source.typeName;
    result.isDirectory = source.isDirectory;
    result.lastWriteTime = source.lastWriteTime;
    result.fileSize = source.fileSize;
    result.sysIconIndex = source.sysIconIndex;
    result.isCut = source.isCut;
    result.shortcutArrow = source.shortcutArrow;
    result.isShortcut = source.isShortcut;
    result.isApplicationShortcut = source.isApplicationShortcut;
    result.shortcutTarget = source.shortcutTarget;
}

std::wstring SectionSourceKey(const State::Source& source)
{
    return source.libraryMember.empty() ? source.id : source.id + L"\n" + source.libraryMember;
}

std::wstring SearchEntryKey(std::wstring_view sourceId, std::wstring_view member, bool indexed,
    const std::wstring& path)
{
    std::wstring key(sourceId);
    key += L'\n';
    key += member;
    key += indexed ? L"\nindex\n" : L"\ndirect\n";
    return key + ToUpperInvariant(path);
}

void SortSearchSection(std::vector<State::Row>& rows, size_t first,
    snowdesktop::list_detail_rules::Column column, bool ascending,
    const std::function<const DesktopItem*(const std::wstring&)>& desktopItem = {},
    const std::vector<FolderEntry>* folders = nullptr)
{
    using snowdesktop::list_detail_rules::Column;
    namespace sort = snowdesktop::folder_sort_rules;
    int mode = sort::kManual;
    switch (column)
    {
    case Column::Name: mode = sort::kName; break;
    case Column::Type: mode = sort::kType; break;
    case Column::Modified: mode = sort::kModified; break;
    case Column::Size: mode = sort::kSize; break;
    default: return;
    }
    struct SortKey
    {
        std::wstring_view name, fullPath, typeName;
        bool isDirectory;
        struct { bool directory; } shortcutTarget;
        FILETIME lastWriteTime;
        std::optional<std::uint64_t> fileSize;
        size_t index;
    };
    std::vector<SortKey> order;
    order.reserve(rows.size() - first);
    for (size_t i = first; i < rows.size(); ++i)
    {
        const auto& row = rows[i];
        const auto* entry = row.recursive.get();
        if (!entry && row.desktopKey.empty() && folders && row.folderIndex < folders->size())
            entry = &(*folders)[row.folderIndex];
        if (entry)
            order.push_back({entry->DisplayName(), entry->fullPath,
                entry->typeName.empty() ? sort::ExtensionOf(entry->name) : std::wstring_view(entry->typeName),
                entry->isDirectory, {entry->shortcutTarget.directory}, entry->lastWriteTime, entry->fileSize, i});
        else if (const auto* item = desktopItem ? desktopItem(row.desktopKey) : nullptr)
        {
            const DWORD attributes = GetFileAttributesW(item->parsingName.c_str());
            const bool directory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
            order.push_back({item->name, item->parsingName,
                item->typeName.empty() ? sort::ExtensionOf(item->name) : std::wstring_view(item->typeName),
                directory, {item->shortcutTarget.directory}, item->modifiedTime.value_or(FILETIME{}), item->fileSize, i});
        }
        else order.push_back({{}, {}, {}, false, {}, {}, {}, i});
    }
    sort::StableSort(order, mode, ascending);
    std::vector<State::Row> sorted;
    sorted.reserve(order.size());
    for (const auto& key : order) sorted.push_back(std::move(rows[key.index]));
    std::move(sorted.begin(), sorted.end(), rows.begin() + first);
}

snowdesktop::widget_item_layout::Layout SearchLayout(
    const ScrollingItemWidget& widget, const State::Section& section)
{
    const auto* data = widget.GetWidgetData();
    const RECT content = widget.GetContentViewportRect();
    const auto metrics = widget.GetItemVisualMetrics();
    if (section.recursive)
        return snowdesktop::widget_item_layout::ResolveList(content, widget.Cu(52.0f), {}, 1);
    if (data->listMode)
        return snowdesktop::widget_item_layout::ResolveList(content,
            std::max(widget.GetListRowHeight(), metrics.minimumListHeight),
            widget.GetListSpacing(), snowdesktop::list_detail_rules::ListColumns(*data));
    return snowdesktop::widget_item_layout::ResolveGrid(content,
        widget.IsPopupHosted()
            ? snowdesktop::collection_popup_layout::ResolveGridColumnCount(
                content.right - content.left, metrics.minimumGridWidth)
            : std::max(1, data->ViewSpan().columns), 0,
        metrics.minimumGridWidth, metrics.minimumGridHeight,
        widget.GetScrollingIconSpacing());
}
}

std::shared_ptr<Item> snowdesktop::CaptureSearchDragItem(const Item& item, DesktopApp* app, bool searchResult)
{
    std::shared_ptr<FolderEntry> entry;
    if (const auto* search = dynamic_cast<const SearchFolderIcon*>(&item))
        entry = std::make_shared<FolderEntry>(*search->GetIconEntry());
    else if (const auto* folder = dynamic_cast<const FolderEntryIcon*>(&item); folder && folder->GetFolderEntry())
        entry = std::make_shared<FolderEntry>(*folder->GetFolderEntry());
    else
    {
        entry = std::make_shared<FolderEntry>();
        entry->name = item.GetTitle(); entry->fullPath = item.GetPath();
        if (const auto* desktop = dynamic_cast<const DesktopIcon*>(&item); desktop && desktop->GetDesktopItem())
        {
            const auto& source = *desktop->GetDesktopItem();
            entry->typeName = source.typeName; entry->fileSize = source.fileSize;
            entry->lastWriteTime = source.modifiedTime.value_or(FILETIME{});
            entry->sysIconIndex = source.sysIconIndex;
            entry->iconBitmapSize = source.iconBitmapSize;
            if (source.iconBitmap) entry->iconBitmap = static_cast<HBITMAP>(
                CopyImage(source.iconBitmap, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
            entry->iconIsMediaThumbnail = source.iconIsMediaThumbnail;
        }
        const DWORD attributes = GetFileAttributesW(entry->fullPath.c_str());
        entry->isDirectory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    entry->selected = true;
    auto snapshot = std::make_shared<SearchFolderIcon>(entry, nullptr, app, item.GetSearchItemSource(),
        nullptr, searchResult);
    snapshot->SetBounds(item.GetBounds());
    return snapshot;
}

bool snowdesktop::IsLibraryFolderSearch(const ScrollingItemWidget* view)
{
    const auto* data = view ? view->GetWidgetData() : nullptr;
    return data && data->libraryLocations && view->UsesFolderSearch();
}

Item* snowdesktop::HitFolderSearchItem(ScrollingItemWidget& view, POINT point)
{
    const RECT content = view.GetContentViewportRect();
    if (!PtInRect(&content, point)) return nullptr;
    for (const auto& slot : view.GetSlots())
    {
        const RECT bounds = slot->GetBounds();
        if (PtInRect(&bounds, point)) return slot->GetItem();
    }
    return nullptr;
}

ScrollingItemWidget::ScrollingItemWidget(DesktopWidget* data, DesktopApp* app)
    : WidgetContainer(data, app), searchPresentationId_(data ? data->id : L"") {}

ScrollingItemWidget::SearchPresentation ScrollingItemWidget::CaptureSearchPresentation() const
{
    return {searchPresentationId_, searchText_, searchCursorPos_, searchSelectionAnchor_, searchFocused_, folderSearch_};
}

void ScrollingItemWidget::RestoreSearchPresentation(const SearchPresentation& state)
{
    if (state.widgetId != searchPresentationId_) return;
    searchText_ = state.text; searchCursorPos_ = state.cursor; searchSelectionAnchor_ = state.anchor;
    searchFocused_ = state.focused; folderSearch_ = state.results;
    if (folderSearch_ && !searchText_.empty()) folderSearch_->refreshRequested = true;
    InvalidateSlots();
}

void ScrollingItemWidget::RefreshFolderSearch()
{
    if (!folderSearch_ || searchText_.empty()) return;
    folderSearch_->refreshRequested = true;
    InvalidateSlots();
}

void ScrollingItemWidget::EnsureFolderSearch() const
{
    if (IsPreviewRendering()) return;
    // Ordinary directory previews filter locally. Library previews have the
    // same ordered set of sources as a library mapping.
    const bool localPreview = app_ && app_->folderPreview_ && data_ == &app_->dockFolderPopupWidget_ &&
        !data_->libraryLocations;
    if (!data_ || !app_ || localPreview || !data_->showSearchBox || searchText_.empty() ||
        (data_->type != DesktopWidgetType::FileCategories &&
        data_->type != DesktopWidgetType::FolderMapping &&
        data_->type != DesktopWidgetType::FileGroup &&
        data_->type != DesktopWidgetType::CollectionGroup))
    {
        if (folderSearch_ && !folderSearch_->identity.empty())
        {
            if (folderSearch_->worker) folderSearch_->worker->Stop();
            folderSearch_.reset();
        }
        return;
    }
    if (!folderSearch_) folderSearch_ = std::make_shared<State>();
    auto& state = *folderSearch_;
    std::vector<const DesktopWidget*> sources;
    const auto addSources = [&](const std::vector<std::wstring>& ids) {
        for (const auto& id : ids)
        {
            const auto index = app_->FindWidgetIndexById(id);
            if (index < app_->widgets_.size()) sources.push_back(&app_->widgets_[index]);
        }
    };
    if (const auto* fileGroup = dynamic_cast<const FileGroup*>(this)) addSources(fileGroup->GetVisibleSourceIds());
    else if (const auto* collectionGroup = dynamic_cast<const CollectionGroup*>(this)) addSources(collectionGroup->GetVisibleCollectionIds());
    else sources.push_back(data_);

    std::wstring sourceIdentity;
    std::vector<State::Source> libraryScopes;
    for (const auto* source : sources)
    {
        if (source->libraryLocations)
        {
            sourceIdentity += source->id + L"\n" + source->title + L"\n" + source->sourceLibraryAddress + L"\n";
            const auto address = snowdesktop::shell_refresh::FolderKey(source->sourceLibraryAddress);
            const auto& members = source->libraryLocations->members;
            std::vector<std::wstring> paths;
            for (const auto& member : members) paths.push_back(member.path);
            for (const auto& path : snowdesktop::category_collection_rules::ResolveTabOrder(
                    paths, app_->folderPreviewViews_.LibraryOrder(address)))
            {
                const auto member = std::ranges::find(members, path, &snowdesktop::item_location::LibraryMember::path);
                if (member == members.end()) continue;
                auto label = app_->folderPreviewViews_.LibraryTabName(address, snowdesktop::shell_refresh::FolderKey(path));
                if (label.empty()) label = member->displayName.empty() ? path : member->displayName;
                if (source != data_ && !source->title.empty()) label = source->title + L" / " + label;
                sourceIdentity += path + L"\n" + label + L"\n";
                libraryScopes.push_back({source->id, std::move(label), path, {path}});
            }
            continue;
        }
        sourceIdentity += source->id + L"\n" + source->title + L"\n" + source->sourceFolderPath + L"\n";
        for (const auto& key : source->itemKeys) sourceIdentity += key + L"\n";
        for (const auto& entry : source->folderEntries) sourceIdentity += entry.fullPath + L"\n" + entry.name + L"\n";
    }
    std::wstring identity = searchText_ + L"\n" + sourceIdentity;
    if (state.identity != identity || state.refreshRequested)
    {
        const bool sameQuery = state.query == searchText_;
        state.refreshRequested = false;
        const bool sourcesChanged = state.sourceIdentity != sourceIdentity || !state.worker;
        state.sourceIdentity = std::move(sourceIdentity);
        state.identity = std::move(identity);
        state.modelIdentity.clear();
        state.query = searchText_;
        if (!sameQuery)
        {
            state.rows.clear(); state.allRows.clear(); state.sections.clear(); state.results.clear();
            state.visibleLimits.clear();
            state.scrollOffset = 0;
        }
        const_cast<ScrollingItemWidget*>(this)->InvalidateSlots();
        state.pending = true;
        ++state.generation;
        if (sourcesChanged)
        {
            if (state.worker) state.worker->Stop();
            state.sources.clear();
            for (const auto* source : sources)
            {
                if (source->libraryLocations)
                {
                    for (auto& scope : libraryScopes)
                        if (scope.id == source->id) state.sources.push_back(std::move(scope));
                    continue;
                }
                State::Source scope;
                scope.id = source->id;
                scope.title = source->title.empty()
                    ? (source->type == DesktopWidgetType::FolderMapping
                        ? _LW("widget.folder_mapping") : _LW("widget.desktop_files")) : source->title;
                if (source->type == DesktopWidgetType::FolderMapping)
                {
                    if (!source->sourceFolderPath.empty())
                        scope.roots.push_back(source->sourceFolderPath);
                }
                else for (const auto& key : source->itemKeys)
                {
                    const size_t index = app_->FindItemIndexByKey(key);
                    if (index >= app_->items_.size()) continue;
                    const auto& item = app_->items_[index];
                    const DWORD attrs = GetFileAttributesW(item.parsingName.c_str());
                    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
                        scope.roots.push_back(item.parsingName);
                }
                state.sources.push_back(std::move(scope));
            }
            const auto scopes = state.sources;
            const auto provider = state.search;
            state.worker = std::make_unique<snowdesktop::QuickNavigationEverythingSearchAsync>(
                [scopes, provider](const std::wstring& query, DWORD limit) {
                    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                    struct ComScope { HRESULT result; ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); } } comScope{com};
                    snowdesktop::QuickNavigationEverythingSearchResponse response;
                    auto client = provider ? nullptr : std::make_unique<EverythingSearchClient>();
                    std::unordered_set<std::wstring> seen;
                    std::unordered_map<std::wstring, int> icons;
                    bool queried = false;
                    for (const auto& scope : scopes)
                    {
                        if (scope.roots.empty()) continue;
                        queried = true;
                        std::wstring scoped = L"<";
                        for (const auto& root : scope.roots)
                        {
                            if (scoped.size() > 1) scoped += L"|";
                            scoped += L"\"" + RootPath(root) + L"\"";
                        }
                        scoped += L"> <" + query + L">";
                        auto part = provider ? provider(scoped, limit)
                            : snowdesktop::QuickNavigationEverythingSearchResponse{client->Search(scoped, limit), client->LastError()};
                        if (part.error != ERROR_SUCCESS) { response.error = part.error; return response; }
                        for (auto& result : part.results)
                            if (seen.insert(ToUpperInvariant(result.path)).second)
                            {
                                const wchar_t* extension = PathFindExtensionW(result.path.c_str());
                                const std::wstring key = result.isDirectory ? L"folder" : ToUpperInvariant(extension);
                                if (!icons.contains(key))
                                {
                                    SHFILEINFOW info{};
                                    const auto loaded = SHGetFileInfoW(result.isDirectory ? L"folder" : extension,
                                        result.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
                                        &info, sizeof(info), SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
                                    icons.emplace(key, loaded ? info.iIcon : -1);
                                }
                                result.systemIconIndex = icons.at(key);
                                response.results.push_back(std::move(result));
                            }
                    }
                    if (!queried)
                    {
                        if (provider) response.error = provider(query, 1).error;
                        else { client->Search(query, 1); response.error = client->LastError(); }
                    }
                    return response;
                });
        }
        // Each source is queried independently so a busy mapped folder cannot
        // consume the result budget of another source in the group.
        if (!state.worker->Submit(app_->hwnd_, snowdesktop::WidgetFolderSearchReadyMessage(),
                {state.generation, state.query, MAXDWORD})) state.pending = false;
    }
    bool changed = false;
    if (state.worker)
        if (auto completed = state.worker->TakeCompleted(); completed &&
            completed->generation == state.generation && completed->query == state.query)
        {
            state.pending = false;
            state.results = std::move(completed->results);
            changed = true;
        }
    std::wstring modelIdentity = state.identity + std::to_wstring(static_cast<int>(data_->contentSortColumn)) +
        std::to_wstring(data_->contentSortAscending);
    for (const auto* source : sources)
        if (!source->libraryLocations)
            modelIdentity += source->activeCategoryId + std::to_wstring(source->showFileCategories);
    if (!changed && state.modelIdentity == modelIdentity) return;
    state.modelIdentity = std::move(modelIdentity);

    // Rebuild lightweight references from current native filters/sort order.
    // The recursive backing entries are retained to preserve selection.
    std::unordered_map<std::wstring, std::shared_ptr<FolderEntry>> previous;
    for (const auto& row : state.allRows)
        if (row.recursive)
            previous.emplace(SearchEntryKey(row.sourceId, row.libraryMember, row.indexed, row.recursive->fullPath),
                row.recursive);
    std::vector<State::Row> rows;
    std::vector<State::Section> sections;
    std::unordered_map<std::wstring, std::unordered_set<std::wstring>> directPaths;
    std::unordered_set<std::wstring> desktopKeys;
    const auto desktopItem = [&](const std::wstring& key) -> const DesktopItem* {
        const size_t index = app_->FindItemIndexByKey(key);
        return index < app_->items_.size() ? &app_->items_[index] : nullptr;
    };
    const auto addDirect = [&](const DesktopWidget& source, std::unordered_set<std::wstring>& paths) {
        if (source.type == DesktopWidgetType::FileCategories || source.type == DesktopWidgetType::Collection)
        {
            const auto* categories = dynamic_cast<const FileCategories*>(this);
            const auto& keys = categories ? categories->GetSearchResultKeys() : source.itemKeys;
            for (const auto& key : keys)
            {
                const auto* item = desktopItem(key);
                if (!item || !NameMatchesQuery(item->name, searchText_)) continue;
                paths.insert(ToUpperInvariant(item->parsingName));
                if (desktopKeys.insert(ToUpperInvariant(item->layoutKey)).second)
                    rows.push_back({source.id, key, 0, {}});
            }
            return;
        }
        const auto appendFolder = [&](size_t i) {
            const auto& entry = source.folderEntries[i];
            if (!NameMatchesQuery(entry.name, searchText_)) return;
            paths.insert(ToUpperInvariant(entry.fullPath));
            rows.push_back({source.id, {}, i, {}});
        };
        if (const auto* mapping = dynamic_cast<const FolderMapping*>(this))
            for (const auto index : mapping->GetVisibleEntryIndices()) appendFolder(index);
        else
            for (size_t index = 0; index < source.folderEntries.size(); ++index) appendFolder(index);
    };
    for (const auto& scope : state.sources)
    {
        const auto source = std::ranges::find_if(sources, [&](const auto* widget) { return widget->id == scope.id; });
        if (source == sources.end()) continue;
        const size_t first = rows.size();
        const auto scopeKey = SectionSourceKey(scope);
        auto& paths = directPaths[scopeKey];
        if (scope.libraryMember.empty())
            addDirect(**source, paths);
        else if (const auto* entries = LibrarySearchEntries(**source, scope.libraryMember))
        {
            for (size_t index = 0; index < entries->size(); ++index)
            {
                const auto& entry = (*entries)[index];
                if (!NameMatchesQuery(entry.name, searchText_)) continue;
                if (!paths.insert(ToUpperInvariant(entry.fullPath)).second) continue;
                // Keep the backing entry alive through a tab change or drag.
                auto& result = previous[SearchEntryKey(scope.id, scope.libraryMember, false, entry.fullPath)];
                if (!result) result = std::make_shared<FolderEntry>();
                CopyLibrarySearchMetadata(*result, entry);
                rows.push_back({scope.id, {}, index, result, false, scope.libraryMember});
            }
        }
        if (IsGroupWidgetType(data_->type) || !scope.libraryMember.empty())
            SortSearchSection(rows, first, data_->contentSortColumn, data_->contentSortAscending,
                desktopItem, &(*source)->folderEntries);
        if (rows.size() > first)
            sections.push_back({IsGroupWidgetType(data_->type) || !scope.libraryMember.empty() ? scope.title : L"",
                first, rows.size() - first, rows.size() - first, scopeKey + L"\ndirect", false});
    }
    for (const auto& scope : state.sources)
    {
        const size_t first = rows.size();
        const auto scopeKey = SectionSourceKey(scope);
        const auto& paths = directPaths[scopeKey];
        for (const auto& result : state.results)
        {
            if (snowdesktop::shell_item_visibility::IsAlwaysHidden(result.path) ||
                paths.contains(ToUpperInvariant(result.path)) ||
                !std::any_of(scope.roots.begin(), scope.roots.end(), [&](const auto& root) { return Inside(result.path, root); })) continue;
            auto& entry = previous[SearchEntryKey(scope.id, scope.libraryMember, true, result.path)];
            if (!entry) entry = std::make_shared<FolderEntry>();
            entry->name = result.name;
            entry->fullPath = result.path;
            entry->isDirectory = result.isDirectory;
            entry->lastWriteTime = result.dateModified;
            entry->sysIconIndex = result.systemIconIndex;
            rows.push_back({scope.id, {}, 0, entry, true, scope.libraryMember});
        }
        SortSearchSection(rows, first, data_->contentSortColumn, data_->contentSortAscending);
        if (rows.size() > first) sections.push_back({scope.title, first, rows.size() - first,
            rows.size() - first, scopeKey + L"\nrecursive", true});
    }
    std::vector<State::Row> visibleRows;
    for (auto& section : sections)
    {
        const size_t first = section.first;
        section.first = visibleRows.size();
        section.count = std::min(section.total, std::max<size_t>(20, state.visibleLimits[section.key]));
        visibleRows.insert(visibleRows.end(), rows.begin() + first, rows.begin() + first + section.count);
    }
    state.allRows = std::move(rows);
    rows = std::move(visibleRows);
    if (rows.size() != state.rows.size()) changed = true;
    if (!changed)
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].sourceId != state.rows[i].sourceId || rows[i].desktopKey != state.rows[i].desktopKey ||
                rows[i].folderIndex != state.rows[i].folderIndex || rows[i].recursive != state.rows[i].recursive ||
                rows[i].indexed != state.rows[i].indexed || rows[i].libraryMember != state.rows[i].libraryMember)
                { changed = true; break; }
    state.rows = std::move(rows); state.sections = std::move(sections);
    if (changed) const_cast<ScrollingItemWidget*>(this)->InvalidateSlots();
}

bool ScrollingItemWidget::UsesFolderSearch() const
{
    if (IsPreviewRendering()) return false;
    EnsureFolderSearch();
    return folderSearch_ && folderSearch_->UsesResultRows();
}

size_t ScrollingItemWidget::FolderSearchCount() const { return folderSearch_->rows.size(); }

bool ScrollingItemWidget::HitTestSearchDrop(POINT point, Slot*& slot, HitRegion& region)
{
    if (!IsSearchActive()) return false;
    const RECT content = GetContentViewportRect();
    if (!PtInRect(&content, point)) return false;
    const bool groupedResults = UsesFolderSearch();

    slot = nullptr;
    region = HitRegion::Blocked;
    if (FolderSearchMoreAtPoint(point) != static_cast<size_t>(-1)) return true;
    for (const auto& candidate : GetSlots())
    {
        const RECT cell = candidate->GetBounds();
        if (!PtInRect(&cell, point)) continue;
        auto* item = candidate->GetItem();
        if (!item) break;
        const auto paths = app_->dragDropController_.IsExternalDragActive()
            ? app_->externalFileDropPaths_ : app_->dragSession_.SourceList().FilePaths();
        const auto path = item->GetPath();
        if (std::ranges::any_of(paths, [&](const auto& source) { return PathsEqualInsensitive(source, path); }))
            return true;
        const auto* folder = dynamic_cast<const FolderEntryIcon*>(item);
        const auto* entry = folder ? folder->GetFolderEntry() : nullptr;
        if (const auto* search = dynamic_cast<const SearchFolderIcon*>(folder))
            entry = search->GetIconEntry();
        if (!item->IsSelected() && candidate->HitTest(point) == HitRegion::Handoff &&
            (!entry || entry->isDirectory || entry->shortcutTarget.directory))
        {
            if (app_->IsSelfContainedFolderDrop(paths, path)) return true;
            slot = app_->popupDragTarget_.BindHandoff(this, cell, candidate->GetIndex(),
                SlotFeedbackRole::Popup, folder ? static_cast<const void*>(folder->GetFolderEntry()) : item,
                [&] { return CopyMemberForPress(*item); });
            region = HitRegion::Handoff;
            return true;
        }
        break;
    }
    if (!groupedResults) return true;

    // A local section identifies the physical member even if another tab is active.
    int y = content.top - GetFolderSearchScrollOffset();
    for (const auto& section : folderSearch_->sections)
    {
        const int top = y;
        if (!section.title.empty()) y += Cu(data_->listMode ? 28.0f : 36.0f);
        y += snowdesktop::widget_item_layout::ContentHeight(SearchLayout(*this, section), section.count);
        if (point.y >= top && point.y < y)
        {
            if (section.recursive) return true;
            const auto& row = folderSearch_->rows[section.first];
            auto* group = dynamic_cast<FileGroup*>(this);
            auto* mapping = dynamic_cast<FolderMapping*>(group ? group->GetSourceContainerById(row.sourceId) : this);
            if (!mapping) return true;
            const RECT bounds{content.left, std::max<LONG>(content.top, top),
                content.right, std::min<LONG>(content.bottom, y)};
            return mapping->BindDirectoryDrop(bounds, row.libraryMember, slot, region);
        }
        if (section.count < section.total) y += Cu(30.0f);
    }
    return true;
}

int ScrollingItemWidget::GetFolderSearchScrollOffset() const
{
    if (!folderSearch_) return 0;
    const int maximum = folderSearch_->UsesResultRows()
        ? std::max(0, FolderSearchContentHeight() - GetVisibleContentHeight() + Cu(kMinCellHeight / 2.0f))
        : GetMaxScrollOffset();
    return std::clamp(folderSearch_->scrollOffset, 0, maximum);
}

bool ScrollingItemWidget::SetFolderSearchScrollOffset(int offset)
{
    EnsureFolderSearch();
    if (!folderSearch_ || searchText_.empty()) return false;
    folderSearch_->scrollOffset = std::max(0, offset);
    folderSearch_->scrollOffset = GetFolderSearchScrollOffset();
    InvalidateSlots();
    return true;
}

int ScrollingItemWidget::FolderSearchContentHeight() const
{
    int height = 0;
    for (const auto& section : folderSearch_->sections)
    {
        if (!section.title.empty()) height += Cu(data_->listMode ? 28.0f : 36.0f);
        height += snowdesktop::widget_item_layout::ContentHeight(SearchLayout(*this, section), section.count);
        if (section.count < section.total) height += Cu(30.0f);
    }
    if (folderSearch_->pending && !folderSearch_->rows.empty()) height += Cu(30.0f);
    return height;
}

RECT ScrollingItemWidget::FolderSearchItemRect(size_t index) const
{
    int y = 0;
    // Geometry must not re-enter UsesFolderSearch/scan source membership for
    // every result while materializing slots or extending a marquee.
    const int scroll = GetFolderSearchScrollOffset();
    for (const auto& section : folderSearch_->sections)
    {
        const auto layout = SearchLayout(*this, section);
        if (!section.title.empty()) y += Cu(data_->listMode ? 28.0f : 36.0f);
        if (index >= section.first && index - section.first < section.count)
        {
            RECT cell = snowdesktop::widget_item_layout::ItemRect(layout, index - section.first, scroll);
            OffsetRect(&cell, 0, y);
            return cell;
        }
        y += snowdesktop::widget_item_layout::ContentHeight(layout, section.count);
        if (section.count < section.total) y += Cu(30.0f);
    }
    return {};
}

Item* ScrollingItemWidget::FolderSearchItem(size_t index, bool dragCache) const
{
    if (index >= FolderSearchCount()) return nullptr;
    const auto& row = folderSearch_->rows[index];
    auto* owner = const_cast<ScrollingItemWidget*>(this);
    std::unique_ptr<Item> item;
    if (row.recursive)
    {
        std::function<const FolderEntry*()> iconEntry;
        if (!row.indexed && !row.libraryMember.empty())
        {
            iconEntry = [app = app_, popup = data_ == &app_->dockFolderPopupWidget_,
                sourceId = row.sourceId, member = row.libraryMember, index = row.folderIndex,
                path = row.recursive->fullPath]() -> const FolderEntry* {
                const auto sourceIndex = popup ? app->widgets_.size() : app->FindWidgetIndexById(sourceId);
                const DesktopWidget* source = popup ? &app->dockFolderPopupWidget_
                    : sourceIndex < app->widgets_.size() ? &app->widgets_[sourceIndex] : nullptr;
                if (!source || source->id != sourceId || !source->libraryLocations) return nullptr;
                const auto* entries = LibrarySearchEntries(*source, member);
                if (!entries) return nullptr;
                if (index < entries->size() && PathsEqualInsensitive((*entries)[index].fullPath, path)) return &(*entries)[index];
                const auto found = std::ranges::find_if(*entries,
                    [&](const auto& entry) { return PathsEqualInsensitive(entry.fullPath, path); });
                return found != entries->end() ? &*found : nullptr;
            };
        }
        item = std::make_unique<SearchFolderIcon>(row.recursive, owner, app_,
            SearchItemSource{row.sourceId, row.libraryMember}, std::move(iconEntry));
    }
    else if (!row.desktopKey.empty())
    {
        const size_t i = app_->FindItemIndexByKey(row.desktopKey);
        if (i < app_->items_.size()) item = std::make_unique<SearchDesktopIcon>(&app_->items_[i], owner, app_, row.sourceId);
    }
    else
    {
        const size_t i = app_->FindWidgetIndexById(row.sourceId);
        auto* source = data_->id == row.sourceId ? data_ : i < app_->widgets_.size() ? &app_->widgets_[i] : nullptr;
        if (source && row.folderIndex < source->folderEntries.size())
            item = std::make_unique<SearchFolderIcon>(&source->folderEntries[row.folderIndex], owner, app_,
                SearchItemSource{row.sourceId, row.libraryMember});
    }
    if (!item) return nullptr;
    item->SetBounds(FolderSearchItemRect(index));
    auto* raw = item.get();
    (dragCache ? dragSourceCache_ : slotItemCache_).push_back(std::move(item));
    return raw;
}

std::unique_ptr<Item> ScrollingItemWidget::CopyMemberForPress(const Item& item)
{
    // A search hit also owns the backing entry. Preserve that ownership when
    // the search replaces its rows and the popup rebuilds its slots.
    if (const auto* search = dynamic_cast<const SearchFolderIcon*>(&item))
        return std::make_unique<SearchFolderIcon>(*search);
    if (const auto* search = dynamic_cast<const SearchDesktopIcon*>(&item))
        return std::make_unique<SearchDesktopIcon>(*search);
    if (const auto* desktop = dynamic_cast<const DesktopIcon*>(&item))
        return std::make_unique<DesktopIcon>(*desktop);
    if (const auto* folder = dynamic_cast<const FolderEntryIcon*>(&item))
        return std::make_unique<FolderEntryIcon>(*folder);
    return nullptr;
}

std::vector<std::unique_ptr<Slot>> ScrollingItemWidget::BuildFolderSearchSlots()
{
    slotItemCache_.clear();
    std::vector<std::unique_ptr<Slot>> slots;
    const RECT viewport = GetContentViewportRect();
    const int scroll = GetScrollOffset();
    const int visibleHeight = std::max<int>(1, viewport.bottom - viewport.top);
    int y = 0;
    for (const auto& section : folderSearch_->sections)
    {
        const auto layout = SearchLayout(*this, section);
        if (!section.title.empty()) y += Cu(data_->listMode ? 28.0f : 36.0f);
        const int height = snowdesktop::widget_item_layout::ContentHeight(layout, section.count);
        if (y < scroll + visibleHeight && y + height > scroll)
        {
            const auto range = snowdesktop::widget_item_layout::VisibleRange(layout, section.count, scroll - y, visibleHeight);
            for (size_t local = range.first; local < range.second; ++local)
            {
                const size_t index = section.first + local;
                const RECT cell = snowdesktop::widget_item_layout::ItemRect(layout, local, scroll - y);
                if (cell.bottom <= viewport.top || cell.top >= viewport.bottom) continue;
                auto slot = std::make_unique<Slot>(this, cell, index);
                auto* item = FolderSearchItem(index, false);
                const auto& row = folderSearch_->rows[index];
                if (item && !row.indexed && !row.libraryMember.empty() && !IsPreviewRendering())
                {
                    const auto* entry = static_cast<SearchFolderIcon*>(item)->GetIconEntry();
                    if (entry != row.recursive.get() && entry->iconState != IconState::FullQuality)
                    {
                        IconLoadTask task;
                        task.sourceStamp = snowdesktop::shell_icon_request::Stamp(*entry);
                        task.serial = app_->iconLoadSerial_;
                        task.widgetId = row.sourceId;
                        task.layoutKey = ToUpperInvariant(entry->fullPath);
                        task.sysIconIndex = entry->sysIconIndex;
                        task.parsingName = task.folderPath = entry->fullPath;
                        task.isDesktopItem = false;
                        task.phase = entry->iconState == IconState::IconReady
                            ? IconLoadPhase::Phase2 : IconLoadPhase::Phase1;
                        app_->EnqueueIconLoad(std::move(task));
                    }
                }
                slot->SetItem(item);
                slots.push_back(std::move(slot));
            }
        }
        y += height;
        if (section.count < section.total) y += Cu(30.0f);
    }
    return slots;
}

std::vector<size_t> ScrollingItemWidget::FolderSearchSelectedIndices() const
{
    std::vector<size_t> selected;
    for (size_t i = 0; i < FolderSearchCount(); ++i)
    {
        const auto& row = folderSearch_->rows[i];
        bool isSelected = row.recursive && row.recursive->selected;
        if (!row.desktopKey.empty())
        {
            const size_t index = app_->FindItemIndexByKey(row.desktopKey);
            isSelected = index < app_->items_.size() && app_->items_[index].selected;
        }
        else if (!row.recursive)
        {
            const size_t index = app_->FindWidgetIndexById(row.sourceId);
            const auto* source = data_->id == row.sourceId ? data_
                : index < app_->widgets_.size() ? &app_->widgets_[index] : nullptr;
            isSelected = source && row.folderIndex < source->folderEntries.size() && source->folderEntries[row.folderIndex].selected;
        }
        if (isSelected) selected.push_back(i);
    }
    return selected;
}

std::vector<Item*> ScrollingItemWidget::FolderSearchSelectedItems() const
{
    dragSourceCache_.clear();
    std::vector<Item*> selected;
    for (size_t i : FolderSearchSelectedIndices())
        if (auto* item = FolderSearchItem(i, true)) selected.push_back(item);
    return selected;
}

void ScrollingItemWidget::ApplyFolderSearchMarquee(const RECT& contentRect)
{
    dragSourceCache_.clear();
    for (size_t index : FolderSearchSelectedIndices())
        if (auto* item = FolderSearchItem(index, true)) item->SetSelected(false);
    const int scroll = GetScrollOffset();
    const auto& pending = PendingFileLayout();
    for (size_t i = 0; i < FolderSearchCount(); ++i)
    {
        const auto position = pending.Member(i);
        if (!position) continue;
        RECT cell = FolderSearchItemRect(*position);
        OffsetRect(&cell, 0, scroll);
        if (RectsIntersect(cell, contentRect))
            if (auto* item = FolderSearchItem(i, true)) item->SetSelected(true);
    }
}

std::wstring ScrollingItemWidget::FolderSearchSourceId(const Item* item) const
{
    return item ? std::wstring(item->GetSearchItemSource().widgetId) : std::wstring{};
}

std::wstring ScrollingItemWidget::FolderSearchSourceId(size_t index) const
{
    return folderSearch_ && index < folderSearch_->rows.size() ? folderSearch_->rows[index].sourceId : std::wstring{};
}

RECT ScrollingItemWidget::GetFolderSearchMoreRect(size_t sectionIndex) const
{
    if (!folderSearch_ || sectionIndex >= folderSearch_->sections.size()) return {};
    const RECT content = GetContentViewportRect();
    int y = content.top - GetScrollOffset();
    for (size_t i = 0; i <= sectionIndex; ++i)
    {
        const auto& section = folderSearch_->sections[i];
        if (!section.title.empty()) y += Cu(data_->listMode ? 28.0f : 36.0f);
        y += snowdesktop::widget_item_layout::ContentHeight(SearchLayout(*this, section), section.count);
        if (i == sectionIndex)
            return section.count < section.total ? RECT{content.left, y, content.right, y + Cu(30.0f)} : RECT{};
        if (section.count < section.total) y += Cu(30.0f);
    }
    return {};
}

size_t ScrollingItemWidget::FolderSearchMoreAtPoint(POINT point) const
{
    if (!UsesFolderSearch()) return static_cast<size_t>(-1);
    const RECT content = GetContentViewportRect();
    if (!PtInRect(&content, point)) return static_cast<size_t>(-1);
    for (size_t i = 0; i < folderSearch_->sections.size(); ++i)
    {
        const RECT rect = GetFolderSearchMoreRect(i);
        if (PtInRect(&rect, point)) return i;
    }
    return static_cast<size_t>(-1);
}

bool ScrollingItemWidget::ExpandFolderSearchAtPoint(POINT point)
{
    const size_t sectionIndex = FolderSearchMoreAtPoint(point);
    if (sectionIndex == static_cast<size_t>(-1)) return false;
    const auto section = folderSearch_->sections[sectionIndex];
    folderSearch_->visibleLimits[section.key] = section.count + 20;
    folderSearch_->modelIdentity.clear();
    EnsureFolderSearch(); InvalidateSlots();
    return true;
}

std::wstring ScrollingItemWidget::FolderSearchNotice() const
{
    if (folderSearch_ && folderSearch_->pending) return _LW("settings.widgets.searching");
    return _LW("widget.categories.no_results");
}

void ScrollingItemWidget::DrawFolderSearch(ID2D1DeviceContext* context)
{
    const RECT content = GetContentViewportRect();
    DrawDetailsHeader(context, content);
    const bool light = UsesLightContentTheme();
    const auto subtle = light ? D2D1::ColorF(0, 0, 0, 0.72f) : D2D1::ColorF(1, 1, 1, 0.52f);
    const bool privacy = IsPrivacyActive();
    const size_t memberCount = FolderSearchCount();
    const auto drawSearchLabels = [&]
    {
        if (memberCount == 0)
        {
            app_->DrawD2DText(context, FolderSearchNotice(), content, GetCuTextFormat(13.0f, false, true), subtle);
            return;
        }
        int y = content.top - GetScrollOffset();
        for (size_t i = 0; i < folderSearch_->sections.size(); ++i)
        {
            const auto& section = folderSearch_->sections[i];
            if (!section.title.empty())
            {
                const int height = Cu(data_->listMode ? 28.0f : 36.0f);
                RECT label{content.left + Cu(8.0f), y, content.right - Cu(8.0f), y + height};
                auto* format = light ? GetCuTextFormatWeight(13.0f, DWRITE_FONT_WEIGHT_LIGHT, false) : GetCuTextFormat(13.0f, false, false);
                if (section.recursive)
                {
                    RECT kind = label;
                    const int width = std::min<int>(Cu(148.0f), (label.right - label.left) * 2 / 3);
                    kind.left = kind.right - width;
                    label.right = std::max<LONG>(label.left, kind.left - Cu(8.0f));
                    app_->DrawD2DTextEllipsis(context, _LW("widget.search.everything_results"), kind,
                        format, subtle, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                }
                app_->DrawD2DTextEllipsis(context, section.title, label, format, subtle,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                y += height;
            }
            y += snowdesktop::widget_item_layout::ContentHeight(SearchLayout(*this, section), section.count);
            if (section.count < section.total)
            {
                const RECT more = GetFolderSearchMoreRect(i);
                app_->DrawD2DText(context, _LW("quickNav.more"), more,
                    GetCuTextFormat(12.0f, false, true), PtInRect(&more, app_->lastMousePoint_)
                        ? (light ? D2D1::ColorF(0, 0, 0, 1) : D2D1::ColorF(1, 1, 1, 1)) : subtle);
                y += Cu(30.0f);
            }
        }
        if (folderSearch_->pending)
        {
            RECT notice{content.left, y, content.right, y + Cu(30.0f)};
            app_->DrawD2DText(context, FolderSearchNotice(), notice, GetCuTextFormat(12.0f, false, true), subtle);
        }
    };
    DrawMemberCells(context, content, memberCount, {data_->listMode, privacy, light}, drawSearchLabels);
}

void ScrollingItemWidget::DrawFolderSearchResult(ID2D1DeviceContext* context, RECT cell,
    const Item& item, const MemberListPresentation& presentation, bool light, bool hovered) const
{
    namespace row = snowdesktop::file_search_result_row;
    const auto subtle = light ? D2D1::ColorF(0, 0, 0, 0.72f) : D2D1::ColorF(1, 1, 1, 0.52f);
    const auto modified = row::ModifiedTime(presentation.details.modifiedTime.value_or(FILETIME{}));
    const auto geometry = row::Resolve(cell, {Cu(28.0f), Cu(12.0f), Cu(10.0f), Cu(6.0f),
        Cu(19.0f), Cu(5.0f), Cu(118.0f), Cu(156.0f), Cu(8.0f)}, !modified.empty());
    app_->DrawD2DRoundedRectangle(context, cell, static_cast<float>(Cu(4.0f)),
        light ? D2D1::ColorF(0, 0, 0, item.IsSelected() ? 0.15f : hovered ? 0.08f : 0.0f)
              : D2D1::ColorF(1, 1, 1, item.IsSelected() ? 0.19f : hovered ? 0.09f : 0.0f), D2D1::ColorF(0, 0));
    {
        std::optional<snowdesktop::ScopedContentOpacityLayer> layer;
        if (const float opacity = MemberIconOpacity(); opacity < 1.0f)
            layer.emplace(context, D2D1::InfiniteRect(), opacity);
        app_->DrawD2DRoundedRectangle(context, geometry.icon, static_cast<float>(Cu(4.0f)),
            D2D1::ColorF(1, 1, 1, 0.08f), D2D1::ColorF(1, 1, 1, 0.12f));
        app_->DrawQuickNavSysIcon(context, presentation.systemIcon, geometry.icon);
    }
    if (presentation.drawTitle) app_->DrawD2DTextEllipsis(context, item.GetTitle(), geometry.name, GetCuTextFormat(13.0f, false, false),
        light ? D2D1::ColorF(0, 0, 0, 0.92f) : D2D1::ColorF(1, 1, 1, 0.92f),
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    app_->DrawD2DTextEllipsis(context, item.GetPath(), geometry.path, GetCuTextFormat(11.0f, false, false),
        subtle, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!modified.empty()) app_->DrawD2DTextEllipsis(context, modified, geometry.modified,
        GetCuTextFormat(11.0f, false, false), subtle, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}
