#include "ui/input/private_pointer.h"
#include "desktop/desktop_content_directory.h"
#include "app/widgets/native_widget_layer.h"
#include "app/app.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "widgets/collection_group_rules.h"
#include "desktop/desktop_source.h"
#include "desktop/windows_desktop_layout.h"
#include "shell/shell_item_visibility.h"
#include "dock/dock_drop_model.h"
#include "dock/dock_desktop_return.h"
#include "layout/grid_occupancy.h"
#include "settings/settings_controller.h"
#include "settings/settings_snapshot.h"

// Dock insertion, collection drops and restoration to the desktop.

bool DockContainer::PreviewFreeOrderForDrag(DesktopApp& app)
{
    auto& session = app.dragSession_;
    if (!session.IsActive() || app.dockSettings_.freeItemOrder || !app.settingsController_ ||
        app.dockRunningDrag_) return false;

    const auto* dock = dynamic_cast<const DockContainer*>(session.TargetContainer());
    const HitRegion region = session.TargetRegion();
    if (!dock || (region != HitRegion::SortBefore && region != HitRegion::SortAfter && region != HitRegion::Empty) ||
        (session.Source() != dock && !dock->HasCapacity(std::max<size_t>(1, session.Items().size()))))
        return false;
    if (app.dragDropController_.IsExternalDragActive() &&
        app.dragDropController_.ExternalSummary().applicationShortcut) return false;

    const POINT point = session.CurrentPoint();
    const bool overFiles = dock->GetSectionAtPoint(point) == DockEntrySection::Files;
    const bool belongsToFiles = dock->HasOnlyFolderDragSource();
    if (!dock->IsRecycleBinDrag() && overFiles == belongsToFiles && !dock->HasMixedFolderDragSource()) return false;

    const bool hadQuickSearch = std::any_of(app.dockEntries_.begin(), app.dockEntries_.end(),
        [](const auto& entry) { return entry.type == DockEntryType::QuickSearch; });
    session.SetDockOrderPreview(hadQuickSearch ? DragSession::DockFreeOrderPreview::ExistingQuickSearch
                                              : DragSession::DockFreeOrderPreview::AddedQuickSearch);
    // Preview the same layout as the switch, while leaving its persisted
    // value untouched until a Dock insertion actually accepts the drop.
    app.dockSettings_.freeItemOrder = true;
    app.ResetDockHandoffDwell();
    app.NormalizeDockRecycleBinPosition();
    app.RebuildContainersAndItems();
    if (session.IsActive())
    {
        app.ResolveCurrentDragTargetAt(point);
        app.ShowDragHintWindow(point, app.GetCurrentDragTargetHint(DropActionToMods(session.Action())));
        if (app.dragDropController_.IsTransportActive()) app.PresentOleDragInteractionFrame();
        else app.PresentPointerInteractionFrame();
    }
    return true;
}

void DockContainer::FinishFreeOrderForDrag(DesktopApp& app, bool dropped)
{
    auto& session = app.dragSession_;
    const auto preview = session.DockOrderPreview();
    if (preview == DragSession::DockFreeOrderPreview::None) return;
    session.SetDockOrderPreview(DragSession::DockFreeOrderPreview::None);

    if (app.settingsController_)
    {
        auto settings = app.settingsController_->Snapshot()->values.dock;
        if (dropped && !settings.freeItemOrder)
        {
            settings.freeItemOrder = true;
            app.settingsController_->UpdateDock(std::move(settings), snowdesktop::SettingsUpdateMode::Commit);
        }
        if (app.settingsController_->Snapshot()->values.dock.freeItemOrder) return;
    }

    app.dockSettings_.freeItemOrder = false;
    if (preview == DragSession::DockFreeOrderPreview::AddedQuickSearch)
        std::erase_if(app.dockEntries_, [](const auto& entry) { return entry.type == DockEntryType::QuickSearch; });
    app.NormalizeDockRecycleBinPosition();
    app.InvalidateDockContainers();
    app.InvalidateDragStaticScene();
}

