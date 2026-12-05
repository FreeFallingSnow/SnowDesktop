#include "ui/input/private_pointer.h"
#include "ui/render/app_font.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "widget/runtime/widget_engine.h"
#include "widget/tasks/widget_app_task_executor.h"
#include "common/utils.h"
#include "ui/input/text_input_window.h"
#include "navigation/everything_search.h"
#include "widget_reference_picker.h"
#include "layout/logical_slot_picker_rules.h"
#include "navigation/name_pinyin.h"
#include "navigation/search_match.h"
#include "shell/shell_item_display_name.h"

#include <algorithm>

// Lua widget data conversion and application-service bridge.

namespace {
const std::vector<std::wstring>& VisibleGroupSources(const ScrollingItemWidget& group)
{
    if (const auto* files = dynamic_cast<const FileGroup*>(&group)) return files->GetVisibleSourceIds();
    return static_cast<const CollectionGroup&>(group).GetVisibleCollectionIds();
}

std::string GroupSourceReference(const std::wstring& id)
{
    return snowdesktop::widget_runtime::MakeWidgetItemReference("collection.group-source", WideToUtf8(id));
}
}

ScrollingItemWidget* DesktopApp::FindLuaCollectionGroup(const std::wstring& rendererId) const
{
    const size_t index = FindWidgetIndexById(rendererId);
    if (index >= widgets_.size() || widgets_[index].type != DesktopWidgetType::LuaScript) return nullptr;
    const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[index]);
    if (owner.collectionRendererId != rendererId || !IsGroupWidgetType(owner.type)) return nullptr;
    for (const auto& container : containers_)
        if (auto* group = dynamic_cast<ScrollingItemWidget*>(container.get());
            group && group->GetWidgetData() == &owner) return group;
    return nullptr;
}

std::vector<LuaCollectionSource> DesktopApp::GetLuaCollectionSources(const std::wstring& rendererId) const
{
    const auto* group = FindLuaCollectionGroup(rendererId);
    if (!group) return {};
    const auto* files = dynamic_cast<const FileGroup*>(group);
    const auto active = files ? files->GetActiveSourceId() : static_cast<const CollectionGroup*>(group)->GetActiveCollectionId();
    const auto& ids = VisibleGroupSources(*group);
    std::vector<LuaCollectionSource> sources;
    sources.reserve(ids.size());
    for (const auto& id : ids)
        if (const auto index = FindWidgetIndexById(id); index < widgets_.size())
            sources.push_back({GroupSourceReference(id), WideToUtf8(widgets_[index].title), id == active});
    return sources;
}

bool DesktopApp::SelectLuaCollectionSource(const std::wstring& rendererId, std::uint64_t token, std::string_view reference)
{
    if (exitRequested_ || dragSession_.HasContext() || dragDropController_.IsTransportActive()) return false;
    uiAnimationScheduler_.ScheduleOnce(0, [this, rendererId, token, reference = std::string(reference)](auto) {
        if (exitRequested_ || dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
            !widgetEngine_ || !widgetEngine_->CollectionPresentation(rendererId, token)) return;
        auto* group = FindLuaCollectionGroup(rendererId);
        if (!group) return;
        const auto& sources = VisibleGroupSources(*group);
        const auto selected = std::ranges::find_if(sources, [&](const auto& id) { return GroupSourceReference(id) == reference; });
        auto* owner = group->GetWidgetData();
        if (selected == sources.end() || owner->activeCategoryId == *selected) return;
        owner->activeCategoryId = *selected;
        owner->scrollOffset = 0;
        group->SetFolderSearchScrollOffset(0);
        if (auto* files = dynamic_cast<FileGroup*>(group)) files->InvalidateHostedView();
        else static_cast<CollectionGroup*>(group)->InvalidateFilterCache();
        if (GetOpenPopupWidget() == owner && IsCollectionPopupInteractive())
        {
            popupScrollOffset_ = 0;
            InvalidateCollectionPopupContent();
            RefreshOpenCollectionPopupGeometry();
            InvalidateCollectionPopupControls();
        }
        (void)QueueDesktopWidgetComposition(owner->id);
        RequestLayoutSave();
    });
    return true;
}

