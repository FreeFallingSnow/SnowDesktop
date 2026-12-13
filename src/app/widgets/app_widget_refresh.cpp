#include "app/app.h"
#include "app/layout/grid_geometry.h"
#include "diagnostics/diagnostic_log.h"
#include "app/shell/icon_load_task.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "shell/shell_item_visibility.h"
#include "widgets/folder_member_order.h"
#include "app/shell/shell_icon_request.h"
#include "layout/folder_mapping_rules.h"
#include "layout/list_detail_rules.h"
#include "widgets/file_category_auto_collect_rules.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

// Folder-mapping enumeration and automatic file-category collection.

namespace snowdesktop::shell_refresh
{
namespace
{
FolderSnapshot ReadPhysicalFolder(
    const std::wstring& path, bool showHiddenItems, MetadataCache* cache)
{
    FolderSnapshot result;
    result.path = path;
    MetadataMap* metadata = cache ? &cache->folders[FolderKey(path)] : nullptr;
    std::unordered_set<std::wstring> seenMetadata;
    if (path.empty())
    {
        result.complete = true;
        result.error = ERROR_INVALID_NAME;
        return result;
    }
    // 磁盘根目录（如 "C:\"）自身以反斜杠结尾：直接拼接会生成 "C:\\名称"
    // 这种双反斜杠路径，SHParseDisplayName 对其返回 E_INVALIDARG，
    // 图标加载任务因此永远无法入队，条目只能停留在占位图标。
    // ChildPath 先剥离尾部分隔符，再用单一反斜杠拼接搜索串与条目路径。
    std::wstring search =
        snowdesktop::folder_mapping_rules::ChildPath(
            path, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(search.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        result.error = error;
        result.complete = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        if (metadata && result.complete) metadata->clear();
        return result;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (snowdesktop::shell_item_visibility::
                IsAlwaysHidden(fd.cFileName))
            continue;
        if (!showHiddenItems && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        FolderEntry entry;
        entry.name = fd.cFileName;
        entry.fullPath =
            snowdesktop::folder_mapping_rules::ChildPath(
                path, fd.cFileName);
        entry.isDirectory = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.displayName = ReadFolderDisplayName(entry.fullPath, entry.name,
            [](const std::wstring& itemPath, SHFILEINFOW& info) {
                // No icon/image-list query and no Shell work on the UI thread.
                return SHGetFileInfoW(itemPath.c_str(), 0, &info, sizeof(info),
                    SHGFI_DISPLAYNAME) != 0;
            }, entry.isDirectory);
        entry.lastWriteTime = fd.ftLastWriteTime;
        if (!entry.isDirectory)
        {
            entry.fileSize =
                (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) |
                static_cast<std::uint64_t>(fd.nFileSizeLow);
        }
        const auto key = ToUpperInvariant(entry.fullPath);
        const auto stamp = FileStamp::From(fd);
        const auto cached = metadata ? metadata->find(key) : MetadataMap::iterator{};
        if (metadata && cached != metadata->end() && cached->second.Matches(entry.fullPath, stamp))
        {
            entry.sysIconIndex = cached->second.info.iIcon;
            entry.typeName = cached->second.info.szTypeName;
            if (cached->second.absoluteId.get())
                result.absoluteIds.emplace(key, Pidl(ILCloneFull(cached->second.absoluteId.get())));
            ++cache->hits;
            seenMetadata.insert(key);
        }
        else entry.sysIconIndex = -1;
        result.entries.push_back(std::move(entry));
    } while (FindNextFileW(hFind, &fd));
    const DWORD error = GetLastError();
    result.complete = error == ERROR_NO_MORE_FILES;
    result.error = result.complete ? ERROR_SUCCESS : error;
    FindClose(hFind);
    if (metadata && result.complete)
        std::erase_if(*metadata, [&](const auto& entry) { return !seenMetadata.contains(entry.first); });
    return result;
}

}

FolderSnapshot ReadFolder(const std::wstring& path, bool showHiddenItems, MetadataCache* cache)
{
    if (!item_location::IsLibraryAddress(path))
        return ReadPhysicalFolder(path, showHiddenItems, cache);

    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return ReadPhysicalFolder(path, showHiddenItems, cache);

    FolderSnapshot result;
    result.path = path;
    auto library = item_location::ReadLibraryLocations(path);
    // Explorer can replace a definition while Shell is reading it. Retry on
    // the existing read worker before publishing a failure for this revision.
    for (const auto delay : {100, 250, 500})
    {
        if (library) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        library = item_location::ReadLibraryLocations(path);
    }
    if (!library)
    {
        result.error = ERROR_PATH_NOT_FOUND;
        return result;
    }

    std::unordered_set<std::wstring> directories;
    std::erase_if(library->members, [&](const auto& member) {
        return !directories.insert(FolderKey(member.path)).second;
    });
    for (auto& member : library->members)
    {
        const DWORD memberAttributes = GetFileAttributesW(member.path.c_str());
        member.available = memberAttributes != INVALID_FILE_ATTRIBUTES &&
            (memberAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    result.libraryLocations = std::make_shared<const item_location::LibraryLocations>(std::move(*library));
    result.complete = true;
    return result;
}

}

std::wstring DesktopApp::LibraryFolderOrderKey(const DesktopWidget& widget, const std::wstring& directory) const
{
    const auto path = snowdesktop::shell_refresh::FolderKey(directory.empty() ? widget.sourceFolderPath : directory);
    if (&widget == &dockFolderPopupWidget_ && folderPreview_) return path;
    return L"library-mapping:" + LibrarySelectionOwner(widget) + L"\n" + path;
}

const std::wstring& DesktopApp::LibrarySelectionOwner(const DesktopWidget& widget) const
{
    return &widget == &dockFolderPopupWidget_
        ? (dockFolderPopupMappingWidgetId_.empty() ? dockFolderPopupSourceId_ : dockFolderPopupMappingWidgetId_)
        : widget.id;
}

std::wstring DesktopApp::SavedLibraryLocation(const DesktopWidget& widget)
{
    const auto& owner = LibrarySelectionOwner(widget);
    if (owner.empty() || (&widget == &dockFolderPopupWidget_ && folderPreview_)) return {};
    const auto saved = folderPreviewViews_.Get(L"library-selection:" + owner);
    if (!saved || !saved->page || saved->sourceWidgetId != widget.sourceLibraryAddress) return {};
    return saved->page->path;
}

void DesktopApp::InvalidateLibraryTabViews(const std::wstring& address)
{
    using snowdesktop::shell_refresh::FolderKey;
    const auto showsLibrary = [&](const DesktopWidget& widget) {
        return widget.libraryLocations && FolderKey(widget.FolderSourceAddress()) == address;
    };
    for (const auto& container : containers_)
    {
        if (auto* view = dynamic_cast<FolderMapping*>(container.get());
            view && view->GetWidgetData() && showsLibrary(*view->GetWidgetData()))
            InvalidateWidgetControls(*view);
        else if (auto* group = dynamic_cast<FileGroup*>(container.get()))
        {
            const auto* source = group->GetActiveSourceContainer();
            if (source && source->GetWidgetData() && showsLibrary(*source->GetWidgetData()))
                InvalidateWidgetControls(*group);
        }
    }
    for (const auto& [host, preview] : inactiveInlineFolderPreviews_)
        if (showsLibrary(preview.model.data)) (void)QueueDesktopWidgetComposition(host);
    if (dockFolderPopupContainer_ && showsLibrary(dockFolderPopupWidget_))
        InvalidateWidgetControls(*dockFolderPopupContainer_);
}

void DesktopApp::SetLibraryTabName(const std::wstring& address, const std::wstring& path, std::wstring name)
{
    constexpr std::wstring_view whitespace = L" \t\r\n";
    const auto first = name.find_first_not_of(whitespace);
    if (first == std::wstring::npos) name.clear();
    else name = name.substr(first, name.find_last_not_of(whitespace) - first + 1);
    if (folderPreviewViews_.SetLibraryTabName(address, snowdesktop::shell_refresh::FolderKey(path), std::move(name)))
        InvalidateLibraryTabViews(address);
    else MessageBeep(MB_ICONWARNING);
}

bool DesktopApp::SaveLibraryFolderOrder(const DesktopWidget& widget)
{
    if (widget.sourceLibraryAddress.empty() || widget.sourceFolderPath.empty() ||
        snowdesktop::item_location::IsLibraryAddress(widget.sourceFolderPath))
        return true;
    if (folderPreviewSort_.Set(LibraryFolderOrderKey(widget),
        {widget.folderSortMode, widget.folderSortAscending, widget.itemKeys})) return true;
    MessageBeep(MB_ICONWARNING);
    return false;
}

namespace
{
void SwapLibraryFolderContent(DesktopWidget& widget, LibraryFolderContent& state)
{
    using std::swap;
    swap(widget.folderEntries, state.entries);
    swap(widget.itemKeys, state.itemKeys);
    swap(widget.activeCategoryId, state.categoryId);
    swap(widget.categoryTabOrder, state.categoryOrder);
    swap(widget.libraryFolderAvailable, state.available);
    swap(widget.scrollOffset, state.scroll);
    swap(widget.tabScrollOffset, state.tabScroll);
    swap(widget.folderSortMode, state.sortMode);
    swap(widget.folderSortAscending, state.sortAscending);
    swap(widget.contentSortColumn, state.sortColumn);
    swap(widget.contentSortAscending, state.contentSortAscending);
}

bool HasLibraryFolderListing(const snowdesktop::shell_refresh::FolderSnapshot& listing)
{
    return listing.complete && (listing.error == ERROR_SUCCESS || listing.error == ERROR_FILE_NOT_FOUND);
}
}

void DesktopApp::InitializeLibraryFolderContent(const DesktopWidget& widget, const std::wstring& path,
    LibraryFolderContent& content, bool inlinePreview)
{
    const auto key = inlinePreview ? snowdesktop::shell_refresh::FolderKey(path) : LibraryFolderOrderKey(widget, path);
    auto sort = folderPreviewSort_.Get(key);
    content.itemKeys = std::move(sort.order);
    content.sortMode = sort.mode;
    content.sortAscending = content.contentSortAscending = sort.ascending;
    content.sortColumn = snowdesktop::list_detail_rules::FromLegacyFolderSortMode(sort.mode);
    if (const auto saved = folderPreviewViews_.Get(L"library-scroll:" + key);
        saved && saved->sourceWidgetId == widget.sourceLibraryAddress && saved->page)
    {
        content.scroll = saved->page->scroll;
        content.categoryId = saved->page->categoryId;
        content.categoryOrder = saved->page->categoryOrder;
        content.tabScroll = saved->page->categoryScroll;
    }
}

void DesktopApp::CacheLibraryFolderListings(const snowdesktop::shell_refresh::Snapshot& snapshot)
{
    using snowdesktop::shell_refresh::FolderKey;
    const auto apply = [&](DesktopWidget& widget, const snowdesktop::folder_preview::Session* preview) {
        if (!widget.libraryLocations) return false;
        bool countChanged = false;
        for (const auto& member : widget.libraryLocations->members)
        {
            const auto key = FolderKey(member.path);
            const auto found = snapshot.folders.find(key);
            if (found == snapshot.folders.end()) continue;
            const auto& listing = found->second;
            if (member.path == widget.sourceFolderPath)
            {
                if (!widget.libraryFolderAvailable && !listing.complete)
                {
                    widget.libraryFolderAvailable = false;
                    InvalidateLibraryTabViews(FolderKey(widget.sourceLibraryAddress));
                }
                continue;
            }
            const auto [position, inserted] = widget.inactiveLibraryFolders.try_emplace(key);
            auto& cached = position->second;
            if (inserted) InitializeLibraryFolderContent(widget, member.path, cached, preview != nullptr);
            if (!listing.complete && cached.available.value_or(false)) continue;
            cached.available = HasLibraryFolderListing(listing);
            if (!*cached.available) continue;

            // Reconcile the inactive member with the same mapping model and ordering rules.
            DesktopWidget mapping;
            mapping.id = widget.id;
            mapping.type = DesktopWidgetType::FolderMapping;
            mapping.sourceFolderPath = member.path;
            const auto previousCount = cached.entries.size();
            SwapLibraryFolderContent(mapping, cached);
            EnumerateFolderMappingEntries(mapping, false, &listing);
            QueueFolderEntryIcons(mapping, &listing, preview && preview->inlineBounds ? preview : nullptr);
            SwapLibraryFolderContent(mapping, cached);
            countChanged |= cached.entries.size() != previousCount;
        }
        return countChanged;
    };
    for (auto& widget : widgets_) apply(widget, nullptr);
    if (dockFolderPopupOpen_)
    {
        const bool countChanged = apply(dockFolderPopupWidget_, folderPreview_ ? &*folderPreview_ : nullptr);
        if (dockFolderPopupContainer_ && dockFolderPopupContainer_->IsSearchActive() &&
            dockFolderPopupWidget_.libraryLocations &&
            (snapshot.folders.contains(FolderKey(dockFolderPopupWidget_.FolderSourceAddress())) ||
            std::ranges::any_of(dockFolderPopupWidget_.libraryLocations->members,
                [&](const auto& member) { return snapshot.folders.contains(FolderKey(member.path)); })))
        {
            dockFolderPopupContainer_->RefreshFolderSearch();
            InvalidateWidgetControls(*dockFolderPopupContainer_);
        }
        if (countChanged && !folderPreview_)
        {
            // Publish newly discovered space when the listing arrives, rather than on a tab press.
            const RECT bounds = GetCollectionPopupRect(dockFolderPopupWidget_);
            if (!EqualRect(&bounds, &popupRect_)) RefreshDockFolderPopupGeometry();
        }
    }
    for (auto& entry : inactiveInlineFolderPreviews_)
        if (entry.second.session) apply(entry.second.model.data, &*entry.second.session);
}

void DesktopApp::QueueUnreadLibraryFolders(const DesktopWidget& widget)
{
    for (const auto& member : widget.libraryLocations->members)
        if (member.path != widget.sourceFolderPath &&
            !widget.inactiveLibraryFolders.contains(snowdesktop::shell_refresh::FolderKey(member.path)))
            QueueFolderRead(member.path);
}

bool DesktopApp::DockPopupSharesFolderState(const DesktopWidget& widget) const
{
    return dockFolderPopupWidget_.sourceLibraryAddress.empty() ||
        PathsEqualInsensitive(widget.sourceFolderPath, dockFolderPopupWidget_.sourceFolderPath);
}

bool DesktopApp::BindLibraryContentFolder(DesktopWidget& widget, const std::wstring& path, bool remember,
    bool inactivePreview)
{
    if (!widget.libraryLocations) return false;
    const auto& members = widget.libraryLocations->members;
    if (std::ranges::find(members, path, &snowdesktop::item_location::LibraryMember::path) == members.end())
        return false;

    const bool activePopup = &widget == &dockFolderPopupWidget_;
    const bool opening = widget.sourceFolderPath == widget.sourceLibraryAddress;
    if (remember && !opening && (!activePopup || !dockFolderPopupLoading_))
        folderPreviewViews_.Set(L"library-scroll:" + LibraryFolderOrderKey(widget),
            {widget.sourceLibraryAddress, snowdesktop::folder_preview::ViewPage{widget.sourceFolderPath,
                activePopup ? popupScrollOffset_ : widget.scrollOffset, {}, widget.activeCategoryId,
                widget.categoryTabOrder, widget.tabScrollOffset}});

    if (widget.sourceFolderPath != path)
    {
        if (!inactivePreview) SaveLibraryFolderOrder(widget);
        // The popup generation identifies the library session. A member
        // switch only swaps the entries those requests are delivered to.
        for (const auto& entry : widget.folderEntries)
            if (entry.iconBitmap) EraseD2DIconCacheForBitmap(entry.iconBitmap);
        if (activePopup && !dockFolderPopupLoading_) widget.scrollOffset = popupScrollOffset_;
        LibraryFolderContent previousContent;
        SwapLibraryFolderContent(widget, previousContent);
        if (!opening && std::ranges::find(members, widget.sourceFolderPath,
                &snowdesktop::item_location::LibraryMember::path) != members.end())
            widget.inactiveLibraryFolders.insert_or_assign(snowdesktop::shell_refresh::FolderKey(widget.sourceFolderPath),
                std::move(previousContent));
        widget.sourceFolderPath = path;
        const auto key = snowdesktop::shell_refresh::FolderKey(path);
        if (const auto cached = widget.inactiveLibraryFolders.find(key); cached != widget.inactiveLibraryFolders.end())
        {
            SwapLibraryFolderContent(widget, cached->second);
            widget.inactiveLibraryFolders.erase(cached);
            ApplyFolderCutState(widget.folderEntries);
            if (!inactivePreview) QueueFolderEntryIcons(widget, nullptr, nullptr);
        }
        else
        {
            LibraryFolderContent content;
            InitializeLibraryFolderContent(widget, path, content, inactivePreview || (activePopup && folderPreview_));
            SwapLibraryFolderContent(widget, content);
        }
        if (opening && !activePopup && !inactivePreview)
        {
            const auto saved = folderPreviewViews_.Get(L"library-selection:" + widget.id);
            if (saved && saved->sourceWidgetId == widget.sourceLibraryAddress && saved->page && saved->page->path == path)
            {
                widget.scrollOffset = previousContent.scroll;
                widget.tabScrollOffset = previousContent.tabScroll;
                widget.activeCategoryId = std::move(previousContent.categoryId);
                widget.categoryTabOrder = std::move(previousContent.categoryOrder);
            }
        }
        if (activePopup)
        {
            popupScrollOffset_ = widget.scrollOffset;
            if (remember && folderPreview_ && !folderPreview_->pages.empty())
                folderPreview_->pages.back().scroll = widget.scrollOffset;
            dockFolderPopupLoading_ = !widget.libraryFolderAvailable.has_value();
            dockFolderPopupAvailable_ = widget.libraryFolderAvailable.value_or(false);
            dockFolderPopupKnownItemCount_ = widget.folderEntries.size();
        }
        if (!widget.libraryFolderAvailable.value_or(false)) QueueFolderRead(path);
        SyncFolderChangeNotifications();
    }
    widget.activeLibraryLocation = path;
    if (remember)
    {
        if (&widget == &dockFolderPopupWidget_ && folderPreview_ && !folderPreview_->pages.empty())
        {
            folderPreview_->pages.back().libraryLocation = widget.activeLibraryLocation;
            SaveFolderPreviewView();
        }
        else
        {
            const auto& owner = LibrarySelectionOwner(widget);
            if (!owner.empty())
                folderPreviewViews_.Set(L"library-selection:" + owner,
                    {widget.sourceLibraryAddress, snowdesktop::folder_preview::ViewPage{path}});
        }
    }
    return true;
}

void DesktopApp::EnumerateFolderMappingEntries(DesktopWidget& widget,
    bool enqueueIconLoads, const snowdesktop::shell_refresh::FolderSnapshot* snapshot,
    const snowdesktop::folder_preview::Session* inlinePreview)
{
    const bool physicalRead = snapshot && snowdesktop::shell_refresh::FolderKey(snapshot->path) ==
        snowdesktop::shell_refresh::FolderKey(widget.sourceFolderPath);
    const bool libraryRead = snapshot && snowdesktop::item_location::IsLibraryAddress(snapshot->path) &&
        snowdesktop::shell_refresh::FolderKey(snapshot->path) ==
            snowdesktop::shell_refresh::FolderKey(widget.FolderSourceAddress());
    if (snapshot && !physicalRead && !libraryRead)
    {
        RequestShellRefresh();
        return;
    }
    if (!snapshot)
    {
        RequestFolderRefresh({widget.FolderSourceAddress()});
        if (widget.sourceFolderPath != widget.FolderSourceAddress())
            RequestFolderRefresh({widget.sourceFolderPath});
        return;
    }
    if (!snapshot->complete)
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Widgets, L"Folder enumeration failed; retaining current entries", DiagnosticLogLevel::Warning);
        return;
    }
    if (libraryRead && snapshot->libraryLocations)
    {
        namespace locations = snowdesktop::item_location;
        widget.sourceLibraryAddress = snapshot->path;
        const bool changed = widget.libraryLocations && snapshot->libraryLocations
            ? *widget.libraryLocations != *snapshot->libraryLocations
            : widget.libraryLocations != snapshot->libraryLocations;
        widget.libraryLocations = snapshot->libraryLocations;
        if (changed)
        {
            folderNotifications_.SetLibraryLocations(widget.sourceLibraryAddress, widget.libraryLocations);
            std::erase_if(widget.inactiveLibraryFolders, [&](const auto& cached) {
                if (widget.libraryLocations && std::ranges::any_of(widget.libraryLocations->members, [&](const auto& member) {
                    return snowdesktop::shell_refresh::FolderKey(member.path) == cached.first;
                })) return false;
                for (const auto& entry : cached.second.entries)
                    if (entry.iconBitmap) EraseD2DIconCacheForBitmap(entry.iconBitmap);
                return true;
            });
        }
        if (widget.libraryLocations && !widget.libraryLocations->members.empty())
        {
            const auto& tabs = widget.libraryLocations->members;
            auto selected = widget.activeLibraryLocation;
            if (selected.empty()) selected = SavedLibraryLocation(widget);
            if (std::ranges::find(tabs, selected, &locations::LibraryMember::path) == tabs.end())
            {
                const auto& order = folderPreviewViews_.LibraryOrder(
                    snowdesktop::shell_refresh::FolderKey(widget.sourceLibraryAddress));
                const auto saved = std::ranges::find_if(order, [&](const auto& path) {
                    return std::ranges::find(tabs, path, &locations::LibraryMember::path) != tabs.end();
                });
                selected = saved != order.end() ? *saved : tabs.front().path;
            }
            if (BindLibraryContentFolder(widget, selected, false, inlinePreview != nullptr))
            {
                if (changed)
                {
                    QueueUnreadLibraryFolders(widget);
                    SyncFolderChangeNotifications();
                }
                return;
            }
        }
        if (!inlinePreview) SaveLibraryFolderOrder(widget);
        widget.sourceFolderPath = widget.sourceLibraryAddress;
        widget.activeLibraryLocation.clear();
        widget.libraryFolderAvailable.reset();
        widget.itemKeys.clear();
        if (changed) SyncFolderChangeNotifications();
    }
    else if (widget.libraryLocations && physicalRead)
    {
        const bool firstRead = !widget.libraryFolderAvailable.has_value();
        widget.libraryFolderAvailable = HasLibraryFolderListing(*snapshot);
        if (firstRead) QueueUnreadLibraryFolders(widget);
        if (!*widget.libraryFolderAvailable) return;
    }
    if (inlinePreview || (folderPreview_ && &widget == &dockFolderPopupWidget_))
    {
        auto sort = folderPreviewSort_.Get(snowdesktop::shell_refresh::FolderKey(snapshot->path));
        widget.folderSortMode = sort.mode;
        widget.contentSortColumn = snowdesktop::list_detail_rules::FromLegacyFolderSortMode(sort.mode);
        widget.folderSortAscending = sort.ascending;
        widget.contentSortAscending = sort.ascending;
        widget.itemKeys = std::move(sort.order);
    }
    auto previous = std::exchange(widget.folderEntries, snapshot->entries);
    std::unordered_map<std::wstring, size_t> previousByPath;
    for (size_t i = 0; i < previous.size(); ++i)
        previousByPath.emplace(ToUpperInvariant(previous[i].fullPath), i);
    for (auto& entry : widget.folderEntries)
    {
        const auto found = previousByPath.find(ToUpperInvariant(entry.fullPath));
        if (found != previousByPath.end())
            snowdesktop::shell_refresh::PreserveRuntime(entry, previous[found->second]);
    }
    for (const auto& oldEntry : previous)
        if (oldEntry.iconBitmap)
            EraseD2DIconCacheForBitmap(oldEntry.iconBitmap);
    ApplyFolderCutState(widget.folderEntries);
    snowdesktop::folder_member_order::Refresh(widget, ToUpperInvariant);
    if (enqueueIconLoads) QueueFolderEntryIcons(widget, snapshot, inlinePreview);
}

void DesktopApp::QueueFolderEntryIcons(DesktopWidget& widget,
    const snowdesktop::shell_refresh::FolderSnapshot* snapshot, const snowdesktop::folder_preview::Session* inlinePreview)
{
    for (auto& entry : widget.folderEntries)
    {
        if (entry.iconBitmap && entry.iconState == IconState::FullQuality) continue;
        IconLoadTask task;
        task.sourceStamp = snowdesktop::shell_icon_request::Stamp(entry);
        task.serial = iconLoadSerial_;
        task.widgetId = widget.id;
        if (inlinePreview)
        {
            task.inlinePreviewHostId = inlinePreview->hostWidgetId;
            task.popupGeneration = inlinePreview->inlineIconGeneration;
        }
        task.layoutKey = ToUpperInvariant(entry.fullPath);
        if (snapshot)
            if (const auto absolute = snapshot->absoluteIds.find(task.layoutKey); absolute != snapshot->absoluteIds.end())
                task.absolutePidl.reset(ILCloneFull(absolute->second.get()));
        task.sysIconIndex = entry.sysIconIndex;
        task.parsingName = entry.fullPath;
        task.isDesktopItem = false;
        task.folderPath = entry.fullPath;
        task.phase = entry.iconState == IconState::IconReady
            ? IconLoadPhase::Phase2 : IconLoadPhase::Phase1;
        EnqueueIconLoad(std::move(task));
    }
}


/**
 * @brief 刷新文件夹映射组件的内容（重新枚举目录）。
 * @param widgetIndex 组件索引。
 */
void DesktopApp::RefreshFolderMappingWidget(size_t widgetIndex)
{
    if (widgetIndex >= widgets_.size()) return;
    auto& w = widgets_[widgetIndex];
    EnumerateFolderMappingEntries(w);
    for (auto& c : containers_)
    {
        auto* wc = dynamic_cast<WidgetContainer*>(c.get());
        if (wc && wc->GetWidgetData() == &w)
        {
            if (auto* mapping = dynamic_cast<FolderMapping*>(wc))
                mapping->InvalidateFilterCache();
            else
                wc->InvalidateSlots();
            break;
        }
    }
    // NOTE: caller must RebuildContainersAndItems + SaveLayoutSlots + InvalidateDesktop
}

/**
 * @brief 收集桌面文件到文件分类组件中。
 * @param widgetIndex 组件索引。
 * @return 实际新增的项目数。
 */
size_t DesktopApp::CollectFileCategoryWidget(size_t widgetIndex)
{
    if (widgetIndex >= widgets_.size() ||
        widgets_[widgetIndex].type != DesktopWidgetType::FileCategories)
        return 0;

    auto& widget = widgets_[widgetIndex];
    const size_t before = widget.itemKeys.size();
    FileCategories collector(&widget, this);
    if (!collector.CollectTopLevelDesktopItems()) return 0;
    RefreshCollectedKeysCache();
    return widget.itemKeys.size() - before;
}

void DesktopApp::QueueFileCollectionHint(const FileCollectionCounts& counts)
{
    if (counts.empty() || !hwnd_ || exitRequested_) return;
    for (const auto& count : counts)
    {
        const auto pending = std::ranges::find(pendingFileCollectionCounts_, count.widgetId, &FileCollectionCount::widgetId);
        if (pending == pendingFileCollectionCounts_.end()) pendingFileCollectionCounts_.push_back(count);
        else pending->count += count.count;
    }
    if (fileCollectionHintToken_) return;
    // Shortcut classification can complete in several callbacks for one Shell refresh.
    constexpr UINT kCollectionHintDelayMs = 180;
    fileCollectionHintToken_ = uiAnimationScheduler_.ScheduleOnce(kCollectionHintDelayMs,
        [this](snowdesktop::UiScheduleToken token) {
            if (fileCollectionHintToken_ != token) return;
            fileCollectionHintToken_ = 0;
            ShowPendingFileCollectionHint();
        });
    if (!fileCollectionHintToken_) ShowPendingFileCollectionHint();
}

void DesktopApp::ShowPendingFileCollectionHint()
{
    const auto counts = std::exchange(pendingFileCollectionCounts_, {});
    if (exitRequested_) return;
    std::wstring text;
    POINT screenPoint{};
    GetCursorPos(&screenPoint);
    bool haveDestinationMonitor = false;
    for (const auto& count : counts)
    {
        const auto index = FindWidgetIndexById(count.widgetId);
        if (index >= widgets_.size()) continue;
        const auto& widget = widgets_[index];
        std::wstring title = widget.title.empty() ? _LW("widget.desktop_files") : widget.title;
        const auto parent = FindFileGroupIndexForChild(widget.id);
        const auto& surface = parent < widgets_.size() ? widgets_[parent] : widget;
        if (parent < widgets_.size())
        {
            const std::wstring groupTitle = surface.title.empty() ? _LW("widget.file_group") : surface.title;
            title = groupTitle + L" / " + title;
        }
        if (!haveDestinationMonitor)
        {
            if (const auto* page = FindGridPage(gridPages_, surface.gridCell.pageId))
            {
                const auto& work = page->workArea;
                screenPoint = {virtualLeft_ + work.left + (work.right - work.left) / 2,
                    virtualTop_ + work.top + (work.bottom - work.top) / 2};
                haveDestinationMonitor = true;
            }
        }
        if (!text.empty()) text += L'\n';
        text += count.count ? _LFW("app.overlay.file_collection_result", std::to_wstring(count.count), title)
                            : _LFW("app.overlay.file_collection_empty", title);
    }
    if (!text.empty()) ShowOperationHint(OperationHint::ActionResult, text.c_str(), screenPoint);
}

/**
 * @brief 保证每个类别只由最后选择它的组件自动收纳。
 * @param activeWidgetIndex 当前激活的组件索引。
 */
bool DesktopApp::EnforceAutoCollectFileCategorySelection(size_t activeWidgetIndex)
{
    return !snowdesktop::file_category_auto_collect_rules::EnforceExclusiveSelection(
        widgets_, activeWidgetIndex, GetCategoryOrder(categorySettings_)).empty();
}

/**
 * @brief 应用所有开启了 autoCollect 的文件分类组件的自动收集。
 */
bool DesktopApp::ApplyAutoCollectFileCategoryWidgets(FileCollectionCounts* deferredCounts)
{
    bool changed = false;
    FileCollectionCounts counts;
    // Remember every collected membership so items that really leave a
    // component can be re-placed instead of reviving their stale cell.
    std::unordered_set<std::wstring> ownedBefore;
    for (const auto& widget : widgets_)
    {
        // Folder mappings list directory entries without taking desktop ownership.
        if (widget.type == DesktopWidgetType::FolderMapping) continue;
        for (const auto& key : widget.itemKeys)
            if (!key.empty()) ownedBefore.insert(ToUpperInvariant(key));
    }
    // Normalize persisted selections too, without switching off unrelated scopes.
    for (size_t i = 0; i < widgets_.size(); ++i)
        changed = EnforceAutoCollectFileCategorySelection(i) || changed;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (widgets_[i].type != DesktopWidgetType::FileCategories)
            continue;

        FileCategories collector(&widgets_[i], this);
        changed = collector.PruneUncollectableItems() || changed;
    }
    RefreshCollectedKeysCache();
    for (size_t i = 0; i < widgets_.size(); ++i)
        if (widgets_[i].type == DesktopWidgetType::FileCategories &&
            widgets_[i].autoCollect)
        {
            const size_t added = CollectFileCategoryWidget(i);
            if (added) counts.push_back({widgets_[i].id, added});
        }
    changed = changed || !counts.empty();
    if (!ownedBefore.empty())
    {
        RefreshCollectedKeysCache();
        std::vector<std::wstring> released;
        for (const auto& key : ownedBefore)
            if (!collectedKeysCache_.contains(key))
                released.push_back(key);
        if (!released.empty())
            changed = PlaceReleasedDesktopItems(released) || changed;
    }
    if (deferredCounts) deferredCounts->insert(deferredCounts->end(), counts.begin(), counts.end());
    else QueueFileCollectionHint(counts);
    return changed;
}

// ── 组件创建辅助函数 ──────────────────────────────────

/**
 * @brief 生成一个新的唯一组件 ID。
 * @return 组件 ID 字符串。
 */
