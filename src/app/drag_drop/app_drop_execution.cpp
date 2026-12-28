#include "desktop/desktop_content_directory.h"
#include "app/app.h"
#include "app/layout/interactive_layout_save.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "settings/settings_snapshot.h"
#include "common/utils.h"
#include "desktop/desktop_source.h"
#include "settings/settings_controller.h"
#include "drag_drop/pending_drop_completion.h"
#include "widgets/collection_group_rules.h"
#include "widgets/collection_renderer_binding.h"
#include "widgets/storage_folder_picker.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "widgets/folder_member_order.h"
#include "widgets/widget_group_drop.h"
#include "layout/folder_self_drop_rules.h"
#include "layout/item_location.h"
#include "layout/category_collection_rules.h"
#include "desktop/desktop_category_item_rules.h"
#include "drag_drop/empty_group_drop_rules.h"
#include "shell/shortcut_category_target.h"
#include "drag_drop/drop_staging.h"
#include "drag_drop/file_backed_drop_request.h"
#include "drag_drop/desktop_file_materialization.h"
#include "drag_drop/file_drop_execution.h"
#include "drag_drop/drop_pipeline.h"
#include "drag_drop/desktop_drop_dispatch.h"
#include "drag_drop/internal_desktop_drop.h"
#include "drag_drop/file_drop_positions.h"
#include <tuple>

// Internal and file-backed drop-plan execution.

bool DesktopApp::IsSelfContainedFolderDrop(
    const std::vector<std::wstring>& sourcePaths,
    const std::wstring& targetFolder) const
{
    return snowdesktop::desktop_file_materialization::IsSelfContainedFolderDrop(sourcePaths, targetFolder);
}

