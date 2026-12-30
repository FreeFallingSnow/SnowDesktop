#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "widgets/collection_renderer_binding.h"
#include "widgets/collection_renderer_drop_target.h"
#include "widgets/lua_stack.h"
#include "widget/runtime/widget_engine.h"
#include "widget/runtime/widget_instance_manifest.h"
#include "layout/widget_displacement.h"
#include "layout/grid_occupancy.h"
#include "common/utils.h"
#include "app/dock/persistent_dock_host.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "settings/animation_settings.h"
#include "widgets/lua_logical_slot.h"
#include "desktop/folder_mapping_visibility_rules.h"

// Desktop-item layout and container rebuild.

void DesktopApp::LayoutItems()
{
    ++layoutPassRevision_;
    for (auto& widget : widgets_)
        widget.projectedStorageSpan = {0, 0};
    snowdesktop::startup_diagnostics::Scope startup(L"LayoutItems");
    RefreshCollectedKeysCache();
    // Guide is a temporary empty-page placeholder. Do not mutate the model
    // during a live drag preview; the committed layout pass removes it once
    // another visible item or standalone widget actually occupies the page.
    if (!dragSession_.IsActive() && widgetAction_ == WidgetAction::None && !barWidgetPointer_.dragging)
        RemoveRedundantGuideWidgets();

    for (auto& item : items_)
    {
        if (item.name.empty()) { item.bounds = {}; continue; }
        if (IsItemInAnyWidget(item) &&
            !snowdesktop::folder_mapping_visibility::HasExplicitOwner(item, widgets_, dockEntries_))
        {
            item.bounds = {};
            continue;
        }
        if (!gridPages_.empty() && item.gridCell.pageId.empty())
        {
            const GridPage* firstPage = GetFirstPageGridPage();
            if (firstPage) item.gridCell.pageId = firstPage->id;
        }
        auto* page = FindGridPage(gridPages_, item.gridCell.pageId);
        if (page)
        {
            const bool stored = snowdesktop::folder_mapping_visibility::HasExplicitOwner(item, widgets_, dockEntries_) ||
                item.gridCell.pageId == kDockPageId;
            if (item.largeIcon && stored) item.gridSpan = {1, 1};
            else if (item.largeIcon)
            {
                const GridSpan desired{std::clamp(item.largeIcon->columns, 1, page->columns),
                    std::clamp(item.largeIcon->rows, 1, page->rows)};
                GridCell anchor = item.gridCell;
                anchor.column = std::clamp(anchor.column, 0, page->columns - desired.columns);
                anchor.row = std::clamp(anchor.row, 0, page->rows - desired.rows);
                std::unordered_set<std::wstring> occupied;
                for (const auto& other : items_)
                    if (&other != &item && !IsItemInAnyWidget(other))
                        MarkGridArea(occupied, other.gridCell, other.gridSpan);
                for (const auto& widget : widgets_)
                    if (!IsGroupedWidget(widget) && !widget.barPlacement.ReplacesDesktop())
                        snowdesktop::grid_occupancy::MarkWidget(occupied, widget);
                if (!AreGridSlotsMarked(occupied, anchor, desired))
                {
                    item.gridSpan = desired;
                    item.gridCell = std::move(anchor);
                }
            }
            item.gridSpan.columns = std::clamp(item.gridSpan.columns, 1, std::max(1, page->columns));
            item.gridSpan.rows    = std::clamp(item.gridSpan.rows,    1, std::max(1, page->rows));
            item.gridCell.column  = std::clamp(item.gridCell.column,  0, std::max(0, page->columns - item.gridSpan.columns));
            item.gridCell.row     = std::clamp(item.gridCell.row,     0, std::max(0, page->rows    - item.gridSpan.rows));
        }
        item.slot   = SlotFromCell(gridPages_, item.gridCell);
        item.bounds = GetGridRect(gridPages_, item.gridCell, item.gridSpan);
    }

    snowdesktop::lua_stack::Normalize(widgets_);
    snowdesktop::lua_stack::Dissolve(widgets_);
    for (auto& widget : widgets_)
        if (widget.type == DesktopWidgetType::LuaStack) ConfigureWidgetGridLimits(widget);

    // If a package instance was removed externally, the collection returns to its native appearance.
    for (auto& collection : widgets_) if (collection.HasCollectionRenderer())
    {
        const auto index = FindWidgetIndexById(collection.collectionRendererId);
        if (index >= widgets_.size() || !widgets_[index].collectionRenderer ||
            snowdesktop::collection_renderer::Owner(widgets_, collection.collectionRendererId) != FindWidgetIndexById(collection.id))
            collection.collectionRendererId.clear();
    }

    // Layout widgets
    for (auto& widget : widgets_)
    {
        if (IsGroupedWidget(widget) || widget.barPlacement.ReplacesDesktop())
        {
            widget.bounds = {};
            widget.cellScale = 1.0f;
            continue;
        }
        if (!gridPages_.empty() && widget.gridCell.pageId.empty())
        {
            const GridPage* firstPage = GetFirstPageGridPage();
            if (firstPage) widget.gridCell.pageId = firstPage->id;
        }
        const GridPage* page = FindGridPage(gridPages_, widget.gridCell.pageId);
        if (page)
        {
            // Preserve unsupported Lua sizes as placeholders, including members
            // just detached from a stack. Placement already reserved this span.
            if (!IsLuaDesktopSurface(widget) || snowdesktop::lua_stack::Supports(widget, widget.gridSpan))
            {
                // Stack limits were resolved above for this layout pass.
                widget.gridSpan = snowdesktop::widget_displacement::ClampSpan(
                    widget, widget.gridSpan, page->columns, page->rows);
            }
            widget.gridCell.column  = std::clamp(widget.gridCell.column,  0, std::max(0, page->columns - widget.gridSpan.columns));
            widget.gridCell.row     = std::clamp(widget.gridCell.row,     0, std::max(0, page->rows    - widget.gridSpan.rows));
            widget.cellScale = GetGridPageCuScale(*page);
        }
        else
            widget.cellScale = 1.0f;
        widget.bounds = GetGridRect(gridPages_, widget.gridCell, widget.gridSpan);
    }

    // A monitor/grid resize can clamp several anchors into the same cells.
    // Resolve that collision using the existing overflow-page placement path;
    // never perform this automatic adaptation during a live drag preview.
    bool largeIconCollision = false;
    if (!dragSession_.IsActive())
        for (const auto& item : items_)
        {
            if (!item.largeIcon || IsItemInAnyWidget(item) || !FindGridPage(gridPages_, item.gridCell.pageId)) continue;
            std::unordered_set<std::wstring> occupied;
            for (const auto& other : items_)
                if (&other != &item && !IsItemInAnyWidget(other)) MarkGridArea(occupied, other.gridCell, other.gridSpan);
            for (const auto& widget : widgets_)
                if (!IsGroupedWidget(widget) && !widget.barPlacement.ReplacesDesktop())
                        snowdesktop::grid_occupancy::MarkWidget(occupied, widget);
            if (AreGridSlotsMarked(occupied, item.gridCell, item.gridSpan)) { largeIconCollision = true; break; }
        }
    if (largeIconCollision)
    {
        RelayoutDisplacedItems();
        for (auto& item : items_)
        {
            item.slot = SlotFromCell(gridPages_, item.gridCell);
            item.bounds = GetGridRect(gridPages_, item.gridCell, item.gridSpan);
        }
        for (auto& widget : widgets_)
            widget.bounds = IsGroupedWidget(widget) || widget.barPlacement.ReplacesDesktop() ?
                RECT{} : GetGridRect(gridPages_, widget.gridCell, widget.gridSpan);
    }
    RebuildContainersAndItems();
}