HitRegion DockContainer::ResolveFreeOrderPreviewTarget(POINT point, Slot*& slot, HitRegion region)
{
    if (region != HitRegion::Handoff) return region;
    const auto* entry = slot ? dynamic_cast<const DockEntryItem*>(slot->GetItem()) : nullptr;
    const bool collectionTarget = entry && IsLogicalDockEntryType(entry->GetEntryType());
    const bool applicationShortcut = app_->dragDropController_.IsExternalDragActive() &&
        app_->dragDropController_.ExternalSummary().applicationShortcut;
    if (applicationShortcut && collectionTarget) return region;
    if (!applicationShortcut &&
        app_->dragSession_.DockOrderPreview() == DragSession::DockFreeOrderPreview::None)
        return region;
    app_->ResetDockHandoffDwell();
    return RedirectDragToNearestInsertion(point, slot);
}

snowdesktop::dock_drop_model::Services DesktopApp::DockDropServices()
{
    snowdesktop::dock_drop_model::Services services;
    services.freeItemOrder = dockSettings_.freeItemOrder;
    services.normalize = ToUpperInvariant;
    services.recycle = [this](const auto& entry) { return IsRecycleBinDockEntry(entry); };
    services.folder = [this](const auto& entry) { return IsFolderDockEntry(entry); };
    services.item = [this](const auto& key) -> DesktopItem* {
        const auto index = FindItemIndexByKey(key);
        return index < items_.size() ? &items_[index] : nullptr;
    };
    services.capacity = [this](size_t count) {
        bool found = false;
        for (const auto& container : containers_)
        {
            const auto* dock = dynamic_cast<DockContainer*>(container.get());
            if (!dock) continue;
            found = true;
            if (!dock->HasCapacity(count)) return false;
        }
        return found;
    };
    return services;
}


void DesktopApp::ShowDockActionResult(HMONITOR monitor, const wchar_t* text)
{
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(monitor, &info)) return;
    const auto& work = info.rcWork;
    ShowOperationHint(OperationHint::ActionResult, text,
        {work.left + (work.right - work.left) / 2, work.top + (work.bottom - work.top) / 2});
}