bool DesktopApp::ExecuteDropPipeline(const DragSourceList& sourceList,
    const DropPreviewList& requestedPreview,
    FileOperationCompletion completion,
    bool executeSynchronously,
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result,
    const std::function<bool(const DesktopWidget*)>& stagedTargetIsCurrent)
{
    if (requestedPreview.targetWidget && requestedPreview.targetWidget->type == DesktopWidgetType::LuaScript)
    {
        namespace renderer = snowdesktop::collection_renderer;
        const auto& target = *requestedPreview.targetWidget;
        const auto rendererId = target.id;
        const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), rendererId);
        if (exitRequested_ || requestedPreview.Empty() || sourceList.Empty() || !target.collectionRenderer ||
            !manifest || !manifest->autoCreateOnDrop) return false;
        const auto creation = *manifest->autoCreateOnDrop;
        const auto targetCount = creation.children.size() + 1;
        const auto packageId = target.packageId;
        const auto stack = snowdesktop::lua_stack::Owner(widgets_, rendererId);
        const std::wstring stackId = stack < widgets_.size() ? widgets_[stack].id : L"";
        const auto rendererIsCurrent = [this, rendererId, packageId, creation, stackId] {
            const size_t index = FindWidgetIndexById(rendererId);
            if (exitRequested_ || index >= widgets_.size()) return false;
            const auto& live = widgets_[index];
            const auto owner = snowdesktop::lua_stack::Owner(widgets_, rendererId);
            if (stackId.empty() ? owner < widgets_.size() : owner >= widgets_.size() || widgets_[owner].id != stackId)
                return false;
            DesktopWidget nativeLimits;
            nativeLimits.type = creation.type;
            ConfigureWidgetGridLimits(nativeLimits);
            if (owner < widgets_.size() && !snowdesktop::lua_stack::Supports(nativeLimits, widgets_[owner].gridSpan))
                return false;
            const auto* runtime = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), rendererId);
            return live.packageId == packageId && live.collectionRenderer && !live.barPlacement.OnBar() &&
                runtime && runtime->autoCreateOnDrop == creation;
        };

        DropPreviewList preview = requestedPreview;
        const auto retarget = [&](DesktopWidget& destination, Container* view, size_t insertIndex) {
            const bool mapping = destination.type == DesktopWidgetType::FolderMapping;
            preview.targetKind = mapping ? DropTargetKind::FolderMapping : DropTargetKind::KeyedWidget;
            preview.fileBacked = preview.fileBacked || mapping;
            preview.targetWidget = &destination;
            preview.targetContainer = view;
            preview.insertIndex = insertIndex;
            for (size_t i = 0; i < preview.landings.size(); ++i)
            {
                auto& landing = preview.landings[i];
                landing.kind = mapping ? DropLandingKind::Folder : DropLandingKind::WidgetIndex;
                landing.widget = &destination;
                landing.widgetId = destination.id;
                landing.cell = destination.gridCell;
                landing.insertIndex = insertIndex + i;
            }
        };
        const size_t owner = renderer::Owner(widgets_, rendererId);
        if (owner < widgets_.size())
        {
            // A delayed read can finish after another first drop has built the structure.
            const auto& root = widgets_[owner];
            if (!preview.fileBacked || root.type != creation.type) return false;
            const size_t dest = creation.children.empty() ? owner : creation.dropChild < root.childWidgetIds.size()
                ? FindWidgetIndexById(root.childWidgetIds[creation.dropChild]) : widgets_.size();
            if (dest >= widgets_.size() || widgets_[dest].type != creation.ItemDestination()) return false;
            auto& destination = widgets_[dest];
            if (destination.type == DesktopWidgetType::FolderMapping &&
                IsSelfContainedFolderDrop(sourceList.FilePaths(), destination.sourceFolderPath)) return false;
            retarget(destination, nullptr, destination.type == DesktopWidgetType::FolderMapping
                ? destination.folderEntries.size() : destination.itemKeys.size());
            return ExecuteDropPipeline(sourceList, preview, std::move(completion), executeSynchronously, std::move(result));
        }
        if (target.barPlacement.OnBar() || targetCount > widgets_.capacity() - widgets_.size()) return false;

        auto staged = std::make_shared<std::vector<DesktopWidget>>();
        staged->reserve(targetCount);
        staged->push_back(BuildNativeStorageWidget(creation.type));
        for (const auto type : creation.children)
            staged->push_back(BuildNativeStorageWidget(type));
        for (auto& model : *staged)
            if (model.type == DesktopWidgetType::FolderMapping &&
                !snowdesktop::storage_folder_picker::ConfigureMapping(model, hwnd_)) return false;
        if (!rendererIsCurrent() || renderer::Owner(widgets_, rendererId) < widgets_.size()) return false;

        const auto& live = widgets_[FindWidgetIndexById(rendererId)];
        const auto& placement = ResolveLuaWidgetFrameOwner(live);
        const auto idBase = rendererId + L"-storage";
        auto rootId = idBase;
        const auto childId = [](const std::wstring& id, size_t index) {
            return id + L"-member-" + std::to_wstring(index);
        };
        for (size_t suffix = 2;; ++suffix)
        {
            auto& root = staged->front();
            root.id = rootId;
            root.childWidgetIds.clear();
            for (size_t i = 1; i < staged->size(); ++i)
            {
                (*staged)[i].id = childId(rootId, i);
                root.childWidgetIds.push_back((*staged)[i].id);
            }
            if (std::ranges::none_of(*staged, [&](const auto& model) {
                    return FindWidgetIndexById(model.id) < widgets_.size();
                })) break;
            rootId = idBase + L"-" + std::to_wstring(suffix);
        }
        for (auto& model : *staged)
        {
            model.gridCell = placement.gridCell;
            model.gridSpan = placement.gridSpan;
            model.showFileCategories = model.type == DesktopWidgetType::FileGroup;
            ConfigureWidgetGridLimits(model);
        }
        auto& destination = (*staged)[creation.children.empty() ? 0 : creation.dropChild + 1];
        if (!creation.children.empty()) staged->front().activeCategoryId = destination.id;
        if (destination.type == DesktopWidgetType::FolderMapping &&
            IsSelfContainedFolderDrop(sourceList.FilePaths(), destination.sourceFolderPath)) return false;

        const auto destinationId = destination.id;
        const auto publish = [this, staged, rendererId, rendererIsCurrent, rootId] {
            if (!rendererIsCurrent()) return false;
            const size_t existing = renderer::Owner(widgets_, rendererId);
            if (existing < widgets_.size()) return widgets_[existing].id == rootId;
            auto& current = widgets_[FindWidgetIndexById(rendererId)];
            auto& root = staged->front();
            if (!renderer::CanAcceptBinding(root, current) || staged->size() > widgets_.capacity() - widgets_.size() ||
                std::ranges::any_of(*staged, [&](const auto& model) { return FindWidgetIndexById(model.id) < widgets_.size(); })) return false;
            std::vector<std::wstring> folders;
            root.keepWhenDesktopHidden = current.keepWhenDesktopHidden;
            renderer::Bind(root, current);
            for (auto& model : *staged)
            {
                if (model.type == DesktopWidgetType::FolderMapping) folders.push_back(model.sourceFolderPath);
                widgets_.push_back(std::move(model));
            }
            EnsureNavTabOrder();
            LayoutItems();
            if (!folders.empty()) RequestFolderRefresh(folders);
            RequestLayoutSave();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        };
        const auto stagedIsCurrent = [this, rendererIsCurrent, rendererId, planned = &destination](const DesktopWidget* model) {
            return model == planned && rendererIsCurrent() && renderer::Owner(widgets_, rendererId) == widgets_.size();
        };

        retarget(destination, nullptr, 0);
        if (preview.fileBacked)
        {
            if (!result) result = std::make_shared<snowdesktop::ShellFileOperationResult>();
            auto finished = [publish, outputs = result, completion = std::move(completion)](bool succeeded) {
                const bool attached = !outputs->outputs.empty() && publish();
                if (completion) completion(succeeded && attached);
            };
            return ExecuteDropPipeline(sourceList, preview, std::move(finished), executeSynchronously,
                std::move(result), stagedIsCurrent);
        }

        auto view = CreateWidget(&destination, this);
        preview.targetContainer = dynamic_cast<WidgetContainer*>(view.get());
        auto sources = sourceList;
        sources.dropSelectionRevision.reset();
        const bool submitted = ExecuteDropPipeline(sources, preview, {}, false, {}, stagedIsCurrent);
        const bool attached = submitted && !destination.itemKeys.empty() && publish();
        if (attached && sourceList.dropSelectionRevision)
            SelectInternalDropResults(sourceList, preview, destinationId);
        if (completion) completion(attached);
        return attached;
    }

    snowdesktop::drop_pipeline::Services services;
    services.stagedTargetIsCurrent = stagedTargetIsCurrent;
    services.runtimeLive = [this](Container* candidate) {
        if (!candidate || candidate == dockFolderPopupContainer_.get()) return true;
        for (const auto& container : containers_)
        {
            if (container.get() == candidate) return true;
            if (auto* group = dynamic_cast<FileGroup*>(container.get()))
            {
                // A direct drop on an inactive source tab is valid. Compare
                // against current hosted owners without dereferencing a
                // possibly retired candidate pointer.
                if (const auto* data = group->GetWidgetData())
                    for (const auto& id : data->childWidgetIds)
                        if (group->GetSourceContainerById(id) == candidate) return true;
            }
        }
        return false;
    };
    services.containsPrograms = [this](const DragSourceList& sources) {
        return snowdesktop::drop_pipeline::ContainsPrograms(sources,
            GetProgramCategoryExtensions(categorySettings_), [this](const auto& key) -> DesktopItem* {
                const auto index = FindItemIndexByKey(key);
                return index < items_.size() ? &items_[index] : nullptr;
            }, ToUpperInvariant);
    };
    services.confirmConversion = [this](bool programs) {
        const TASKDIALOG_BUTTON buttons[] = {
            {IDYES, _LW("widget.group.convert_continue")}, {IDCANCEL, _LW("app.settings.cancel")}};
        TASKDIALOGCONFIG dialog{};
        dialog.cbSize = sizeof(dialog);
        dialog.hwndParent = controlHwnd_ ? controlHwnd_ : hwnd_;
        dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
        dialog.pszWindowTitle = L"SnowDesktop";
        dialog.pszMainInstruction = _LW("widget.group.convert_title");
        dialog.pszContent = programs ? _LW("widget.group.convert_programs_message") :
            _LW("widget.group.convert_files_message");
        dialog.pButtons = buttons;
        dialog.cButtons = static_cast<UINT>(std::size(buttons));
        dialog.nDefaultButton = IDCANCEL;
        int selected = IDCANCEL;
        return SUCCEEDED(snowdesktop::operation_feedback::ShowTaskDialog(&dialog, &selected, nullptr, nullptr)) && selected == IDYES;
    };
    services.confirmPrograms = [this] {
        const TASKDIALOG_BUTTON buttons[] = {
            {IDYES, _LW("app.settings.widgets_enable")}, {IDCANCEL, _LW("app.settings.cancel")}};
        TASKDIALOGCONFIG dialog{};
        dialog.cbSize = sizeof(dialog);
        dialog.hwndParent = controlHwnd_ ? controlHwnd_ : hwnd_;
        dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
        dialog.pszWindowTitle = L"SnowDesktop";
        dialog.pszMainInstruction = _LW("app.settings.collect_programs_confirm_title");
        dialog.pszContent = _LW("app.settings.collect_programs_confirm_message");
        dialog.pButtons = buttons;
        dialog.cButtons = static_cast<UINT>(std::size(buttons));
        dialog.nDefaultButton = IDCANCEL;
        int selected = IDCANCEL;
        return SUCCEEDED(snowdesktop::operation_feedback::ShowTaskDialog(&dialog, &selected, nullptr, nullptr)) && selected == IDYES;
    };
    services.exiting = [this] { return exitRequested_; };
    services.createConvertedView = [this](DesktopWidget* widget) {
        std::shared_ptr<Widget> view(CreateWidget(widget, this));
        return snowdesktop::drop_pipeline::ConvertedView{view, dynamic_cast<WidgetContainer*>(view.get())};
    };
    services.saveLayout = [this] { RequestLayoutSave(); };
    services.convertedLayout = [this] { LayoutItems(); RequestLayoutSave(); InvalidateRect(hwnd_, nullptr, FALSE); };
    services.programsEnabled = [this] { return categorySettings_.collectProgramsEnabled; };
    services.enablePrograms = [this] {
        CategorySettings enabled = categorySettings_;
        enabled.collectProgramsEnabled = true;
        if (!SaveCategorySettings(GetCategorySettingsPath().c_str(), enabled)) return false;
        categorySettings_ = enabled;
        // Merge the saved flag into any active category draft.
        if (settingsController_ && !settingsController_->SynchronizeCategory(enabled))
        {
            if (const auto snapshot = settingsController_->Snapshot(); snapshot && !snapshot->values.category.collectProgramsEnabled)
            {
                auto draft = snapshot->values.category;
                draft.collectProgramsEnabled = true;
                settingsController_->UpdateCategory(std::move(draft), snowdesktop::SettingsUpdateMode::Draft);
            }
        }
        for (auto& container : containers_)
        {
            if (auto* categories = dynamic_cast<FileCategories*>(container.get())) categories->InvalidateCategoryCache();
            else if (auto* group = dynamic_cast<FileGroup*>(container.get())) group->InvalidateHostedView();
        }
        return true;
    };
    services.autoCollectSource = [this](const auto& sources) { return IsAutoCollectFileCategorySource(sources); };
    services.normalize = ToUpperInvariant;
    services.refreshCollectedKeys = [this] { RefreshCollectedKeysCache(); };
    services.dockChanged = [this] {
        RequestLayoutSave(); LayoutItems(); InvalidateRect(hwnd_, nullptr, FALSE);
    };
    services.files = [this](const auto& sources, const auto& preview, auto done, bool sync, auto outputs) {
        return ExecuteFileBackedDropPlan(sources, preview, std::move(done), sync, std::move(outputs));
    };
    services.internal = [this](const DragSourceList& sources, const DropPreviewList& preview) {
        const auto widgetId = sources.dropSelectionRevision && preview.targetWidget
            ? preview.targetWidget->id : std::wstring{};
        // Only a verified same-file move from a mapping can arrive here as
        // an internal folder entry. Preserve the original file payload for
        // every other destination, Copy, Link and overwrite operation.
        const auto commit = [&](const DragSourceList& local) {
            if (!ExecuteInternalDropPlan(local, preview)) return false;
            if (local.dropSelectionRevision) SelectInternalDropResults(local, preview, widgetId);
            return true;
        };
        if (preview.action == DropAction::Move && sources.MapsDesktopFiles() &&
            (preview.targetKind == DropTargetKind::Desktop || preview.targetKind == DropTargetKind::KeyedWidget))
        {
            auto local = sources;
            local.hasFolderEntries = false;
            local.hasDesktopIcons = true;
            for (auto& entry : local.entries)
            {
                const auto index = FindItemIndexByKey(entry.desktopKey);
                if (index >= items_.size() || !PathsEqualInsensitive(items_[index].parsingName, entry.filePath) ||
                    IsProtectedDesktopIcon(items_[index])) return false;
                entry.kind = DropSourceKind::DesktopIcon;
                entry.desktopIndex = index;
                entry.memberIndex = static_cast<size_t>(-1);
            }
            return commit(local);
        }
        if (preview.targetKind != DropTargetKind::Desktop || !sources.hasFolderEntries) return commit(sources);
        if (!IsAutoArrangeDesktopMove(sources, preview.action) || !CanPinExistingDesktopPaths(sources.FilePaths()))
            return false;
        auto local = sources;
        for (auto& entry : local.entries)
        {
            const auto index = FindItemIndexByKey(snowdesktop::desktop_drop_dispatch::MoveKey(entry));
            if (index >= items_.size()) return false;
            entry.desktopKey = items_[index].layoutKey;
        }
        return commit(local);
    };
    services.collectionTitle = _LW("widget.collection");
    services.filesTitle = _LW("widget.desktop_files");
    return snowdesktop::drop_pipeline::Execute(sourceList, requestedPreview, widgets_, dockEntries_, services,
        std::move(completion), executeSynchronously, std::move(result));
}