/**
 * @brief 重建容器和项目对象层次结构（DesktopGrid、DesktopIcon、WidgetContainer 等）。
 *
 * 根据 items_ 和 widgets_ 数据重建运行时的 Container 和 Item 对象，
 * 并重新绑定拖拽源。
 */
void DesktopApp::SyncBarWidgetRuntime()
{
    if (!widgetEngine_) return;
    const bool statusAvailable = !BarWidgetMonitors(false).empty();
    const bool dockAvailable = !gameMode_.dockMasked && !BarWidgetMonitors(true).empty();
    for (const auto& widget : widgets_)
    {
        if (widget.HasCollectionRenderer())
            widgetEngine_->SetWidgetSamplingPaused(widget.collectionRendererId, gameMode_.active);
        if (widget.type != DesktopWidgetType::LuaScript) continue;
        const auto dockOwner = snowdesktop::lua_stack::DockOwner(widgets_, widget.id);
        const bool dockMember = dockOwner < widgets_.size();
        const bool dock = dockMember ? ResolveLuaWidgetContent(&widgets_[dockOwner]) == &widget :
            snowdesktop::IsDockWidgetPosition(widget.barPlacement.position);
        const bool status = widget.barPlacement.OnStatus();
        if ((!status && !dock && !dockMember) || widgetEngine_->EnsureWidgetLoaded(widget.id, widget.packageId))
        {
            bool statusVisible = status && statusAvailable;
            if (statusVisible && gameMode_.informationMasked)
            {
                const auto presentation = widgetEngine_->GetBarPresentation(widget.id);
                statusVisible = widget.barPlacement.position != snowdesktop::WidgetBarPosition::StatusMixed &&
                    (!presentation || !presentation->statusContent);
            }
            const bool visible = statusVisible || (dock && dockAvailable);
            widgetEngine_->SetWidgetBarVisible(widget.id, visible);
            widgetEngine_->SetWidgetSamplingPaused(widget.id, gameMode_.active && !visible);
        }
        if (widget.barPlacement.Native()) continue;
        if ((dockMember && !widget.barPlacement.shortcut) || widget.barPlacement.ReplacesDesktop())
            widgetEngine_->SetWidgetDesktopVisible(widget.id, false);
    }
    RefreshNativeWidgets();
}