DropReceipt DesktopApp::CommitDockDrop(const std::vector<Item*>& sourceItems,
    Container* origin, DockContainer* targetDock, size_t insertIndex, int mods, DWORD allowed,
    std::optional<DockEntrySection> section, std::optional<std::uint64_t> selectionRevision)
{
    if (!targetDock || sourceItems.empty()) return {};
    const HMONITOR monitor = targetDock->GetMonitor();
    auto services = DockDropServices();
    if (dockSettings_.freeItemOrder) services.dropSection = section.value_or(targetDock->GetSectionAtPoint(lastMousePoint_));
    if ((mods & (MK_CONTROL | MK_ALT)) != 0)
    {
        std::vector<Item*> files;
        for (Item* source : sourceItems)
        {
            const auto* widget = dynamic_cast<const Widget*>(source);
            const auto* data = widget ? widget->GetWidgetData() : nullptr;
            if (!data || !snowdesktop::single_cell_widget::IsIconMode(*data)) files.push_back(source);
        }
        if (files.size() != sourceItems.size())
        {
            const auto receipt = files.empty() ? DropReceipt{} :
                CommitDockDrop(files, origin, targetDock, insertIndex, mods, allowed, section, selectionRevision);
            ShowDockActionResult(monitor, _LW("app.overlay.dock_widget_mapping_unavailable"));
            return receipt;
        }
    }

    const bool fromDock = dynamic_cast<DockContainer*>(origin) != nullptr;
    const bool pinFrequent = fromDock && std::all_of(sourceItems.begin(), sourceItems.end(),
        [](const Item* item) { return dynamic_cast<const DockFrequentItem*>(item) != nullptr; });
    if (fromDock && !pinFrequent)
    {
        if (!(allowed & DROPEFFECT_MOVE)) return {};
        std::vector<size_t> indices;
        std::vector<DockEntry> destinations;
        for (Item* item : sourceItems)
            if (auto* dockItem = dynamic_cast<DockEntryItem*>(item))
            {
                const size_t index = dockItem->GetEntryIndex();
                if (index < dockEntries_.size())
                {
                    indices.push_back(index);
                    if (selectionRevision) destinations.push_back(dockEntries_[index]);
                }
            }
        const auto result = snowdesktop::dock_drop_model::Reorder(dockEntries_, std::move(indices), insertIndex, services, true);
        if (result != snowdesktop::dock_drop_model::ReorderResult::Changed)
        {
            if (result == snowdesktop::dock_drop_model::ReorderResult::MixedSections) MessageBeep(MB_ICONWARNING);
            return {};
        }
        SelectDockDropResults(destinations, selectionRevision);
        InvalidateDockContainers();
        return {DropAction::Move};
    }

    const bool folderEntriesOnly =
        std::all_of(
            sourceItems.begin(), sourceItems.end(),
            [](Item* source) {
                return dynamic_cast<FolderEntryIcon*>(
                    source) != nullptr;
            });
    if (folderEntriesOnly)
    {
        auto sourceList = BuildDragSourceList(sourceItems, origin);
        if (sourceList.MapsDesktopFiles())
        {
            const bool keep = (mods & MK_CONTROL) != 0;
            const auto action = keep ? DropAction::Copy : DropAction::Move;
            if (!(allowed & DropEffectFromAction(action))) return {};
            std::vector<DockEntry> pins;
            for (const auto& entry : sourceList.entries)
                pins.push_back({DockEntryType::DesktopItem, entry.desktopKey, keep});
            services.capacity = [targetDock](size_t count) { return targetDock->HasCapacity(count); };
            if (!PinDockEntries(pins, insertIndex, services, selectionRevision, monitor)) return {};
            return {action};
        }
        if (!(allowed & DROPEFFECT_LINK)) return {};
        if (!targetDock->HasCapacity(sourceItems.size()))
        {
            MessageBeep(MB_ICONWARNING);
            return {};
        }
        sourceList.dropSelectionRevision = selectionRevision;
        const auto preview = targetDock->FilePinPreview(sourceList, insertIndex, dragSession_.CurrentPoint());
        return DropReceipt::Submitted(ExecuteDropPipeline(sourceList, preview), DropAction::Link);
    }

    const bool keepSource = (mods & MK_CONTROL) != 0;
    std::vector<DockEntry> additions;
    for (Item* source : sourceItems)
    {
        if (pinFrequent)
        {
            const size_t index = static_cast<const DockFrequentItem*>(source)->GetItemIndex();
            if (index >= items_.size() || items_[index].layoutKey.empty()) return {};
            const auto key = ToUpperInvariant(items_[index].layoutKey);
            if (std::none_of(dockEntries_.begin(), dockEntries_.end(), [&](const auto& entry) {
                return entry.type == DockEntryType::DesktopItem && PathsEqualInsensitive(entry.reference, key);
            }))
                additions.push_back({DockEntryType::DesktopItem, key, keepSource});
            continue;
        }
        if (auto* icon = dynamic_cast<DesktopIcon*>(source))
        {
            DesktopItem* item = icon->GetDesktopItem();
            if (!item || item->layoutKey.empty()) continue;
            additions.push_back({ DockEntryType::DesktopItem,
                ToUpperInvariant(item->layoutKey), keepSource });
            continue;
        }

        auto* widget = dynamic_cast<Widget*>(source);
        DesktopWidget* data = widget ? widget->GetWidgetData() : nullptr;
        if (data && IsWidgetDockEntryType(DockEntryTypeForWidget(data->type)))
            additions.push_back({ DockEntryTypeForWidget(data->type), data->id, false });
        else if (auto* collectionEntry = dynamic_cast<CollectionGroupEntryItem*>(source))
        {
            const size_t child = FindWidgetIndexById(collectionEntry->GetCollectionId());
            if (child >= widgets_.size() || widgets_[child].type != DesktopWidgetType::Collection) return {};
            additions.push_back({ DockEntryType::Collection, widgets_[child].id, false });
        }
        else if (auto* groupEntry =
                     dynamic_cast<FileGroupEntryItem*>(source))
        {
            const size_t widgetIndex =
                FindWidgetIndexById(
                    groupEntry->GetChildWidgetId());
            if (widgetIndex < widgets_.size() &&
                (widgets_[widgetIndex].type == DesktopWidgetType::FolderMapping ||
                 widgets_[widgetIndex].type == DesktopWidgetType::FileCategories))
            {
                additions.push_back({
                    DockEntryTypeForWidget(widgets_[widgetIndex].type),
                    widgets_[widgetIndex].id,
                    false });
            }
            else return {};
        }
        else return {};
    }
    const auto action = keepSource && std::all_of(additions.begin(), additions.end(),
        [](const auto& entry) { return entry.keepOnDesktop; }) ? DropAction::Copy : DropAction::Move;
    if (additions.empty() || !(allowed & DropEffectFromAction(action))) return {};

    services.capacity = [targetDock](size_t count) { return targetDock->HasCapacity(count); };
    if (!PinDockEntries(additions, insertIndex, services, selectionRevision, monitor)) return {};
    return {action};
}