void DesktopApp::SelectInternalDropResults(const DragSourceList& sources,
    const DropPreviewList& preview, const std::wstring& widgetId)
{
    DesktopWidget* target = nullptr;
    if (widgetId == kDockFolderPopupWidgetId && dockFolderPopupOpen_)
        target = &dockFolderPopupWidget_;
    else if (!widgetId.empty())
    {
        const auto index = FindWidgetIndexById(widgetId);
        if (index < widgets_.size()) target = &widgets_[index];
    }
    std::vector<bool*> results;
    for (const auto& landing : preview.landings)
    {
        const auto source = std::ranges::find(sources.entries, landing.sourceIndex, &DragSourceEntry::sourceIndex);
        if (source == sources.entries.end()) continue;
        if (preview.targetKind == DropTargetKind::FolderMapping)
        {
            if (!target || source->filePath.empty()) continue;
            const auto entry = std::ranges::find_if(target->folderEntries, [&](const FolderEntry& entry) {
                return PathsEqualInsensitive(entry.fullPath, source->filePath);
            });
            if (entry != target->folderEntries.end()) results.push_back(&entry->selected);
        }
        else if (!source->desktopKey.empty())
        {
            const auto index = FindItemIndexByKey(source->desktopKey);
            if (index >= items_.size()) continue;
            if (preview.targetKind == DropTargetKind::Desktop ||
                (target && std::ranges::any_of(target->itemKeys, [&](const auto& key) {
                    return PathsEqualInsensitive(key, source->desktopKey);
                })))
                results.push_back(&items_[index].selected);
        }
        else if (!source->widgetId.empty() && (preview.targetKind == DropTargetKind::Desktop ||
            (target && std::ranges::find(target->childWidgetIds, source->widgetId) != target->childWidgetIds.end())))
        {
            const auto index = FindWidgetIndexById(source->widgetId);
            if (index < widgets_.size()) results.push_back(&widgets_[index].selected);
        }
    }
    if (results.empty() || !BeginDropResultSelection(sources.dropSelectionRevision)) return;
    for (bool* selected : results) *selected = true;
    SyncKeyboardNavFromSelection();
}

/**
 * @brief 执行内部拖拽放置计划（桌面间移动或组件间重排）。
 * @param sourceList 拖拽源列表。
 * @param preview 拖拽预览列表。
 * @return 执行成功返回 true。
 */