std::optional<DesktopApp::StorageRendererMember> DesktopApp::FindStorageRendererMember(
    size_t widgetIndex, std::string_view reference) const
{
    if (widgetIndex >= widgets_.size()) return std::nullopt;
    const auto& owner = widgets_[widgetIndex];
    if (!owner.HasCollectionRenderer()) return std::nullopt;
    for (const auto& container : containers_)
    {
        const auto* view = dynamic_cast<const WidgetContainer*>(container.get());
        if (!view || view->GetWidgetData() != &owner) continue;
        const auto* model = view->GetContentViewData();
        if (!model) break;
        const auto rows = view->VisibleDropMembers(*model);
        for (size_t row = 0; row < rows.Count(); ++row)
        {
            const auto& key = rows.KeyAt(row);
            if (snowdesktop::widget_runtime::MakeWidgetItemReference("collection.renderer", WideToUtf8(key)) != reference)
                continue;
            const auto* source = rows.search ? (*rows.search)[row].owner : model;
            if (!source) break;
            const auto index = rows.search ? (*rows.search)[row].index : rows.indices ? (*rows.indices)[row] : row;
            return StorageRendererMember{source, key, index};
        }
        break;
    }
    return std::nullopt;
}

std::string LuaWidgetWideToUtf8(const std::wstring& value)
{
    if (value.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        result.data(), len, nullptr, nullptr);
    return result;
}

std::wstring LuaWidgetUtf8ToWide(const std::string& value)
{
    if (value.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        nullptr, 0);
    if (len <= 0) return {};
    std::wstring result(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        result.data(), len);
    return result;
}

/**
 * @brief 构建 Lua 桌面快照：收集所有桌面项和文件夹条目的信息
 * @param selectedOnly 是否仅包含选中的项
 * @return LuaDesktopItemInfo 向量，供 Lua 脚本使用
 */
std::vector<LuaDesktopItemInfo> DesktopApp::BuildLuaDesktopSnapshot(bool selectedOnly) const
{
    std::vector<LuaDesktopItemInfo> result;
    auto appendDesktopItem = [&](const DesktopItem& item, const std::wstring& source) {
        if (selectedOnly && !item.selected) return;
        LuaDesktopItemInfo info;
        info.id = LuaWidgetWideToUtf8(item.layoutKey.empty() ? item.parsingName : item.layoutKey);
        info.title = LuaWidgetWideToUtf8(item.name);
        info.path = LuaWidgetWideToUtf8(item.parsingName);
        info.source = LuaWidgetWideToUtf8(source);
        info.type = LuaWidgetWideToUtf8(item.typeName.empty() ? L"desktopItem" : item.typeName);
        info.selected = item.selected;
        result.push_back(std::move(info));
    };

    for (const auto& item : items_)
    {
        if (!IsItemInAnyWidget(item))
            appendDesktopItem(item, L"desktop");
    }

    for (const auto& widget : widgets_)
    {
        if (widget.type == DesktopWidgetType::FolderMapping)
        {
            for (const auto& entry : widget.folderEntries)
            {
                if (selectedOnly && !entry.selected) continue;
                LuaDesktopItemInfo info;
                info.id = LuaWidgetWideToUtf8(entry.fullPath);
                info.title = LuaWidgetWideToUtf8(
                    snowdesktop::shell_item_display_name::ForPath(
                        entry.fullPath, entry.name, entry.isDirectory));
                info.path = LuaWidgetWideToUtf8(entry.fullPath);
                info.source = LuaWidgetWideToUtf8(widget.title.empty() ? L"folderMapping" : widget.title);
                info.type = entry.isDirectory ? "folder" : "file";
                info.selected = entry.selected;
                result.push_back(std::move(info));
            }
            continue;
        }

        for (const auto& key : widget.itemKeys)
        {
            size_t idx = FindItemIndexByKey(key);
            if (idx != static_cast<size_t>(-1))
                appendDesktopItem(items_[idx], widget.title.empty() ? L"widget" : widget.title);
        }
    }
    return result;
}

std::vector<LuaDesktopItemInfo>
DesktopApp::BuildLuaApplicationSearch(
    const std::string& query, int maxResults)
{
    std::vector<LuaDesktopItemInfo> result;
    const std::wstring queryWide =
        LuaWidgetUtf8ToWide(query);
    if (queryWide.empty() || maxResults <= 0)
        return result;

    StartQuickNavigationAppIndexing();
    if (!quickNavigation_->appsIndexed)
        return result;

    const size_t resultLimit = static_cast<size_t>(
        std::clamp(maxResults, 1, 200));
    std::array<std::vector<size_t>,
        kNameSearchNoMatchRank> buckets;
    for (size_t index = 0;
        index < quickNavigation_->appEntries.size();
        ++index)
    {
        const int rank = NameSearchMatchRank(
            quickNavigation_->appEntries[index].name,
            queryWide);
        if (rank >= 0 &&
            rank < kNameSearchNoMatchRank)
        {
            buckets[static_cast<size_t>(rank)]
                .push_back(index);
        }
    }

    result.reserve(std::min(
        resultLimit,
        quickNavigation_->appEntries.size()));
    for (const auto& bucket : buckets)
    {
        for (const size_t index : bucket)
        {
            const QuickNavigationAppEntry& entry =
                quickNavigation_->appEntries[index];
            if (entry.parsingName.empty())
                continue;
            const std::wstring launchPath = snowdesktop::
                logical_slot_picker_rules::NormalizeApplicationLaunchTarget(
                    entry.parsingName);
            LuaDesktopItemInfo info;
            info.id = LuaWidgetWideToUtf8(
                entry.parsingName);
            info.title = LuaWidgetWideToUtf8(
                entry.name);
            info.path = LuaWidgetWideToUtf8(
                launchPath);
            info.source = "Applications";
            info.type = "application";
            result.push_back(std::move(info));
            if (result.size() >= resultLimit)
                return result;
        }
    }
    return result;
}

