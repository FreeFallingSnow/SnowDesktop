#include "app/app.h"
#include "widgets/collection_renderer_binding.h"
#include "widgets/storage_folder_picker.h"
#include "widgets/lua_stack.h"
#include "widgets/widget_group_membership.h"
#include "widgets/single_cell_widget_rules.h"
#include "common/l10n.h"
#include "platform/operation_feedback.h"
#include "native_widget_creation.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "common/utils.h"
#include "widget_package_source_capture.h"
#include "widget_grid_size.h"
#include "native_widget_layer.h"
#include "widget/packages/widget_package.h"
#include "widget/packages/widget_size_rules.h"
#include "widget/preview/widget_preset_preview.h"
#include "desktop/folder_mapping_visibility_rules.h"
#include "dock/dock_drop_model.h"
#include "widgets/collection_group_rules.h"
#include "steam/steam_app_identity.h"
#include "drag_drop/desktop_widget_icon_drop_rules.h"
#include "widgets/widget_group_drop.h"
#include "layout/grid_occupancy.h"
#include "layout/widget_displacement.h"

#include <objbase.h>

#include <algorithm>
#include <limits>

// Widget creation, collection/file-group membership and release operations.

size_t DesktopApp::FindCollectionGroupIndexForChild(
    const std::wstring& childId) const
{
    return snowdesktop::widget_groups::FindParent(widgets_, childId,
        DesktopWidgetType::CollectionGroup).value_or(static_cast<size_t>(-1));
}

bool DesktopApp::IsGroupedCollection(
    const DesktopWidget& widget) const
{
    return widget.type == DesktopWidgetType::Collection &&
        FindCollectionGroupIndexForChild(widget.id) < widgets_.size();
}

size_t DesktopApp::FindFileGroupIndexForChild(
    const std::wstring& childId) const
{
    return snowdesktop::widget_groups::FindParent(widgets_, childId,
        DesktopWidgetType::FileGroup).value_or(static_cast<size_t>(-1));
}

bool DesktopApp::IsGroupedWidget(
    const DesktopWidget& widget) const
{
    return snowdesktop::widget_groups::HasOwner(widgets_, widget);
}

DesktopWidget* DesktopApp::ResolveWidgetContentViewData(DesktopWidget* widget) const
{
    if (!widget || !IsGroupWidgetType(widget->type)) return widget;
    for (const auto& container : containers_)
        if (auto* view = dynamic_cast<WidgetContainer*>(container.get());
            view && view->GetWidgetData() == widget)
            return view->GetContentViewData();
    // Icon/Dock menus may be opened before a content container exists.
    if (widget->type == DesktopWidgetType::CollectionGroup)
    {
        CollectionGroup view(widget, const_cast<DesktopApp*>(this));
        return view.GetContentViewData();
    }
    FileGroup view(widget, const_cast<DesktopApp*>(this));
    return view.GetContentViewData();
}


std::wstring DesktopApp::MakeNewWidgetId() const
{
    return L"widget-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(widgets_.size() + 1);
}

void DesktopApp::CaptureWidgetPackageSource(DesktopWidget& widget) const
{
    if (!widget.HasLuaRenderer() ||
        widget.packageId.empty())
        return;
    const auto source = WidgetEngine::GetWidgetPackageSource(
        widget.packageId);
    snowdesktop::widget_source_capture::Apply(widget, source,
        WideToUtf8, Utf8ToWide, snowdesktop::SnowDesktopSteamCommunityItemUrl);
}

bool DesktopApp::ResolveLuaStackGridLimits(DesktopWidget& widget) const
{
    widget.minGridSpan = { 1, 1 };
    widget.maxGridSpan = { 0, 0 };
    int maxC = (std::numeric_limits<int>::max)(), maxR = maxC;
    for (const auto& id : widget.childWidgetIds)
    {
        const size_t child = FindWidgetIndexById(id);
        if (child >= widgets_.size()) return false;
        DesktopWidget limits;
        if (!ResolveStackMemberGridLimits(widgets_[child], limits)) return false;
        widget.minGridSpan.columns = std::max(widget.minGridSpan.columns, limits.minGridSpan.columns);
        widget.minGridSpan.rows = std::max(widget.minGridSpan.rows, limits.minGridSpan.rows);
        if (limits.maxGridSpan.columns) maxC = std::min(maxC, limits.maxGridSpan.columns);
        if (limits.maxGridSpan.rows) maxR = std::min(maxR, limits.maxGridSpan.rows);
    }
    if (maxC < widget.minGridSpan.columns || maxR < widget.minGridSpan.rows) return false;
    widget.maxGridSpan = {maxC == (std::numeric_limits<int>::max)() ? 0 : maxC,
        maxR == (std::numeric_limits<int>::max)() ? 0 : maxR};
    return true;
}

void DesktopApp::ConfigureWidgetGridLimits(DesktopWidget& widget) const
{
    widget.minGridSpan = { 1, 1 };
    widget.maxGridSpan = { 0, 0 };
    if (widget.type == DesktopWidgetType::LuaStack)
    {
        if (!ResolveLuaStackGridLimits(widget))
            widget.minGridSpan = widget.maxGridSpan = widget.gridSpan;
        return;
    }

    if (widget.type == DesktopWidgetType::CollectionGroup ||
        widget.type == DesktopWidgetType::FileGroup ||
        widget.type == DesktopWidgetType::FileCategories ||
        widget.type == DesktopWidgetType::FolderMapping)
    {
        widget.minGridSpan = { 2, 2 };
    }
    else if (widget.HasLuaRenderer() && !widget.packageId.empty())
    {
        // Use the same generation as the renderer. During startup or when
        // adding an instance there may not be a live VM yet.
        const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), widget.id);
        std::optional<LuaWidgetManifest> unloaded;
        if (!manifest || manifest->packageId != WideToUtf8(widget.packageId))
        {
            unloaded.emplace(WidgetEngine::GetWidgetManifest(widget.packageId));
            manifest = &*unloaded;
        }
        widget.minGridSpan = {
            std::max(1, manifest->minColumns),
            std::max(1, manifest->minRows)
        };
        widget.maxGridSpan = {
            std::max(0, manifest->maxColumns),
            std::max(0, manifest->maxRows)
        };
    }
}

std::optional<GridSpan> DesktopApp::ResolveBarWidgetDesktopSpan(const DesktopWidget& widget, const GridPage* page) const
{
    if (widget.type != DesktopWidgetType::LuaStack ||
        !snowdesktop::IsDockWidgetPosition(widget.barPlacement.position)) return widget.gridSpan;
    DesktopWidget limits;
    limits.type = DesktopWidgetType::LuaStack;
    limits.childWidgetIds = snowdesktop::lua_stack::ReturningMembers(widgets_, widget);
    if (limits.childWidgetIds.size() <= 1)
    {
        const auto child = limits.childWidgetIds.empty() ? snowdesktop::lua_stack::Active(widgets_, FindWidgetIndexById(widget.id))
            : FindWidgetIndexById(limits.childWidgetIds.front());
        if (child >= widgets_.size()) return {};
        return widgets_[child].gridSpan;
    }
    if (!ResolveLuaStackGridLimits(limits)) return {};
    const int columns = page ? page->columns : (std::numeric_limits<int>::max)();
    const int rows = page ? page->rows : (std::numeric_limits<int>::max)();
    if (columns < limits.minGridSpan.columns || rows < limits.minGridSpan.rows) return {};
    return snowdesktop::widget_displacement::ClampSpan(limits, widget.gridSpan, columns, rows);
}

GridSpan DesktopApp::ClampWidgetGridSpan(const DesktopWidget& widget, GridSpan span,
    int availableColumns, int availableRows) const
{
    if (widget.type == DesktopWidgetType::LuaStack)
    {
        // Hot reload may change a member's limits without a layout pass.
        // Both live resize previews and final placement use fresh limits.
        DesktopWidget limits;
        limits.type = DesktopWidgetType::LuaStack;
        limits.gridSpan = widget.gridSpan;
        limits.childWidgetIds = widget.childWidgetIds;
        ConfigureWidgetGridLimits(limits);
        return snowdesktop::widget_displacement::ClampSpan(limits, span, availableColumns, availableRows);
    }
    return snowdesktop::widget_displacement::ClampSpan(widget, span, availableColumns, availableRows);
}

/**
 * @brief 将组件添加到网格中，自动查找空闲位置。
 * @param widget 组件对象（移动语义）。
 * @param span 组件跨度。
 */