bool DesktopApp::ExecuteInternalDropPlan(const DragSourceList& sourceList,
    const DropPreviewList& preview)
{
    auto sourceMemberIndices = [&]() {
        std::vector<size_t> indices;
        for (const auto& entry : sourceList.entries)
            if (entry.memberIndex != static_cast<size_t>(-1))
                indices.push_back(entry.memberIndex);
        std::sort(indices.begin(), indices.end());
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        return indices;
    };

    if (preview.targetKind == DropTargetKind::Desktop)
    {
        if (preview.desktopInsertion && !preview.desktopInsertion->placements.empty())
            return CommitDesktopIconInsertion(*preview.desktopInsertion);

        if (sourceList.hasCollectionGroupEntries ||
            sourceList.hasFileGroupEntries)
        {
            const bool changed = snowdesktop::widget_group_drop::ReleasePlan(sourceList, preview,
                [this](const auto& id, GridCell cell, bool collection) {
                    return collection ? ReleaseCollectionFromGroup(id, cell) : ReleaseWidgetFromFileGroup(id, cell);
                });
            if (changed)
            {
                EnsureNavTabOrder();
                LayoutItems();
                RequestLayoutSave();
                InvalidateRect(hwnd_, nullptr, TRUE);
            }
            return changed;
        }
        snowdesktop::internal_desktop_drop::Services services;
        services.removeKeys = [this](const auto& keys) { RemoveDesktopKeysFromWidgets(keys); };
        services.findWidget = [this](const auto& id) { return FindWidgetIndexById(id); };
        services.findItem = [this](const auto& key) { return FindItemIndexByKey(key); };
        services.slot = [this](const auto& cell) { return SlotFromCell(gridPages_, cell); };
        services.prepareLayout = [this, &preview, &sourceList] {
            // Releasing existing items changes widget membership without a
            // Shell file event, so auto-collection must run at this boundary.
            ApplyAutoCollectFileCategoryWidgets();
            RefreshCollectedKeysCache();
            // Resolve the captured boundary before mapping can reclaim an
            // empty source page and renumber the destination.
            if (preview.desktopInsertion)
            {
                std::vector<const DragSourceEntry*> arrivals;
                for (const auto& landing : preview.landings)
                {
                    if (landing.showManualDesktopPlacement) continue;
                    const auto source = std::ranges::find(sourceList.entries, landing.sourceIndex, &DragSourceEntry::sourceIndex);
                    if (source != sourceList.entries.end()) arrivals.push_back(&*source);
                }
                // The free-placement commit already changed gridCell. Mixed
                // selections must retain the ordinary icons' pre-drag order.
                if (sourceList.origin == GetDesktopGrid())
                    std::ranges::stable_sort(arrivals, {}, [&](const auto* source) {
                        const auto& cell = source->originalCell;
                        const auto page = std::ranges::find(savedPageIds_, cell.pageId) - savedPageIds_.begin();
                        return preview.desktopInsertion->target.horizontal
                            ? std::tuple{page, cell.row, cell.column} : std::tuple{page, cell.column, cell.row};
                    });
                std::vector<std::wstring> keys;
                for (const auto* source : arrivals) keys.push_back(source->desktopKey);
                ApplyDesktopIconArrival(preview.desktopInsertion->target, keys);
            }
        };
        services.mapPages = [this] { ApplyPageMapping(); };
        services.committed = [this] {
            LayoutItems();
            RequestLayoutSave();
            InvalidateRect(hwnd_, nullptr, TRUE);
        };
        return snowdesktop::internal_desktop_drop::Execute(sourceList, preview, items_, widgets_,
            {savedPageIds_, savedPageColumns_, savedPageRows_}, services);
    }

    if (preview.targetKind == DropTargetKind::KeyedWidget && preview.targetWidget)
    {
        WidgetContainer* targetWidget =
            dynamic_cast<WidgetContainer*>(
                preview.targetContainer);
        if (targetWidget &&
            targetWidget->GetWidgetData() !=
                preview.targetWidget)
            targetWidget = nullptr;
        for (auto& container : containers_)
        {
            if (targetWidget) break;
            auto* widget = dynamic_cast<WidgetContainer*>(container.get());
            if (widget && widget->GetWidgetData() == preview.targetWidget)
            {
                targetWidget = widget;
                break;
            }
        }
        CollectionGroup* collectionGroupProxy = nullptr;
        if (!targetWidget)
        {
            collectionGroupProxy =
                dynamic_cast<CollectionGroup*>(
                    preview.targetContainer);
            DesktopWidget* groupData =
                collectionGroupProxy
                    ? collectionGroupProxy->GetWidgetData()
                    : nullptr;
            if (groupData &&
                std::find(
                    groupData->childWidgetIds.begin(),
                    groupData->childWidgetIds.end(),
                    preview.targetWidget->id) !=
                    groupData->childWidgetIds.end())
                targetWidget = collectionGroupProxy;
        }
        std::unique_ptr<Widget> closedWidgetView;
        if (!targetWidget && !preview.targetContainer &&
            (preview.targetWidget->type == DesktopWidgetType::Collection ||
                preview.targetWidget->type == DesktopWidgetType::FileCategories))
        {
            // A closed Dock collection can accept an existing desktop item through its model.
            closedWidgetView = CreateWidget(preview.targetWidget, this);
            targetWidget = dynamic_cast<WidgetContainer*>(closedWidgetView.get());
        }
        if (!targetWidget) return false;

        if ((sourceList.hasCollectionGroupEntries &&
             preview.targetWidget->type ==
                DesktopWidgetType::CollectionGroup) ||
            (sourceList.hasFileGroupEntries &&
             preview.targetWidget->type ==
                DesktopWidgetType::FileGroup))
        {
            if (!snowdesktop::widget_group_drop::ApplyPlan(widgets_, dockEntries_, sourceList, preview)) return false;
            for (auto& container : containers_)
            {
                if (auto* group =
                        dynamic_cast<CollectionGroup*>(
                            container.get()))
                    group->InvalidateFilterCache();
                else if (auto* fileGroup =
                             dynamic_cast<FileGroup*>(
                                 container.get()))
                    fileGroup->InvalidateHostedView();
            }
            NormalizeDockRecycleBinPosition();
            RefreshCollectedKeysCache();
            EnsureNavTabOrder();
            LayoutItems();
            RequestLayoutSave();
            InvalidateRect(hwnd_, nullptr, TRUE);
            return true;
        }

        const bool reorderInsideCollectionGroup =
            collectionGroupProxy &&
            targetWidget->GetWidgetData() !=
                preview.targetWidget &&
            collectionGroupProxy->GetActiveCollectionId() ==
                preview.targetWidget->id;
        // A group exposes its active collection through a proxy, while the
        // target can resolve to that child's own runtime container. Ownership
        // still identifies a reorder; treating it as an incoming transfer
        // loses the removal-before-insertion adjustment for middle drops.
        const bool reorderActiveCollection =
            sourceList.hasOriginWidget &&
            sourceList.originWidgetType == DesktopWidgetType::CollectionGroup &&
            preview.targetWidget->type == DesktopWidgetType::Collection &&
            !sourceList.entries.empty() &&
            std::all_of(sourceList.entries.begin(), sourceList.entries.end(),
                [&](const DragSourceEntry& entry) {
                    return entry.kind == DropSourceKind::DesktopIcon &&
                        entry.widgetId == preview.targetWidget->id && !entry.desktopKey.empty();
                });
        if ((sourceList.origin == targetWidget || reorderActiveCollection) &&
            preview.action == DropAction::Move &&
            (!collectionGroupProxy ||
                reorderInsideCollectionGroup))
        {
            if (collectionGroupProxy &&
                targetWidget->GetWidgetData() !=
                    preview.targetWidget)
            {
                std::unordered_set<std::wstring> movingKeys;
                for (const auto& key :
                    sourceList.DesktopKeys())
                    movingKeys.insert(
                        ToUpperInvariant(key));
                if (movingKeys.empty()) return false;

                auto& targetKeys =
                    preview.targetWidget->itemKeys;
                std::vector<std::wstring> moving;
                size_t removedBefore = 0;
                const bool moveBetweenCollections =
                    std::any_of(
                        sourceList.entries.begin(),
                        sourceList.entries.end(),
                        [&](const DragSourceEntry& entry) {
                            return entry.kind ==
                                    DropSourceKind::DesktopIcon &&
                                !entry.widgetId.empty() &&
                                entry.widgetId !=
                                    preview.targetWidget->id;
                        });

                if (moveBetweenCollections)
                {
                    for (const auto& entry :
                        sourceList.entries)
                    {
                        if (entry.kind !=
                                DropSourceKind::DesktopIcon ||
                            entry.widgetId.empty() ||
                            entry.desktopKey.empty())
                            continue;
                        const size_t sourceIndex =
                            FindWidgetIndexById(entry.widgetId);
                        if (sourceIndex >= widgets_.size() ||
                            widgets_[sourceIndex].type !=
                                DesktopWidgetType::Collection)
                            continue;
                        auto& sourceKeys =
                            widgets_[sourceIndex].itemKeys;
                        auto sourceIt = std::find_if(
                            sourceKeys.begin(), sourceKeys.end(),
                            [&](const std::wstring& key) {
                                return ToUpperInvariant(key) ==
                                    ToUpperInvariant(
                                        entry.desktopKey);
                            });
                        if (sourceIt == sourceKeys.end())
                            continue;
                        moving.push_back(*sourceIt);
                        sourceKeys.erase(sourceIt);
                    }
                }
                else
                {
                    for (size_t i = 0;
                        i < targetKeys.size(); ++i)
                    {
                        if (!movingKeys.contains(
                                ToUpperInvariant(
                                    targetKeys[i])))
                            continue;
                        if (i < preview.insertIndex)
                            ++removedBefore;
                        moving.push_back(targetKeys[i]);
                    }
                }
                if (moving.empty()) return false;

                std::erase_if(
                    targetKeys,
                    [&](const std::wstring& key) {
                        return movingKeys.contains(
                            ToUpperInvariant(key));
                    });
                size_t insertAt =
                    preview.insertIndex > removedBefore
                        ? preview.insertIndex - removedBefore
                        : 0;
                insertAt = std::min(
                    insertAt, targetKeys.size());
                targetKeys.insert(
                    targetKeys.begin() +
                        static_cast<std::ptrdiff_t>(insertAt),
                    moving.begin(), moving.end());
                collectionGroupProxy->InvalidateFilterCache();
                RefreshCollectedKeysCache();
                RefreshOpenCollectionPopupGeometry();
                RequestLayoutSave();
                InvalidateRect(hwnd_, nullptr, TRUE);
                return true;
            }

            std::vector<size_t> indices;
            if (reorderActiveCollection)
            {
                // Bind captured identities to current membership; a refresh
                // may have changed indices since the drag began.
                const auto& keys = preview.targetWidget->itemKeys;
                std::unordered_set<std::wstring> movingKeys;
                movingKeys.reserve(sourceList.entries.size());
                for (const auto& entry : sourceList.entries)
                    movingKeys.insert(ToUpperInvariant(entry.desktopKey));
                for (size_t i = 0; i < keys.size(); ++i)
                    if (movingKeys.contains(ToUpperInvariant(keys[i]))) indices.push_back(i);
                if (indices.empty()) return false;
            }
            else indices = sourceMemberIndices();
            if (indices.empty())
                indices = targetWidget->GetSelectedMemberIndices();
            targetWidget->ReorderMembers(indices, preview.insertIndex);
            if (targetWidget == dockFolderPopupContainer_.get())
            {
                snowdesktop::InteractiveLayoutSave save(this);
                CommitDockFolderPopupStateToSource();
            }
            targetWidget->InvalidateSlots();
            if (reorderActiveCollection)
                if (auto* group = dynamic_cast<CollectionGroup*>(sourceList.origin))
                    group->InvalidateFilterCache();
            return true;
        }

        WidgetContainer* originWidget = dynamic_cast<WidgetContainer*>(sourceList.origin);
        std::vector<std::wstring> accepted;
        accepted.reserve(preview.landings.size());
        for (const auto& landing : preview.landings)
        {
            const DragSourceEntry* entry = nullptr;
            if (landing.sourceIndex < sourceList.entries.size() &&
                sourceList.entries[landing.sourceIndex].sourceIndex == landing.sourceIndex)
                entry = &sourceList.entries[landing.sourceIndex];
            else
            {
                const auto found = std::ranges::find(sourceList.entries, landing.sourceIndex,
                    &DragSourceEntry::sourceIndex);
                if (found != sourceList.entries.end()) entry = &*found;
            }
            if (!entry || entry->desktopKey.empty()) continue;
            auto key = ToUpperInvariant(entry->desktopKey);
            if (!targetWidget->AllowsDesktopKey(key)) continue;
            accepted.push_back(std::move(key));
        }
        auto& targetKeys = preview.targetWidget->itemKeys;
        const bool moving = preview.action == DropAction::Move;
        // Existing target members must retain the sequential removal/insertion
        // semantics. Ordinary cross-collection moves can revoke ownership once.
        const std::unordered_set<std::wstring> movingKeys(accepted.begin(), accepted.end());
        const bool bulkMove = moving && movingKeys.size() == accepted.size() &&
            std::ranges::none_of(targetKeys, [&](const auto& key) {
                return movingKeys.contains(ToUpperInvariant(key));
            });
        if (bulkMove)
        {
            RemoveDesktopKeysFromWidgets(accepted);
            const size_t insertAt = std::min(preview.insertIndex, targetKeys.size());
            targetKeys.insert(targetKeys.begin() + static_cast<std::ptrdiff_t>(insertAt),
                accepted.begin(), accepted.end());
        }
        else
        {
            size_t inserted = 0;
            for (const auto& key : accepted)
            {
                if (moving) RemoveDesktopKeysFromWidgets({key});
                if (std::ranges::any_of(targetKeys, [&](const auto& existing) {
                        return ToUpperInvariant(existing) == key;
                    })) continue;
                const size_t insertAt = std::min(preview.insertIndex + inserted, targetKeys.size());
                targetKeys.insert(targetKeys.begin() + static_cast<std::ptrdiff_t>(insertAt), key);
                ++inserted;
            }
        }
        for (const auto& key : accepted)
        {
            size_t itemIndex = FindItemIndexByKey(key);
            if (itemIndex != static_cast<size_t>(-1))
                items_[itemIndex].gridCell = preview.targetWidget->gridCell;
        }
        if (originWidget) originWidget->InvalidateSlots();
        preview.targetWidget->contentSortColumn =
            snowdesktop::list_detail_rules::Column::None;
        targetWidget->InvalidateSlots();
        if (GetDesktopGrid()) GetDesktopGrid()->InvalidateSlots();
        RefreshCollectedKeysCache();
        RefreshOpenCollectionPopupGeometry();
        RequestLayoutSave();
        InvalidateRect(hwnd_, nullptr, TRUE);
        return true;
    }

    if (preview.targetKind == DropTargetKind::FolderMapping && preview.targetWidget &&
        !preview.fileBacked && preview.action == DropAction::Move)
    {
        auto* targetWidget = dynamic_cast<WidgetContainer*>(preview.targetContainer);
        if (!targetWidget) return false;
        if (folderPreview_ && targetWidget == dockFolderPopupContainer_.get())
        {
            auto& widget = dockFolderPopupWidget_;
            std::unordered_set<std::wstring> movingPaths;
            for (const auto& entry : sourceList.entries)
                if (!entry.filePath.empty()) movingPaths.insert(ToUpperInvariant(entry.filePath));
            std::vector<size_t> indices;
            for (size_t i = 0; i < widget.folderEntries.size(); ++i)
                if (movingPaths.contains(ToUpperInvariant(widget.folderEntries[i].fullPath))) indices.push_back(i);
            const int previousMode = widget.folderSortMode;
            const auto previousColumn = widget.contentSortColumn;
            const auto previousOrder = widget.itemKeys;
            if (!snowdesktop::folder_member_order::Reorder(widget, indices, preview.insertIndex)) return false;

            const bool changed = previousOrder != widget.itemKeys;
            const bool saved = !changed || folderPreviewSort_.Set(
                snowdesktop::shell_refresh::FolderKey(widget.sourceFolderPath),
                {snowdesktop::folder_sort_rules::kManual, widget.folderSortAscending, widget.itemKeys});
            if (!changed || !saved)
            {
                widget.folderSortMode = previousMode;
                widget.contentSortColumn = previousColumn;
                if (!saved)
                {
                    widget.itemKeys = previousOrder;
                    snowdesktop::folder_member_order::Refresh(widget, ToUpperInvariant);
                    MessageBeep(MB_ICONWARNING);
                }
            }
            dockFolderPopupContainer_->InvalidateFilterCache();
            if (changed && saved) SyncFolderPreviewSortToOtherViews();
            RefreshDockFolderPopupGeometry();
            return saved;
        }
        std::vector<size_t> indices;
        if (sourceList.origin == preview.targetContainer)
        {
            indices = sourceMemberIndices();
            if (indices.empty()) indices = targetWidget->GetSelectedMemberIndices();
        }
        else
        {
            // The other view has its own sort order. Resolve every member
            // against the destination snapshot before touching any placement.
            const auto& files = preview.targetWidget->folderEntries;
            for (const auto& entry : sourceList.entries)
            {
                const auto match = std::ranges::find_if(files, [&](const auto& file) {
                    return PathsEqualInsensitive(entry.filePath, file.fullPath);
                });
                if (match == files.end()) return false;
                indices.push_back(static_cast<size_t>(match - files.begin()));
            }
            std::sort(indices.begin(), indices.end());
            if (CanPinExistingDesktopPaths(sourceList.FilePaths()))
                RemoveDesktopKeysFromWidgets(sourceList.DesktopKeys());
        }
        targetWidget->ReorderMembers(indices, preview.insertIndex);
        if (targetWidget == dockFolderPopupContainer_.get())
        {
            snowdesktop::InteractiveLayoutSave save(this);
            CommitDockFolderPopupStateToSource();
        }
        return true;
    }

    return false;
}

