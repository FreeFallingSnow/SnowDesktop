/**
 * @file desktop.cpp
 * @brief 桌面网格容器的实现
 * @details DesktopGrid 负责管理桌面图标的网格布局，包括网格插槽的构建、拖放操作、
 *          命中测试、选中项管理以及拖放预览绘制等功能。作为桌面容器，它将桌面项
 *          组织在由 GridPage 定义的多页网格中。
 */

#include "desktop.h"
#include "slot.h"
#include "item.h"
#include "widget.h"
#include "app/app.h"
#include "widgets/single_cell_widget_rules.h"
#include "dock/dock_desktop_return.h"
#include "drag_drop/desktop_drop_dispatch.h"
#include "common/types.h"
#include "common/constants.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "icons/large_icon_visibility_rules.h"
#include "icons/large_icon_renderer.h"
#include "app/drag_drop/desktop_preview_source.h"
#include <algorithm>
#include <shlobj.h>
#include <shlwapi.h>
#include <unordered_set>

/**
 * @brief 构造函数，初始化桌面网格
 * @param pages 网格页面列表指针
 * @param items 桌面项列表指针
 * @param app 桌面应用指针
 * @details 计算所有页面的整体边界矩形，将 bounds_ 扩展为包含所有页面的最小矩形。
 *          每个页面的行/列数、单元格尺寸和间隙由 GridPage 结构定义。
 */
DesktopGrid::DesktopGrid(std::vector<GridPage>* pages, std::vector<DesktopItem>* items, DesktopApp* app)
    : pages_(pages), items_(items), app_(app)
{
    if (pages_ && !pages_->empty())
    {
        bounds_ = pages_->front().bounds;
        for (const auto& p : *pages_)
        {
            bounds_.left   = std::min(bounds_.left,   p.bounds.left);
            bounds_.top    = std::min(bounds_.top,    p.bounds.top);
            bounds_.right  = std::max(bounds_.right,  p.bounds.right);
            bounds_.bottom = std::max(bounds_.bottom, p.bounds.bottom);
        }
    }
}

/**
 * @brief 默认析构函数
 */
DesktopGrid::~DesktopGrid() = default;

/**
 * @brief 获取网格标题
 * @return 返回固定字符串 L"Desktop"
 */
std::wstring DesktopGrid::GetTitle() const { return L"Desktop"; }

/**
 * @brief 获取网格整体边界矩形
 * @return 包含所有页面范围的边界矩形
 */
RECT DesktopGrid::GetBounds() const { return bounds_; }

/**
 * @brief 构建所有页面的网格插槽列表
 * @return 包含所有插槽唯一指针的向量
 * @details 遍历每个 GridPage，根据页面定义的行数、列数、边距、单元格尺寸和间隙，
 *          计算每个单元格的边界矩形，并为每个单元格创建一个 Slot 对象。
 *          插槽按页面顺序和行列顺序连续编号。
 */
std::vector<std::unique_ptr<Slot>> DesktopGrid::BuildSlots()
{
    std::vector<std::unique_ptr<Slot>> slots;
    if (!pages_) return slots;

    for (const auto& page : *pages_)
    {
        for (int row = 0; row < page.rows; ++row)
        {
            for (int col = 0; col < page.columns; ++col)
            {
                const int x = GetGridAxisOffset(page, col, true);
                const int y = GetGridAxisOffset(page, row, false);
                RECT cellBounds = {
                    page.workArea.left + page.marginX + x,
                    page.workArea.top  + page.marginY + y,
                    page.workArea.left + page.marginX + x + page.cellWidth,
                    page.workArea.top  + page.marginY + y + page.cellHeight
                };
                slots.push_back(std::make_unique<Slot>(this, cellBounds, slots.size()));
            }
        }
    }
    return slots;
}

/**
 * @brief 命中测试：判断指定点所在的网格区域
 * @param pt 测试点的屏幕坐标
 * @param[out] outSlot 输出参数，指向命中的插槽指针（如未命中则为 nullptr）
 * @return 命中区域类型：None（未命中任何页面）、Empty（空插槽）或 SortBefore（有图标的插槽）
 * @details 首先检查点落在哪个 GridPage 的边界内，然后根据页面行列布局计算对应的
 *          列索引和行索引，定位到具体插槽。最后检查该插槽是否被某个桌面项占据，
 *          被收集的项（collectedKeysCache_ 中）会被跳过。
 */