void DesktopApp::AddWidgetToGrid(DesktopWidget&& widget, GridSpan span)
{
    ConfigureWidgetGridLimits(widget);
    const GridPage* page = GridPageFromScreenPoint(lastContextMenuScreenPoint_);
    GridCell cell;
    if (page)
    {
        cell.pageId = page->id;
        POINT clientPoint = lastContextMenuScreenPoint_;
        ScreenToClient(hwnd_, &clientPoint);
        cell.column = GetGridAxisIndexFromPoint(*page, clientPoint.x, true);
        cell.row = GetGridAxisIndexFromPoint(*page, clientPoint.y, false);
    }
    if (widget.type == DesktopWidgetType::FolderMapping && !widget.sourceDesktopItemKey.empty())
    {
        const size_t sourceIndex = FindItemIndexByKey(widget.sourceDesktopItemKey);
        if (sourceIndex < items_.size() && items_[sourceIndex].gridCell.pageId != kDockPageId &&
            FindGridPage(gridPages_, items_[sourceIndex].gridCell.pageId))
            cell = items_[sourceIndex].gridCell;
    }
    if (cell.pageId.empty())
    {
        if (const GridPage* firstPage = GetFirstPageGridPage())
            cell = { firstPage->id, 0, 0 };
        if (cell.pageId.empty() && !widget.nativeStorageSpan.columns) return;
    }

    std::unordered_set<std::wstring> usedSlots;
    for (const auto& w : widgets_)
        if (!IsGroupedWidget(w))
            snowdesktop::grid_occupancy::MarkWidget(usedSlots, w);
    for (const auto& item : items_)
    {
        if (item.name.empty() || IsItemInAnyWidget(item) ||
            (widget.type == DesktopWidgetType::FolderMapping &&
                (snowdesktop::folder_mapping_visibility::IsSourceFolder(item, widget.sourceFolderPath) ||
                    snowdesktop::folder_mapping_visibility::EqualInsensitive(
                        item.layoutKey, widget.sourceDesktopItemKey)))) continue;
        MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
    }

    GridCell freeCell;
    const GridPage* cellPage = FindGridPage(gridPages_, cell.pageId);
    if (cellPage)
        span = ClampWidgetGridSpan(widget, span, cellPage->columns, cellPage->rows);
    bool needSearch = AreGridSlotsMarked(usedSlots, cell, span) ||
        !IsGridAreaValid(cell, span);
    if (!needSearch && cellPage)
    {
        if (cell.column + span.columns > cellPage->columns ||
            cell.row + span.rows > cellPage->rows)
            needSearch = true;
    }
    if (needSearch)
    {
        int startSlot = 0;
        const GridPage* searchPage = FindGridPage(gridPages_, cell.pageId);
        if (searchPage)
            startSlot = cell.column * std::max(1, searchPage->rows) + cell.row;
        if (!TryFindFreeCell(span, usedSlots, freeCell, cell.pageId, startSlot))
        {
            if (!TryFindFreeCell(span, usedSlots, freeCell, cell.pageId, 0))
                TryFindFreeCell(span, usedSlots, freeCell, L"", 0);
        }
        if (freeCell.pageId.empty())
        {
            // A full or inactive software desktop cannot veto a Windows card.
            // Reserve a software overflow page without moving existing widgets.
            if (!widget.nativeStorageSpan.columns) return;
            if (!FindDockReturnCell(usedSlots, cell.pageId, 0, span, freeCell)) return;
        }
        cell = freeCell;
    }

    widget.gridCell = cell;
    widget.gridSpan = span;
    widget.keepInitialComposition = true;
    widgets_.push_back(std::move(widget));
    EnsureNavTabOrder();
    LayoutItems();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

DesktopWidget DesktopApp::BuildNativeStorageWidget(DesktopWidgetType type) const
{
    DesktopWidget widget;
    widget.type = type;
    widget.showTitle = true;
    switch (type)
    {
    case DesktopWidgetType::Collection: widget.title = _LW("widget.collection"); break;
    case DesktopWidgetType::CollectionGroup: widget.title = _LW("widget.collection_group"); break;
    case DesktopWidgetType::FileGroup: widget.title = _LW("widget.file_group"); break;
    case DesktopWidgetType::FileCategories: widget.title = _LW("widget.desktop_files"); break;
    default: break;
    }
    return widget;
}

/**
 * @brief 按组件预览页所表达的尺寸与显示模式创建组件。
 */
std::wstring DesktopApp::ApplyWidgetPreviewSettings(POINT screenPoint,
    const snowdesktop::component_preview::ApplySettings& settings)
{
    using snowdesktop::component_preview::ApplyKind;
    if (settings.kind == ApplyKind::None) return {};
    const bool nativeLayer = settings.barPosition == snowdesktop::WidgetBarPosition::NativeDesktop;
    if (nativeLayer && (customDesktopVisible_ || generalSettings_.softwareDesktopEnabled ||
        !desktopItemsReady_ || layoutReload_.Pending() || ExplorerRecoveryActive() || gameMode_.active)) return {};
    const bool directBar = !nativeLayer && settings.barPosition != snowdesktop::WidgetBarPosition::Desktop;
    const bool nativeDock = settings.kind != ApplyKind::LuaScript &&
        snowdesktop::IsDockWidgetPosition(settings.barPosition);
    const bool nativeStorage = nativeLayer && settings.kind != ApplyKind::LuaScript;
    if (nativeStorage && !NativeStorageActive()) return {};
    if ((directBar || nativeLayer) && !nativeStorage && !nativeDock && (settings.kind != ApplyKind::LuaScript || settings.packageId.empty() ||
        !widgetEngine_ || DeferBarWidgetPreviewApply(screenPoint, settings))) return {};

    lastContextMenuScreenPoint_ = screenPoint;
    GridSpan span{
        nativeLayer ? std::max(1, settings.columns) : std::clamp(settings.columns, 1, 8),
        nativeLayer ? std::max(1, settings.rows) : std::clamp(settings.rows, 1, 8),
    };
    DesktopWidget widget;
    widget.id = MakeNewWidgetId();
    widget.listMode = settings.listMode;
    widget.scrollContainerMode = settings.scrollContainerMode;
    widget.singleCellIconMode = !nativeStorage && settings.singleCellIconMode;
    widget.largeFolderTitleless = settings.largeFolderTitleless;
    widget.dateHeaders = settings.dateHeaders;
    widget.showFileCategories = settings.showFileCategories;
    widget.showSearchBox = settings.showSearchBox;

    const auto buildNativeStorage = [&](DesktopWidgetType type) {
        const auto native = BuildNativeStorageWidget(type);
        widget.type = native.type;
        widget.title = native.title;
        widget.showTitle = native.showTitle;
        widget.bottomBarHover = native.bottomBarHover;
    };
    switch (settings.kind)
    {
    case ApplyKind::Collection: buildNativeStorage(DesktopWidgetType::Collection); break;
    case ApplyKind::CollectionGroup: buildNativeStorage(DesktopWidgetType::CollectionGroup); break;
    case ApplyKind::FileGroup: buildNativeStorage(DesktopWidgetType::FileGroup); break;
    case ApplyKind::FileCategories: buildNativeStorage(DesktopWidgetType::FileCategories); break;
    case ApplyKind::FolderMapping:
        if (!snowdesktop::storage_folder_picker::ConfigureMapping(widget, ShellDialogOwnerHwnd())) return {};
        break;
    case ApplyKind::LuaScript:
        if (settings.packageId.empty()) return {};
        {
            const auto manifest = WidgetEngine::GetWidgetManifest(settings.packageId);
            widget.type = DesktopWidgetType::LuaScript;
            widget.collectionRenderer = manifest.extendsCollection;
            widget.acceptsStorageSources = manifest.acceptsStorageSources;
            if (manifest.extendsCollection && (directBar || nativeLayer)) return {};
            const snowdesktop::widget::PreviewVariant* variant = nullptr;
            if (!settings.sizeVariantId.empty())
                for (const auto& candidate : manifest.previewVariants)
                    if (candidate.id == settings.sizeVariantId)
                    {
                        variant = &candidate;
                        break;
                    }
            const snowdesktop::widget::CreationPreset* preset = nullptr;
            for (const auto& candidate : manifest.creationPresets)
                if (candidate.id == settings.creationPresetId && candidate.size)
                {
                    preset = &candidate;
                    break;
                }
            const auto size = snowdesktop::widget::SelectWidgetCreationSize(
                {manifest.defaultColumns, manifest.defaultRows, manifest.defaultAspectSize}, variant, preset);
            if (size.aspect || preset)
            {
                POINT point = screenPoint;
                ScreenToClient(hwnd_, &point);
                const auto* page = GridPageFromPoint(point);
                const auto resolved = snowdesktop::widget::ResolveWidgetSize(size,
                    nativeLayer ? snowdesktop::widget::NativeWidgetSizeMetrics() :
                        snowdesktop::widget::WidgetSizeMetricsForPage(page, CellFromPoint(point)),
                    manifest.minColumns, manifest.minRows, manifest.maxColumns, manifest.maxRows);
                span = {std::clamp(resolved.first, 1, 8), std::clamp(resolved.second, 1, 8)};
            }
        }
        if (!settings.creationPresetId.empty() &&
            (!widgetEngine_ || !widgetSettingsService_ || !widgetSettingsBackend_)) return {};
        widget.packageId = settings.packageId;
        CaptureWidgetPackageSource(widget);
        widget.title = WidgetEngine::GetWidgetDisplayName(settings.packageId);
        if (widget.title.empty()) widget.title = settings.packageId;
        widget.bottomBarHover = true;
        if (widgetEngine_)
        {
            // Ordinary adds retain permission/error placeholders without a Lua
            // runtime. Only a creation preset requires a live settings model.
            if (!widgetEngine_->EnsureWidgetLoaded(widget.id, settings.packageId) &&
                (directBar || !settings.creationPresetId.empty()))
            {
                if (directBar) widgetEngine_->DeleteWidgetInstance(widget.id);
                return {};
            }
            if (!settings.creationPresetId.empty())
            {
                const auto manifest = WidgetEngine::GetWidgetManifest(settings.packageId);
                const auto preset = std::find_if(manifest.creationPresets.begin(),
                    manifest.creationPresets.end(), [&](const auto& candidate) {
                        return candidate.id == settings.creationPresetId;
                    });
                bool applied = false;
                if (preset != manifest.creationPresets.end() &&
                    widgetSettingsService_ && widgetSettingsBackend_)
                {
                    const auto loaded = widgetSettingsService_->Load(widget.id);
                    snowdesktop::widget_runtime::WidgetSettingsBackendDescriptor descriptor;
                    if (loaded.Succeeded() && loaded.snapshot &&
                        widgetSettingsBackend_->Describe(widget.id, descriptor).Succeeded())
                    {
                        std::vector<snowdesktop::widget_runtime::WidgetSettingOrdinaryWrite> writes;
                        std::unordered_map<std::string, std::string> previewValues;
                        std::string error;
                        if (snowdesktop::widget_runtime::NormalizeCreationPreset(
                                *preset, loaded.snapshot->fields, writes, previewValues, error))
                            applied = widgetSettingsBackend_->ApplyOrdinaryTransaction(descriptor,
                                snowdesktop::widget_runtime::WidgetSettingMutationGuard::FromSnapshot(
                                    *loaded.snapshot), writes).Succeeded();
                    }
                    widgetSettingsService_->Close(widget.id);
                }
                if (!applied)
                {
                    widgetEngine_->DeleteWidgetInstance(widget.id);
                    return {};
                }
            }
            widget.showTitle = widgetEngine_->ReadBoolFlag(
                settings.packageId, "showTitle", false);
            widget.bottomBarHover = widgetEngine_->ReadBoolFlag(
                settings.packageId, "bottomBarHover", true);
        }
        break;
    default:
        return {};
    }

    const bool enumerateFolder =
        widget.type == DesktopWidgetType::FolderMapping;
    const std::wstring createdId = widget.id;
    const auto placeNativeCard = [&] {
        RefreshNativeWidgets();
        widget.barPlacement.position = snowdesktop::WidgetBarPosition::NativeDesktop;
        ConfigureWidgetGridLimits(widget);
        widget.gridSpan = snowdesktop::widget_displacement::ClampSpan(widget, span,
            std::max(span.columns, widget.minGridSpan.columns), std::max(span.rows, widget.minGridSpan.rows));
        return nativeWidgets_ && nativeWidgets_->Add(widget, screenPoint);
    };
    if (nativeStorage)
    {
        RefreshNativeWidgets();
        if (!nativeWidgets_) return {};
        ConfigureWidgetGridLimits(widget);
        widget.nativeStorageSpan = ClampWidgetGridSpan(widget, span,
            std::max(span.columns, widget.minGridSpan.columns), std::max(span.rows, widget.minGridSpan.rows));
        if (!nativeWidgets_->Add(widget, screenPoint)) return {};
    }
    else if (nativeLayer)
    {
        if (!placeNativeCard())
        {
            widgetEngine_->DeleteWidgetInstance(createdId);
            snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_,
                _LW("app.settings.widgets_add_to_desktop_failed"), L"SnowDesktop", MB_OK | MB_ICONWARNING);
            return {};
        }
        widgets_.push_back(std::move(widget));
        RebuildContainersAndItems();
        RequestLayoutSave();
        return createdId;
    }
    if (nativeDock)
    {
        const auto type = DockEntryTypeForWidget(widget.type);
        if (!IsWidgetDockEntryType(type) || !generalSettings_.dockEnabled) return {};
        const HMONITOR monitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONULL);
        const auto target = std::ranges::find_if(containers_, [monitor](const auto& container) {
            const auto* dock = dynamic_cast<const DockContainer*>(container.get());
            return dock && monitor && dock->GetMonitor() == monitor;
        });
        if (target == containers_.end()) return {};
        const auto* dock = static_cast<const DockContainer*>(target->get());
        if (!dock->HasCapacity(1))
        {
            MessageBeep(MB_ICONWARNING);
            return {};
        }

        ConfigureWidgetGridLimits(widget);
        widget.gridSpan = ClampWidgetGridSpan(widget, span, 8, 8);
        namespace dock_model = snowdesktop::dock_drop_model;
        auto services = DockDropServices();
        services.capacity = [dock](size_t count) { return dock->HasCapacity(count); };
        const DockEntry entry{type, createdId};
        const bool files = IsFolderDockEntry(entry);
        const auto section = files ? DockEntrySection::Files : DockEntrySection::Fixed;
        services.dropSection = section;
        const auto range = dock_model::SectionRange(dockEntries_, section, services);
        const auto insertIndex = files ? range.begin : range.end;
        widgets_.push_back(std::move(widget));
        if (!dock_model::Pin({dockEntries_, widgets_}, {entry}, insertIndex, services))
        {
            widgets_.pop_back();
            LayoutItems();
            return {};
        }
        if (enumerateFolder) EnumerateFolderMappingEntries(widgets_.back());
        LayoutItems();
        RequestLayoutSave();
        return createdId;
    }
    if (directBar)
    {
        const bool dock = snowdesktop::IsDockWidgetPosition(settings.barPosition);
        widget.barPlacement.visibility = settings.barVisibility;
        const auto presentation = widgetEngine_->GetBarPresentation(createdId);
        if (!presentation || (dock ? !presentation->dock :
            (!presentation->statusContent && presentation->statusGlyph.empty())) ||
            BarWidgetMonitors(dock).empty())
        {
            widgetEngine_->DeleteWidgetInstance(createdId);
            return {};
        }
        // Add Widget creates a bar-only instance unless the target requires a desktop card.
        const bool shortcut = !dock && presentation->statusMode == WidgetBarPresentation::StatusMode::Shortcut;
        if (shortcut && !generalSettings_.softwareDesktopEnabled && !customDesktopVisible_)
        {
            if (!placeNativeCard())
            {
                widgetEngine_->DeleteWidgetInstance(createdId);
                return {};
            }
            widgets_.push_back(std::move(widget));
        }
        else if (shortcut)
        {
            AddWidgetToGrid(std::move(widget), span);
        }
        else
        {
            const GridPage* page = GridPageFromScreenPoint(screenPoint);
            if (!page) page = GetFirstPageGridPage();
            if (!page)
            {
                widgetEngine_->DeleteWidgetInstance(createdId);
                return {};
            }
            POINT local = screenPoint;
            ScreenToClient(hwnd_, &local);
            ConfigureWidgetGridLimits(widget);
            widget.gridSpan = ClampWidgetGridSpan(widget, span, page->columns, page->rows);
            widget.gridCell = {page->id,
                std::clamp(GetGridAxisIndexFromPoint(*page, local.x, true), 0,
                    (std::max)(0, page->columns - widget.gridSpan.columns)),
                std::clamp(GetGridAxisIndexFromPoint(*page, local.y, false), 0,
                    (std::max)(0, page->rows - widget.gridSpan.rows))};
            widgets_.push_back(std::move(widget));
        }
        snowdesktop::BarWidgetDropTarget target{settings.barPosition, widgets_.size(), {}};
        target.choice = settings.barChoice;
        if (CommitBarWidgetDrop(createdId, target, nullptr, shortcut))
            return createdId;
        if (std::erase_if(widgets_, [&](const auto& entry) { return entry.id == createdId; }))
        {
            LayoutItems();
            RequestLayoutSave();
        }
        widgetEngine_->DeleteWidgetInstance(createdId);
        return {};
    }
    AddWidgetToGrid(std::move(widget), span);
    // LayoutItems may remove an empty-page Guide during this insertion.
    // Confirm the created instance rather than comparing vector sizes.
    const size_t createdIndex = FindWidgetIndexById(createdId);
    if (createdIndex >= widgets_.size()) return {};
    if (enumerateFolder)
    {
        EnumerateFolderMappingEntries(widgets_[createdIndex]);
        RebuildContainersAndItems();
    }
    if (!nativeStorage)
    {
        ClearWidgetAddedHint();
        ShowWidgetAddedHint();
    }
    return createdId;
}