/**
 * @brief 将文件实际复制/移动/创建快捷方式到桌面目录。
 * @param sourceList 拖拽源列表。
 * @param action 拖拽动作（复制/移动/链接）。
 * @param duplicateDesktopCopyNames 是否对已在桌面的文件生成副本名称。
 * @param createdPathsBySource 输出参数，记录每个源索引对应的创建路径。
 * @return 操作成功返回 true。
 */
bool DesktopApp::MaterializeFilesToDesktop(const DragSourceList& sourceList,
    DropAction action, bool duplicateDesktopCopyNames,
    std::unordered_map<size_t, std::wstring>* createdPathsBySource,
    FileOperationCompletion completion,
    bool executeSynchronously,
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result,
    const std::wstring& destinationOverride)
{
    const auto destination = destinationOverride.empty() ? snowdesktop::desktop_source::Directory() : destinationOverride;
    if (destination.empty()) return false;
    snowdesktop::desktop_file_materialization::Services services;
    services.isStaging = snowdesktop::drop_staging::Contains;
    services.pathsEqual = PathsEqualInsensitive;
    services.normalize = ToUpperInvariant;
    if (duplicateDesktopCopyNames && action == DropAction::Copy)
    {
        const auto roots = snowdesktop::desktop_content_directory::DesktopRoots(
            ActiveDesktopContentDirectory());
        std::vector<std::wstring> directories;
        directories.reserve(roots.size());
        for (const auto& root : roots)
            if (!root.empty()) directories.push_back(root.wstring());
        services.duplicateCopySuffixes = std::make_shared<const snowdesktop::ShellDuplicateCopySuffixes>(
            snowdesktop::ShellDuplicateCopySuffixes{
                _LW("app.grid.copy_suffix"),
                _LW("app.grid.copy_suffix_num"),
                _LW("app.grid.copy_suffix_1000"),
                std::move(directories)});
    }
    services.shortcutName = _LW("widget.shortcut");
    services.dispatch = [this](auto request, auto done, bool sync) {
        return DispatchMaterializedFileOperation(std::move(request), std::move(done), sync);
    };
    const auto directory = TrimTrailingPathSeparators(destination);
    if (action == DropAction::Move && result && !createdPathsBySource)
    {
        auto sources = sourceList;
        std::vector<snowdesktop::ShellFileOperationOutput> alreadyThere;
        const auto roots = snowdesktop::desktop_content_directory::DesktopRoots(ActiveDesktopContentDirectory());
        std::erase_if(sources.entries, [&](const auto& entry) {
            // A mixed batch may also contain files that already belong to this
            // desktop. Their actual path stays valid until placement is committed.
            if (!PathsEqualInsensitive(std::filesystem::path(entry.filePath).parent_path().wstring(), directory) &&
                !snowdesktop::desktop_content_directory::IsDesktopFile(roots, entry.filePath)) return false;
            if (GetFileAttributesW(entry.filePath.c_str()) != INVALID_FILE_ATTRIBUTES)
                alreadyThere.push_back({entry.filePath, entry.filePath});
            return true;
        });
        if (sources.entries.empty())
        {
            result->outputs = std::move(alreadyThere);
            if (completion) completion(!result->outputs.empty());
            return !result->outputs.empty();
        }
        if (!alreadyThere.empty())
        {
            auto finished = [result, alreadyThere = std::move(alreadyThere), completion = std::move(completion)](bool succeeded) {
                result->outputs.insert(result->outputs.end(), alreadyThere.begin(), alreadyThere.end());
                if (completion) completion(succeeded);
            };
            return snowdesktop::desktop_file_materialization::Materialize(sources, action, directory,
                pendingDesktopMaterializedPaths_, services, nullptr, std::move(finished), executeSynchronously, std::move(result));
        }
        return snowdesktop::desktop_file_materialization::Materialize(sources, action, directory,
            pendingDesktopMaterializedPaths_, services, nullptr, std::move(completion), executeSynchronously, std::move(result));
    }
    return snowdesktop::desktop_file_materialization::Materialize(sourceList, action, directory,
        pendingDesktopMaterializedPaths_, services, createdPathsBySource, std::move(completion), executeSynchronously, std::move(result));
}

