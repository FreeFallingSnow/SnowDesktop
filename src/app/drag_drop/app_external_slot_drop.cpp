#include "desktop/desktop_content_directory.h"
#include "app/app.h"
#include "app/layout/grid_geometry.h"
#include "desktop_application_shortcut.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "desktop/desktop_source.h"
#include "drag_drop/external_drop_resources.h"
#include "drag_drop/external_slot_transfer.h"
#include "drag_drop/external_file_destination.h"
#include "drag_drop/drop_staging.h"
#include "drag_drop/default_file_drop_action.h"
#include "drag_drop/library_location_drop.h"
#include "drag_drop/ole_drag_rules.h"
#include "drag_drop/pending_drop_completion.h"
#include "widgets/lua_logical_slot.h"

#include <filesystem>
#include <stdexcept>

namespace
{
namespace content = snowdesktop::external_drop_content;

bool WidgetOwnsDesktopShortcut(const DesktopWidget& widget, const std::wstring& desktopKey)
{
    return std::ranges::any_of(widget.itemKeys, [&](const auto& key) {
        return PathsEqualInsensitive(key, desktopKey);
    });
}

std::wstring ShortcutOwnerTitle(const DesktopWidget& widget)
{
    if (!widget.title.empty()) return widget.title;
    return widget.type == DesktopWidgetType::FileCategories
        ? _LW("widget.desktop_files") : _LW("widget.collection");
}

content::Paths DownloadSlotUrls(const content::Paths& urls, std::stop_token stop)
{
    for (const auto& url : urls)
    {
        if (stop.stop_requested()) throw std::runtime_error("drop cancelled");
        snowdesktop::UrlDropDownloadRequest request;
        request.url = url;
        request.destinationDirectory = snowdesktop::drop_staging::Directory();
        if (request.destinationDirectory.empty()) return {};
        const auto result = snowdesktop::UrlDropDownloadWorker::Execute(request, stop);
        if (result.outcome == snowdesktop::UrlDropDownloadOutcome::Downloaded)
            return {result.localPath};
        if (!result.CanRetryAlternateUrl()) break;
    }
    if (stop.stop_requested()) throw std::runtime_error("drop cancelled");
    return {};
}

std::wstring ReserveShortcutPath(const std::filesystem::path& directory, const std::wstring& stem,
    snowdesktop::dock_drop_rules::MaterializedPathReservations& reservations)
{
    if (directory.empty()) return {};
    for (int index = 1; index <= 1000; ++index)
    {
        const auto suffix = index == 1 ? std::wstring{} : L" (" + std::to_wstring(index) + L")";
        auto candidate = (directory / (stem + suffix + L".lnk")).wstring();
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES &&
            reservations.TryReserve(candidate))
            return candidate;
    }
    return {};
}
}

DWORD DesktopApp::ExternalFileDropPreferredEffect(POINT point) const
{
    const auto* target = dragSession_.TargetContainer();
    const auto* desktop = containers_.empty() ? nullptr : containers_.front().get();
    if (dragSession_.TargetRegion() == HitRegion::Handoff)
    {
        const auto* slot = dragSession_.TargetSlot();
        const auto* libraryItem = slot
            ? dynamic_cast<const snowdesktop::LibraryLocationDropItem*>(slot->GetItem()) : nullptr;
        if (libraryItem)
            return snowdesktop::default_file_drop_action::Preferred(externalFileDropPaths_,
                libraryItem->Drop().directory).value_or(DROPEFFECT_COPY);
        return DROPEFFECT_MOVE;
    }
    if (generalSettings_.UsesContentStorage() && dynamic_cast<const DockContainer*>(target))
    {
        if (AreDesktopContentPaths(externalFileDropPaths_)) return DROPEFFECT_MOVE;
        auto directory = snowdesktop::desktop_content_directory::Directory(generalSettings_.dockContentStorageDirectory);
        return snowdesktop::default_file_drop_action::Preferred(externalFileDropPaths_, directory).value_or(DROPEFFECT_COPY);
    }
    if (!externalLuaFileDropAvailable_)
        return target == desktop ? DROPEFFECT_COPY : DROPEFFECT_MOVE;
    std::wstring directory;
    if (target && target != desktop)
    {
        DragSourceList placeholder;
        placeholder.hasExternalFiles = true;
        DragSourceEntry entry; entry.kind = DropSourceKind::ExternalFile; entry.displayName = L"drop";
        placeholder.entries.push_back(std::move(entry));
        const auto preview = BuildDropPreviewList(placeholder, dragSession_.TargetContainer(),
            dragSession_.TargetSlot(), dragSession_.TargetRegion(), MK_CONTROL, point);
        if (preview.targetKind == DropTargetKind::FolderMapping && preview.targetWidget)
            directory = preview.targetWidget->sourceFolderPath;
        else if (preview.targetKind == DropTargetKind::KeyedWidget && preview.targetWidget &&
            UsesWidgetContentStorage(*preview.targetWidget))
        {
            if (AreDesktopContentPaths(externalFileDropPaths_)) return DROPEFFECT_MOVE;
            directory = ActiveDesktopContentDirectory();
        }
        else if (preview.targetKind != DropTargetKind::KeyedWidget) return DROPEFFECT_MOVE;
    }
    if (directory.empty())
    {
        wchar_t path[MAX_PATH]{};
        if (snowdesktop::desktop_source::CopyDirectory(path)) directory = path;
    }
    // Delayed paths are unavailable during hover. Preserve non-destructive
    // provisional feedback; the real commit resolves them after source read.
    return snowdesktop::default_file_drop_action::Preferred(externalFileDropPaths_, directory)
        .value_or(DROPEFFECT_COPY);
}