bool DesktopApp::PinDockEntries(const std::vector<DockEntry>& additions, size_t insertIndex,
    const snowdesktop::dock_drop_model::Services& services,
    std::optional<std::uint64_t> selectionRevision, HMONITOR monitor)
{
    const bool alreadyInDock = std::ranges::all_of(additions, [&](const auto& addition) {
        if (addition.type != DockEntryType::DesktopItem) return false;
        const auto key = services.normalize(addition.reference);
        return std::ranges::any_of(dockEntries_, [&](const auto& pin) {
            return pin.type == DockEntryType::DesktopItem && pin.keepOnDesktop == addition.keepOnDesktop &&
                services.normalize(pin.reference) == key;
        });
    });
    if (!snowdesktop::dock_drop_model::Pin({dockEntries_, widgets_}, additions, insertIndex, services))
    {
        MessageBeep(MB_ICONWARNING);
        return false;
    }
    SelectDockDropResults(additions, selectionRevision);
    RefreshCollectedKeysCache();
    InvalidateDockContainers();
    InvalidateDragStaticScene();
    if (alreadyInDock && monitor) ShowDockActionResult(monitor, _LW("app.overlay.items_already_in_dock"));
    return true;
}

bool DesktopApp::PinMovedDesktopFiles(const std::vector<std::wstring>& paths, size_t insertIndex,
    std::optional<DockEntrySection> section, std::optional<std::uint64_t> selectionRevision,
    HMONITOR monitor)
{
    auto services = DockDropServices();
    services.dropSection = section;
    std::vector<DockEntry> additions;
    for (const auto& path : paths)
    {
        if (path.empty() || snowdesktop::shell_item_visibility::IsAlwaysHidden(path)) continue;
        additions.push_back({DockEntryType::DesktopItem, ToUpperInvariant(path), false});
    }
    return !additions.empty() && PinDockEntries(additions, insertIndex, services, selectionRevision, monitor);
}

bool DesktopApp::AddMaterializedItemsToDock(
    const std::vector<std::wstring>& createdPaths,
    size_t insertIndex, bool keepOnDesktop, std::optional<DockEntrySection> section,
    std::optional<std::uint64_t> selectionRevision, HMONITOR duplicateHintMonitor)
{
    using snowdesktop::dock_drop_model::MaterializedPinResult;
    auto services = DockDropServices();
    services.dropSection = section;
    const auto result = snowdesktop::dock_drop_model::AddMaterialized({dockEntries_, widgets_}, createdPaths,
        insertIndex, keepOnDesktop, services);
    if (result == MaterializedPinResult::Rejected) return false;
    if (selectionRevision)
    {
        std::vector<DockEntry> destinations;
        for (const auto& path : createdPaths)
            destinations.push_back({DockEntryType::DesktopItem, path});
        SelectDockDropResults(destinations, selectionRevision);
    }
    RefreshCollectedKeysCache();
    InvalidateDockContainers();
    InvalidateDragStaticScene();
    if (result == MaterializedPinResult::AlreadyMapped && duplicateHintMonitor)
        ShowDockActionResult(duplicateHintMonitor, _LW("app.overlay.items_already_in_dock"));
    return true;
}

void DesktopApp::SelectDockDropResults(const std::vector<DockEntry>& destinations,
    std::optional<std::uint64_t> selectionRevision)
{
    if (destinations.empty() || !BeginDropResultSelection(selectionRevision)) return;
    for (auto& entry : dockEntries_)
        if (std::ranges::any_of(destinations, [&](const DockEntry& destination) {
                return entry.type == destination.type && PathsEqualInsensitive(entry.reference, destination.reference);
            }))
            entry.selected = true;
}

bool DesktopApp::CanPinExistingDesktopPaths(const std::vector<std::wstring>& paths) const
{
    return snowdesktop::dock_drop_rules::CanReferenceDesktopPaths(paths,
        snowdesktop::desktop_content_directory::DesktopRoots());
}

bool DesktopApp::AreDesktopContentPaths(const std::vector<std::wstring>& paths) const
{
    namespace content = snowdesktop::desktop_content_directory;
    const auto roots = content::DesktopRoots(ActiveDesktopContentDirectory());
    return !paths.empty() && std::ranges::all_of(paths, [&](const auto& path) {
        return content::IsDesktopFile(roots, path);
    });
}