/**
 * @brief 将文件实际复制/移动/创建快捷方式到指定文件夹。
 * @param sourceList 拖拽源列表。
 * @param folderPath 目标文件夹路径。
 * @param action 拖拽动作。
 * @return 操作成功返回 true。
 */
bool DesktopApp::MaterializeFilesToFolder(const DragSourceList& sourceList,
    const std::wstring& folderPath, DropAction action,
    FileOperationCompletion completion,
    bool executeSynchronously,
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result)
{
    snowdesktop::desktop_file_materialization::Services services;
    services.dispatch = [this](auto request, auto done, bool sync) {
        return DispatchMaterializedFileOperation(std::move(request), std::move(done), sync);
    };
    return snowdesktop::desktop_file_materialization::MaterializeFolder(sourceList, folderPath,
        action, services, std::move(completion), executeSynchronously, std::move(result));
}

/**
 * @brief 缓存待处理的放置结果，供后续 ApplyPendingPlacement 使用。
 * @param sourceList 拖拽源列表。
 * @param preview 拖拽预览列表。
 * @param existingKeys 放置前的桌面键快照。
 * @param createdPathsBySource 可选参数，记录每个源索引对应的创建路径。
 */
PendingLandingCache DesktopApp::BuildPendingLandingCache(const DragSourceList& sourceList,
    const DropPreviewList& preview, const std::unordered_set<std::wstring>& existingKeys,
    const std::unordered_map<size_t, std::wstring>* createdPathsBySource)
{
    return snowdesktop::pending_drop::BuildLanding(sourceList, preview, existingKeys,
        GetTickCount(), FileNameFromPath, createdPathsBySource);
}