std::optional<DesktopApp::ExternalSlotDestination>
DesktopApp::CaptureExternalSlotDestination(POINT point, DWORD keyState)
{
    if (const auto index = HitTestLuaFileDropTarget(point); index < widgets_.size())
    {
        const auto* widget = ResolveLuaWidgetContent(&widgets_[index]);
        if (!widget) return std::nullopt;
        const RECT frame = GetStandaloneWidgetFrameRect(widgets_[index]);
        ExternalSlotDestination result;
        result.preview.action = DropAction::Copy;
        result.fileDropTarget = widgetEngine_->CaptureFileDropTarget(
            widget->id, point.x - frame.left, point.y - frame.top);
        if (!result.fileDropTarget) return std::nullopt;
        return result;
    }

    Container* target = dragSession_.TargetContainer();
    Slot* slot = dragSession_.TargetSlot();
    HitRegion region = dragSession_.TargetRegion();
    if (!target || target == GetDesktopGrid() || region == HitRegion::None || region == HitRegion::Blocked)
        return std::nullopt;

    std::unique_ptr<Widget> dockCollectionView;
    if (region == HitRegion::Handoff)
    {
        const auto* entry = slot ? dynamic_cast<const DockEntryItem*>(slot->GetItem()) : nullptr;
        if (!dynamic_cast<const DockContainer*>(target) || !entry || !IsLogicalDockEntryType(entry->GetEntryType()))
            return std::nullopt;
        const auto index = FindWidgetIndexById(entry->GetReference());
        if (index >= widgets_.size()) return std::nullopt;
        auto& model = widgets_[index];
        const auto view = std::ranges::find_if(containers_, [&](const auto& candidate) {
            auto* widget = dynamic_cast<WidgetContainer*>(candidate.get());
            return widget && widget->GetWidgetData() == &model;
        });
        if (view != containers_.end()) target = view->get();
        else
        {
            dockCollectionView = CreateWidget(&model, this);
            target = dynamic_cast<WidgetContainer*>(dockCollectionView.get());
            if (!target) return std::nullopt;
        }
        slot = nullptr;
        region = HitRegion::SortAfter;
    }

    ExternalSlotDestination result;
    result.dropScreenPoint = point;
    ClientToScreen(hwnd_, &result.dropScreenPoint);
    if (auto* lua = dynamic_cast<LuaLogicalSlotContainer*>(target))
    {
        result.luaWidgetId = lua->WidgetId();
        result.luaSlotId = lua->SlotId();
        result.insertIndex = lua->GetDropInsertIndex(slot, region);
        result.preview.action = DropAction::Copy;
        return result;
    }

    DragSourceList placeholder;
    placeholder.hasExternalFiles = true;
    DragSourceEntry entry;
    entry.kind = DropSourceKind::ExternalFile;
    entry.displayName = L"drop";
    placeholder.entries.push_back(std::move(entry));
    if (auto* dock = dynamic_cast<DockContainer*>(target))
    {
        result.preview = BuildDropPreviewList(placeholder, GetDesktopGrid(),
            nullptr, HitRegion::Empty, MK_ALT, point);
        result.preview.action = DropAction::Link;
        result.preview.fileBacked = true;
        result.preview.pinMaterializedItemsToDock = true;
        result.preview.storeInDockDirectory = generalSettings_.UsesContentStorage();
        if (result.preview.storeInDockDirectory)
        {
            result.preview.action = DropActionFromMods(static_cast<int>(keyState));
            result.volumeDefault = (keyState & (MK_CONTROL | MK_SHIFT | MK_ALT)) == 0;
        }
        result.preview.dockInsertIndex = dock->GetExternalDropInsertIndex(slot, region);
        if (dockSettings_.freeItemOrder) result.preview.dockSection = dock->GetSectionAtPoint(point);
        result.preview.dockMonitor = dock->GetMonitor();
    }
    else
    {
        result.preview = BuildDropPreviewList(placeholder, target, slot, region,
            static_cast<int>(keyState), point);
        if (result.preview.Empty() || !result.preview.targetWidget)
            return std::nullopt;
        const auto& widget = *result.preview.targetWidget;
        result.preview.storeInDockDirectory = result.preview.targetKind == DropTargetKind::KeyedWidget &&
            UsesWidgetContentStorage(widget);
        result.widgetId = widget.id;
        result.widgetType = widget.type;
        result.folderPath = widget.sourceFolderPath;
        result.dockFolderPopup = target == dockFolderPopupContainer_.get();
        if (result.dockFolderPopup && folderPreview_)
            result.folderPreviewSort = PendingFolderPlacement::PreviewSort{
                widget.folderSortMode, widget.folderSortAscending};
        result.volumeDefault = (keyState & (MK_CONTROL | MK_SHIFT | MK_ALT)) == 0;
    }
    // The read/download may outlive a popup, page, container tree or vector
    // reallocation. No pointers from the drag session cross that boundary.
    result.preview.targetContainer = nullptr;
    result.preview.targetWidget = nullptr;
    for (auto& landing : result.preview.landings) landing.widget = nullptr;
    return result;
}