LuaApplicationCatalogSnapshot DesktopApp::BuildLuaApplicationCatalog()
{
    LuaApplicationCatalogSnapshot snapshot;
    StartQuickNavigationAppIndexing();
    if (!quickNavigation_->appsIndexed)
    {
        snapshot.state = quickNavigation_->appIndexing.load()
            ? "indexing" : "unavailable";
        return snapshot;
    }

    snapshot.state = "ready";
    constexpr std::size_t MaximumEntries = 20000;
    snapshot.entries.reserve(std::min(
        quickNavigation_->appEntries.size(), MaximumEntries));
    for (const auto& entry : quickNavigation_->appEntries)
    {
        if (snapshot.entries.size() >= MaximumEntries)
            break;
        const std::wstring launchTarget = snowdesktop::
            logical_slot_picker_rules::NormalizeApplicationLaunchTarget(
                entry.parsingName);
        if (launchTarget.empty()) continue;

        snowdesktop::widget_runtime::WidgetAppCatalogEntry item;
        item.id = LuaWidgetWideToUtf8(entry.parsingName);
        item.title = LuaWidgetWideToUtf8(entry.name);
        item.launchTarget = LuaWidgetWideToUtf8(launchTarget);
        item.foldedTitle = LuaWidgetWideToUtf8(
            ToUpperInvariant(entry.name));
        item.pinyinFull = BuildNamePinyinFullKey(entry.name);
        item.pinyinInitials = BuildNamePinyinInitialKey(entry.name);
        item.source = "Applications";
        item.type = "application";
        if (!item.id.empty() && !item.title.empty())
            snapshot.entries.push_back(std::move(item));
    }
    return snapshot;
}

std::string DesktopApp::BuildLuaApplicationIndexStatus()
{
    StartQuickNavigationAppIndexing();
    if (quickNavigation_->appsIndexed) return "ready";
    return quickNavigation_->appIndexing.load()
        ? "indexing" : "unavailable";
}

std::vector<LuaDesktopItemInfo> DesktopApp::BuildLuaEverythingSearch(const std::string& query, int maxResults) const
{
    std::vector<LuaDesktopItemInfo> result;
    std::wstring queryWide = LuaWidgetUtf8ToWide(query);
    if (queryWide.empty() || maxResults <= 0)
        return result;
    std::unordered_set<std::wstring> seenPaths;
    DWORD limit = static_cast<DWORD>(std::clamp(maxResults, 1, 200));
    EverythingSearchClient search;
    std::vector<EverythingSearchResult> entries =
        search.Search(queryWide, limit);
    const std::wstring normalizedQuery = ToUpperInvariant(queryWide);
    std::stable_sort(entries.begin(), entries.end(),
        [&normalizedQuery](const EverythingSearchResult& left,
            const EverythingSearchResult& right) {
            const int leftRank = NameSearchMatchRank(
                left.name, normalizedQuery);
            const int rightRank = NameSearchMatchRank(
                right.name, normalizedQuery);
            if (leftRank != rightRank) return leftRank < rightRank;
            return ToUpperInvariant(left.name) <
                ToUpperInvariant(right.name);
        });
    for (const auto& entry : entries)
    {
        std::wstring normalizedPath = ToUpperInvariant(entry.path);
        if (normalizedPath.empty() || seenPaths.contains(normalizedPath))
            continue;
        seenPaths.insert(std::move(normalizedPath));

        LuaDesktopItemInfo info;
        info.id = LuaWidgetWideToUtf8(entry.path);
        info.title = LuaWidgetWideToUtf8(entry.name);
        info.path = LuaWidgetWideToUtf8(entry.path);
        info.source = "Everything";
        info.type = entry.isDirectory ? "folder" : "file";
        info.selected = false;
        result.push_back(std::move(info));
    }
    return result;
}