void DesktopApp::RebuildContainersAndItems()
{
    CancelRenameClick();
    snowdesktop::startup_diagnostics::Scope startup(L"RebuildContainersAndItems");
    namespace startup_diagnostics = snowdesktop::startup_diagnostics;
    startup_diagnostics::Call(L"Rebuild.SyncFolderChangeNotifications",
        [&] { SyncFolderChangeNotifications(); });
    // Cover direct rebuild callers as well as LayoutItems. A nested paint must
    // not publish the temporary single-member group while its caller unwinds.
    if (std::any_of(widgets_.begin(), widgets_.end(),
            snowdesktop::widget_pair_drop::ShouldDissolve))
        widgetGroupTransition_.Request();
    demoCollectionIdentityCache_.clear();
    const bool wasDragging = dragSession_.IsActive();
    // A folder popup source lives outside the desktop container tree. Snapshot
    // it before the rebuild can clear its pressed item or change its view.
    if (wasDragging)
        PreserveDockFolderPopupDragSourceForTransition();
    const bool retainedPopupSource = dockFolderPopupDragSourceContainer_ &&
        dragSession_.Source() == dockFolderPopupDragSourceContainer_.get();
    if (retainedPopupSource)
        dragSession_.UpdateTarget(nullptr, nullptr, HitRegion::None);
    else if (wasDragging)
        dragSession_.DetachRuntimeBindings();

    // All of these point into the runtime object tree that is about to be
    // destroyed. Clear them before releasing containers and item wrappers.
    mouseDownHit_ = nullptr;
    pendingCtrlToggleWidgetItem_ = nullptr;
    ClearDockPressedState();
    widgetDockTargetContainer_ = nullptr;
    ClearPopupDragTarget();
    ClearPopupMouseDownItem();

    std::vector<ScrollingItemWidget::SearchPresentation> searchPresentations;
    for (const auto& container : containers_)
        if (auto* widget = dynamic_cast<ScrollingItemWidget*>(container.get()))
        {
            auto state = widget->CaptureSearchPresentation();
            if (widget->IsSearchComposing()) widget->SetSearchFocused(false);
            if (!state.text.empty()) searchPresentations.push_back(std::move(state));
        }
    std::vector<DockContainer::PresentationState> dockPresentationStates;
    dockPresentationStates.reserve(dockAreas_.size());
    for (const auto& container : containers_)
        if (const auto* dock = dynamic_cast<const DockContainer*>(container.get()))
            dockPresentationStates.push_back(dock->CapturePresentationState());

    floatingDockContainer_ = nullptr;
    for (const auto& host : persistentDockHosts_)
        if (host)
            host->container = nullptr;
    containers_.clear();
    items_oo_.clear();

    // A first drop can publish a group and its children. Reserve before
    // constructing containers that borrow the models' addresses.
    const auto luaCount = std::ranges::count(widgets_, DesktopWidgetType::LuaScript, &DesktopWidget::type);
    widgets_.reserve(widgets_.size() + static_cast<size_t>(luaCount) *
        (snowdesktop::widget::CollectionDropCreation::MaxChildren + 1));
    startup_diagnostics::Call(L"Rebuild.RefreshDesktopStackStorage",
        [&] { RefreshDesktopStackStorageProjection(); });

    RefreshCollectedKeysCache();
    for (auto& item : items_)
        if (item.largeIcon && (snowdesktop::folder_mapping_visibility::HasExplicitOwner(
                item, widgets_, dockEntries_) || item.gridCell.pageId == kDockPageId))
        {
            if (largeIconEdit_.key == item.layoutKey) largeIconEdit_ = {};
            item.gridSpan = {1, 1};
            item.bounds = GetGridRect(gridPages_, item.gridCell, item.gridSpan);
        }
    ApplyDesktopAutoArrange();
    const auto& collectedKeys = collectedKeysCache_;

    // DesktopGrid
    auto grid = std::make_unique<DesktopGrid>(&gridPages_, &items_, this);
    containers_.push_back(std::move(grid));

    // DesktopIcon for each NON-collected DesktopItem
    startup_diagnostics::Scope buildIcons(L"Rebuild.CreateDesktopIcons");
    for (auto& item : items_)
    {
        if (item.name.empty()) continue;
        if (collectedKeys.contains(ToUpperInvariant(item.layoutKey))) continue;
        auto icon = std::make_unique<DesktopIcon>(&item, containers_.back().get(), this);
        items_oo_.push_back(std::move(icon));
    }
    buildIcons.Finish();

    startup_diagnostics::Call(L"Rebuild.SyncBarWidgetRuntime", [&] { SyncBarWidgetRuntime(); });
    // Widgets
    startup_diagnostics::Scope buildWidgets(L"Rebuild.CreateWidgetRuntime");
    for (auto& w : widgets_)
    {
        if (w.barPlacement.ReplacesDesktop())
        {
            w.bounds = {};
            continue;
        }
        // Collection popups need their WidgetContainer for selection, sorting
        // and drops. Keep grouped collections in the runtime tree at all
        // times; their empty model bounds keep them off the desktop. Other
        // grouped source widgets remain hosted exclusively by their group.
        if (w.collectionRenderer && snowdesktop::collection_renderer::Owner(widgets_, w.id) < widgets_.size()) continue;
        const auto stackOwner = snowdesktop::lua_stack::Owner(widgets_, w.id);
        const bool stackMember = stackOwner < widgets_.size();
        const bool stackedLua = w.type == DesktopWidgetType::LuaScript && stackMember;
        if (IsGroupedWidget(w) && w.type != DesktopWidgetType::Collection && !stackMember) continue;
        if (stackedLua)
        {
            if (widgets_[stackOwner].barPlacement.ReplacesDesktop()) continue;
            if (!w.collectionRenderer && snowdesktop::lua_stack::Active(widgets_, stackOwner) != FindWidgetIndexById(w.id)) continue;
        }
        const bool dockExclusive = IsDockExclusiveWidgetId(w.id);
        auto widget = CreateWidget(&w, this);
        if (!widget) continue;

        if (auto* wc = dynamic_cast<WidgetContainer*>(widget.get()))
        {
            // Dock-exclusive collections still need a runtime container so
            // their popup can participate in selection, reorder and drops.
            // Their saved Dock page has no grid rect, so normal widget drawing
            // remains suppressed by the empty bounds.
            widget.release();
            containers_.push_back(std::unique_ptr<Container>(wc));
        }
        else if (!dockExclusive)
        {
            if (!stackedLua) items_oo_.push_back(std::move(widget));
            if (w.type == DesktopWidgetType::LuaScript && widgetEngine_ &&
                widgetEngine_->EnsureWidgetLoaded(w.id, w.packageId))
            {
                const auto* manifest = snowdesktop::widget_runtime::LoadedManifest(widgetEngine_.get(), w.id);
                if (!manifest) continue;
                if (manifest->extendsCollection)
                {
                    w.collectionRenderer = true;
                    w.acceptsStorageSources = manifest->acceptsStorageSources;
                    if (manifest->autoCreateOnDrop)
                        containers_.push_back(std::make_unique<snowdesktop::collection_renderer::InitialDropTarget>(
                            w, *manifest->autoCreateOnDrop, [this, id = w.id](POINT point) {
                                const auto index = FindWidgetIndexById(id);
                                const auto hit = HitTestStandaloneWidgetIndex(point);
                                return index < widgets_.size() && hit < widgets_.size() &&
                                    ResolveLuaWidgetContent(&widgets_[hit]) == &widgets_[index];
                            }, [this](const ItemDrop& drop) {
                                return ExecuteDropPipeline(drop.sources, drop.preview);
                            }));
                    continue;
                }
                for (const auto& [slotId, declaration] :
                    manifest->logicalSlots)
                {
                    (void)declaration;
                    const std::wstring widgetId = w.id;
                    containers_.push_back(
                        std::make_unique<LuaLogicalSlotContainer>(
                            widgetId, slotId,
                            [this, widgetId, slotId]() {
                                return widgetEngine_
                                    ? widgetEngine_->RuntimeLogicalSlotSurface(
                                        widgetId, slotId)
                                    : std::optional<LogicalSlotHostSurface>{};
                            },
                            [this, widgetId, slotId](
                                const std::vector<Item*>& sourceItems,
                                std::size_t targetIndex) {
                                return CommitLuaLogicalSlotDrop(widgetId,
                                    slotId, sourceItems, targetIndex);
                            }));
                }
            }
        }
    }
    buildWidgets.Finish();

    startup_diagnostics::Scope buildDock(L"Rebuild.CreateDockContainers");
    if (generalSettings_.dockEnabled)
    {
        for (const RECT& dockArea : dockAreas_)
        {
            if (!IsRectEmptyRect(dockArea))
            {
                auto dock = std::make_unique<DockContainer>(this, &dockEntries_, dockArea);
                const auto previous = std::find_if(
                    dockPresentationStates.begin(), dockPresentationStates.end(),
                    [&](const DockContainer::PresentationState& state) {
                        return EqualRect(&state.reservedArea, &dockArea) != FALSE;
                    });
                if (previous != dockPresentationStates.end() &&
                    dock->RestorePresentationState(*previous))
                {
                    wchar_t phase[512]{};
                    swprintf_s(phase,
                        L"Dock magnification retained across runtime rebuild: "
                        L"area=[%ld,%ld,%ld,%ld] focus=[%ld,%ld,%ld,%ld] "
                        L"waveScale=%.3f singleScale=%.3f animating=%d pointer=%ld,%ld",
                        dockArea.left, dockArea.top, dockArea.right, dockArea.bottom,
                        previous->focusRect.left, previous->focusRect.top,
                        previous->focusRect.right, previous->focusRect.bottom,
                        previous->entry.FocusScale(snowdesktop::dock_magnification::
                            ResolveFocusScale(dock->MonitorLayout().hoverEffect, dock->MonitorLayout().hoverScale,
                                snowdesktop::animation::RuntimeAnimationsEnabled())),
                        previous->single.Scale(), dock->IsMagnificationAnimating() ? 1 : 0,
                        lastMousePoint_.x, lastMousePoint_.y);
                    snowdesktop::dock_taskbar_diagnostics::Record(phase);
                }
                containers_.push_back(std::move(dock));
            }
        }
    }
    buildDock.Finish();
    // Every Dock is rendered by its display's persistent top-level Host.
    // Rebind after each runtime-tree rebuild because DockContainer pointers
    // are invalidated even though the HWND and composition resources remain.
    SyncPersistentDockHosts();
    // First/last display pins and Dock scope changes rebuild this tree without
    // necessarily changing the foreground. Reconcile taskbar targets on the
    // next guard tick instead of retaining the previous Dock monitor binding.
    systemTaskbarBackdropRefreshTick_ = 0;
    windowObservationRevision_.fetch_add(1, std::memory_order_relaxed);
    for (auto& container : containers_)
        if (auto* widget = dynamic_cast<ScrollingItemWidget*>(container.get()))
            for (const auto& state : searchPresentations) widget->RestoreSearchPresentation(state);
    if (NativeStorageActive() && nativeWidgets_) nativeWidgets_->SyncStorageViews();
    if (!retainedPopupSource) RebindDragSourceAfterRebuild();
    if (wasDragging && !dragSession_.IsActive())
    {
        mouseDown_ = false;
        mouseDownWidgetIndex_ = static_cast<size_t>(-1);
        detailColumnResizeActive_ = false;
        detailColumnResizePopup_ = false;
        detailColumnResizeColumn_ =
            snowdesktop::list_detail_rules::Column::None;
        HideDragHintWindow();
        ReleaseCapture();
    }
    InvalidateDragStaticScene();
    // Deleting widgets/files or returning a pin need not refresh running
    // windows or move the pointer. Arm retained exits at the model handoff.
    if (std::any_of(containers_.begin(), containers_.end(), [](const auto& container) {
            const auto* dock = dynamic_cast<const DockContainer*>(container.get());
            return dock && dock->IsEntryRemovalAnimating();
        })) EnsureUiAnimationFrame();
    startup_diagnostics::Call(L"Rebuild.ResumeInlineFolderPreview",
        [&] { ResumeInlineFolderPreview(); });
}

/**
 * @brief 枚举文件夹映射组件对应的物理目录，填充 folderEntries 列表。
 * @param widget 目标组件。
 */