bool DesktopApp::CommitExternalApplicationShortcut(const content::ApplicationSource& source,
    DropPreviewList preview, FileOperationCompletion completion, bool synchronously)
{
    if (exitRequested_) return false;
    if (!preview.pinMaterializedItemsToDock && preview.targetKind != DropTargetKind::Desktop) return false;
    // Match again on release in case a shortcut or Dock pin changed during hover.
    if (preview.pinMaterializedItemsToDock && snowdesktop::FindPinnedApplicationShortcut(source, dockEntries_))
    {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        const auto dockMonitor = preview.dockMonitor ? preview.dockMonitor :
            MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY);
        if (GetMonitorInfoW(dockMonitor, &monitor))
        {
            const auto& work = monitor.rcWork;
            ShowOperationHint(OperationHint::ActionResult,
                _LW("app.overlay.application_already_in_dock"),
                {work.left + (work.right - work.left) / 2, work.top + (work.bottom - work.top) / 2});
        }
        if (completion) completion(true);
        return true;
    }
    const auto existing = snowdesktop::FindDesktopApplicationShortcut(source, items_);
    if (preview.pinMaterializedItemsToDock)
    {
        if (!existing.empty())
        {
            const bool pinned = AddMaterializedItemsToDock(
                {existing}, preview.dockInsertIndex, true, preview.dockSection);
            if (pinned)
            {
                RequestLayoutSave();
                RequestShellRefresh();
            }
            if (completion) completion(pinned);
            return pinned;
        }
        if (source.targetId.empty()) return false;
        DockRunningPinTarget target;
        target.entry.name = source.name;
        target.entry.absolutePidl.reset(ILCloneFull(
            reinterpret_cast<PCIDLIST_ABSOLUTE>(source.targetId.data())));
        // Start has a Shell target but no running window to adopt.
        const bool pinned = PinDockRunningTarget({}, target, preview.dockInsertIndex,
            preview.dockSection, false);
        if (completion) completion(pinned);
        return pinned;
    }
    if (!existing.empty() || snowdesktop::FindPinnedApplicationShortcut(source, dockEntries_))
    {
        if (const auto* page = FindGridPage(gridPages_, preview.anchorCell.pageId))
        {
            const RECT& work = page->workArea;
            const POINT screenPoint{virtualLeft_ + work.left + (work.right - work.left) / 2,
                virtualTop_ + work.top + (work.bottom - work.top) / 2};
            std::wstring message;
            if (!existing.empty())
            {
                const auto itemIndex = FindItemIndexByKey(existing);
                const auto& desktopKey = itemIndex < items_.size() ? items_[itemIndex].layoutKey : existing;
                const auto owner = std::ranges::find_if(widgets_, [&](const auto& widget) {
                    return (widget.type == DesktopWidgetType::Collection || widget.type == DesktopWidgetType::FileCategories) &&
                        WidgetOwnsDesktopShortcut(widget, desktopKey);
                });
                if (owner != widgets_.end())
                    message = _LFW("app.overlay.application_already_in_widget", ShortcutOwnerTitle(*owner));
            }
            if (message.empty())
            {
                const bool inDockOnly = existing.empty() || std::ranges::any_of(dockEntries_, [&](const auto& entry) {
                    return entry.type == DockEntryType::DesktopItem && !entry.keepOnDesktop &&
                        PathsEqualInsensitive(entry.reference, existing);
                });
                message = inDockOnly ? _LW("app.overlay.application_already_in_dock")
                                     : _LW("app.overlay.application_already_on_desktop");
            }
            ShowOperationHint(OperationHint::ActionResult, message.c_str(), screenPoint);
        }
        if (completion) completion(true);
        return true;
    }
    if (preview.landings.empty()) return false;
    const auto path = ReserveShortcutPath(snowdesktop::desktop_source::Directory(),
        SanitizeShortcutFileStem(source.name), pendingDesktopMaterializedPaths_);
    if (path.empty()) return false;

    DragSourceList sources;
    DragSourceEntry entry;
    entry.kind = DropSourceKind::ExternalFile;
    entry.filePath = source.id;
    entry.displayName = source.name;
    sources.entries.push_back(std::move(entry));
    preview.action = DropAction::Link;
    auto landing = BuildPendingLandingCache(sources, preview, SnapshotDesktopKeys(), nullptr);
    snowdesktop::ShellFileOperationRequest request;
    request.shortcuts.push_back({source.id, path, {}, true, source.targetId});
    request.result = std::make_shared<snowdesktop::ShellFileOperationResult>();
    const auto ticket = BeginFileDropVisual(std::move(landing), synchronously, &sources, DropAction::Link,
        preview.readPlacement.get());
    auto completed = [this, path, ticket, result = request.result,
        completion = std::move(completion)](bool succeeded) mutable {
        pendingDesktopMaterializedPaths_.Release({path});
        snowdesktop::pending_drop::Complete(pendingLandingCaches_, TakeFileDropVisual(ticket), *result);
        if (!result->outputs.empty()) RequestShellRefresh();
        if (completion) completion(succeeded);
    };
    if (synchronously)
    {
        const bool succeeded = snowdesktop::ShellFileOperationWorker::Execute(request);
        completed(succeeded);
        return succeeded;
    }
    if (QueueShellFileOperation(std::move(request), std::move(completed))) return true;
    TakeFileDropVisual(ticket);
    pendingDesktopMaterializedPaths_.Release({path});
    return false;
}