bool DesktopApp::IsLuaLogicalSlotPickerOpen() const
{
    return !quickNavigation_->slotPickerRequest.widgetId.empty();
}

bool DesktopApp::LuaLogicalSlotPickerAccepts(std::string_view kind) const
{
    return IsLuaLogicalSlotPickerOpen() &&
        snowdesktop::logical_slot_picker_rules::Accepts(
            quickNavigation_->slotPickerRequest.accepts, kind);
}

bool DesktopApp::LuaLogicalSlotPickerAcceptsType(
    std::string_view type) const
{
    return IsLuaLogicalSlotPickerOpen() &&
        snowdesktop::logical_slot_picker_rules::MatchesType(
            quickNavigation_->slotPickerRequest.referenceType, type);
}

bool DesktopApp::OpenLuaLogicalSlotPicker(
    const LogicalSlotPickerRequest& incoming)
{
    auto request = incoming;
    const bool native = request.showCollection && request.slotId.empty();
    if (request.widgetId.empty() || (!native && (request.slotId.empty() || request.accepts.empty())) || !widgetEngine_ ||
        (!request.referenceType.empty() &&
            request.referenceType != "file" &&
            request.referenceType != "folder"))
        return false;
    const size_t widgetIndex = FindWidgetIndexById(request.widgetId);
    if (widgetIndex >= widgets_.size() ||
        widgets_[widgetIndex].type != DesktopWidgetType::LuaScript ||
        (native && !ResolveLuaWidgetFrameOwner(widgets_[widgetIndex]).HasCollectionRenderer()))
        return false;

    const auto& runtimes = widgetEngine_->GetWidgets();
    const auto runtime = std::find_if(runtimes.begin(), runtimes.end(),
        [&request](const auto& widget) { return widget.widgetId == request.widgetId; });
    if (runtime == runtimes.end() || !runtime->valid || runtime->preview ||
        (request.ownerToken && request.ownerToken != runtime->runtimeToken))
        return false;
    request.ownerToken = runtime->runtimeToken;

    if (native)
    {
        const POINT anchor = lastMousePoint_;
        const auto popupGeneration = IsCollectionPopupForRenderer(ResolveLuaWidgetFrameOwner(widgets_[widgetIndex]))
            ? std::optional{floatingPopupMouseHookGeneration_} : std::nullopt;
        uiAnimationScheduler_.ScheduleOnce(0, [this, request, anchor, popupGeneration](auto) {
            const auto index = FindWidgetIndexById(request.widgetId);
            if (exitRequested_ || index >= widgets_.size() || !widgetEngine_ ||
                !widgetEngine_->CollectionPresentation(request.widgetId, request.ownerToken)) return;
            const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[index]);
            if (owner.collectionRendererId != request.widgetId) return;
            if (snowdesktop::lua_stack::Owner(widgets_, owner.id) < widgets_.size() &&
                !IsPresentedStackStorage(owner)) return;
            // A background click can request a toggle before its pointer
            // handler closes the open popup. Do not reopen it on the next tick.
            if (popupGeneration && (*popupGeneration != floatingPopupMouseHookGeneration_ ||
                !IsCollectionPopupForRenderer(owner))) return;
            OpenCollectionPopupAt(FindWidgetIndexById(owner.id), anchor);
        });
        return true;
    }
    if (request.showCollection)
    {
        POINT anchor = lastMousePoint_;
        ClientToScreen(hwnd_, &anchor);
        uiAnimationScheduler_.ScheduleOnce(0, [this, request, anchor](auto) {
            if (!exitRequested_) ShowLogicalCollectionPopup(request, anchor);
        });
        return true;
    }
    if (quickNavigation_->open)
    {
        const auto& open = quickNavigation_->slotPickerRequest;
        if (open.widgetId == request.widgetId && open.ownerToken == request.ownerToken &&
            open.slotId == request.slotId && open.referenceType == request.referenceType &&
            open.accepts == request.accepts && open.targetIndex == request.targetIndex)
        {
            const HWND target = quickNavigation_->searchEdit
                ? quickNavigation_->searchEdit : quickNavigation_->hwnd;
            if (target && IsWindow(target))
            {
                (void)FocusKeyboardWindow(target, true, L"Logical slot picker", true);
                return true;
            }
        }
        CloseQuickNavigationThen([this, request] {
            (void)OpenLuaLogicalSlotPicker(request);
        });
        return true;
    }
    if (quickNavigation_->hwnd && !quickNavigation_->animation.IsHidden())
    {
        auto pending = std::move(quickNavigation_->postCloseAction);
        quickNavigation_->postCloseAction = [this, request, pending = std::move(pending)] {
            if (pending) pending();
            (void)OpenLuaLogicalSlotPicker(request);
        };
        return true;
    }

    quickNavigation_->slotPickerRequest = request;
    quickNavigation_->activeWidgetIndex = static_cast<size_t>(-1);
    OpenQuickNavigation(QuickNavigationInvocationSource::Pointer);
    if (!quickNavigation_->open)
    {
        quickNavigation_->slotPickerRequest = {};
        return false;
    }
    return true;
}