HitRegion DesktopGrid::HitTestAtPoint(POINT pt, Slot*& outSlot)
{
    outSlot = nullptr;
    if (!pages_ || pages_->empty()) return HitRegion::None;

    const GridPage* page = nullptr;
    for (const auto& p : *pages_)
    {
        if (PtInRect(&p.bounds, pt)) { page = &p; break; }
    }
    if (!page) return HitRegion::None;

    auto axisIndex = [](const GridPage& pg, int coord, bool horizontal) -> int {
        const int count = horizontal ? pg.columns : pg.rows;
        int margin = horizontal ? pg.marginX : pg.marginY;
        int cellSize = horizontal ? pg.cellWidth : pg.cellHeight;
        int origin = horizontal ? pg.workArea.left : pg.workArea.top;
        int bestIndex = 0;
        int bestDistance = INT_MAX;
        for (int i = 0; i < count; ++i)
        {
            int center = origin + margin + GetGridAxisOffset(pg, i, horizontal) + cellSize / 2;
            int distance = std::abs(coord - center);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                bestIndex = i;
            }
        }
        return bestIndex;
    };

    int col = axisIndex(*page, pt.x, true);
    int row = axisIndex(*page, pt.y, false);

    size_t idx = 0;
    for (const auto& p : *pages_)
    {
        if (p.id == page->id) { idx += col + row * p.columns; break; }
        idx += p.columns * p.rows;
    }

    auto& slots = GetSlots();
    if (idx >= slots.size()) return HitRegion::Empty;
    outSlot = slots[idx].get();

    DesktopItem* occupiedBy = nullptr;
    for (auto& item : *items_)
    {
        if (item.gridCell.pageId != page->id ||
            item.gridCell.column != col ||
            item.gridCell.row != row ||
            item.bounds.left >= item.bounds.right ||
            item.bounds.top >= item.bounds.bottom)
            continue;
        if (app_ && app_->collectedKeysCache_.count(
                ToUpperInvariant(item.layoutKey)))
            continue;
        occupiedBy = &item;
        break;
    }

    if (!occupiedBy) return HitRegion::Empty;
    return HitRegion::SortBefore;
}

/**
 * @brief 处理项目被拖放到桌面网格上的事件
 * @param sourceItems 拖动的源项目列表
 * @param origin 拖放操作的来源容器（可为 nullptr，表示外部来源）
 * @param targetSlot 目标插槽
 * @param region 命中区域类型
 * @param mods 键盘修饰键状态
 * @details 包含两种处理路径：
 *          - Handoff 模式：将项目委托给目标图标处理（调用 DropSelectedItemsOnTarget）
 *          - 常规模式：通过 BuildDragSourceList / BuildDropPreviewList /
 *            ExecuteDropPipeline 三步完成拖放管道处理
 */