DragSourceList DesktopApp::DesktopFileSources(const std::vector<std::wstring>& paths) const
{
    DragSourceList sources;
    sources.hasDesktopIcons = true;
    for (size_t source = 0; source < paths.size(); ++source)
    {
        const auto& path = paths[source];
        const auto index = FindItemIndexByKey(path);
        if (index >= items_.size() || !PathsEqualInsensitive(items_[index].parsingName, path) ||
            IsProtectedDesktopIcon(items_[index])) continue;
        const auto& item = items_[index];
        auto& entry = sources.entries.emplace_back();
        entry.kind = DropSourceKind::DesktopIcon;
        entry.sourceIndex = source;
        entry.desktopIndex = index;
        entry.desktopKey = item.layoutKey;
        entry.filePath = item.parsingName;
        entry.displayName = item.name;
        entry.originalCell = item.gridCell;
        entry.originalSpan = item.gridSpan;
        // Only an exclusive pin hands off ownership. An independent mapping
        // must remain usable after the file changes location.
        for (const auto& pin : dockEntries_)
            if (pin.type == DockEntryType::DesktopItem && !pin.keepOnDesktop &&
                PathsEqualInsensitive(pin.reference, entry.desktopKey))
            {
                entry.fromDock = true;
                entry.dockReference = pin.reference;
                entry.dockEntryType = pin.type;
                break;
            }
    }
    return sources;
}

bool DesktopApp::CommitExternalSlotPaths(const ExternalSlotDestination& destination,
    const std::vector<std::wstring>& paths, bool owned, bool copyOnly,
    FileOperationCompletion completion, bool synchronously,
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result)
{
    if (exitRequested_ || paths.empty()) return false;
    if (owned && (!destination.luaWidgetId.empty() || destination.fileDropTarget))
    {
        DragSourceList sources;
        sources.hasExternalFiles = true;
        for (const auto& path : paths)
        {
            DragSourceEntry entry;
            entry.kind = DropSourceKind::ExternalFile;
            entry.sourceIndex = sources.entries.size(); entry.filePath = path;
            sources.entries.push_back(std::move(entry));
        }
        auto outputs = std::make_shared<snowdesktop::ShellFileOperationResult>();
        auto committedResult = std::make_shared<bool>(false);
        // Lua slots and file-drop handles need paths that outlive staging.
        // Publish actual desktop files before handing the paths to the component.
        const bool queued = MaterializeFilesToDesktop(sources, DropAction::Copy, false, nullptr,
            [this, destination, paths, outputs, committedResult, synchronously, completion = std::move(completion)](bool succeeded) mutable {
                std::vector<std::wstring> published;
                for (const auto& path : paths)
                    for (const auto& output : outputs->outputs)
                        if (_wcsicmp(output.source.c_str(), path.c_str()) == 0 && !output.destination.empty())
                        { published.push_back(output.destination); break; }
                const bool committed = succeeded && published.size() == paths.size() &&
                    CommitExternalSlotPaths(destination, published, false, true, {}, true, {});
                *committedResult = committed;
                if (!committed && destination.fileDropTarget)
                    for (const auto& path : published) DeleteFileW(path.c_str());
                if (!outputs->outputs.empty()) RequestShellRefresh();
                if (completion && (committed || !synchronously)) completion(committed);
            }, synchronously, outputs);
        return queued && (!synchronously || *committedResult);
    }
    if (destination.fileDropTarget)
    {
        const auto& target = *destination.fileDropTarget;
        const auto index = FindWidgetIndexById(target.widgetId);
        if (!widgetEngine_ || index >= widgets_.size() ||
            widgets_[index].type != DesktopWidgetType::LuaScript) return false;
        const bool committed = widgetEngine_->InvokeFileDrop(target, paths);
        if (committed && completion) completion(true);
        return committed;
    }
    if (!destination.luaWidgetId.empty())
    {
        for (const auto& candidate : containers_)
        {
            auto* lua = dynamic_cast<LuaLogicalSlotContainer*>(candidate.get());
            if (!lua || lua->WidgetId() != destination.luaWidgetId ||
                lua->SlotId() != destination.luaSlotId) continue;
            if (!lua->AcceptsDragPayload(
                    snowdesktop::slot_contract::DragPayloadKind::ExternalFile,
                    paths.size())) return false;
            std::vector<std::unique_ptr<ExternalFileItem>> ownedItems;
            std::vector<Item*> items;
            for (const auto& path : paths)
            {
                ownedItems.push_back(std::make_unique<ExternalFileItem>(path));
                items.push_back(ownedItems.back().get());
            }
            Slot boundary(lua, RECT{}, destination.insertIndex);
            const bool committed = lua->CommitItems(items, &boundary, HitRegion::SortBefore);
            if (completion) completion(committed);
            return committed;
        }
        return false;
    }

    // A preview is transient. When the live window has switched directories,
    // file operations and pending placements still use the directory at release.
    DesktopWidget capturedPreview;
    if (destination.folderPreviewSort)
    {
        capturedPreview.id = destination.widgetId;
        capturedPreview.type = destination.widgetType;
        capturedPreview.sourceFolderPath = destination.folderPath;
        capturedPreview.folderSortMode = destination.folderPreviewSort->mode;
        capturedPreview.folderSortAscending = destination.folderPreviewSort->ascending;
    }
    snowdesktop::external_file_destination::Services services;
    services.resolveTarget = [this, &capturedPreview](const std::wstring& id, bool popup) -> DesktopWidget* {
        if (popup)
        {
            if (dockFolderPopupOpen_ && dockFolderPopupWidget_.id == id &&
                (capturedPreview.id.empty() || (folderPreview_ &&
                    PathsEqualInsensitive(dockFolderPopupWidget_.sourceFolderPath, capturedPreview.sourceFolderPath))))
                return &dockFolderPopupWidget_;
            return capturedPreview.id.empty() ? nullptr : &capturedPreview;
        }
        const size_t index = FindWidgetIndexById(id);
        return index < widgets_.size() ? &widgets_[index] : nullptr;
    };
    services.desktopPreview = [this](const GridCell& anchor, size_t count) {
        return BuildExternalDesktopPreviewList(anchor, count);
    };
    services.canPinExisting = [this](const auto& files) { return AreDesktopContentPaths(files); };
    const auto selectionRevision = paths.size() > 1 ? destination.selectionRevision : std::nullopt;
    const auto& drop = destination.preview;
    if (!owned && !copyOnly && drop.pinMaterializedItemsToDock && drop.storeInDockDirectory &&
        drop.action == DropAction::Move && AreDesktopContentPaths(paths))
    {
        if (!PinMovedDesktopFiles(paths, drop.dockInsertIndex, drop.dockSection, selectionRevision, drop.dockMonitor))
            return false;
        RequestLayoutSave();
        RequestShellRefresh();
        if (completion) completion(true);
        return true;
    }
    services.pinExisting = [this, section = destination.preview.dockSection, selectionRevision,
        monitor = destination.preview.dockMonitor](const auto& files, size_t index) {
        return AddMaterializedItemsToDock(files, index, true, section, selectionRevision, monitor);
    };
    services.dockHasCapacity = [this](size_t count) {
        const auto* dock = GetDockContainer();
        return dock && dock->HasCapacity(count);
    };
    services.afterPin = [this] { RequestLayoutSave(); RequestShellRefresh(); };
    services.fileName = FileNameFromPath;
    services.execute = [this, selectionRevision, &paths](const DragSourceList& sources, DropPreviewList preview,
        FileOperationCompletion done, bool sync, auto outputs) {
        auto capturedSources = sources;
        if (preview.targetKind == DropTargetKind::KeyedWidget && preview.action == DropAction::Move)
        {
            auto desktop = DesktopFileSources(paths);
            if (desktop.entries.size() == paths.size() && AreDesktopContentPaths(paths))
            {
                capturedSources = std::move(desktop);
                preview.fileBacked = false;
                preview.storeInDockDirectory = false;
            }
            else
                for (const auto& entry : desktop.entries)
                    capturedSources.entries[entry.sourceIndex].desktopKey = entry.desktopKey;
        }
        capturedSources.dropSelectionRevision = selectionRevision;
        return ExecuteDropPipeline(capturedSources, preview, std::move(done), sync, std::move(outputs));
    };
    return snowdesktop::external_file_destination::Commit(destination, paths, owned, copyOnly,
        std::move(completion), synchronously, std::move(result), services);
}