std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
DesktopApp::BuildLuaLogicalSlotPickerCandidate(
    const QuickNavigationAppEntry& entry) const
{
    if (!LuaLogicalSlotPickerAccepts("app.reference") ||
        entry.parsingName.empty())
        return std::nullopt;
    const std::wstring target = snowdesktop::logical_slot_picker_rules::
        NormalizeApplicationLaunchTarget(entry.parsingName);
    if (target.empty()) return std::nullopt;

    snowdesktop::widget_runtime::LogicalSlotItem candidate;
    candidate.kind = "app.reference";
    candidate.title = LuaWidgetWideToUtf8(entry.name);
    candidate.source = "host.picker";
    candidate.type = "application";
    candidate.target = LuaWidgetWideToUtf8(target);
    candidate.available = true;
    if (candidate.title.empty()) candidate.title = candidate.target;
    return LuaLogicalSlotPickerAcceptsType(candidate.type)
        ? std::optional<snowdesktop::widget_runtime::LogicalSlotItem>(
            std::move(candidate))
        : std::nullopt;
}

std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
DesktopApp::BuildLuaLogicalSlotPickerCandidate(
    const QuickNavigationEverythingEntry& entry) const
{
    if (!LuaLogicalSlotPickerAccepts("filesystem.reference") ||
        entry.path.empty())
        return std::nullopt;
    snowdesktop::widget_runtime::LogicalSlotItem candidate;
    candidate.kind = "filesystem.reference";
    candidate.title = LuaWidgetWideToUtf8(entry.name);
    candidate.source = "host.picker";
    candidate.type = entry.isDirectory ? "folder" : "file";
    candidate.target = LuaWidgetWideToUtf8(entry.path);
    candidate.available = true;
    if (candidate.title.empty()) candidate.title = candidate.target;
    return LuaLogicalSlotPickerAcceptsType(candidate.type)
        ? std::optional<snowdesktop::widget_runtime::LogicalSlotItem>(
            std::move(candidate))
        : std::nullopt;
}