DropReceipt DesktopGrid::OnItemsDropped(const ItemDrop& drop)
{
    if (!app_) return {};
    const auto& sourceItems = drop.items;
    auto* origin = drop.sources.origin;
    if (dynamic_cast<DockContainer*>(origin) &&
        !(drop.preview.fileBacked && drop.preview.action == DropAction::Move &&
            snowdesktop::desktop_drop_dispatch::OrdinaryFiles(drop.sources)))
    {
        DropAction action = DropAction::Move;
        const auto submitted = snowdesktop::desktop_drop_dispatch::Dock(true, drop.sources, drop.modifiers,
            [&] {
                return drop.Allows(action) && app_->MoveDockItemsToDesktop(sourceItems,
                    app_->ResolveDesktopRequestCell(drop.sources, drop.point), drop.sources.dropSelectionRevision,
                    drop.preview.desktopInsertion ? &drop.preview.desktopInsertion->target : nullptr);
            }, [&](const auto& sources, int) {
                action = drop.preview.action;
                return drop.Allows(action) && app_->ExecuteDropPipeline(sources, drop.preview);
            });
        return DropReceipt::Submitted(submitted.value_or(false), action);
    }

    if (dynamic_cast<FileGroup*>(origin))
    {
        std::vector<std::wstring> mappingIds;
        bool folderMappingsOnly =
            !sourceItems.empty();
        for (Item* source : sourceItems)
        {
            auto* groupEntry =
                dynamic_cast<
                    FileGroupEntryItem*>(
                    source);
            const std::wstring id =
                groupEntry
                ? groupEntry->
                    GetChildWidgetId()
                : L"";
            const size_t childIndex =
                app_->FindWidgetIndexById(id);
            if (childIndex >=
                    app_->widgets_.size() ||
                app_->widgets_[childIndex].
                    type !=
                    DesktopWidgetType::
                        FolderMapping)
            {
                folderMappingsOnly = false;
                break;
            }
            mappingIds.push_back(id);
        }
        if (folderMappingsOnly)
        {
            if (!drop.Allows(DropAction::Move)) return {};
            // LayoutItems replaces this DesktopGrid after the batch.
            auto* app = app_;
            const GridCell target = app->ResolveDesktopRequestCell(drop.sources, drop.point);
            bool changed = false;
            for (const auto& id : mappingIds)
            {
                if (!app->ReleaseWidgetFromFileGroup(id, target)) continue;
                changed = true;
                if (app->BeginDropResultSelection(drop.sources.dropSelectionRevision))
                {
                    const auto index = app->FindWidgetIndexById(id);
                    if (index < app->widgets_.size()) app->widgets_[index].selected = true;
                }
            }
            if (changed)
            {
                app->EnsureNavTabOrder();
                app->LayoutItems();
                app->RequestLayoutSave();
                InvalidateRect(app->hwnd_, nullptr, TRUE);
            }
            return DropReceipt::Submitted(changed, DropAction::Move);
        }
    }

    return DropReceipt::Submitted(drop.Allows(drop.preview.action) && app_->ExecuteDropPipeline(drop.sources, drop.preview), drop.preview.action);
}

/**
 * @brief 获取当前选中的桌面项列表
 * @return 选中项的 Item 指针向量
 * @details 遍历应用的所有项对象（itemsOO_），筛选出 DesktopIcon 类型且对应的
 *          DesktopItem 处于选中状态（selected=true）且名称非空的项。
 *          dragSourceCache_ 在此处仅用于确保其存在（作为拖放源缓存的预留）。
 */
std::vector<Item*> DesktopGrid::GetSelectedItems() const
{
    dragSourceCache_.clear();
    std::vector<Item*> result;
    if (!app_) return result;

    for (auto& oo : app_->GetItemsOO())
    {
        auto* icon = dynamic_cast<DesktopIcon*>(oo.get());
        if (!icon) continue;
        DesktopItem* di = icon->GetDesktopItem();
        if (di && di->selected && !di->name.empty())
            result.push_back(icon);
    }
    for (const auto& container : app_->containers_)
    {
        auto* widget = dynamic_cast<WidgetContainer*>(container.get());
        const auto* data = widget ? widget->GetWidgetData() : nullptr;
        if (data && snowdesktop::single_cell_widget::IsIconMode(*data) &&
            !app_->IsGroupedWidget(*data) && widget->IsSelected())
            result.push_back(widget);
    }
    (void)dragSourceCache_; // Runtime containers own widget entrances too.
    return result;
}

/**
 * @brief 拖放操作中的命中测试，包含 Handoff 检测
 * @param pt 测试点的屏幕坐标
 * @param[out] outSlot 输出参数，指向命中的插槽指针
 * @return 命中区域类型，可能包含 Handoff（可委托处理）
 * @details 在 HitTestAtPoint 的基础上增加 Handoff 逻辑：如果鼠标位于一个未选中
 *          图标的图标矩形区域内，则返回 HitRegion::Handoff，表示可将拖放操作
 *          委托给该目标图标处理。
 */