/**
 * @brief 在右键菜单位置添加集合组件。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::AddCollectionWidgetAt(POINT screenPoint)
{
    ApplyWidgetPreviewSettings(screenPoint, snowdesktop::NativeWidgetCreationDefaults(
        snowdesktop::component_preview::ApplyKind::Collection));
}

/**
 * @brief 在右键菜单位置添加集合组组件。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::AddCollectionGroupWidgetAt(POINT screenPoint)
{
    ApplyWidgetPreviewSettings(screenPoint, snowdesktop::NativeWidgetCreationDefaults(
        snowdesktop::component_preview::ApplyKind::CollectionGroup));
}

void DesktopApp::AddFileGroupWidgetAt(POINT screenPoint)
{
    ApplyWidgetPreviewSettings(screenPoint, snowdesktop::NativeWidgetCreationDefaults(
        snowdesktop::component_preview::ApplyKind::FileGroup));
}

RECT DesktopApp::GetWidgetPlacementTargetRect(const DesktopWidget& widget) const
{
    if (IsLuaDesktopSurface(widget)) return GetStandaloneWidgetFrameRect(widget);
    for (const auto& container : containers_)
        if (const auto* target = dynamic_cast<WidgetContainer*>(container.get());
            target && target->GetWidgetData() == &widget)
            return target->GetFrameRect();
    return widget.bounds;
}

size_t DesktopApp::HitTestWidgetPairTarget(POINT point, size_t sourceIndex,
    std::wstring_view sourceGroupId, const snowdesktop::lua_stack::MemberDrag* memberDrag) const
{
    if (sourceIndex >= widgets_.size() ||
        IsPointOccludedByOpenPopup(point) || IsExternalDropWindowAt(point))
        return static_cast<size_t>(-1);
    if (auto* dock = GetDockContainerAtPoint(point))
    {
        const auto* item = dock->EntryAtPoint(point);
        if (!item || !IsWidgetDockEntryType(item->GetEntryType())) return static_cast<size_t>(-1);
        RECT center = item->GetBounds();
        InflateRect(&center, -16, -10);
        if (!PtInRect(&center, point)) return static_cast<size_t>(-1);
        const size_t target = FindWidgetIndexById(item->GetReference());
        return !memberDrag && snowdesktop::widget_pair_drop::CanPair(widgets_, sourceIndex, target, sourceGroupId)
            ? target : static_cast<size_t>(-1);
    }
    // A desktop card's expanded frame contains its collapsed and animated
    // hit areas. Icons, hosted popups and native windows have other geometry.
    const bool desktopFrames = customDesktopVisible_ && !NativeStorageActive() &&
        !GetOpenPopupWidget() && !folderPreview_;
    for (size_t i = widgets_.size(); i-- > 0;)
    {
        const auto& candidate = widgets_[i];
        if (i == sourceIndex || (desktopIconsHidden_ && !candidate.keepWhenDesktopHidden)) continue;
        if (desktopFrames && !snowdesktop::single_cell_widget::IsIconMode(candidate))
        {
            const RECT envelope = GetExpandedWidgetFrameRect(candidate);
            if (!PtInRect(&envelope, point)) continue;
        }
        if (IsGroupedWidget(candidate)) continue;
        const RECT frame = GetWidgetPlacementTargetRect(candidate);
        if (IsRectEmptyRect(frame) || !PtInRect(&frame, point)) continue;
        // An incompatible foreground component blocks targets behind it.
        const bool compatible = memberDrag ? CanStackLuaWidgets(sourceIndex, i, memberDrag) :
            snowdesktop::widget_pair_drop::CanPair(widgets_, sourceIndex, i, sourceGroupId);
        return compatible ? i : static_cast<size_t>(-1);
    }
    return static_cast<size_t>(-1);
}

std::optional<GridSpan> DesktopApp::GetWidgetPairGroupSpan(
    size_t sourceIndex, size_t targetIndex, std::wstring_view sourceGroupId) const
{
    if (!snowdesktop::widget_pair_drop::CanPair(widgets_, sourceIndex, targetIndex, sourceGroupId))
        return std::nullopt;
    namespace pair = snowdesktop::widget_pair_drop;
    const auto& target = widgets_[targetIndex];
    const auto options = pair::GetOptions(widgets_, sourceIndex, targetIndex, sourceGroupId);
    if (options.group == pair::Action::BindCollection)
    {
        DesktopWidget limits;
        return target.type != DesktopWidgetType::LuaStack ||
            (ResolveStackMemberGridLimits(widgets_[sourceIndex], limits) && snowdesktop::lua_stack::Supports(limits, target.gridSpan))
            ? std::optional<GridSpan>{target.gridSpan} : std::nullopt;
    }
    if (options.group == pair::Action::CreateLuaStack)
        return CanStackLuaWidgets(sourceIndex, targetIndex) ? std::optional<GridSpan>{target.gridSpan} : std::nullopt;
    DesktopWidget group;
    group.type = DesktopWidgetType::FileGroup;
    ConfigureWidgetGridLimits(group);
    if (IsDockExclusiveWidgetId(target.id) || target.IsProjectedStorage())
        return ClampWidgetGridSpan(group, target.gridSpan,
            std::numeric_limits<int>::max(), std::numeric_limits<int>::max());
    const auto* page = FindGridPage(gridPages_, target.gridCell.pageId);
    if (!page) return std::nullopt;
    const auto span = ClampWidgetGridSpan(group, target.gridSpan,
        page->columns - target.gridCell.column, page->rows - target.gridCell.row);
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& other = widgets_[i];
        if (i == sourceIndex || i == targetIndex || !snowdesktop::grid_occupancy::ReservesCells(other) ||
            IsGroupedWidget(other) ||
            other.gridCell.pageId != target.gridCell.pageId)
            continue;
        if (target.gridCell.column < other.gridCell.column + other.gridSpan.columns &&
            other.gridCell.column < target.gridCell.column + span.columns &&
            target.gridCell.row < other.gridCell.row + other.gridSpan.rows &&
            other.gridCell.row < target.gridCell.row + span.rows)
            return std::nullopt;
    }
    return span;
}

bool DesktopApp::CommitWidgetPairDrop(size_t sourceIndex, size_t targetIndex,
    snowdesktop::widget_pair_drop::Action action, std::wstring_view sourceGroupId)
{
    namespace pair = snowdesktop::widget_pair_drop;
    if (action == pair::Action::CreateLuaStack) return sourceGroupId.empty() && CommitLuaWidgetStack(sourceIndex, targetIndex);
    if (!pair::CanPair(widgets_, sourceIndex, targetIndex, sourceGroupId)) return false;
    if (action == pair::Action::BindCollection)
    {
        const std::wstring sourceId = widgets_[sourceIndex].id;
        const std::wstring targetId = widgets_[targetIndex].id;
        if (GetOpenPopupWidget())
        {
            CloseCollectionPopup();
            FinalizeCloseCollectionPopup();
            sourceIndex = FindWidgetIndexById(sourceId);
            targetIndex = FindWidgetIndexById(targetId);
            if (!pair::CanPair(widgets_, sourceIndex, targetIndex, sourceGroupId)) return false;
        }
        if (!GetWidgetPairGroupSpan(sourceIndex, targetIndex, sourceGroupId)) return false;
        const auto binding = pair::BindingTarget(widgets_, sourceIndex, targetIndex);
        if (binding >= widgets_.size()) return false;
        auto& collection = widgets_[sourceIndex];
        auto& renderer = widgets_[binding];
        pair::DetachGroupedSource(widgets_, collection.id, sourceGroupId);
        snowdesktop::collection_renderer::Bind(collection, renderer);
        // The collection now occupies the renderer's desktop slot.
        std::erase_if(dockEntries_, [&](const auto& entry) {
            return IsWidgetDockEntryType(entry.type) && entry.reference == sourceId;
        });
        mouseDownWidgetIndex_ = static_cast<size_t>(-1);
        LayoutItems();
        RequestLayoutSave();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    const std::wstring targetId = widgets_[targetIndex].id;
    const std::wstring sourceId = widgets_[sourceIndex].id;
    const auto targetDock = std::find_if(dockEntries_.begin(), dockEntries_.end(),
        [&](const DockEntry& entry) { return IsWidgetDockEntryType(entry.type) && entry.reference == targetId; });
    const bool targetInDock = targetDock != dockEntries_.end();
    size_t dockInsert = 0;
    if (targetInDock)
        for (auto entry = dockEntries_.begin(); entry != targetDock; ++entry)
            if (entry->reference != sourceId) ++dockInsert;
    DesktopWidget group;
    group.id = MakeNewWidgetId();
    group.type = action == pair::Action::CreateCollectionGroup
        ? DesktopWidgetType::CollectionGroup : DesktopWidgetType::FileGroup;
    group.title = _LW(action == pair::Action::CreateCollectionGroup
        ? "widget.collection_group" : "widget.file_group");
    group.showTitle = true;
    group.gridCell = widgets_[targetIndex].gridCell;
    group.gridSpan = widgets_[targetIndex].gridSpan;
    group.singleCellIconMode = widgets_[targetIndex].singleCellIconMode;
    group.keepWhenDesktopHidden = widgets_[targetIndex].keepWhenDesktopHidden;
    group.positionLocked = widgets_[targetIndex].positionLocked;
    ConfigureWidgetGridLimits(group);
    if (action != pair::Action::Merge)
    {
        const auto plannedSpan = GetWidgetPairGroupSpan(sourceIndex, targetIndex, sourceGroupId);
        if (!plannedSpan) return false;
        group.gridSpan = *plannedSpan;
    }
    const bool nativeGroup = widgets_[targetIndex].IsProjectedStorage();
    GridCell landing = group.gridCell;
    const GridSpan span = group.gridSpan;
    if (nativeGroup && action != pair::Action::Merge &&
        (span.columns != widgets_[targetIndex].gridSpan.columns || span.rows != widgets_[targetIndex].gridSpan.rows))
    {
        // Enlarging a compact collection to a group must not displace unrelated
        // widgets on the other desktop. Reuse the existing overflow allocator.
        std::unordered_set<std::wstring> occupied;
        for (size_t i = 0; i < widgets_.size(); ++i)
            if (i != sourceIndex && i != targetIndex && !IsGroupedWidget(widgets_[i]))
                snowdesktop::grid_occupancy::MarkWidget(occupied, widgets_[i]);
        for (const auto& item : items_)
            if (!item.name.empty() && !IsItemInAnyWidget(item))
                MarkGridArea(occupied, item.gridCell, item.gridSpan);
        if ((!IsGridAreaValid(landing, span) || AreGridSlotsMarked(occupied, landing, span)) &&
            !FindDockReturnCell(occupied, group.gridCell.pageId, 0, span, landing)) return false;
        group.gridCell = landing;
    }
    const std::wstring groupId = group.id;
    // Vector insertion/erasure invalidates every popup's widget pointer/index.
    if (GetOpenPopupWidget())
    {
        CloseCollectionPopup();
        FinalizeCloseCollectionPopup();
    }
    if (!pair::Apply(widgets_, dockEntries_, sourceIndex, targetIndex,
            action, std::move(group), ToUpperInvariant, sourceGroupId))
        return false;
    // A storage ID can also be in a stack on the other desktop. Keep the
    // destination's stack slot when grouping and release a removed source.
    for (auto& wrapper : widgets_)
    {
        if (wrapper.type != DesktopWidgetType::LuaStack) continue;
        std::erase(wrapper.childWidgetIds, sourceId);
        if (action == pair::Action::Merge) continue;
        std::ranges::replace(wrapper.childWidgetIds, targetId, groupId);
        if (wrapper.activeCategoryId == targetId) wrapper.activeCategoryId = groupId;
    }
    snowdesktop::lua_stack::Normalize(widgets_);
    snowdesktop::lua_stack::Dissolve(widgets_);
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    if (action != pair::Action::Merge)
    {
        // Small collections can form a group with a larger minimum span;
        // use the existing placement transaction to resolve its neighbours.
        EnsureNavTabOrder();
        if (targetInDock)
        {
            auto& created = widgets_.back();
            created.gridCell = {kDockPageId, 0, 0};
            dockEntries_.insert(dockEntries_.begin() + static_cast<std::ptrdiff_t>(std::min(dockInsert, dockEntries_.size())),
                {DockEntryTypeForWidget(created.type), groupId, false});
            NormalizeDockRecycleBinPosition();
            LayoutItems();
            RequestLayoutSave();
        }
        else if (nativeGroup)
        {
            ApplyPageMapping();
            LayoutItems();
            RequestLayoutSave();
        }
        else PlaceWidgetWithDisplacement(FindWidgetIndexById(groupId), landing, span, true);
    }
    else
    {
        EnsureNavTabOrder();
        ApplyPageMapping();
        LayoutItems();
        RequestLayoutSave();
    }
    InvalidateRect(hwnd_, nullptr, TRUE);
    return true;
}

snowdesktop::widget_pair_drag::Source DesktopApp::GetWidgetPairDragSource() const
{
    if (!dragSession_.IsActive()) return {};
    return snowdesktop::widget_pair_drag::ResolveSource(
        dragSession_.SourceList(), widgets_, dockEntries_);
}

snowdesktop::widget_pair_drop::Action DesktopApp::ResolveWidgetPairAction(
    const snowdesktop::widget_pair_drag::Source& source, size_t target, int mods, std::wstring& hint) const
{
    namespace pair = snowdesktop::widget_pair_drop;
    auto action = pair::Action::None;
    if (target < widgets_.size())
    {
        const auto type = widgets_[source.widgetIndex].type;
        const auto options = pair::GetOptions(widgets_, source.widgetIndex, target, source.groupId);
        action = pair::ResolveAction(options,
            (mods & MK_CONTROL) != 0, (mods & MK_SHIFT) != 0, (mods & MK_ALT) != 0);
        if ((action == pair::Action::CreateCollectionGroup ||
             action == pair::Action::CreateFileGroup ||
             action == pair::Action::BindCollection ||
             action == pair::Action::CreateLuaStack) &&
            !GetWidgetPairGroupSpan(source.widgetIndex, target, source.groupId))
            action = pair::Action::None;
        if (options.group == pair::Action::BindCollection)
            hint = _LW(type == DesktopWidgetType::Collection ? "app.collection_renderer.bind" : "app.storage_renderer.bind");
        else if (options.group == pair::Action::CreateLuaStack)
            hint = _LW("core.drag.lua_stack_hint");
        else if (action == pair::Action::Merge)
            hint = _LW(type == DesktopWidgetType::Collection
                ? "core.drag.merge_collections" : "core.drag.merge_desktop_files");
        else if (action == pair::Action::CreateCollectionGroup)
            hint = _LW("core.drag.collection_pair_hint");
        else if (action == pair::Action::CreateFileGroup)
            hint = _LW(options.merge ? "core.drag.desktop_files_pair_hint" : "core.drag.file_source_pair_hint");
    }
    return action;
}

bool DesktopApp::UpdateWidgetPairDragHint(POINT point, int mods)
{
    namespace pair = snowdesktop::widget_pair_drop;
    const size_t previousTarget = widgetPairTargetIndex_;
    const auto previousAction = widgetPairAction_;
    const auto source = GetWidgetPairDragSource();
    widgetPairTargetIndex_ = HitTestWidgetPairTarget(point, source.widgetIndex, source.groupId);
    std::wstring hint;
    widgetPairAction_ = ResolveWidgetPairAction(source, widgetPairTargetIndex_, mods, hint);
    if (previousTarget != widgetPairTargetIndex_ || previousAction != widgetPairAction_)
        InvalidateDragStaticScene();
    if (hint.empty()) return false;
    if (widgetPairAction_ != pair::Action::None)
    {
        dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
        SetPageNavHotEdgeHover(0);
        navAutoFlipDir_ = 0;
        navAutoFlipTick_ = 0;
    }
    ShowDragHintWindow(point, hint, widgetPairAction_ != pair::Action::None);
    return true;
}

bool DesktopApp::TryCommitWidgetPairDragDrop(POINT point, int mods)
{
    const auto source = GetWidgetPairDragSource();
    UpdateWidgetPairDragHint(point, mods); // Commit uses the release point and keys.
    if (widgetPairAction_ == snowdesktop::widget_pair_drop::Action::None)
        return false;
    const size_t target = widgetPairTargetIndex_;
    const auto action = widgetPairAction_;
    // End the session before erasing widgets or rebuilding Dock item wrappers.
    EndDragSession();
    HideDragHintWindow();
    if (!CommitWidgetPairDrop(source.widgetIndex, target, action, source.groupId))
        MessageBeep(MB_ICONWARNING);
    return true; // A rejected transaction preserves its Dock or grouped source.
}

void DesktopApp::FinishWidgetGroupTransitions()
{
    // Called only by the outer application pump, after dispatch has released
    // stack-local widget/container references (including Dock input handlers).
    const bool canRestore = !mouseDown_ && !dragSession_.HasContext() &&
        !dragDropController_.IsTransportActive() &&
        widgetAction_ == WidgetAction::None && !renameController_.IsActive() &&
        !HasActiveContextMenuSession() && !reloading_ &&
        !compositionPaintInProgress_;
    if (!widgetGroupTransition_.FinishDispatch(canRestore,
            [this] { DissolveSingleItemWidgetGroups(); })) return;
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        // Rebuild the final content and glass in one paint before the pump
        // flushes DComp. Startup prepares its first frame explicitly below.
        if (!desktopStartupPresentationPending_) UpdateWindow(hwnd_);
    }
}

void DesktopApp::DissolveSingleItemWidgetGroups()
{
    namespace pair = snowdesktop::widget_pair_drop;
    std::vector<std::wstring> candidates;
    for (const auto& widget : widgets_)
        if (pair::ShouldDissolve(widget)) candidates.push_back(widget.id);
    bool changed = false;
    for (const auto& id : candidates)
    {
        const size_t index = FindWidgetIndexById(id);
        if (index >= widgets_.size() || !pair::ShouldDissolve(widgets_[index])) continue;
        const auto& group = widgets_[index];
        const auto stack = snowdesktop::lua_stack::StorageOwner(widgets_, id, false);
        const std::wstring stackId = stack < widgets_.size() ? widgets_[stack].id : L"";
        GridCell landing = stackId.empty() ? group.gridCell : widgets_[stack].gridCell;
        const auto dock = std::find_if(dockEntries_.begin(), dockEntries_.end(),
            [&](const DockEntry& entry) { return IsGroupDockEntryType(entry.type) && entry.reference == id; });
        const bool dockHosted = dock != dockEntries_.end();
        const std::wstring survivingChild = group.childWidgetIds.empty() ? L"" : group.childWidgetIds.front();
        const size_t dockIndex = static_cast<size_t>(std::distance(dockEntries_.begin(), dock));
        if (!group.childWidgetIds.empty() && stackId.empty())
        {
            const size_t child = FindWidgetIndexById(group.childWidgetIds.front());
            if (child >= widgets_.size() || IsDockExclusiveWidgetId(widgets_[child].id)) continue;
            const auto span = group.gridSpan;
            std::unordered_set<std::wstring> used;
            for (size_t i = 0; i < widgets_.size(); ++i)
                if (i != index && i != child && !IsGroupedWidget(widgets_[i]) &&
                    widgets_[i].gridCell.pageId != kDockPageId)
                    snowdesktop::grid_occupancy::MarkWidget(used, widgets_[i]);
            for (const auto& item : items_)
                if (!item.name.empty() && item.gridCell.pageId != kDockPageId && !IsItemInAnyWidget(item))
                    MarkGridArea(used, item.gridCell, item.gridSpan);
            const auto* page = FindGridPage(gridPages_, landing.pageId);
            if (!dockHosted && (!page || !GridAreaFitsPage(*page, landing, span) ||
                    AreGridSlotsMarked(used, landing, span)) &&
                !FindDockReturnCell(used, landing.pageId, 0, span, landing))
                continue;
        }
        if (GetOpenPopupWidget())
        {
            CloseCollectionPopup();
            FinalizeCloseCollectionPopup();
        }
        if (pair::Dissolve(widgets_, index, landing))
        {
            for (auto& wrapper : widgets_)
            {
                if (wrapper.type != DesktopWidgetType::LuaStack) continue;
                if (survivingChild.empty()) std::erase(wrapper.childWidgetIds, id);
                else std::ranges::replace(wrapper.childWidgetIds, id, survivingChild);
                if (wrapper.activeCategoryId == id) wrapper.activeCategoryId = survivingChild;
            }
            snowdesktop::lua_stack::Normalize(widgets_);
            snowdesktop::lua_stack::Dissolve(widgets_);
            if (dockHosted)
            {
                const size_t child = FindWidgetIndexById(survivingChild);
                if (child < widgets_.size())
                    dockEntries_[dockIndex] = { DockEntryTypeForWidget(widgets_[child].type), survivingChild, false };
                else
                    dockEntries_.erase(dockEntries_.begin() + static_cast<std::ptrdiff_t>(dockIndex));
                NormalizeDockRecycleBinPosition();
            }
            changed = true;
        }
    }
    if (!changed) return;
    mouseDownWidgetIndex_ = static_cast<size_t>(-1);
    keyboardNavInsideWidget_ = false;
    keyboardNavWidgetIndex_ = static_cast<size_t>(-1);
    EnsureNavTabOrder();
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

size_t DesktopApp::HitTestCollectionGroupIndex(
    POINT point, size_t excludeWidgetIndex) const
{
    if (IsPointOccludedByOpenPopup(point))
    {
        auto* group = GetGroupPopupView();
        const RECT frame = group ? group->GetFrameRect() : RECT{};
        return group && group->GetWidgetData()->type == DesktopWidgetType::CollectionGroup &&
                popupWidgetIndex_ != excludeWidgetIndex && PtInRect(&frame, point)
            ? popupWidgetIndex_ : static_cast<size_t>(-1);
    }
    if (auto* dock = GetDockContainerAtPoint(point))
        if (auto* item = dock->EntryAtPoint(point); item && item->GetEntryType() == DockEntryType::CollectionGroup)
        {
            RECT center = item->GetBounds();
            InflateRect(&center, -16, -10);
            if (PtInRect(&center, point)) return FindWidgetIndexById(item->GetReference());
        }
    for (size_t i = widgets_.size(); i-- > 0;)
    {
        if (i == excludeWidgetIndex ||
            widgets_[i].type != DesktopWidgetType::CollectionGroup)
            continue;
        const auto* popup = popupWidgetIndex_ == i ? GetGroupPopupView() : nullptr;
        const RECT bounds = popup ? popup->GetFrameRect() : GetWidgetPlacementTargetRect(widgets_[i]);
        if (!IsRectEmptyRect(bounds) && PtInRect(&bounds, point))
            return i;
    }
    return static_cast<size_t>(-1);
}

size_t DesktopApp::HitTestFileGroupIndex(
    POINT point, size_t excludeWidgetIndex) const
{
    if (IsPointOccludedByOpenPopup(point))
    {
        auto* group = GetGroupPopupView();
        const RECT frame = group ? group->GetFrameRect() : RECT{};
        return group && group->GetWidgetData()->type == DesktopWidgetType::FileGroup &&
                popupWidgetIndex_ != excludeWidgetIndex && PtInRect(&frame, point)
            ? popupWidgetIndex_ : static_cast<size_t>(-1);
    }
    if (auto* dock = GetDockContainerAtPoint(point))
        if (auto* item = dock->EntryAtPoint(point); item && item->GetEntryType() == DockEntryType::FileGroup)
        {
            RECT center = item->GetBounds();
            InflateRect(&center, -16, -10);
            if (PtInRect(&center, point)) return FindWidgetIndexById(item->GetReference());
        }
    for (size_t i = widgets_.size(); i-- > 0;)
    {
        if (i == excludeWidgetIndex ||
            widgets_[i].type != DesktopWidgetType::FileGroup)
            continue;
        const auto* popup = popupWidgetIndex_ == i ? GetGroupPopupView() : nullptr;
        const RECT bounds = popup ? popup->GetFrameRect() : GetWidgetPlacementTargetRect(widgets_[i]);
        if (!IsRectEmptyRect(bounds) && PtInRect(&bounds, point))
            return i;
    }
    return static_cast<size_t>(-1);
}

bool DesktopApp::AddWidgetToFileGroup(
    size_t childIndex, size_t groupIndex, size_t insertIndex)
{
    if (childIndex >= widgets_.size() ||
        groupIndex >= widgets_.size() ||
        childIndex == groupIndex ||
        widgets_[groupIndex].type != DesktopWidgetType::FileGroup)
        return false;
    const DesktopWidgetType childType = widgets_[childIndex].type;
    const auto childKind =
        childType == DesktopWidgetType::FileCategories
            ? snowdesktop::collection_group_rules::
                FileGroupChildKind::DesktopFileCategories
            : (childType ==
                    DesktopWidgetType::FolderMapping
                ? snowdesktop::collection_group_rules::
                    FileGroupChildKind::FolderMapping
                : snowdesktop::collection_group_rules::
                    FileGroupChildKind::Collection);
    if (!snowdesktop::collection_group_rules::
            AcceptsFileGroupChild(childKind))
        return false;

    const std::wstring childId = widgets_[childIndex].id;
    for (auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::FileGroup) continue;
        std::erase(widget.childWidgetIds, childId);
        if (widget.activeCategoryId == childId)
            widget.activeCategoryId =
                widget.childWidgetIds.empty()
                    ? L""
                    : widget.childWidgetIds.front();
    }

    DesktopWidget& group = widgets_[groupIndex];
    if (insertIndex == static_cast<size_t>(-1))
        insertIndex = group.childWidgetIds.size();
    insertIndex = std::min(insertIndex, group.childWidgetIds.size());
    group.childWidgetIds.insert(
        group.childWidgetIds.begin() +
            static_cast<std::ptrdiff_t>(insertIndex),
        childId);
    if (group.activeCategoryId.empty())
        group.activeCategoryId = childId;
    widgets_[childIndex].selected = false;
    group.scrollOffset = 0;
    EnsureNavTabOrder();
    LayoutItems();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, TRUE);
    return true;
}

DropReceipt DesktopApp::DropDesktopWidgetIconsIntoGroup(WidgetContainer* group, const ItemDrop& drop)
{
    if (!group || !group->GetWidgetData() || !IsGroupWidgetType(group->GetWidgetData()->type)) return {};
    const std::wstring groupId = group->GetWidgetData()->id;
    const auto groupType = group->GetWidgetData()->type;
    const auto insertIndex = drop.preview.groupInsertIndex;
    const auto eligible = snowdesktop::desktop_widget_icon_drop::Filter(drop.sources,
        snowdesktop::slot_contract::SurfaceForWidgetType(groupType), drop.modifiers);
    std::vector<std::wstring> movingIds;
    for (const auto& entry : eligible.entries)
    {
        if (!entry.desktopWidgetIcon) continue;
        const size_t index = FindWidgetIndexById(entry.widgetId);
        if (index >= widgets_.size() || widgets_[index].type != *entry.widgetType ||
            !snowdesktop::single_cell_widget::IsIconMode(widgets_[index]) || IsGroupedWidget(widgets_[index]) ||
            widgets_[index].id == groupId) continue;
        if (std::find(movingIds.begin(), movingIds.end(), entry.widgetId) == movingIds.end())
            movingIds.push_back(entry.widgetId);
    }
    const auto files = drop.sources.WithoutDesktopWidgetIcons();
    const auto& filePreview = drop.preview;
    if ((!movingIds.empty() && !drop.Allows(DropAction::Move)) ||
        (!files.Empty() && !drop.Allows(filePreview.action))) return {};
    if (movingIds.empty())
        return DropReceipt::Submitted(!files.Empty() && ExecuteDropPipeline(files, filePreview), filePreview.action);

    // File submission can rebuild containers or create an empty group's first
    // source. Retain IDs only across that boundary; never reuse Item/Slot pointers.
    EndDragSession();
    DropReceipt submittedFiles;
    if (!files.Empty() && !filePreview.Empty())
    {
        submittedFiles = DropReceipt::Submitted(ExecuteDropPipeline(files, filePreview), filePreview.action);
        if (!submittedFiles.action) return {};
    }
    const size_t targetIndex = FindWidgetIndexById(groupId);
    if (targetIndex >= widgets_.size() || widgets_[targetIndex].type != groupType) return submittedFiles;
    std::vector<std::unique_ptr<Widget>> wrappers;
    std::vector<Item*> members;
    for (const auto& id : movingIds)
    {
        const size_t index = FindWidgetIndexById(id);
        if (index >= widgets_.size() || IsGroupedWidget(widgets_[index]) ||
            !snowdesktop::single_cell_widget::IsIconMode(widgets_[index])) return submittedFiles;
        wrappers.push_back(std::make_unique<Widget>(&widgets_[index], this));
        members.push_back(wrappers.back().get());
    }
    return MoveWidgetSourcesToGroup(members, targetIndex, insertIndex, drop.sources.dropSelectionRevision)
        ? DropReceipt{DropAction::Move} : submittedFiles;
}

bool DesktopApp::MoveWidgetSourcesToGroup(
    const std::vector<Item*>& sourceItems, size_t groupIndex, size_t insertIndex,
    std::optional<std::uint64_t> selectionRevision)
{
    if (sourceItems.empty() ||
        groupIndex >= widgets_.size() ||
        !IsGroupWidgetType(widgets_[groupIndex].type))
        return false;

    const auto groupType = widgets_[groupIndex].type;
    const auto acceptsChild = [groupType](DesktopWidgetType type) {
        return snowdesktop::widget_group_drop::AcceptsChild(groupType, type);
    };

    std::vector<std::wstring> movingIds;
    for (Item* source : sourceItems)
    {
        std::wstring id;
        if (auto* dockItem =
                dynamic_cast<DockEntryItem*>(source))
        {
            id = dockItem->GetReference();
        }
        else if (auto* groupEntry =
                     dynamic_cast<
                         FileGroupEntryItem*>(
                         source))
        {
            id = groupEntry->GetChildWidgetId();
        }
        else if (auto* collectionEntry = dynamic_cast<CollectionGroupEntryItem*>(source))
        {
            id = collectionEntry->GetCollectionId();
        }
        else if (auto* widget =
                     dynamic_cast<Widget*>(source))
        {
            DesktopWidget* data =
                widget->GetWidgetData();
            if (!data || !acceptsChild(data->type))
                return false;
            id = data->id;
        }
        else
        {
            return false;
        }

        const size_t childIndex =
            FindWidgetIndexById(id);
        if (childIndex >= widgets_.size() ||
            !acceptsChild(widgets_[childIndex].type))
            return false;
        if (const auto* dockItem = dynamic_cast<DockEntryItem*>(source);
            dockItem && dockItem->GetEntryType() != DockEntryTypeForWidget(widgets_[childIndex].type))
            return false;
        if (std::find(
                movingIds.begin(),
                movingIds.end(), id) ==
            movingIds.end())
            movingIds.push_back(
                std::move(id));
    }
    if (movingIds.empty())
        return false;

    if (!snowdesktop::widget_group_drop::Apply(widgets_, dockEntries_, groupIndex, movingIds, insertIndex))
        return false;
    if (BeginDropResultSelection(selectionRevision))
        for (const auto& id : movingIds)
        {
            const auto index = FindWidgetIndexById(id);
            if (index < widgets_.size()) widgets_[index].selected = true;
        }

    NormalizeDockRecycleBinPosition();
    RefreshCollectedKeysCache();
    EnsureNavTabOrder();
    LayoutItems();
    RequestLayoutSave();
    InvalidateDragStaticScene();
    InvalidateRect(hwnd_, nullptr, TRUE);
    return true;
}

bool DesktopApp::ReleaseWidgetFromFileGroup(
    const std::wstring& childId, GridCell preferredCell)
{
    using namespace snowdesktop::widget_group_drop;
    return Release(widgets_, childId, DesktopWidgetType::FileGroup,
        [&](size_t childIndex, size_t) -> std::optional<ReleasePlacement> {
            std::unordered_set<std::wstring> usedSlots;
            GridSpan span{};
            const auto cell = FindFileGroupReleaseLanding(childIndex, preferredCell, usedSlots, &span);
            return cell ? std::make_optional(ReleasePlacement{*cell, span}) : std::nullopt;
        });
}
std::optional<GridCell> DesktopApp::FindFileGroupReleaseLanding(
    size_t childIndex, GridCell preferredCell,
    std::unordered_set<std::wstring>& usedSlots,
    GridSpan* outSpan) const
{
    if (childIndex >= widgets_.size()) return std::nullopt;
    const DesktopWidget& child = widgets_[childIndex];

    const size_t groupIndex = FindFileGroupIndexForChild(child.id);
    const GridCell fallback = groupIndex < widgets_.size() ? widgets_[groupIndex].gridCell : GridCell{};
    if (usedSlots.empty())
    {
        for (size_t i = 0; i < widgets_.size(); ++i)
        {
            if (i == childIndex || IsGroupedWidget(widgets_[i]))
                continue;
            snowdesktop::grid_occupancy::MarkWidget(usedSlots, widgets_[i]);
        }
        for (const auto& item : items_)
        {
            if (item.name.empty() || IsItemInAnyWidget(item)) continue;
            MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
        }
    }

    const auto placement = snowdesktop::widget_group_drop::PlanRelease(child, preferredCell,
        fallback, gridPages_, usedSlots, false,
        [&](const auto& widget, GridSpan span, int columns, int rows) {
            const auto clamped = ClampWidgetGridSpan(widget, span, columns, rows);
            if (outSpan) *outSpan = clamped;
            return clamped;
        }, [&](auto span, auto& slots, auto& cell, const auto& page, int start) {
            return TryFindFreeCell(span, slots, cell, page, start);
        });
    return placement ? std::optional<GridCell>(placement->cell) : std::nullopt;
}
bool DesktopApp::AddCollectionToGroup(
    size_t collectionIndex, size_t groupIndex, size_t insertIndex)
{
    if (collectionIndex >= widgets_.size() ||
        groupIndex >= widgets_.size() ||
        collectionIndex == groupIndex ||
        widgets_[collectionIndex].type != DesktopWidgetType::Collection ||
        widgets_[groupIndex].type != DesktopWidgetType::CollectionGroup)
        return false;

    const std::wstring collectionId = widgets_[collectionIndex].id;
    for (auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::CollectionGroup) continue;
        std::erase(widget.childWidgetIds, collectionId);
        if (widget.activeCategoryId == collectionId)
            widget.activeCategoryId =
                widget.childWidgetIds.empty()
                    ? L""
                    : widget.childWidgetIds.front();
    }

    DesktopWidget& group = widgets_[groupIndex];
    if (insertIndex == static_cast<size_t>(-1))
        insertIndex = group.childWidgetIds.size();
    insertIndex = std::min(insertIndex, group.childWidgetIds.size());
    group.childWidgetIds.insert(
        group.childWidgetIds.begin() +
            static_cast<std::ptrdiff_t>(insertIndex),
        collectionId);
    if (group.activeCategoryId.empty())
        group.activeCategoryId = collectionId;

    std::erase_if(dockEntries_, [&](const DockEntry& entry) {
        return entry.type == DockEntryType::Collection &&
            entry.reference == collectionId;
    });
    if (popupWidgetIndex_ == collectionIndex)
        CloseCollectionPopup();
    widgets_[collectionIndex].selected = false;
    group.scrollOffset = std::clamp(
        group.scrollOffset, 0, INT_MAX);
    EnsureNavTabOrder();
    LayoutItems();
    RequestLayoutSave();
    InvalidateRect(hwnd_, nullptr, TRUE);
    return true;
}

bool DesktopApp::ReleaseCollectionFromGroup(
    const std::wstring& collectionId, GridCell preferredCell)
{
    using namespace snowdesktop::widget_group_drop;
    return Release(widgets_, collectionId, DesktopWidgetType::CollectionGroup,
        [&](size_t childIndex, size_t groupIndex) {
            std::unordered_set<std::wstring> usedSlots;
            for (size_t index = 0; index < widgets_.size(); ++index)
                if (index != childIndex && !IsGroupedWidget(widgets_[index]))
                    snowdesktop::grid_occupancy::MarkWidget(usedSlots, widgets_[index]);
            for (const auto& item : items_)
                if (!item.name.empty() && !IsItemInAnyWidget(item))
                    MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
            return PlanRelease(widgets_[childIndex], preferredCell, widgets_[groupIndex].gridCell,
                gridPages_, usedSlots, true,
                [&](const auto& child, auto span, int columns, int rows) {
                    return ClampWidgetGridSpan(child, span, columns, rows);
                }, [&](auto span, auto& slots, auto& cell, const auto& page, int start) {
                    return TryFindFreeCell(span, slots, cell, page, start);
                });
        });
}

void DesktopApp::ReleaseCollectionGroupChildren(size_t groupIndex)
{
    if (groupIndex >= widgets_.size() ||
        widgets_[groupIndex].type != DesktopWidgetType::CollectionGroup)
        return;

    DesktopWidget& group = widgets_[groupIndex];
    const std::vector<std::wstring> childIds =
        snowdesktop::collection_group_rules::
            TakeAllForRelease(
                group.childWidgetIds,
                group.activeCategoryId);

    std::unordered_set<std::wstring> childSet(
        childIds.begin(), childIds.end());
    std::unordered_set<std::wstring> usedSlots;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (i == groupIndex ||
            childSet.contains(widgets_[i].id) ||
            IsGroupedWidget(widgets_[i]))
            continue;
        snowdesktop::grid_occupancy::MarkWidget(usedSlots, widgets_[i]);
    }
    for (const auto& item : items_)
    {
        if (item.name.empty() || IsItemInAnyWidget(item)) continue;
        MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
    }

    const std::wstring preferredPage = group.gridCell.pageId;
    int startSlot = SlotFromCell(gridPages_, group.gridCell);
    for (const auto& childId : childIds)
    {
        const size_t childIndex = FindWidgetIndexById(childId);
        if (childIndex >= widgets_.size() ||
            widgets_[childIndex].type != DesktopWidgetType::Collection)
            continue;
        DesktopWidget& child = widgets_[childIndex];
        GridCell landing;
        if (!TryFindFreeCell(child.gridSpan, usedSlots, landing,
            preferredPage, startSlot) &&
            !TryFindFreeCell(child.gridSpan, usedSlots, landing, L"", 0) &&
            !FindDockReturnCell(
                usedSlots, preferredPage, startSlot,
                child.gridSpan, landing))
            continue;
        child.gridCell = landing;
        child.selected = false;
        MarkGridArea(usedSlots, landing, child.gridSpan);
        startSlot = FindGridPage(gridPages_, landing.pageId)
            ? SlotFromCell(gridPages_, landing) + 1
            : 0;
    }
}

void DesktopApp::ReleaseFileGroupChildren(size_t groupIndex)
{
    if (groupIndex >= widgets_.size() ||
        widgets_[groupIndex].type != DesktopWidgetType::FileGroup)
        return;

    DesktopWidget& group = widgets_[groupIndex];
    const std::vector<std::wstring> childIds =
        snowdesktop::collection_group_rules::
            TakeAllForRelease(
                group.childWidgetIds,
                group.activeCategoryId);

    std::unordered_set<std::wstring> childSet(
        childIds.begin(), childIds.end());
    std::unordered_set<std::wstring> usedSlots;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (i == groupIndex ||
            childSet.contains(widgets_[i].id) ||
            IsGroupedWidget(widgets_[i]))
            continue;
        snowdesktop::grid_occupancy::MarkWidget(usedSlots, widgets_[i]);
    }
    for (const auto& item : items_)
    {
        if (item.name.empty() || IsItemInAnyWidget(item)) continue;
        MarkGridArea(usedSlots, item.gridCell, item.gridSpan);
    }

    const std::wstring preferredPage = group.gridCell.pageId;
    int startSlot = SlotFromCell(gridPages_, group.gridCell);
    for (const auto& childId : childIds)
    {
        const size_t childIndex = FindWidgetIndexById(childId);
        if (childIndex >= widgets_.size())
            continue;
        DesktopWidget& child = widgets_[childIndex];
        if (child.type != DesktopWidgetType::FileCategories &&
            child.type != DesktopWidgetType::FolderMapping)
            continue;
        GridCell landing;
        if (!TryFindFreeCell(
                child.gridSpan, usedSlots, landing,
                preferredPage, startSlot) &&
            !TryFindFreeCell(
                child.gridSpan, usedSlots, landing, L"", 0) &&
            !FindDockReturnCell(
                usedSlots, preferredPage, startSlot,
                child.gridSpan, landing))
            continue;
        child.gridCell = landing;
        child.selected = false;
        MarkGridArea(usedSlots, landing, child.gridSpan);
        startSlot = FindGridPage(
                gridPages_, landing.pageId)
            ? SlotFromCell(gridPages_, landing) + 1
            : 0;
    }
}

void DesktopApp::ReleaseDesktopItemsFromWidget(
    size_t widgetIndex)
{
    if (widgetIndex >= widgets_.size())
        return;

    const DesktopWidget& source = widgets_[widgetIndex];
    if (source.type != DesktopWidgetType::Collection &&
        source.type != DesktopWidgetType::FileCategories &&
        source.type != DesktopWidgetType::FolderMapping)
        return;

    std::vector<std::wstring> claimedKeys;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (i == widgetIndex) continue;
        if (widgets_[i].type == DesktopWidgetType::FolderMapping) continue;
        for (const auto& key : widgets_[i].itemKeys)
        {
            if (!key.empty())
                claimedKeys.push_back(
                    ToUpperInvariant(key));
        }
    }
    for (const auto& entry : dockEntries_)
    {
        if (entry.type ==
                DockEntryType::DesktopItem &&
            !entry.keepOnDesktop &&
            !entry.reference.empty())
        {
            claimedKeys.push_back(
                ToUpperInvariant(entry.reference));
        }
    }
    for (const auto& item : items_)
        if (snowdesktop::folder_mapping_visibility::HasMappingForItem(
                item, widgets_, source.id))
            claimedKeys.push_back(ToUpperInvariant(item.layoutKey));

    std::vector<std::wstring> sourceKeys;
    if (source.type == DesktopWidgetType::FolderMapping)
    {
        for (const auto& item : items_)
            if (snowdesktop::folder_mapping_visibility::IsSourceFolder(
                    item, source.sourceFolderPath) ||
                snowdesktop::folder_mapping_visibility::EqualInsensitive(
                    item.layoutKey, source.sourceDesktopItemKey))
                sourceKeys.push_back(ToUpperInvariant(item.layoutKey));
    }
    else
    {
        sourceKeys.reserve(source.itemKeys.size());
        for (const auto& key : source.itemKeys)
            sourceKeys.push_back(ToUpperInvariant(key));
    }
    const std::vector<std::wstring> releasedKeys =
        snowdesktop::collection_group_rules::
            ClaimUniqueAllowedItems(
                sourceKeys, claimedKeys,
                [](const std::wstring& key) {
                    return !key.empty();
                });
    if (releasedKeys.empty())
        return;

    std::unordered_set<std::wstring> releasedSet(
        releasedKeys.begin(), releasedKeys.end());
    std::unordered_set<std::wstring> usedSlots;
    for (size_t i = 0; i < widgets_.size(); ++i)
    {
        if (i == widgetIndex ||
            IsGroupedWidget(widgets_[i]))
            continue;
        snowdesktop::grid_occupancy::MarkWidget(usedSlots, widgets_[i]);
    }
    for (const auto& item : items_)
    {
        if (item.name.empty() ||
            releasedSet.contains(
                ToUpperInvariant(item.layoutKey)) ||
            IsItemInAnyWidget(item) ||
            item.gridCell.pageId ==
                kDockPageId)
            continue;
        MarkGridArea(
            usedSlots, item.gridCell,
            item.gridSpan);
    }

    GridCell preferredCell = source.gridCell;
    if (source.type ==
            DesktopWidgetType::Collection)
    {
        const size_t groupIndex =
            FindCollectionGroupIndexForChild(
                source.id);
        if (groupIndex < widgets_.size())
            preferredCell =
                widgets_[groupIndex].gridCell;
    }
    else
    {
        const size_t groupIndex =
            FindFileGroupIndexForChild(source.id);
        if (groupIndex < widgets_.size())
            preferredCell =
                widgets_[groupIndex].gridCell;
    }

    auto isKnownPage =
        [&](const std::wstring& pageId) {
            return !pageId.empty() &&
                pageId != kDockPageId &&
                (FindGridPage(
                     gridPages_, pageId) !=
                     nullptr ||
                 (savedPageColumns_.contains(pageId) &&
                  savedPageRows_.contains(pageId)));
        };
    if (!isKnownPage(preferredCell.pageId))
    {
        const GridPage* firstPage =
            GetFirstPageGridPage();
        if (!firstPage) return;
        preferredCell = {
            firstPage->id, 0, 0
        };
    }

    auto slotForCell =
        [&](const GridCell& cell) {
            int rows = 1;
            if (const GridPage* page =
                    FindGridPage(
                        gridPages_, cell.pageId))
                rows = std::max(1, page->rows);
            else if (const auto it =
                         savedPageRows_.find(
                             cell.pageId);
                     it != savedPageRows_.end())
                rows = std::max(1, it->second);
            return std::max(0, cell.column) *
                    rows +
                std::max(0, cell.row);
        };

    const auto sourcePositionFits = [&](const DesktopItem& item) {
        if (!isKnownPage(item.gridCell.pageId)) return false;
        if (const GridPage* page = FindGridPage(gridPages_, item.gridCell.pageId))
            return GridAreaFitsPage(*page, item.gridCell, item.gridSpan);
        return item.gridCell.column >= 0 && item.gridCell.row >= 0 &&
            item.gridCell.column + item.gridSpan.columns <= savedPageColumns_.at(item.gridCell.pageId) &&
            item.gridCell.row + item.gridSpan.rows <= savedPageRows_.at(item.gridCell.pageId);
    };

    std::wstring preferredPage =
        preferredCell.pageId;
    int startSlot = slotForCell(preferredCell);
    for (const auto& key : releasedKeys)
    {
        const size_t itemIndex =
            FindItemIndexByKey(key);
        if (itemIndex >= items_.size())
            continue;

        DesktopItem& item = items_[itemIndex];
        item.gridSpan.columns =
            std::max(1, item.gridSpan.columns);
        item.gridSpan.rows =
            std::max(1, item.gridSpan.rows);

        GridCell landing;
        // Prefer the saved source-folder position if it is still free. The
        // mapping itself is excluded above, so its old cells can be reused.
        if (source.type == DesktopWidgetType::FolderMapping &&
            sourcePositionFits(item) &&
            !AreGridSlotsMarked(usedSlots, item.gridCell, item.gridSpan))
            landing = item.gridCell;
        else if (!FindDockReturnCell(
                usedSlots, preferredPage,
                startSlot, item.gridSpan,
                landing))
            continue;

        item.gridCell = landing;
        item.slot = slotForCell(landing);
        item.selected = false;
        MarkGridArea(
            usedSlots, landing, item.gridSpan);
        preferredPage = landing.pageId;
        startSlot = item.slot + 1;
    }
}

/**
 * @brief 在右键菜单位置添加桌面文件分类组件。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::AddFileCategoryWidgetAt(POINT screenPoint)
{
    ApplyWidgetPreviewSettings(screenPoint, snowdesktop::NativeWidgetCreationDefaults(
        snowdesktop::component_preview::ApplyKind::FileCategories));
}

/**
 * @brief 在右键菜单位置添加文件夹映射组件（弹出文件夹选择对话框）。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::AddFolderMappingWidgetAt(POINT screenPoint)
{
    ApplyWidgetPreviewSettings(screenPoint, snowdesktop::NativeWidgetCreationDefaults(
        snowdesktop::component_preview::ApplyKind::FolderMapping));
}



/**
 * @brief 将组件放置到指定网格位置，并重新安置被挤占的桌面项。
 * @param widgetIndex 组件索引。
 * @param targetCell 目标单元格。
 * @param targetSpan 目标跨度。
 * @param isMove 是否为移动操作（而非缩放）。
 */