std::optional<snowdesktop::widget_runtime::LogicalSlotItem>
DesktopApp::BuildLuaLogicalSlotPickerCandidate(
    const QuickNavigationEntry& entry) const
{
    snowdesktop::widget_runtime::LogicalSlotItem candidate;
    candidate.source = "host.picker";
    candidate.available = true;
    if (entry.kind == QuickNavigationEntry::Kind::FolderEntry)
    {
        if (!LuaLogicalSlotPickerAccepts("filesystem.reference") ||
            entry.path.empty())
            return std::nullopt;
        candidate.kind = "filesystem.reference";
        candidate.title = LuaWidgetWideToUtf8(entry.name);
        candidate.target = LuaWidgetWideToUtf8(entry.path);
        const DWORD attributes = GetFileAttributesW(entry.path.c_str());
        candidate.type = attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
            ? "folder" : "file";
    }
    else
    {
        if (entry.itemIndex >= items_.size()) return std::nullopt;
        const DesktopItem& item = items_[entry.itemIndex];
        std::wstring target = !item.parsingName.empty()
            ? item.parsingName
            : (!item.layoutKey.empty() ? item.layoutKey
                : item.desktopIconClsid);
        const std::string_view kind = snowdesktop::
            logical_slot_picker_rules::DesktopCandidateKind(
                quickNavigation_->slotPickerRequest.accepts,
                item.isApplicationShortcut,
                !item.parsingName.empty());
        if (kind.empty() || target.empty()) return std::nullopt;
        candidate.kind = std::string(kind);
        if (candidate.kind == "app.reference")
        {
            target = snowdesktop::logical_slot_picker_rules::
                NormalizeApplicationLaunchTarget(target);
            if (target.empty()) return std::nullopt;
        }
        candidate.title = LuaWidgetWideToUtf8(item.name);
        candidate.target = LuaWidgetWideToUtf8(target);
        if (candidate.kind == "filesystem.reference")
        {
            const DWORD attributes = GetFileAttributesW(target.c_str());
            candidate.type = attributes != INVALID_FILE_ATTRIBUTES &&
                    (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                ? "folder" : "file";
        }
        else
        {
            candidate.type = item.typeName.empty()
                ? (item.isApplicationShortcut
                    ? "application" : "desktop.item")
                : LuaWidgetWideToUtf8(item.typeName);
        }
    }
    if (candidate.title.empty()) candidate.title = candidate.target;
    return LuaLogicalSlotPickerAcceptsType(candidate.type)
        ? std::optional<snowdesktop::widget_runtime::LogicalSlotItem>(
            std::move(candidate))
        : std::nullopt;
}

bool DesktopApp::CanPickLuaLogicalSlotEntry(
    const QuickNavigationEntry& entry) const
{
    return !IsLuaLogicalSlotPickerOpen() ||
        BuildLuaLogicalSlotPickerCandidate(entry).has_value();
}

bool DesktopApp::CommitLuaLogicalSlotPickerCandidate(
    snowdesktop::widget_runtime::LogicalSlotItem candidate)
{
    if (!widgetEngine_ || !IsLuaLogicalSlotPickerOpen()) return false;
    const LogicalSlotPickerRequest request = quickNavigation_->slotPickerRequest;
    quickNavigation_->slotPickerRequest = {};
    CloseQuickNavigationThen(
        [this, request, candidate = std::move(candidate)]() mutable {
            if (!widgetEngine_) return;
            std::string error;
            if (!snowdesktop::CommitWidgetReferencePicker(
                    widgetSettingsService_.get(), request.widgetId, request.ownerToken,
                    request.slotId, std::move(candidate),
                    [this, &request](auto item, auto& change, auto& detail) {
                        const auto& runtimes = widgetEngine_->GetWidgets();
                        const auto owner = std::find_if(runtimes.begin(), runtimes.end(),
                            [&request](const auto& widget) { return widget.widgetId == request.widgetId; });
                        if (owner == runtimes.end() || owner->runtimeToken != request.ownerToken)
                        {
                            detail = "logical slot picker owner is stale";
                            return false;
                        }
                        return widgetEngine_->RuntimeBindHostLogicalSlot(
                            request.widgetId, request.slotId, std::move(item), request.targetIndex,
                            change, detail, "host.picker");
                    },
                    [this, &request](auto keys) {
                        (void)widgetEngine_->RuntimeNotifySettingsChanged(
                            request.widgetId, std::move(keys), false);
                    }, error))
            {
                widgetEngine_->RuntimeRecordError(request.widgetId,
                    "logical slot picker: " + error);
                MessageBeep(MB_ICONWARNING);
                return;
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    return true;
}

/**
 * @brief Lua 调用：将指定路径提交给 Shell 启动工作线程
 * @param path 要打开的文件或文件夹路径
 * @return 是否成功提交打开请求
 */
bool DesktopApp::LuaOpenPath(const std::wstring& path)
{
    return shellLaunchWorker_.Enqueue(
        hwnd_, path);
}

/**
 * @brief Lua 调用：在资源管理器中选中并显示指定路径
 * @param path 要揭示的文件或文件夹路径
 * @return 是否成功执行
 */
bool DesktopApp::LuaRevealPath(const std::wstring& path)
{
    return snowdesktop::item_location::Reveal(hwnd_, path);
}

/**
 * @brief Lua 调用：设置指定小部件的标题
 * @param widgetId 小部件 ID
 * @param title 新标题
 */
void DesktopApp::LuaSetWidgetTitle(const std::wstring& widgetId, const std::wstring& title)
{
    if (title.empty()) return;
    for (auto& widget : widgets_)
    {
        if (widget.id != widgetId) continue;
        widget.scriptTitle = title;
        if (widget.collectionRenderer || !widget.customTitle.empty()) return;
        if (widget.title == title) return;
        widget.title = title;
        SaveLayoutSlots();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
}

/**
 * @brief 开始 Lua 内联文本编辑（创建弹出式编辑框）
 * @param request 编辑请求参数（位置、文本、多行模式等）
 */
void DesktopApp::BeginLuaInlineTextEdit(const LuaInlineTextEditRequest& request)
{
    if (renameController_.IsActive() || request.widgetId.empty() || request.storageKey.empty())
        return;
    if (luaInlineEdit_ != nullptr)
        CommitLuaInlineTextEdit(false);

    size_t widgetIndex = static_cast<size_t>(-1);
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (widgets_[i].id == request.widgetId && widgets_[i].type == DesktopWidgetType::LuaScript)
        {
            widgetIndex = i;
            break;
        }
    }
    if (widgetIndex == static_cast<size_t>(-1))
        return;

    RECT frame = GetStandaloneWidgetFrameRect(widgets_[widgetIndex]);
    RECT rect = {
        frame.left + request.localRect.left,
        frame.top + request.localRect.top,
        frame.left + request.localRect.right,
        frame.top + request.localRect.bottom
    };
    rect.left = std::max<LONG>(frame.left + 2, std::min<LONG>(rect.left, frame.right - 4));
    rect.top = std::max<LONG>(frame.top + 2, std::min<LONG>(rect.top, frame.bottom - 4));
    rect.right = std::min<LONG>(std::max<LONG>(rect.right, rect.left + 24), frame.right - 2);
    rect.bottom = std::min<LONG>(std::max<LONG>(rect.bottom, rect.top + 22), frame.bottom - 2);
    if (IsRectEmptyRect(rect))
        return;

    RECT screenRect = rect;
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screenRect), 2);

    std::wstring initial = Utf8ToWide(request.text);
    DWORD style = WS_POPUP | WS_VISIBLE | ES_LEFT | ES_NOHIDESEL | ES_AUTOVSCROLL;
    if (request.multiline)
        style |= ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL;
    else
        style |= ES_AUTOHSCROLL;

    luaInlineEdit_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        snowdesktop::text_input::WindowClass(), initial.c_str(), style,
        screenRect.left, screenRect.top,
        screenRect.right - screenRect.left, screenRect.bottom - screenRect.top,
        hwnd_, nullptr, instance_, nullptr);
    if (!luaInlineEdit_)
        return;

    luaInlineEditWidgetId_ = request.widgetId;
    interactionPinnedWidgetId_ = request.widgetId;
    luaInlineEditStorageKey_ = request.storageKey;
    luaInlineEditOriginalText_ = initial;
    luaInlineEditMultiline_ = request.multiline;
    luaInlineEditLiveUpdate_ = request.liveUpdate;
    luaInlineEditTextColor_ = RGB((request.textColor >> 16) & 0xFF,
        (request.textColor >> 8) & 0xFF, request.textColor & 0xFF);
    luaInlineEditBackgroundColor_ = RGB((request.backgroundColor >> 16) & 0xFF,
        (request.backgroundColor >> 8) & 0xFF, request.backgroundColor & 0xFF);
    if (luaInlineEditBackgroundBrush_) DeleteObject(luaInlineEditBackgroundBrush_);
    luaInlineEditBackgroundBrush_ = CreateSolidBrush(luaInlineEditBackgroundColor_);

    if (luaInlineEditFont_) DeleteObject(luaInlineEditFont_);
    const int editFontSize = std::clamp(
        static_cast<int>(std::round(request.fontSize)), 9, 96);
    luaInlineEditFont_ = CreateFontW(-editFontSize, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
    SendMessageW(luaInlineEdit_, WM_SETFONT,
        reinterpret_cast<WPARAM>(luaInlineEditFont_ ? luaInlineEditFont_ : GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    SendMessageW(luaInlineEdit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    SetWindowSubclass(luaInlineEdit_, &DesktopApp::LuaInlineEditSubclassProc, 1,
        reinterpret_cast<DWORD_PTR>(this));
    SetWindowPos(luaInlineEdit_, HWND_TOPMOST, screenRect.left, screenRect.top,
        screenRect.right - screenRect.left, screenRect.bottom - screenRect.top, SWP_SHOWWINDOW);
    if (request.selectAll)
        SendMessageW(luaInlineEdit_, EM_SETSEL, 0, -1);
    else
        SendMessageW(luaInlineEdit_, EM_SETSEL,
            static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
    snowdesktop::private_pointer::SetInputFocus(luaInlineEdit_);
}

/**
 * @brief 判断鼠标点是否位于任意小部件的装饰区域（含独立小部件）
 * @param pt 客户端坐标点
 * @return 若在小部件装饰区上返回 true
 */

void DesktopApp::PreviewLuaInlineTextEdit()
{
    if (!luaInlineEditLiveUpdate_ || !luaInlineEdit_ || !widgetEngine_ ||
        luaInlineEditWidgetId_.empty() || luaInlineEditStorageKey_.empty())
        return;

    int length = GetWindowTextLengthW(luaInlineEdit_);
    std::vector<wchar_t> buffer(static_cast<size_t>(std::max(0, length)) + 1);
    GetWindowTextW(luaInlineEdit_, buffer.data(), length + 1);
    widgetEngine_->RuntimeSetStorageValue(luaInlineEditWidgetId_, luaInlineEditStorageKey_,
        LuaWidgetWideToUtf8(std::wstring(buffer.data())));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

/**
 * @brief 提交或取消 Lua 内联文本编辑
 * @param cancel 是否取消编辑
 */
void DesktopApp::CommitLuaInlineTextEdit(bool cancel)
{
    if (luaInlineEdit_ == nullptr) return;

    HWND edit = luaInlineEdit_;
    luaInlineEdit_ = nullptr;
    RemoveWindowSubclass(edit, &DesktopApp::LuaInlineEditSubclassProc, 1);

    std::wstring value;
    if (!cancel)
    {
        int length = GetWindowTextLengthW(edit);
        std::vector<wchar_t> buffer(static_cast<size_t>(std::max(0, length)) + 1);
        GetWindowTextW(edit, buffer.data(), length + 1);
        value.assign(buffer.data());
    }

    DestroyWindow(edit);
    if (luaInlineEditFont_) { DeleteObject(luaInlineEditFont_); luaInlineEditFont_ = nullptr; }
    if (luaInlineEditBackgroundBrush_)
    {
        DeleteObject(luaInlineEditBackgroundBrush_);
        luaInlineEditBackgroundBrush_ = nullptr;
    }

    if (widgetEngine_ && !luaInlineEditWidgetId_.empty() && !luaInlineEditStorageKey_.empty())
    {
        if (cancel && luaInlineEditLiveUpdate_)
            widgetEngine_->RuntimeSetStorageValue(luaInlineEditWidgetId_, luaInlineEditStorageKey_,
                LuaWidgetWideToUtf8(luaInlineEditOriginalText_));
        else if (!cancel)
            widgetEngine_->RuntimeSetStorageValue(luaInlineEditWidgetId_, luaInlineEditStorageKey_,
                LuaWidgetWideToUtf8(value));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    luaInlineEditWidgetId_.clear();
    luaInlineEditStorageKey_.clear();
    luaInlineEditOriginalText_.clear();
    luaInlineEditMultiline_ = false;
    luaInlineEditLiveUpdate_ = false;
    luaInlineEditTextColor_ = RGB(0, 0, 0);
    luaInlineEditBackgroundColor_ = RGB(255, 255, 255);
    interactionPinnedWidgetId_.clear();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

/**
 * @brief Lua 内联编辑框的子类化窗口过程
 */
LRESULT CALLBACK DesktopApp::LuaInlineEditSubclassProc(
    HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData)
{
    (void)subclassId;
    auto* app = reinterpret_cast<DesktopApp*>(refData);
    if (!app) return DefSubclassProc(hwnd, message, wParam, lParam);

    switch (message)
    {
    case WM_KEYDOWN:
        if (snowdesktop::text_input::IsComposing(hwnd))
            break;
        if (wParam == VK_ESCAPE) { app->CommitLuaInlineTextEdit(true); return 0; }
        if (wParam == VK_RETURN)
        {
            bool ctrl = (snowdesktop::private_pointer::KeyState(VK_CONTROL) & 0x8000) != 0;
            if (!app->luaInlineEditMultiline_ || ctrl)
            {
                app->CommitLuaInlineTextEdit(false);
                return 0;
            }
        }
        if ((wParam == VK_DELETE || wParam == VK_BACK ||
            ((snowdesktop::private_pointer::KeyState(VK_CONTROL)&0x8000)&&(wParam=='Z'||wParam=='Y'||wParam=='X'||wParam=='V')))
            && app->luaInlineEditLiveUpdate_)
        {
            LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
            app->PreviewLuaInlineTextEdit();
            return result;
        }
        break;
    case WM_CHAR:
    case WM_PASTE:
    case WM_CUT:
    case WM_CLEAR:
    case WM_UNDO:
    {
        LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        app->PreviewLuaInlineTextEdit();
        return result;
    }
    case WM_IME_COMPOSITION:
    {
        LRESULT result = DefSubclassProc(hwnd, message, wParam, lParam);
        if ((lParam & GCS_RESULTSTR) != 0)
            app->PreviewLuaInlineTextEdit();
        return result;
    }
    case WM_KILLFOCUS:
        if (snowdesktop::text_input::HasEditingMenu(hwnd)) return 0;
        snowdesktop::text_input::CompleteComposition(hwnd);
        app->CommitLuaInlineTextEdit(false);
        return 0;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

/**
 * @brief 判断两个窗口是否在同一窗口树中
 * @param parent 父窗口
 * @param window 待检查窗口
 * @return 若 window 是 parent 自身或子窗口则返回 true
 */