HitRegion DesktopGrid::HitTestDrag(POINT pt, Slot*& outSlot)
{
    outSlot = nullptr;
    HitRegion region = HitTestAtPoint(pt, outSlot);
    if (app_ && app_->desktopIconsHidden_ && region != HitRegion::None)
    {
        const auto* target = app_->HitTestIcon(pt);
        const bool retainedTarget = target && target->GetDesktopItem() &&
            app_->IsRetainedLargeIcon(*target->GetDesktopItem());
        if (!snowdesktop::large_icon_visibility_rules::AllowsHiddenDesktopDrop(
                app_->dragSession_.Items().empty(),
                region != HitRegion::Empty, retainedTarget))
            return HitRegion::Blocked;
    }
    if (app_ && app_->dragSession_.IsActive() &&
        (app_->dragSession_.SourceList().
                hasCollectionGroupEntries ||
            app_->dragSession_.SourceList().
                hasFileGroupEntries ||
            app_->dragSession_.SourceList().
                UsesFileGroupSourceInsertion()))
    {
        outSlot = nullptr;
        return region == HitRegion::None
            ? HitRegion::None
            : HitRegion::Empty;
    }
    const bool supportsShellHandoff =
        !app_ || !app_->dragSession_.IsActive() ||
        app_->dragSession_.SourceList().
            SupportsDesktopShellHandoff();
    if (app_ && app_->dragSession_.IsActive() &&
        app_->dragSession_.SourceList().HasDesktopWidgetIcons() && !supportsShellHandoff)
    {
        const int hit = app_->HitTestItem(pt);
        if (hit >= 0 && !(*items_)[hit].selected)
        {
            RECT icon = app_->GetItemIconRect((*items_)[hit].bounds);
            InflateRect(&icon, 4, 4);
            if (PtInRect(&icon, pt)) return HitRegion::Blocked;
        }
    }
    if (region != HitRegion::None && app_ &&
        supportsShellHandoff)
    {
        // Check for Handoff: mouse on an unselected icon
        int hit = app_->HitTestItem(pt);
        if (hit >= 0 && !(*items_)[hit].selected &&
            (region == HitRegion::SortBefore || (*items_)[hit].largeIcon))
        {
            const auto& item = (*items_)[hit];
            RECT iconRect = app_->GetItemIconRect(item.bounds);
            RECT hf = item.largeIcon ? app_->GetLargeIconFrameRect(item)
                : RECT{iconRect.left - 4, iconRect.top - 2,
                       iconRect.right + 4, iconRect.bottom + 4};
            if (PtInRect(&hf, pt))
                region = HitRegion::Handoff;
        }
    }
    // A retained desktop is not a destination for creating hidden ordinary
    // files. External input must actually resolve to a Shell handoff.
    if (app_ && app_->desktopIconsHidden_ &&
        app_->dragSession_.Items().empty() &&
        region != HitRegion::None && region != HitRegion::Handoff)
        return HitRegion::Blocked;
    return region;
}

/**
 * @brief 获取拖放操作的提示文本
 * @param slot 目标插槽（当前未使用）
 * @param region 命中区域类型
 * @param sourceItems 拖动的源项目列表（当前未使用）
 * @param origin 拖放来源容器
 * @param mods 键盘修饰键状态（Ctrl/Alt/Shift）
 * @return 提示字符串，根据拖放类型和修饰键返回不同的中文提示
 * @details 根据以下情况生成合适的拖放提示：
 *          - Handoff 模式：提示交给目标应用处理
 *          - 外部拖放（origin 为空）：根据实际落地动作提示创建快捷方式/移动/复制
 *          - 内部拖放：根据修饰键和最佳放置位置提示创建快捷方式/复制/移动
 */