bool DesktopApp::IsDockContentWidget(const DesktopWidget& widget) const
{
    return std::ranges::any_of(dockEntries_, [&](const auto& entry) {
        if (!IsLogicalDockEntryType(entry.type)) return false;
        if (entry.reference == widget.id) return true;
        if (!IsGroupDockEntryType(entry.type)) return false;
        const auto index = FindWidgetIndexById(entry.reference);
        return index < widgets_.size() && std::ranges::find(widgets_[index].childWidgetIds, widget.id) !=
            widgets_[index].childWidgetIds.end();
    });
}

bool DesktopApp::UsesWidgetContentStorage(const DesktopWidget& widget) const
{
    // Folder mappings own their source directory. A File Group delegates
    // writes to its resolved active source, including a mapped folder.
    return generalSettings_.UsesContentStorage() && SupportsStorageRenderer(widget.type) &&
        widget.type != DesktopWidgetType::FolderMapping &&
        (generalSettings_.nativeStorageWidgetsEnabled || IsDockContentWidget(widget));
}

bool DesktopApp::IsStoredDragSource(const DragSourceList& sources) const
{
    if (NativeStorageActive() && sources.HasDesktopWidgetIcons()) return true;
    // Inline previews and popups can retire their runtime container during
    // a handoff. Keep the source identity captured at drag start.
    if (sources.hasFolderEntries && sources.hasOriginWidget && sources.originWidgetId == kDockFolderPopupWidgetId)
        return true;
    const auto widget = FindWidgetIndexById(sources.originWidgetId);
    return dynamic_cast<DockContainer*>(sources.origin) ||
        (sources.origin && (sources.origin == dockFolderPopupContainer_.get() ||
            sources.origin == dockFolderPopupDragSourceContainer_.get())) ||
        (widget < widgets_.size() && (IsDockContentWidget(widgets_[widget]) ||
            (NativeStorageActive() && SupportsStorageRenderer(widgets_[widget].type))));
}

bool DesktopApp::IsDockFileDrag(const DragSourceList& sources) const
{
    if (sources.entries.empty() || sources.hasWidgets || sources.hasCollectionGroupEntries ||
        sources.hasFileGroupEntries || sources.HasDesktopWidgetIcons()) return false;
    return IsStoredDragSource(sources) && std::ranges::all_of(sources.entries, [](const auto& source) {
        return !source.protectedDesktopIcon && !source.filePath.empty() &&
            std::filesystem::path(source.filePath).is_absolute();
    });
}

bool DesktopApp::IsNativeDockDropAt(POINT point, const DragSourceList& sources) const
{
    if (!generalSettings_.UsesContentStorage() || customDesktopVisible_ || desktopPassthroughActive_ ||
        explorerDesktopRecreatePending_ || !hwnd_ || !IsStoredDragSource(sources)) return false;
    if (GetDockContainerAtPoint(point) || IsPointOccludedByOpenPopup(point) || !ClientToScreen(hwnd_, &point)) return false;
    if (NativeStorageActive() && nativeWidgets_ && nativeWidgets_->WindowAt(point)) return false;
    const HWND hit = snowdesktop::private_pointer::Active()
        ? snowdesktop::private_pointer::WindowAtPoint(point) : ResolveWindowBelowDragPreviewAt(point);
    return IsBaseDesktopHoverSurfaceWindow(snowdesktop::ResolveNativeTooltipHoverWindow(hit));
}

std::wstring DesktopApp::NativeDockDropHint(POINT point, DWORD modifiers) const
{
    if (auto removal = GetDockDragOutRemovalHint(point); !removal.empty()) return removal;
    const auto& sources = dragSession_.SourceList();
    if (NativeStorageActive() && GetWidgetPairDragSource().widgetIndex < widgets_.size())
        return IsRectEmpty(&nativeWidgetDropPreview_) ? std::wstring{} : _LW("core.drag.move_widget");
    const bool returnIcons = CanReturnDesktopIcons(sources);
    if (returnIcons ? (modifiers & (MK_CONTROL | MK_ALT)) != 0 : !IsDockFileDrag(sources)) return {};
    if (ChooseDropEffect(modifiers, DROPEFFECT_MOVE | DROPEFFECT_COPY | DROPEFFECT_LINK) == DROPEFFECT_MOVE &&
        IsAutoCollectFileCategorySource(sources)) return {};
    return _LW("settings.desktopContentStorage.dropOnDesktop");
}