void DesktopApp::CaptureDesktopLargeIconCopies(PendingLandingCache& cache, const DragSourceList& sources) const
{
    if (!CanEditLargeIcons()) return;
    for (const auto& source : sources.entries)
    {
        if (source.filePath.empty() || source.fromDock) continue;
        const auto index = FindItemIndexByKey(source.desktopKey.empty() ? source.filePath : source.desktopKey);
        if (index >= items_.size()) continue;
        const auto& item = items_[index];
        if (!item.largeIcon || !PathsEqualInsensitive(item.parsingName, source.filePath)) continue;

        const auto entry = std::find_if(cache.entries.begin(), cache.entries.end(), [&](const auto& landing) {
            return landing.kind == DropLandingKind::DesktopCell && landing.sourceIndex == source.sourceIndex;
        });
        if (entry != cache.entries.end())
        {
            entry->copiedLargeIcon = item.largeIcon;
            continue;
        }
        // Clipboard copies and drops without a preview cell use the new file's
        // initial desktop cell as the starting point when it is enumerated.
        PendingLandingEntry landing;
        landing.kind = DropLandingKind::DesktopCell;
        landing.action = DropAction::Copy;
        landing.sourceIndex = source.sourceIndex;
        landing.sourcePath = source.filePath;
        landing.span = item.gridSpan;
        landing.copiedLargeIcon = item.largeIcon;
        cache.entries.push_back(std::move(landing));
    }
}

void DesktopApp::StorePendingLandingCache(const DragSourceList& sourceList,
    const DropPreviewList& preview, const std::unordered_set<std::wstring>& existingKeys,
    const std::unordered_map<size_t, std::wstring>* createdPathsBySource)
{
    auto cache = BuildPendingLandingCache(sourceList, preview, existingKeys, createdPathsBySource);
    if (createdPathsBySource) cache.dropSelectionRevision = sourceList.dropSelectionRevision;
    cache.visualId = ++nextFileDropVisual_;
    CaptureFileDropAppearance(cache, sourceList);
    ContinueFileDropRead(preview.readPlacement.get(), cache);
    fileDropLayouts_.clear();
    snowdesktop::pending_drop::Publish(pendingLandingCaches_, std::move(cache));
}

std::wstring DesktopApp::PendingFolderPopupId() const
{
    return folderPreview_
        ? L"folder-preview:" + snowdesktop::shell_refresh::FolderKey(dockFolderPopupWidget_.sourceFolderPath)
        : dockFolderPopupSourceId_;
}

PendingFolderPlacement DesktopApp::BuildPendingFolderPlacement(
    const DesktopWidget& targetWidget,
    size_t insertIndex,
    const DragSourceList* sourceList) const
{
    const bool popup = targetWidget.id == kDockFolderPopupWidgetId;
    const bool capturedPreview = popup && &targetWidget != &dockFolderPopupWidget_;
    const bool directoryPreview = popup && (capturedPreview || folderPreview_);
    auto placement = snowdesktop::pending_drop::BuildFolder(targetWidget, insertIndex, sourceList,
        directoryPreview ? std::wstring{} : popup ? dockFolderPopupMappingWidgetId_ : targetWidget.id,
        directoryPreview ? L"folder-preview:" + snowdesktop::shell_refresh::FolderKey(targetWidget.sourceFolderPath)
                        : popup ? PendingFolderPopupId() : std::wstring{},
        ToUpperInvariant, FileNameFromPath);
    if (directoryPreview)
        placement.previewSortAtDrop = PendingFolderPlacement::PreviewSort{
            targetWidget.folderSortMode, targetWidget.folderSortAscending};
    return placement;
}