DWORD DesktopApp::DropExternalSlotContent(IDataObject* dataObject,
    ExternalSlotDestination destination, DWORD allowedEffects,
    bool asynchronousSource, const std::vector<std::wstring>& knownPaths)
{
    if (!dataObject) return DROPEFFECT_NONE;
    destination.selectionRevision = selectionController_.InteractionRevision();
    const bool desktopFilesToDock = destination.preview.pinMaterializedItemsToDock &&
        destination.preview.storeInDockDirectory && AreDesktopContentPaths(knownPaths);
    if (desktopFilesToDock && !destination.volumeDefault && destination.preview.action == DropAction::Copy)
        destination.preview.storeInDockDirectory = false;
    const bool volumeDefault = destination.volumeDefault &&
        (allowedEffects & (DROPEFFECT_MOVE | DROPEFFECT_COPY)) == (DROPEFFECT_MOVE | DROPEFFECT_COPY) &&
        (!knownPaths.empty() || content::ProbeFileSource(dataObject).available);
    std::wstring physicalDirectory = destination.preview.targetKind == DropTargetKind::FolderMapping
        ? destination.folderPath : std::wstring{};
    if (destination.preview.storeInDockDirectory)
        physicalDirectory = snowdesktop::desktop_content_directory::Directory(generalSettings_.dockContentStorageDirectory);
    if (volumeDefault && physicalDirectory.empty())
    {
        wchar_t path[MAX_PATH]{};
        if (snowdesktop::desktop_source::CopyDirectory(path)) physicalDirectory = path;
    }
    const bool allowContent = (allowedEffects & DROPEFFECT_COPY) != 0;
    DWORD effect = destination.preview.action == DropAction::Move ? DROPEFFECT_MOVE :
        destination.preview.action == DropAction::Link ? DROPEFFECT_LINK : DROPEFFECT_COPY;
    if (destination.preview.pinMaterializedItemsToDock && !destination.preview.storeInDockDirectory)
        effect = snowdesktop::dock_drop_rules::ChooseExternalMappingEffect(allowedEffects);
    else if (desktopFilesToDock && destination.volumeDefault)
        effect = DROPEFFECT_MOVE;
    else if (volumeDefault)
        effect = destination.preview.storeInDockDirectory && AreDesktopContentPaths(knownPaths)
            ? DROPEFFECT_MOVE : snowdesktop::default_file_drop_action::Preferred(knownPaths, physicalDirectory).value_or(DROPEFFECT_COPY);
    if (!desktopFilesToDock && destination.preview.storeInDockDirectory &&
        (effect & allowedEffects) == 0 && destination.volumeDefault)
        effect = snowdesktop::ole_drag_rules::ChooseDropEffect(0, allowedEffects, DROPEFFECT_COPY);
    if ((effect & allowedEffects) == 0) return DROPEFFECT_NONE;

    // An explicit drop on an inactive tab activates that captured child only
    // after a successful commit. Ordinary content drops must not undo a later
    // user tab switch while their external source is still being read.
    std::wstring activationGroupId;
    DesktopWidgetType activationGroupType = DesktopWidgetType::CollectionGroup;
    if (auto* group = dynamic_cast<CollectionGroup*>(dragSession_.TargetContainer()))
    {
        const auto* data = group->GetWidgetData();
        const auto hit = group->CategoryIdAtPoint(dragSession_.CurrentPoint());
        if (data && !hit.empty() && hit == destination.widgetId && hit != group->GetActiveCollectionId())
        { activationGroupId = data->id; activationGroupType = data->type; }
    }
    else if (auto* fileGroup = dynamic_cast<FileGroup*>(dragSession_.TargetContainer()))
    {
        const auto* data = fileGroup->GetWidgetData();
        const auto hit = fileGroup->SourceIdAtPoint(dragSession_.CurrentPoint());
        if (data && !hit.empty() && hit == destination.widgetId && hit != fileGroup->GetActiveSourceId())
        { activationGroupId = data->id; activationGroupType = data->type; }
    }
    const auto resolveActivationGroup = [this, activationGroupId, activationGroupType, destination]() -> DesktopWidget* {
        const auto parent = FindWidgetIndexById(activationGroupId);
        const auto child = FindWidgetIndexById(destination.widgetId);
        if (parent >= widgets_.size() || child >= widgets_.size()) return nullptr;
        auto& group = widgets_[parent];
        const auto& target = widgets_[child];
        if (group.type != activationGroupType || target.type != destination.widgetType ||
            target.sourceFolderPath != destination.folderPath ||
            std::find(group.childWidgetIds.begin(), group.childWidgetIds.end(), destination.widgetId) == group.childWidgetIds.end())
            return nullptr;
        return &group;
    };

    // A slot pointer and its numeric index cannot survive the delayed read.
    // Keep only the indicated member identity and side; the original target
    // is independently revalidated below before its current order is used.
    std::wstring insertionAnchor;
    const bool insertAfterAnchor = dragSession_.TargetRegion() == HitRegion::SortAfter;
    if (!destination.widgetId.empty())
        if (auto* slot = dragSession_.TargetSlot())
            if (auto* item = slot->GetItem()) insertionAnchor = item->GetPath();

    auto result = std::make_shared<snowdesktop::ShellFileOperationResult>();
    auto value = content::MakeContent(result);
    const auto stop = externalSlotReadStopSource_.get_token();
    const auto downloadUrls = [stop](const content::Paths& urls) {
        return DownloadSlotUrls(urls, stop);
    };
    const bool componentDrop = !destination.widgetId.empty() || !destination.luaWidgetId.empty() ||
        destination.fileDropTarget.has_value();
    const auto shellApplication = componentDrop && !asynchronousSource && knownPaths.empty()
        ? content::ReadApplicationSource(dataObject) : std::nullopt;
    auto read = [allowContent, downloadUrls, filesOnly = destination.fileDropTarget.has_value(),
        applicationKnown = shellApplication.has_value(),
        literalText = widgetTextDragSource_.has_value()](IDataObject* source, bool download,
        const content::Paths& files) {
        if (applicationKnown) return content::Content{};
        const auto resolvedFiles = files.empty() ? GetDropPaths(source) : files;
        if (filesOnly) return content::Content{resolvedFiles, {}, false, true};
        const auto snapshot = resolvedFiles.empty()
            ? ReadDropReferenceSnapshot(source, literalText) : DropReferenceSnapshot{};
        const auto urls = ExtractDropUrls(snapshot);
        auto descriptors = resolvedFiles.empty()
            ? snowdesktop::virtual_file_drop::ReadDescriptors(source)
            : std::vector<snowdesktop::virtual_file_drop::VirtualFileDescriptor>{};
        if (descriptors.size() == 1 && !urls.empty())
        {
            const auto extension = std::filesystem::path(
                descriptors.front().suggestedFileName).extension().wstring();
            if (_wcsicmp(extension.c_str(), L".url") == 0 ||
                _wcsicmp(extension.c_str(), L".website") == 0 ||
                _wcsicmp(extension.c_str(), L".lnk") == 0)
                descriptors.clear();
        }
        content::Readers readers;
        readers.files = [&] { return resolvedFiles; };
        readers.localFileUrls = [&] { return TryExtractLocalFileUrlFromDataObject(snapshot); };
        readers.image = [&] { return TryExtractImageFromDataObject(source); };
        readers.dataUrl = [&] { return TryExtractDataUrlFromDataObject(snapshot); };
        readers.virtualFiles = [&]() -> content::Paths {
            if (descriptors.empty()) return {};
            bool complete = false;
            auto paths = TryMaterializeVirtualFilesFromDataObject(source, descriptors, &complete);
            if (!complete)
            {
                for (const auto& path : paths) DeleteFileW(path.c_str());
                throw std::runtime_error("incomplete virtual file drop");
            }
            return paths;
        };
        readers.virtualFileCount = descriptors.size();
        readers.urls = [&] { return urls; };
        if (download) readers.download = downloadUrls;
        readers.shortcut = [&] { return TryExtractUrlFromDataObject(snapshot); };
        readers.text = [&] { return TryExtractTextFromDataObject(snapshot); };
        return content::Read(false, allowContent, readers);
    };

    snowdesktop::external_slot_transfer::Callbacks callbacks;
    callbacks.deferKnownFileMove = destination.preview.storeInDockDirectory;
    callbacks.read = std::move(read);
    callbacks.resolveUrls = [downloadUrls](const content::Paths& urls) {
        content::Readers readers;
        readers.urls = [urls] { return urls; };
        readers.download = downloadUrls;
        readers.shortcut = [urls]() -> content::Paths {
            const auto path = urls.empty() ? std::wstring{} : CreateUrlShortcut(urls.front());
            return path.empty() ? content::Paths{} : content::Paths{path};
        };
        return content::Read(false, true, readers);
    };
    const auto committedEffect = std::make_shared<DWORD>(effect);
    const bool desktopApplicationDrop = destination.preview.targetKind == DropTargetKind::Desktop &&
        !destination.preview.pinMaterializedItemsToDock && destination.luaWidgetId.empty() &&
        !destination.fileDropTarget;
    if (volumeDefault || desktopApplicationDrop || componentDrop)
        callbacks.committedEffect = [committedEffect] { return *committedEffect; };
    std::uint64_t readVisual = 0;
    if (!shellApplication && (asynchronousSource || knownPaths.empty()) &&
        !destination.fileDropTarget && destination.luaWidgetId.empty())
    {
        auto readPreview = destination.preview;
        readPreview.action = DropActionFromMods(static_cast<int>(snowdesktop::ole_drag_rules::ModifiersForDropEffect(effect)));
        readVisual = BeginFileDropRead(readPreview, true, destination.widgetId,
            destination.folderPath, destination.dockFolderPopup, knownPaths);
    }
    callbacks.commit = [this, readVisual, destination, activationGroupId, resolveActivationGroup, insertionAnchor,
        insertAfterAnchor, result, committedEffect, volumeDefault, physicalDirectory,
        desktopApplicationDrop, componentDrop, shellApplication, allowedEffects](const content::Content& input,
        FileOperationCompletion finished, bool synchronously) {
        // Expand the provisional read indicator into the exact source batch.
        auto resolved = destination;
        FinishFileDropRead(readVisual, resolved.preview);
        auto application = shellApplication;
        if (!application && !input.owned &&
            (!input.copyOnly || destination.fileDropTarget) &&
            (desktopApplicationDrop || destination.preview.pinMaterializedItemsToDock || componentDrop))
            application = content::ResolveApplicationSource(input.paths);
        if (application && (desktopApplicationDrop || destination.preview.pinMaterializedItemsToDock))
        {
            // The application stays in Start even when the source also
            // advertises the file-move effect.
            if (desktopApplicationDrop)
                *committedEffect = (*committedEffect & DROPEFFECT_MOVE) != 0
                    ? DROPEFFECT_NONE
                    : snowdesktop::ole_drag_rules::ChooseDropEffect(0,
                        allowedEffects & (DROPEFFECT_LINK | DROPEFFECT_COPY), DROPEFFECT_LINK);
            return *committedEffect != DROPEFFECT_NONE &&
                CommitExternalApplicationShortcut(*application, resolved.preview,
                    std::move(finished), synchronously);
        }
        // The tab's original owner is part of this explicit destination. A
        // replacement group or detached child cannot receive a pending drop.
        if (!activationGroupId.empty() && !resolveActivationGroup()) return false;
        if (resolved.preview.pinMaterializedItemsToDock && !resolved.preview.storeInDockDirectory)
            resolved.preview.action = DropAction::Link;
        if (resolved.preview.storeInDockDirectory)
        {
            const auto resolvedEffect = input.owned || input.copyOnly ? DROPEFFECT_COPY : *committedEffect;
            if (!(resolvedEffect & allowedEffects)) return false;
            *committedEffect = resolvedEffect;
            resolved.preview.action = DropActionFromClipboardEffect(resolvedEffect);
        }
        if (!insertionAnchor.empty())
        {
            const auto index = FindWidgetIndexById(destination.widgetId);
            const auto* target = destination.dockFolderPopup
                ? dockFolderPopupOpen_ ? &dockFolderPopupWidget_ : nullptr
                : index < widgets_.size() ? &widgets_[index] : nullptr;
            if (target && target->id == destination.widgetId && target->type == destination.widgetType &&
                target->sourceFolderPath == destination.folderPath)
            {
                const bool mapped = target->type == DesktopWidgetType::FolderMapping;
                const auto count = mapped ? target->folderEntries.size() : target->itemKeys.size();
                std::size_t anchor = 0;
                for (; anchor < count; ++anchor)
                {
                    const auto& key = mapped ? target->folderEntries[anchor].fullPath : target->itemKeys[anchor];
                    if (ToUpperInvariant(key) == ToUpperInvariant(insertionAnchor)) break;
                }
                resolved.preview.insertIndex = anchor == count ? count : anchor + (insertAfterAnchor ? 1u : 0u);
            }
        }
        if (!application && volumeDefault && !input.owned && !input.copyOnly)
        {
            *committedEffect = resolved.preview.storeInDockDirectory && AreDesktopContentPaths(input.paths)
                ? DROPEFFECT_MOVE : snowdesktop::default_file_drop_action::Preferred(input.paths, physicalDirectory)
                    .value_or(DROPEFFECT_COPY);
            resolved.preview.action = DropActionFromMods(static_cast<int>(
                snowdesktop::ole_drag_rules::ModifiersForDropEffect(*committedEffect)));
        }
        auto completed = [this, destination, activationGroupId, resolveActivationGroup,
            finished = std::move(finished)](bool succeeded) mutable {
            if (succeeded && !activationGroupId.empty())
                if (auto* group = resolveActivationGroup())
                {
                    group->activeCategoryId = destination.widgetId;
                    for (const auto& container : containers_)
                        if (auto* view = dynamic_cast<WidgetContainer*>(container.get());
                            view && view->GetWidgetData() == group)
                        {
                            if (auto* collections = dynamic_cast<CollectionGroup*>(view)) collections->InvalidateFilterCache();
                            else if (auto* files = dynamic_cast<FileGroup*>(view)) files->InvalidateHostedView();
                        }
                    RequestLayoutSave();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            if (finished) finished(succeeded);
        };
        if (application)
        {
            *committedEffect = snowdesktop::dock_drop_rules::ChooseExternalMappingEffect(allowedEffects);
            if (*committedEffect == DROPEFFECT_NONE) return false;

            if (resolved.preview.targetKind == DropTargetKind::KeyedWidget && !resolved.widgetId.empty() &&
                resolved.widgetType != DesktopWidgetType::LuaScript)
            {
                const auto widgetIndex = FindWidgetIndexById(resolved.widgetId);
                if (widgetIndex >= widgets_.size()) return false;
                auto& widget = widgets_[widgetIndex];
                if (widget.type != resolved.widgetType || widget.sourceFolderPath != resolved.folderPath)
                    return false;

                content::Paths members;
                for (const auto& key : widget.itemKeys)
                {
                    const auto index = FindItemIndexByKey(key);
                    members.push_back(index < items_.size() ? items_[index].parsingName : key);
                }
                if (!content::FindMatchingApplicationShortcut(*application, members).empty())
                {
                    const auto text = _LFW("app.overlay.application_already_in_widget", ShortcutOwnerTitle(widget));
                    completed(true);
                    ShowOperationHint(OperationHint::ActionResult, text.c_str(), resolved.dropScreenPoint);
                    return true;
                }

                const auto existing = snowdesktop::FindDesktopApplicationShortcut(*application, items_);
                if (!existing.empty())
                {
                    const auto itemIndex = FindItemIndexByKey(existing);
                    if (itemIndex >= items_.size())
                    {
                        // The file exists even if the desktop model has not admitted it yet.
                        RequestShellRefresh();
                        return false;
                    }
                    // The Shell source stays in Start. The collection receives the existing desktop item.
                    DragSourceList sources;
                    DragSourceEntry entry;
                    entry.kind = DropSourceKind::DesktopIcon;
                    const auto desktopKey = items_[itemIndex].layoutKey;
                    entry.desktopKey = desktopKey;
                    entry.filePath = existing;
                    entry.displayName = items_[itemIndex].name;
                    const bool wasOwnedByTarget = WidgetOwnsDesktopShortcut(widget, desktopKey);
                    const auto pin = std::ranges::find_if(dockEntries_, [&](const auto& candidate) {
                        return candidate.type == DockEntryType::DesktopItem && !candidate.keepOnDesktop &&
                            PathsEqualInsensitive(candidate.reference, existing);
                    });
                    if (pin != dockEntries_.end())
                    {
                        entry.fromDock = true;
                        entry.dockReference = pin->reference;
                    }
                    sources.entries.push_back(std::move(entry));
                    auto preview = resolved.preview;
                    preview.action = DropAction::Move;
                    preview.fileBacked = false;
                    preview.targetWidget = &widget;
                    preview.landings = {DropLanding{.kind = DropLandingKind::WidgetIndex,
                        .cell = widget.gridCell, .insertIndex = preview.insertIndex,
                        .widget = &widget, .widgetId = widget.id}};
                    if (!ExecuteDropPipeline(sources, preview, std::move(completed), synchronously, result))
                        return false;
                    // The existing shortcut is reassigned synchronously. Some widget
                    // targets filter the offered desktop keys even when the drop is handled.
                    const auto targetIndex = FindWidgetIndexById(resolved.widgetId);
                    if (!wasOwnedByTarget && targetIndex < widgets_.size() &&
                        WidgetOwnsDesktopShortcut(widgets_[targetIndex], desktopKey))
                    {
                        const auto text = _LFW("app.overlay.application_collected_by_widget",
                            ShortcutOwnerTitle(widgets_[targetIndex]));
                        ShowOperationHint(OperationHint::ActionResult, text.c_str(), resolved.dropScreenPoint);
                    }
                    return true;
                }
            }
            else if (resolved.fileDropTarget || !resolved.luaWidgetId.empty())
            {
                const auto existing = snowdesktop::FindDesktopApplicationShortcut(*application, items_);
                if (!existing.empty())
                    return CommitExternalSlotPaths(resolved, {existing}, false, true,
                        std::move(completed), synchronously, result);
            }

            // Feed a real shortcut into the same component placement as a file
            // drop. The staged copy lives until the destination finishes.
            const auto path = ReserveShortcutPath(snowdesktop::drop_staging::Directory(),
                SanitizeShortcutFileStem(application->name), pendingDesktopMaterializedPaths_);
            if (path.empty()) return false;
            snowdesktop::ShellFileOperationRequest request;
            request.shortcuts.push_back({application->id, path, {}, true, application->targetId});
            auto staged = content::MakeContent(result);
            const bool created = snowdesktop::ShellFileOperationWorker::Execute(request);
            pendingDesktopMaterializedPaths_.Release({path});
            if (!created) return false;
            staged->paths.push_back(path);
            staged->owned = true;
            return CommitExternalSlotPaths(resolved, staged->paths, true, true,
                [staged, completed = std::move(completed)](bool succeeded) mutable { completed(succeeded); },
                synchronously, result);
        }
        return CommitExternalSlotPaths(resolved, input.paths, input.owned,
            input.copyOnly, std::move(completed), synchronously, result);
    };
    callbacks.completed = [this, readVisual](bool succeeded) {
        TakeFileDropVisual(readVisual);
        if (!succeeded)
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, L"External file drop failed during content reading or destination commit", DiagnosticLogLevel::Warning);
    };
    const HWND window = controlHwnd_ && IsWindow(controlHwnd_) ? controlHwnd_ : hwnd_;
    const auto performed = snowdesktop::external_slot_transfer::Transfer(dataObject, effect,
        asynchronousSource, knownPaths, std::move(value), externalSlotReadWorker_,
        stop, window, kShellFileOperationCompletedMessage, std::move(callbacks));
    if (performed == DROPEFFECT_NONE) TakeFileDropVisual(readVisual);
    return performed;
}