void DesktopApp::PlaceNativeDropIcons(std::vector<std::wstring> paths, POINT screenPoint)
{
    if (paths.empty() || exitRequested_) return;
    const HWND receiver = controlHwnd_ ? controlHwnd_ : hwnd_;
    shellModelWork_.Submit(L"native-desktop-drop:" + std::to_wstring(++nativeDesktopDropSerial_),
        [paths = std::move(paths), screenPoint, stop = nativeDesktopLayoutLifetime_.get_token()] {
            return snowdesktop::windows_desktop_layout::PlaceDroppedIcons(paths, screenPoint, stop);
        }, [](HRESULT) {}, receiver, kBackgroundShellReadyMessage);
}

void DesktopApp::CompleteDockFileMove(const DragSourceList& sources, const std::vector<std::wstring>& paths)
{
    std::vector<std::wstring> keys;
    for (const auto& source : sources.entries)
    {
        if (std::ranges::none_of(paths, [&](const auto& path) { return PathsEqualInsensitive(path, source.filePath); })) continue;
        if (!source.desktopKey.empty()) keys.push_back(source.desktopKey);
        if (source.fromDock && !source.dockReference.empty())
            std::erase_if(dockEntries_, [&](const auto& entry) {
                return entry.type == DockEntryType::DesktopItem && PathsEqualInsensitive(entry.reference, source.dockReference);
            });
    }
    if (!keys.empty()) RemoveDesktopKeysFromWidgets(keys);
    RefreshCollectedKeysCache();
    RequestLayoutSave();
    RequestShellRefresh();
}

bool DesktopApp::CommitNativeDockFileDrop(const DragSourceList& sources, DropAction action, POINT screenPoint)
{
    const auto desktop = snowdesktop::desktop_source::Directory();
    if (desktop.empty()) return false;
    auto paths = sources.FilePaths();
    if (action == DropAction::Move)
    {
        // The same desktop item survives this drop. Release its ownership first.
        // Only the Explorer drop point needs to wait for the physical result.
        if (AreDesktopContentPaths(paths) && std::ranges::all_of(sources.entries,
            [](const auto& entry) { return !entry.desktopKey.empty(); }))
        {
            CompleteDockFileMove(sources, paths);
            if (CanPinExistingDesktopPaths(paths)) PlaceNativeDropIcons(std::move(paths), screenPoint);
            else nativeDesktopDrops_.push_back({std::move(paths), screenPoint});
            nextDesktopContentCheck_ = 0;
            LayoutItems();
            ContinueDockContentMigration();
            return true;
        }
        std::erase_if(paths, [this](const auto& path) { return CanPinExistingDesktopPaths({path}); });
    }
    if (IsSelfContainedFolderDrop(paths, desktop)) return false;
    auto result = std::make_shared<snowdesktop::ShellFileOperationResult>();
    return MaterializeFilesToDesktop(sources, action, true, nullptr,
        [this, sources, action, screenPoint, result](bool) {
            if (result->outputs.empty()) return;
            std::vector<std::wstring> destinations;
            destinations.reserve(result->outputs.size());
            for (const auto& output : result->outputs)
                if (!output.destination.empty()) destinations.push_back(output.destination);
            PlaceNativeDropIcons(std::move(destinations), screenPoint);
            if (action == DropAction::Move)
            {
                std::vector<std::wstring> moved;
                moved.reserve(result->outputs.size());
                for (const auto& output : result->outputs)
                    moved.push_back(output.source);
                CompleteDockFileMove(sources, moved);
                FollowDesktopFileMoves(*result);
            }
            else RequestShellRefresh();
        }, false, result);
}