void DesktopApp::ActivatePendingFolderPlacement(PendingFolderPlacement placement)
{
    if (placement.sourceFolderPath.empty() || placement.popupSourceId.starts_with(L"folder-preview:"))
        return; // A Shell handoff without output paths cannot identify new preview members.
    PendingLandingCache cache;
    cache.visualId = ++nextFileDropVisual_;
    cache.folderPlacements.push_back(std::move(placement));
    snowdesktop::pending_drop::Publish(pendingLandingCaches_, std::move(cache));
}

/**
 * @brief 执行基于文件系统的拖拽放置计划（复制/移动到桌面或文件夹映射）。
 * @param sourceList 拖拽源列表。
 * @param preview 拖拽预览列表。
 * @return 执行成功返回 true。
 */
bool DesktopApp::ExecuteFileBackedDropPlan(const DragSourceList& sourceList,
    const DropPreviewList& preview, FileOperationCompletion completion,
    bool executeSynchronously,
    std::shared_ptr<snowdesktop::ShellFileOperationResult> result)
{
    std::wstring storageDirectory;
    if (preview.storeInDockDirectory)
    {
        if (!generalSettings_.UsesContentStorage()) return false;
        storageDirectory = snowdesktop::desktop_content_directory::PrepareDirectory(generalSettings_.dockContentStorageDirectory);
        if (storageDirectory.empty() || IsSelfContainedFolderDrop(sourceList.FilePaths(), storageDirectory))
        {
            ShowBalloonNotification(L"SnowDesktop", _LW("settings.desktopContentStorage.invalidDirectory"));
            return false;
        }
    }
    snowdesktop::file_drop_execution::Services services;
    services.beginPlacement = [this, read = preview.readPlacement, revision = sourceList.dropSelectionRevision, dockTarget = preview.pinMaterializedItemsToDock,
        desktopTarget = preview.targetKind == DropTargetKind::Desktop,
        monitor = preview.dockMonitor, index = preview.dockInsertIndex, section = preview.dockSection](PendingLandingCache cache,
            const DragSourceList& sources, DropAction action) {
        cache.dropSelectionRevision = revision;
        if (dockTarget)
        {
            auto* dock = GetDockContainer();
            cache.dockMonitor = monitor ? monitor : (dock ? dock->GetMonitor() : nullptr);
            cache.dockInsertIndex = index;
            cache.dockSection = section;
        }
        else if (desktopTarget && action == DropAction::Copy)
            CaptureDesktopLargeIconCopies(cache, sources);
        return BeginFileDropVisual(std::move(cache), true, &sources, action, read.get());
    };
    services.takePlacement = [this](std::uint64_t id) { return TakeFileDropVisual(id); };
    services.snapshotDesktopKeys = [this] { return SnapshotDesktopKeys(); };
    services.folderPlacement = [this](const auto& widget, size_t index, const DragSourceList* sources) {
        return BuildPendingFolderPlacement(widget, index, sources);
    };
    services.fileName = FileNameFromPath;
    services.pathsEqual = PathsEqualInsensitive;
    services.desktop = [this, directory = std::move(storageDirectory)](const auto& sources, DropAction action, bool duplicate,
        auto done, bool sync, auto outputs) {
        return MaterializeFilesToDesktop(sources, action, duplicate, nullptr, std::move(done), sync, std::move(outputs), directory);
    };
    services.folder = [this](const auto& sources, const auto& path, DropAction action,
        auto done, bool sync, auto outputs) {
        return MaterializeFilesToFolder(sources, path, action, std::move(done), sync, std::move(outputs));
    };
    services.pin = [this, section = preview.dockSection, revision = sourceList.dropSelectionRevision,
        moving = preview.storeInDockDirectory && preview.action == DropAction::Move](const auto& paths, size_t index) {
        if (moving) return PinMovedDesktopFiles(paths, index, section, revision);
        return AddMaterializedItemsToDock(paths, index, false, section, revision);
    };
    services.pinned = [this](const PendingLandingCache& placement, const snowdesktop::ShellFileOperationResult& result) {
        if (fileDropDrag_.ticket != placement.visualId &&
            std::ranges::none_of(placement.files, [](const auto& file) { return file.position.has_value(); })) return;
        auto bound = placement;
        for (auto& file : bound.files)
        {
            const auto output = std::ranges::find_if(result.outputs, [&](const auto& value) {
                return PathsEqualInsensitive(value.source, file.sourcePath);
            });
            if (output == result.outputs.end() || output->destination.empty()) continue;
            file.destination = output->destination;
            if (fileDropDrag_.ticket == placement.visualId && fileDropDrag_.sourceIndex == file.sourceIndex)
                fileDropDrag_.result = file.destination;
        }
        if (snowdesktop::file_drop_positions::Restore(dockEntries_, bound, placement.existingDesktopKeys,
                [](const DockEntry& entry) -> const auto& { return entry.reference; }))
        {
            NormalizeDockRecycleBinPosition();
            LayoutItems();
        }
    };
    services.savePins = [this] { RequestLayoutSave(); };
    services.forgetMovedKeys = [this, target = preview.targetKind](const auto& keys) {
        if (keys.empty()) return;
        RemoveDesktopKeysFromWidgets(keys);
        std::erase_if(dockEntries_, [&](const auto& entry) {
            if (entry.type != DockEntryType::DesktopItem) return false;
            if (target == DropTargetKind::FolderMapping)
            {
                if (!IsStoredDesktopContentPath(entry.reference)) return false;
            }
            else if (entry.keepOnDesktop) return false;
            return std::ranges::any_of(keys, [&](const auto& key) { return PathsEqualInsensitive(entry.reference, key); });
        });
    };
    const auto previewDirectory = preview.targetWidget && preview.targetWidget->id == kDockFolderPopupWidgetId &&
        (folderPreview_ || preview.targetWidget != &dockFolderPopupWidget_)
        ? preview.targetWidget->sourceFolderPath : std::wstring{};
    services.refresh = [this, previewDirectory] {
        fileDropLayouts_.clear();
        if (!previewDirectory.empty()) RequestFolderRefresh({previewDirectory});
        RequestShellRefresh();
    };
    return snowdesktop::file_drop_execution::Execute(sourceList, preview, pendingLandingCaches_,
        std::move(services), std::move(completion), executeSynchronously, std::move(result));
}