std::wstring DesktopGrid::GetDragHint(Slot* slot, HitRegion region,
    const std::vector<Item*>& sourceItems, Container* origin, int mods) const
{
    if (!app_) return L"";

    bool ctrlDown = (mods & MK_CONTROL) != 0;
    bool altDown  = (mods & MK_ALT) != 0;

    POINT dragPoint = app_->dragSession_.CurrentPoint();

    if (region == HitRegion::Handoff)
    {
        int hit = app_->HitTestItem(dragPoint);
        if (hit >= 0 && !(*items_)[hit].selected)
        {
            if (origin)
                return _LFW("core.drag.release_handle", (*items_)[hit].name);
            else
                return _LFW("core.drag.release_drop_into", (*items_)[hit].name);
        }
    }

    // 与 BuildDropPreviewList 的外部文件策略保持一致：默认复制，
    // 修饰键可切换为移动或创建快捷方式，不再显示笼统的“放置”。
    if (!origin)
    {
        switch (DropActionFromMods(
            mods, DropAction::Copy))
        {
        case DropAction::Link:
            return _LW("core.drag.release_create_shortcut");
        case DropAction::Copy:
            return _LW("core.drag.release_copy_desktop");
        case DropAction::Move:
        default:
            return _LW("core.drag.release_move_desktop");
        }
    }

    const DragSourceList& sourceList =
        app_->dragSession_.SourceList();
    if (region != HitRegion::Handoff &&
        app_->CanAutoArrangeDesktopArrival(sourceList, DropActionFromMods(mods, DropAction::Move)))
    {
        if (!ctrlDown && !altDown && app_->IsAutoCollectFileCategorySource(sourceList))
            return _LW("core.drag.auto_collect_off_first");
        if (app_->IsAutoArrangeDesktopMove(sourceList, DropActionFromMods(mods, DropAction::Move))) return {};
        if (altDown) return _LW("core.drag.release_create_shortcut");
        if (ctrlDown) return _LW("core.drag.release_copy_desktop");
        if (snowdesktop::desktop_drop_dispatch::OrdinaryFiles(sourceList))
        {
            const auto& preview = app_->GetCachedDesktopDropPreview(true, sourceList,
                const_cast<DesktopGrid*>(this), slot, region, mods, dragPoint);
            if (!preview.fileBacked && preview.Empty()) return _LW("core.drag.release_occupied");
        }
        return _LW("core.drag.release_move_desktop");
    }
    if (!ctrlDown && !altDown && dynamic_cast<DockContainer*>(origin) &&
        std::any_of(sourceItems.begin(), sourceItems.end(), [](Item* item) { return dynamic_cast<DockEntryItem*>(item) != nullptr; }))
    {
        const auto plan = app_->PlanDockDesktopReturn(sourceItems, app_->ResolveDesktopRequestCell(sourceList, dragPoint));
        return !plan.empty() && std::all_of(plan.begin(), plan.end(), [](const auto& landing) { return landing.accepted; })
            ? _LW("core.drag.release_move_here") : _LW("core.drag.release_occupied");
    }
    if (sourceList.hasCollectionGroupEntries ||
        sourceList.hasFileGroupEntries)
    {
        DropPreviewList preview =
            app_->BuildDropPreviewList(
                sourceList,
                const_cast<DesktopGrid*>(this),
                nullptr, HitRegion::Empty, 0,
                dragPoint);
        return preview.landings.size() ==
                sourceList.entries.size()
            ? _LW("core.drag.release_move_here")
            : _LW("core.drag.release_occupied");
    }

    // 文件组里的文件夹映射标签：这类载荷保持 Widget 家族，BuildDropPreviewList
    // 不会生成落点，这里按 ReleaseWidgetFromFileGroup 的同一算法判断是否可放置，
    // 避免 1x1 网格占用判断与真实落位不一致。
    if (dynamic_cast<FileGroup*>(origin) &&
        sourceList.UsesFileGroupSourceInsertion())
    {
        std::unordered_set<std::wstring> usedSlots;
        const GridCell requested = app_->ResolveDesktopRequestCell(sourceList, dragPoint);
        bool placed = !sourceList.entries.empty();
        for (const auto& entry : sourceList.entries)
        {
            if (entry.kind != DropSourceKind::Widget ||
                entry.widgetId.empty())
            {
                placed = false;
                break;
            }
            const size_t widgetIndex =
                app_->FindWidgetIndexById(entry.widgetId);
            if (widgetIndex >= app_->widgets_.size() ||
                app_->widgets_[widgetIndex].type !=
                    DesktopWidgetType::FolderMapping)
            {
                placed = false;
                break;
            }
            if (!app_->FindFileGroupReleaseLanding(
                    widgetIndex, requested, usedSlots, nullptr))
            {
                placed = false;
                break;
            }
        }
        return placed
            ? _LW("core.drag.release_move_here")
            : _LW("core.drag.release_occupied");
    }

    if (!ctrlDown && !altDown &&
        app_->IsAutoCollectFileCategorySource(sourceList))
        return _LW("core.drag.auto_collect_off_first");

    // Internal drag
    if (altDown)  return _LW("core.drag.release_shortcut_here");
    if (ctrlDown) return _LW("core.drag.release_copy_here");

    GridCell bestCell = app_->FindBestDropCell(
        sourceList,
        app_->ResolveDesktopRequestCell(sourceList, dragPoint));

    // When dragging from a widget (not from desktop itself), the selected items
    // are not in the desktop items_ — check cell occupancy directly instead.
    if (origin != app_->GetDesktopGrid())
    {
        if (app_->IsGridAreaOccupiedByUnselected(bestCell, {1, 1}))
            return _LW("core.drag.release_occupied");
        return _LW("core.drag.release_move_here");
    }

    if (app_->BuildSelectedMove(bestCell, &sourceList).empty())
        return _LW("core.drag.release_occupied");

    return _LW("core.drag.release_move_here");
}