bool DesktopApp::FindDockReturnCell(
    std::unordered_set<std::wstring>& usedSlots,
    const std::wstring& preferredPageId, int startSlot, GridSpan span,
    GridCell& result)
{
    span.columns = std::max(1, span.columns);
    span.rows = std::max(1, span.rows);
    if (TryFindFreeCell(span, usedSlots, result, preferredPageId, startSlot))
        return true;

    // Try saved pages that are currently off-screen before allocating a new one.
    for (const std::wstring& pageId : savedPageIds_)
    {
        auto columnsIt = savedPageColumns_.find(pageId);
        auto rowsIt = savedPageRows_.find(pageId);
        if (columnsIt == savedPageColumns_.end() || rowsIt == savedPageRows_.end()) continue;
        const int columns = std::max(1, columnsIt->second);
        const int rows = std::max(1, rowsIt->second);
        for (int slot = 0; slot < columns * rows; ++slot)
        {
            GridCell candidate{ pageId, slot / rows, slot % rows };
            if (candidate.column + span.columns <= columns &&
                candidate.row + span.rows <= rows &&
                !AreGridSlotsMarked(usedSlots, candidate, span))
            {
                result = candidate;
                return true;
            }
        }
    }

    if (gridPages_.empty()) return false;
    const std::vector<size_t> order = BuildMonitorRenderOrder();
    const GridPage& reference = gridPages_[order.empty() ? 0 : order.back()];
    const std::wstring pageId = GeneratePageId();
    RememberSavedPageId(pageId);
    savedPageColumns_[pageId] = std::max(span.columns, reference.columns);
    savedPageRows_[pageId] = std::max(span.rows, reference.rows);
    result = { pageId, 0, 0 };
    return true;
}

DropReceipt DesktopApp::DropItemsIntoDockCollection(const ItemDrop& drop, DockEntryItem* targetItem)
{
    if (!targetItem || !IsLogicalDockEntryType(targetItem->GetEntryType())) return {};
    const size_t index = FindWidgetIndexById(targetItem->GetReference());
    if (index >= widgets_.size()) return {};
    auto& model = widgets_[index];
    const auto& sources = drop.sources;
    const auto& sourceItems = drop.items;
    const auto point = drop.point;
    const auto mods = drop.modifiers;
    const auto allowed = drop.allowedEffects;
    auto commit = [&](WidgetContainer& target) {
        auto preview = BuildDropPreviewList(sources, &target, nullptr, HitRegion::SortAfter, mods, point);
        // A Dock group entry represents the entire group, independent of the desktop tab geometry.
        preview.groupInsertIndex = model.childWidgetIds.size();
        return target.OnItemsDropped({sourceItems, sources, preview, nullptr, HitRegion::SortAfter, mods, point, allowed});
    };
    if (IsGroupWidgetType(model.type))
    {
        if (!sources.HasDesktopWidgetIcons() && (sources.UsesFileGroupSourceInsertion() ||
            sources.SlotPayloadKind() == snowdesktop::slot_contract::DragPayloadKind::CollectionWidget ||
            sources.hasCollectionGroupEntries))
            return DropReceipt::Submitted((allowed & DROPEFFECT_MOVE) &&
                MoveWidgetSourcesToGroup(sourceItems, index, model.childWidgetIds.size(),
                    sources.dropSelectionRevision), DropAction::Move);
        for (const auto& container : containers_)
            if (auto* group = dynamic_cast<WidgetContainer*>(container.get()); group && group->GetWidgetData() == &model)
                return commit(*group);
        return {};
    }
    if (model.type == DesktopWidgetType::FileCategories)
    {
        FileCategories view(&model, this);
        return commit(view);
    }
    if (model.type != DesktopWidgetType::Collection) return {};
    Collection view(&model, this);
    return commit(view);
}

snowdesktop::dock_desktop_return::Services DesktopApp::DockDesktopReturnServices() const
{
    snowdesktop::dock_desktop_return::Services services;
    services.normalize = ToUpperInvariant;
    services.grouped = [this](const auto& widget) { return IsGroupedWidget(widget); };
    services.owned = [this](const auto& item) { return IsItemInAnyWidget(item); };
    services.itemIndex = [this](const auto& key) { return FindItemIndexByKey(key); };
    services.autoArrange = desktopAutoArrangeMode_.has_value();
    services.pending = &pendingLandingCaches_;
    return services;
}

std::vector<snowdesktop::dock_desktop_return::Landing> DesktopApp::PlanDockDesktopReturn(
    const std::vector<Item*>& sourceItems, GridCell target) const
{
    std::vector<size_t> indices;
    for (Item* source : sourceItems)
        if (auto* item = dynamic_cast<DockEntryItem*>(source)) indices.push_back(item->GetEntryIndex());
    return snowdesktop::dock_desktop_return::Plan({dockEntries_, widgets_, items_, gridPages_},
        std::move(indices), std::move(target), DockDesktopReturnServices());
}

bool DesktopApp::MoveDockItemsToDesktop(
    const std::vector<Item*>& sourceItems, GridCell targetCell,
    std::optional<std::uint64_t> selectionRevision, const DesktopInsertionTarget* insertion)
{
    const auto landings = PlanDockDesktopReturn(sourceItems, std::move(targetCell));
    const bool prune = desktopAutoArrangeMode_ && std::ranges::any_of(landings, [this](const auto& landing) {
        if (!landing.accepted || landing.type != DockEntryType::DesktopItem) return false;
        const auto index = FindItemIndexByKey(landing.reference);
        if (index >= items_.size()) return false;
        const auto& page = items_[index].gridCell.pageId;
        return !page.empty() && page != kDockPageId && page != landing.cell.pageId;
    });
    // Delete-key/menu returns may animate. A drag already supplies its own
    // visual handoff and must release the source slot immediately.
    for (const auto& landing : landings)
        if (landing.accepted)
            for (const auto& container : containers_)
                if (auto* dock = dynamic_cast<DockContainer*>(container.get()))
                    dock->PrepareEntryRemoval(landing.entryIndex);
    if (!snowdesktop::dock_desktop_return::Apply(dockEntries_, widgets_, items_, landings, DockDesktopReturnServices())) return false;
    if (insertion)
    {
        RefreshCollectedKeysCache();
        std::vector<std::wstring> keys;
        for (const auto& landing : landings)
            if (landing.accepted && landing.type == DockEntryType::DesktopItem) keys.push_back(landing.reference);
        ApplyDesktopIconArrival(*insertion, keys);
    }
    if (BeginDropResultSelection(selectionRevision))
    {
        for (const auto& landing : landings)
        {
            if (!landing.accepted) continue;
            if (landing.type == DockEntryType::DesktopItem)
            {
                const auto index = FindItemIndexByKey(landing.reference);
                if (index < items_.size()) items_[index].selected = true;
            }
            else
            {
                const auto index = FindWidgetIndexById(landing.reference);
                if (index < widgets_.size()) widgets_[index].selected = true;
            }
        }
    }
    NormalizeDockRecycleBinPosition();
    LayoutItems();
    if (prune) QueueDragPageCleanup(true);
    return true;
}

void DesktopApp::RestoreDockEntriesToDesktop()
{
    const auto isSearch = [](const DockEntry& entry) { return entry.type == DockEntryType::QuickSearch; };
    if (std::all_of(dockEntries_.begin(), dockEntries_.end(), isSearch)) return;
    const GridPage* first = GetFirstPageGridPage();
    const std::wstring preferredPage = first ? first->id : L"";
    std::unordered_set<std::wstring> usedSlots;
    for (const auto& widget : widgets_)
        if (!IsGroupedWidget(widget) &&
            widget.gridCell.pageId != kDockPageId)
            snowdesktop::grid_occupancy::MarkWidget(usedSlots, widget);
    for (const auto& item : items_)
        if (!item.name.empty() && item.gridCell.pageId != kDockPageId && !IsItemInAnyWidget(item))
            MarkGridArea(usedSlots, item.gridCell, item.gridSpan);

    int startSlot = 0;
    for (const DockEntry& entry : dockEntries_)
    {
        if (entry.keepOnDesktop || IsDockLayoutEntry(entry.type)) continue;
        GridSpan span{ 1, 1 };
        if (IsWidgetDockEntryType(entry.type))
        {
            size_t widgetIndex = FindWidgetIndexById(entry.reference);
            if (widgetIndex < widgets_.size()) span = widgets_[widgetIndex].gridSpan;
        }
        GridCell cell;
        if (!FindDockReturnCell(usedSlots, preferredPage, startSlot, span, cell)) continue;
        MarkGridArea(usedSlots, cell, span);
        ++startSlot;
        if (entry.type == DockEntryType::DesktopItem)
        {
            size_t itemIndex = FindItemIndexByKey(entry.reference);
            if (itemIndex < items_.size()) items_[itemIndex].gridCell = cell;
        }
        else
        {
            size_t widgetIndex = FindWidgetIndexById(entry.reference);
            if (widgetIndex < widgets_.size()) widgets_[widgetIndex].gridCell = cell;
        }
    }
    std::erase_if(dockEntries_, [&](const DockEntry& entry) { return !isSearch(entry); });
    RefreshCollectedKeysCache();
}