/**
 * @brief 绘制拖放预览效果
 * @param ctx D2D 设备上下文指针
 * @param slot 目标插槽
 * @param region 命中区域类型
 * @details 根据拖放操作的状态绘制预览：
 *          - Handoff 模式跳过绘制（由 RenderFrame 统一处理）
 *          - 有项目拖放时：调用 BuildDropPreviewList 构建预览列表并绘制
 *          - 无项目拖放（外部文件拖放）时：根据鼠标位置构建外部桌面预览列表并绘制
 */
void DesktopGrid::DrawDropPreview(ID2D1DeviceContext* ctx, Slot* slot, HitRegion region)
{
    if (!app_ || !ctx) return;

    // Handoff now unified in RenderFrame — skip here
    if (region == HitRegion::Handoff) return;

    const bool hasItemDrag = app_->dragSession_.IsActive() && !app_->dragSession_.Items().empty();
    POINT dragPoint = app_->dragSession_.CurrentPoint();

    // Dock 组件及普通移动返回桌面的入口，预览与最终提交共用落点规划。
    if (hasItemDrag && dynamic_cast<DockContainer*>(app_->dragSession_.Source()))
    {
        const bool hasReturnEntry = std::any_of(app_->dragSession_.Items().begin(),
            app_->dragSession_.Items().end(), [&](Item* item) {
                auto* dockItem = dynamic_cast<DockEntryItem*>(item);
                return dockItem &&
                    (IsWidgetDockEntryType(dockItem->GetEntryType()) || app_->dragSession_.Action() == DropAction::Move);
        });
        // Automatically arranged icons use the cached insertion line (or
        // no manual marker for property sorting), including stored files.
        const auto& sources = app_->dragSession_.SourceList();
        if (hasReturnEntry && !(snowdesktop::desktop_drop_dispatch::OrdinaryFiles(sources) &&
                app_->CanAutoArrangeDesktopArrival(sources, app_->dragSession_.Action())))
        {
            GridCell requested = app_->ResolveDesktopRequestCell(
                app_->dragSession_.SourceList(), dragPoint);
            const auto landings = app_->PlanDockDesktopReturn(app_->dragSession_.Items(), requested);
            for (const auto& landing : landings)
            {
                const RECT bounds = GetGridRect(app_->gridPages_, landing.cell, landing.span);
                if (!landing.accepted)
                {
                    app_->DrawD2DRoundedRectangle(ctx, bounds, 8.0f,
                        D2D1::ColorF(1.0f, 0.30f, 0.30f, 0.18f),
                        D2D1::ColorF(1.0f, 0.25f, 0.25f, 0.85f), 2.0f);
                    continue;
                }
                app_->DrawD2DRoundedRectangle(ctx, bounds, 8.0f,
                    D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.15f),
                    D2D1::ColorF(0.39f, 0.66f, 1.0f, 0.78f), 2.0f);
            }
            return;
        }
    }

    // 文件组里的文件夹映射标签拖到桌面：此类载荷被归类为 Widget（hasWidgets），
    // BuildDropPreviewList 会直接返回空，因此这里按 ReleaseWidgetFromFileGroup
    // 的同一落点算法绘制蓝色位置预览；有条目找不到空位时在指针格绘制红色占用提示。
    if (hasItemDrag &&
        dynamic_cast<FileGroup*>(app_->dragSession_.Source()) &&
        app_->dragSession_.SourceList().
            UsesFileGroupSourceInsertion())
    {
        const DragSourceList& sourceList =
            app_->dragSession_.SourceList();
        const bool allFolderMappingLabels =
            !sourceList.entries.empty() &&
            std::all_of(
                sourceList.entries.begin(),
                sourceList.entries.end(),
                [&](const DragSourceEntry& entry) {
                    if (entry.kind !=
                            DropSourceKind::Widget ||
                        entry.widgetId.empty())
                        return false;
                    const size_t widgetIndex =
                        app_->FindWidgetIndexById(
                            entry.widgetId);
                    return widgetIndex <
                            app_->widgets_.size() &&
                        app_->widgets_[widgetIndex].type ==
                            DesktopWidgetType::FolderMapping;
                });
        if (allFolderMappingLabels)
        {
            const GridCell requested = app_->ResolveDesktopRequestCell(sourceList, dragPoint);
            std::unordered_set<std::wstring> usedSlots;
            bool anyFailed = false;
            for (const auto& entry : sourceList.entries)
            {
                const size_t widgetIndex =
                    app_->FindWidgetIndexById(
                        entry.widgetId);
                GridSpan span{};
                const auto landing =
                    app_->FindFileGroupReleaseLanding(
                        widgetIndex, requested,
                        usedSlots, &span);
                if (!landing)
                {
                    anyFailed = true;
                    continue;
                }
                RECT bounds = GetGridRect(
                    app_->gridPages_, *landing, span);
                app_->DrawD2DRoundedRectangle(
                    ctx, bounds, 8.0f,
                    D2D1::ColorF(
                        0.39f, 0.66f, 1.0f, 0.15f),
                    D2D1::ColorF(
                        0.39f, 0.66f, 1.0f, 0.78f),
                    2.0f);
            }
            if (anyFailed)
            {
                const auto& first =
                    sourceList.entries.front();
                const size_t widgetIndex =
                    app_->FindWidgetIndexById(
                        first.widgetId);
                GridSpan span{};
                if (widgetIndex < app_->widgets_.size())
                {
                    std::unordered_set<std::wstring> probe;
                    (void)app_->FindFileGroupReleaseLanding(
                        widgetIndex, requested,
                        probe, &span);
                }
                GridCell cell = requested;
                if (const GridPage* page =
                        FindGridPage(app_->gridPages_,
                            cell.pageId))
                {
                    span.columns = std::max(
                        1, span.columns);
                    span.rows = std::max(1, span.rows);
                    span.columns = std::min(
                        span.columns, page->columns);
                    span.rows = std::min(
                        span.rows, page->rows);
                    cell.column = std::clamp(
                        cell.column, 0,
                        page->columns - span.columns);
                    cell.row = std::clamp(
                        cell.row, 0,
                        page->rows - span.rows);
                    RECT bounds = GetGridRect(
                        app_->gridPages_, cell, span);
                    app_->DrawD2DRoundedRectangle(
                        ctx, bounds, 8.0f,
                        D2D1::ColorF(
                            1.0f, 0.30f, 0.30f, 0.18f),
                        D2D1::ColorF(
                            1.0f, 0.25f, 0.25f, 0.85f),
                        2.0f);
                }
            }
            return;
        }
    }

    int mods = 0;
    if (hasItemDrag)
        mods = DropActionToMods(app_->dragSession_.Action());

    // 使用缓存避免每帧重建 BuildDropPreviewList（位置/动作/目标不变时复用）
    const DropPreviewList& preview = app_->GetCachedDesktopDropPreview(
        hasItemDrag,
        hasItemDrag ? app_->dragSession_.SourceList() : DragSourceList{},
        this, slot, region, mods, dragPoint);
    app_->DrawDesktopDropPreviewList(ctx, preview);
    if (hasItemDrag && preview.Empty() && !preview.fileBacked &&
        app_->dragSession_.SourceList().origin == this)
    {
        const auto& entries = app_->dragSession_.SourceList().entries;
        const snowdesktop::desktop_preview_source::Lookup previewSources(app_->items_, true);
        const bool hasLarge = std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
            return previewSources.Find(entry) != nullptr;
        });
        if (hasLarge)
        {
            // Fit the blocked preview like a widget: move its origin inward
            // instead of letting GetGridRect shorten the requested footprint.
            auto anchor = app_->ResolveDesktopRequestCell(app_->dragSession_.SourceList(), dragPoint);
            if (const auto* page = FindGridPage(app_->gridPages_, anchor.pageId))
            {
                int left = INT_MAX, top = INT_MAX;
                int right = INT_MIN, bottom = INT_MIN;
                for (const auto& entry : entries)
                {
                    left = std::min(left, entry.originalCell.column);
                    top = std::min(top, entry.originalCell.row);
                    right = std::max(right, entry.originalCell.column + std::max(1, entry.originalSpan.columns));
                    bottom = std::max(bottom, entry.originalCell.row + std::max(1, entry.originalSpan.rows));
                }
                // Fit the whole selection once so individual icons keep their
                // original spans and relative positions at the right/bottom edge.
                anchor = ClampGridCellToFitPage(*page, anchor,
                    {std::max(1, right - left), std::max(1, bottom - top)});
                ctx->PushAxisAlignedClip(app_->ToD2DRect(page->bounds), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                for (const auto& entry : entries)
                {
                    const auto* sourceItem = previewSources.Find(entry);
                    if (preview.hideDesktopPlacement && !sourceItem && !entry.desktopWidgetIcon) continue;
                    GridCell cell{anchor.pageId, anchor.column + entry.originalCell.column - left,
                        anchor.row + entry.originalCell.row - top};
                    DesktopWidget geometry; geometry.gridCell = cell;
                    geometry.bounds = GetGridRect(app_->gridPages_, cell, entry.originalSpan);
                    geometry.cellScale = GetGridPageCuScale(*page);
                    if (sourceItem)
                    {
                        const auto config = snowdesktop::large_icon_render_rules::ResolveComponentRadius(
                            app_->EffectiveLargeIconConfig(*sourceItem),
                            app_->CurrentPersonalization().cornerRadius);
                        snowdesktop::large_icon_renderer::DrawPlacementPreview(ctx, config,
                            app_->GetStandaloneWidgetFrameRect(geometry), app_->GetItemLayoutScale(geometry.bounds), false, &geometry.bounds);
                        continue;
                    }
                    app_->DrawD2DRoundedRectangle(ctx, app_->GetStandaloneWidgetFrameRect(geometry), 8.f,
                        D2D1::ColorF(1.f, .30f, .30f, .18f), D2D1::ColorF(1.f, .25f, .25f, .85f), 2.f);
                }
                ctx->PopAxisAlignedClip();
            }
        }
    }
    if (preview.hideDesktopPlacement) return;
    if (hasItemDrag &&
        (app_->dragSession_.SourceList().
                hasCollectionGroupEntries ||
            app_->dragSession_.SourceList().
                hasFileGroupEntries) &&
        preview.Empty())
    {
        const auto& entries =
            app_->dragSession_.SourceList().entries;
        if (!entries.empty())
        {
            GridSpan span{
                std::max(1,
                    entries.front().originalSpan.columns),
                std::max(1,
                    entries.front().originalSpan.rows)
            };
            GridCell cell = app_->ResolveDesktopRequestCell(app_->dragSession_.SourceList(), dragPoint);
            if (const GridPage* page =
                    FindGridPage(app_->gridPages_,
                        cell.pageId))
            {
                span.columns = std::min(
                    span.columns, page->columns);
                span.rows = std::min(
                    span.rows, page->rows);
                cell.column = std::clamp(
                    cell.column, 0,
                    page->columns - span.columns);
                cell.row = std::clamp(
                    cell.row, 0,
                    page->rows - span.rows);
                RECT bounds = GetGridRect(
                    app_->gridPages_, cell, span);
                app_->DrawD2DRoundedRectangle(
                    ctx, bounds, 8.0f,
                    D2D1::ColorF(
                        1.0f, 0.30f, 0.30f, 0.18f),
                    D2D1::ColorF(
                        1.0f, 0.25f, 0.25f, 0.85f),
                    2.0f);
            }
        }
    }
}

/**
 * @brief 绘制桌面网格的装饰层
 * @param context D2D 设备上下文指针
 * @param mousePt 当前鼠标位置（当前未使用）
 * @details 桌面网格的装饰层当前为空操作，无额外绘制内容。
 */
void DesktopGrid::DrawChrome(ID2D1DeviceContext* context, POINT mousePt)
{
    (void)context;
    (void)mousePt;
}
