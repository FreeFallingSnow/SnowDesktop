#include "app/app.h"
#include "diagnostics/debug_profile.h"
#include "diagnostics/diagnostic_log.h"
#include "common/utils.h"
#include "dock/dock_appbar.h"
#include "layout/page_mapping.h"
#include "platform/explorer_shell_launch.h"
#include "desktop/desktop_drop_search.h"
#include "layout/selected_desktop_move.h"
#include "widgets/collection_group_rules.h"
#include "desktop/windows_desktop_layout.h"
#include "desktop/windows_desktop_layout_rules.h"
#include "widgets/single_cell_widget_rules.h"

// Grid geometry, drag-group planning and cross-monitor migration.

void DesktopApp::InitializeGridFromWindows()
{
    if (!initializeGridFromWindows_) return;
    initializeGridFromWindows_ = false;
    if (gridPages_.empty() || !layoutRecords_.empty() ||
        !widgets_.empty() || std::any_of(dockEntries_.begin(), dockEntries_.end(),
            [](const auto& entry) { return entry.type != DockEntryType::QuickSearch; })) return;

    // Offer help only for actual initialization, including capture fallback.
    // Opening the page respects the saved panel preference and starts no practice.
    usageGuideWelcomePending_ = usageGuideWelcomeQueued_ = true;

    namespace native = snowdesktop::windows_desktop_layout;
    const auto snapshot = native::Capture();
    if (!snapshot.Available())
    {
        const std::wstring message = L"Windows desktop grid capture unavailable; estimating grid from Windows metrics. HRESULT=" +
            std::to_wstring(static_cast<unsigned long>(snapshot.status)) +
            L", stage=" + snapshot.stage + L", attempts=" + std::to_wstring(snapshot.attempts);
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, message.c_str(), DiagnosticLogLevel::Warning);
    }

    const bool importItemPositions = !snowdesktop::debug_profile::Enabled();
    const auto spacingByPage = native::GridSpacingForMonitors(gridPages_, snapshot);
    for (size_t index = 0; index < gridPages_.size(); ++index)
    {
        auto& page = gridPages_[index];
        page.defaultDimensions = native::GridDimensions(page, spacingByPage[index]);
        page.columns = page.defaultDimensions.columns;
        page.rows = page.defaultDimensions.rows;
    }

    struct NativePlacement
    {
        size_t pageIndex;
        native::Cell requested;
    };
    std::unordered_map<std::wstring, NativePlacement> positions;
    // Native geometry is useful for both real and simulated desktops, even
    // when none of their item identities match.
    for (const auto& item : snapshot.items)
    {
        // GridPage bounds and work areas are relative to the virtual desktop,
        // while the Shell capture uses physical screen coordinates.
        const POINT point{item.screenPosition.x - virtualLeft_,
            item.screenPosition.y - virtualTop_};
        for (size_t pageIndex = 0; pageIndex < gridPages_.size(); ++pageIndex)
        {
            auto& page = gridPages_[pageIndex];
            if (!PtInRect(&page.bounds, point)) continue;
            const POINT spacing = spacingByPage[pageIndex];
            const native::Cell cell{
                native::AxisIndex(point.x, page.systemWorkArea.left, spacing.x),
                native::AxisIndex(point.y, page.systemWorkArea.top, spacing.y)};
            // Explorer may use a partially visible last row/column. Preserve
            // those cells instead of folding their items onto the previous one.
            page.columns = std::max(page.columns, cell.column + 1);
            page.rows = std::max(page.rows, cell.row + 1);
            if (importItemPositions)
                positions.try_emplace(ToUpperInvariant(item.parsingName), NativePlacement{pageIndex, cell});
            break;
        }
    }

    std::vector<std::vector<bool>> occupied;
    occupied.reserve(gridPages_.size());
    for (auto& page : gridPages_)
    {
        savedPageColumns_[page.id] = page.columns;
        savedPageRows_[page.id] = page.rows;
        ApplyIconSpacingToPage(page);
        if (!positions.empty())
            occupied.emplace_back(static_cast<size_t>(page.columns * page.rows), false);
    }
    size_t imported = 0;
    if (!positions.empty())
    {
        for (auto& item : items_)
        {
            if (item.name.empty()) continue;
            const auto found = positions.find(ToUpperInvariant(item.parsingName));
            if (found == positions.end()) continue;
            const auto& placement = found->second;
            const auto& page = gridPages_[placement.pageIndex];
            const auto cell = native::ClaimNearestCell(placement.requested,
                page.columns, page.rows, occupied[placement.pageIndex]);
            if (!cell) continue; // Existing overflow placement handles a full page.
            item.gridCell = {page.id, cell->column, cell->row};
            item.gridSpan = {1, 1};
            ++imported;
        }
    }
    RefreshIconBitmapResolution();
    if (!snapshot.Available()) return;
    const std::wstring message = L"Initialized grid from Windows: spacing=" +
        std::to_wstring(snapshot.spacing.x) + L"x" + std::to_wstring(snapshot.spacing.y) +
        L", icon=" + std::to_wstring(snapshot.iconSize) +
        L", captured=" + std::to_wstring(snapshot.items.size()) +
        L", imported=" + std::to_wstring(imported);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Layout, message.c_str());
}

bool DesktopApp::UpdateLayoutWorkArea(bool preserveActiveDimensions)
{
    // Build a complete valid sample before replacing any live geometry or
    // dimensions. A failed monitor query must not look like a disconnected
    // display and prune its empty page.
    std::vector<GridPage> nextPages;
    MonitorEnumContext ctx{};
    ctx.virtualLeft = virtualLeft_;
    ctx.virtualTop = virtualTop_;
    ctx.pages = &nextPages;
    if (!EnumDisplayMonitors(nullptr, nullptr, EnumGridPageMonitorProc,
            reinterpret_cast<LPARAM>(&ctx)) || nextPages.empty())
    {
        ScheduleDisplayTopologyRefresh();
        return false;
    }
    for (auto& page : nextPages)
    {
        const auto work = snowdesktop::display_topology_refresh::
            ResolveMonitorWorkArea(
                { page.bounds.left, page.bounds.top,
                    page.bounds.right, page.bounds.bottom },
                { page.workArea.left, page.workArea.top,
                    page.workArea.right, page.workArea.bottom });
        if (!work)
        {
            ScheduleDisplayTopologyRefresh();
            return false;
        }
        page.workArea = MakeRect(work->left, work->top,
            work->right, work->bottom);
        page.systemWorkArea = page.workArea;
        if (dockAppBars_)
        {
            RECT screen = page.bounds; OffsetRect(&screen, virtualLeft_, virtualTop_);
            RECT available = page.workArea; OffsetRect(&available, virtualLeft_, virtualTop_);
            available = dockAppBars_->RestoreWorkArea(MonitorFromRect(&screen, MONITOR_DEFAULTTONULL), screen, available);
            OffsetRect(&available, -virtualLeft_, -virtualTop_);
            page.workArea = available;
        }
        page.visualWorkArea = page.workArea;
        if (statusBar_)
        {
            RECT screen = page.bounds; OffsetRect(&screen, virtualLeft_, virtualTop_);
            RECT sizing = page.visualWorkArea; OffsetRect(&sizing, virtualLeft_, virtualTop_);
            sizing = statusBar_->MergedSizingWorkArea(MonitorFromRect(&screen, MONITOR_DEFAULTTONULL), sizing);
            OffsetRect(&sizing, -virtualLeft_, -virtualTop_);
            page.visualWorkArea = sizing;
        }
    }

    namespace native = snowdesktop::windows_desktop_layout;
    // The first import already captures Explorer's active view. Probe here
    // only when this remap will create monitor slots during normal operation.
    const auto metrics = !initializeGridFromWindows_ && nextPages.size() > savedPageIds_.size()
        ? native::CaptureGridMetrics() : native::Snapshot{};
    const auto spacing = native::GridSpacingForMonitors(nextPages, metrics);
    for (size_t index = 0; index < nextPages.size(); ++index)
    {
        auto& page = nextPages[index];
        page.defaultDimensions = native::GridDimensions(page, spacing[index]);
        page.columns = page.defaultDimensions.columns;
        page.rows = page.defaultDimensions.rows;
    }

    // CaptureGridMetrics can dispatch Shell messages. Do not install pages
    // from two different monitor samples in the same virtual coordinate space.
    if (updatingDisplayTopology_)
    {
        RECT extent{};
        bool hasPrimary = false;
        for (const auto& page : nextPages)
        {
            UnionRect(&extent, &extent, &page.bounds);
            hasPrimary |= page.isPrimary;
        }
        const RECT expected{0, 0, virtualWidth_, virtualHeight_};
        const DWORD shell = snowdesktop::ShellDesktopProcessId();
        if (!hasPrimary || !EqualRect(&extent, &expected) ||
            virtualLeft_ != GetSystemMetrics(SM_XVIRTUALSCREEN) || virtualTop_ != GetSystemMetrics(SM_YVIRTUALSCREEN) ||
            virtualWidth_ != GetSystemMetrics(SM_CXVIRTUALSCREEN) || virtualHeight_ != GetSystemMetrics(SM_CYVIRTUALSCREEN) ||
            exitRequested_ || ExplorerRecoveryActive() || !shell ||
            (customDesktopVisible_ && desktopHostExplorerProcessId_ && shell != desktopHostExplorerProcessId_))
        {
            ScheduleDisplayTopologyRefresh();
            return false;
        }
    }
    layoutWorkArea_ = MakeRect(0, 0, virtualWidth_, virtualHeight_);
    // Preserve the active page dimensions before rebuilding monitor geometry.
    // DPI, resolution and work-area changes may resize cells, but must not
    // replace an already established row/column count.
    if (preserveActiveDimensions)
    {
        for (const auto& page : gridPages_)
        {
            if (page.id.empty()) continue;
            savedPageColumns_[page.id] = std::max(1, page.columns);
            savedPageRows_[page.id] = std::max(1, page.rows);
        }
    }

    // The pages below are rebuilt from MONITORINFO::rcWork, so their work
    // areas no longer contain our previous Dock reservation. Discard the old
    // rectangles before ApplyDockWorkAreaReservation() runs; otherwise it
    // "restores" that stale reservation into the fresh work area and can
    // expand it across the Windows taskbar.
    dockAreas_.clear();
    dockAreaTargets_.clear();
    dockReservedAreas_.clear();
    dockWorkAreaReservationApplied_ = false;
    gridPages_ = std::move(nextPages);

    // 从枚举结果提取系统主屏 monitorId（供双锚点回退解析使用）
    primaryMonitorId_.clear();
    for (const auto& p : gridPages_)
        if (p.isPrimary) { primaryMonitorId_ = p.monitorId; break; }
    if (primaryMonitorId_.empty() && !gridPages_.empty())
        primaryMonitorId_ = gridPages_.front().monitorId;

    std::sort(gridPages_.begin(), gridPages_.end(), [](const GridPage& a, const GridPage& b) {
        return a.bounds.left < b.bounds.left;
    });

    ApplyPageMapping();
    return true;
}

GridSpan DesktopApp::ReadNewPageGridDimensions(const GridPage& target) const
{
    namespace native = snowdesktop::windows_desktop_layout;
    const auto spacing = native::GridSpacingForMonitors(gridPages_, native::CaptureGridMetrics());
    const auto index = static_cast<size_t>(&target - gridPages_.data());
    return native::GridDimensions(target, spacing[index]);
}

/**
 * @brief 将保存的列/行数设置应用到当前网格页面。
 */
void DesktopApp::ApplySavedGridDimensions()
{
    snowdesktop::page_mapping::Dimensions(PageMappingState(), PageMappingServices());
}

/**
 * @brief 根据固定行列数与图标间距比例重新计算页面布局。
 * @param page 目标网格页面。
 */
void DesktopApp::ApplyIconSpacingToPage(GridPage& page) const
{
    page.columns = std::max(1, page.columns);
    page.rows = std::max(1, page.rows);

    const int pageW = static_cast<int>(std::max<LONG>(
        1, page.workArea.right - page.workArea.left));
    const int pageH = static_cast<int>(std::max<LONG>(
        1, page.workArea.bottom - page.workArea.top));
    const RECT visualArea = IsRectEmptyRect(page.visualWorkArea)
        ? page.workArea : page.visualWorkArea;
    const int visualW = static_cast<int>(std::max<LONG>(
        1, visualArea.right - visualArea.left));
    const int visualH = static_cast<int>(std::max<LONG>(
        1, visualArea.bottom - visualArea.top));

    const auto sizing = snowdesktop::ResolvePageVisualSizing(visualW, visualH, page.columns, page.rows);
    const int baseMarginX = sizing.marginX, baseMarginY = sizing.marginY;
    page.itemPitchWidth = sizing.pitchWidth;
    page.itemPitchHeight = sizing.pitchHeight;
    const auto visualMetrics = GetPageItemVisualMetrics(page);

    const auto horizontal = snowdesktop::grid_spacing_rules::ResolveAxis(
        pageW, page.columns, baseMarginX, kGapPercentX,
        visualMetrics.minimumGridWidth, iconSpacingScale_);
    const auto vertical = snowdesktop::grid_spacing_rules::ResolveAxis(
        pageH, page.rows, baseMarginY, kGapPercentY,
        visualMetrics.minimumGridHeight, iconSpacingScale_);
    page.marginX = horizontal.margin;
    page.cellWidth = horizontal.cell;
    page.gapX = horizontal.gap;
    page.marginY = vertical.margin;
    page.cellHeight = vertical.cell;
    page.gapY = vertical.gap;
}

// ── 拖拽辅助函数 ──────────────────────────────────────────────

extern inline const GridPage* FindGridPage(const std::vector<GridPage>& pages, const std::wstring& pageId);
extern inline int GetGridAxisOffset(const GridPage& page, int index, bool horizontal);
extern inline RECT GetGridRect(const std::vector<GridPage>& pages, const GridCell& cell, GridSpan span);
extern inline int SlotFromCell(const std::vector<GridPage>& pages, const GridCell& cell);

/**
 * @brief 根据坐标计算网格轴上的索引位置（采用最近距离法）。
 * @param page 网格页面。
 * @param coordinate 像素坐标。
 * @param horizontal true 为水平轴，false 为垂直轴。
 * @return 最近的轴索引。
 */
int DesktopApp::GetGridAxisIndexFromPoint(const GridPage& page, int coordinate, bool horizontal)
{
    return GridPointAxisIndex(page, coordinate, horizontal);
}

/**
 * @brief 根据点坐标获取对应的网格单元格（页面 ID + 行列）。
 * @param point 客户区坐标。
 * @return 对应的 GridCell。
 */
GridCell DesktopApp::CellFromPoint(POINT point) const
{
    return GridCellFromPoint(gridPages_, point, GetFirstPageGridPage());
}

/**
 * @brief 拖拽放置用的网格命中：按左上角边界包含而非中心距离，
 *        使图标左上角越过单元格边界即命中该格，消除半格偏移。
 */
GridCell DesktopApp::CellFromPointForDrag(POINT point) const
{
    const GridPage* page = GridPageFromPoint(point);
    GridCell cell;
    if (!page) return cell;
    cell.pageId = page->id;

    auto axisIndexForDrag = [&](bool horizontal) -> int {
        const int count = horizontal ? page->columns : page->rows;
        const int coordinate = horizontal ? point.x : point.y;
        const int margin = horizontal ? page->marginX : page->marginY;
        const int cellSize = horizontal ? page->cellWidth : page->cellHeight;
        const int origin = (horizontal ? page->workArea.left : page->workArea.top) + margin;

        for (int i = 0; i < count; ++i)
        {
            const int cellLeft = origin + GetGridAxisOffset(*page, i, horizontal);
            const int cellRight = cellLeft + cellSize;
            if (coordinate < cellRight)
                return i;
        }
        return count - 1;
    };

    cell.column = axisIndexForDrag(true);
    cell.row = axisIndexForDrag(false);
    return cell;
}

GridCell DesktopApp::CellFromDragOrigin(POINT origin, POINT pointer) const
{
    return ResolveGridDragCell(gridPages_, pointer, origin, GetFirstPageGridPage());
}

/**
 * @brief 检查网格区域是否被未选中的项目或组件占据。
 * @param cell 起始单元格。
 * @param span 跨度。
 * @return 被占据返回 true。
 */
bool DesktopApp::IsGridAreaOccupiedByUnselected(const GridCell& cell, GridSpan span) const
{
    return snowdesktop::selected_desktop_move::Occupied({items_, widgets_, gridPages_, &pendingLandingCaches_}, cell, span,
        {[this](const auto& item) { return IsItemInAnyWidget(item); }, [this](const auto& widget) { return IsGroupedWidget(widget); }});
}

/**
 * @brief 构建选中项目的移动计划（将选中项目平移到目标单元格并保持相对位置）。
 * @param targetCell 目标单元格。
 * @return 移动计划列表，无法移动时返回空列表。
 */
std::vector<DesktopApp::PendingGridMove> DesktopApp::BuildSelectedMove(GridCell targetCell, const DragSourceList* sources) const
{
    const auto planned = snowdesktop::selected_desktop_move::Build({items_, widgets_, gridPages_, &pendingLandingCaches_}, std::move(targetCell),
        {[this](const auto& item) { return IsItemInAnyWidget(item); }, [this](const auto& widget) { return IsGroupedWidget(widget); }}, sources);
    std::vector<PendingGridMove> result;
    for (const auto& move : planned) result.push_back({move.index, move.cell, move.widget});
    return result;
}

/**
 * @brief 寻找最佳的放置单元格（优先沿拖拽方向查找空闲位置）。
 * @param targetCell 初始目标单元格。
 * @return 最佳的可用单元格。
 */
GridCell DesktopApp::FindBestDropCell(const DragSourceList& sourceList, GridCell targetCell) const
{
    // Share the nearest landing with both component previews and move hints.
    // Keep new-page requests anchored here until the full plan is committed.
    if (containers_.empty() || sourceList.origin != containers_.front().get())
    {
        const auto landings = BuildDesktopLandings(sourceList, targetCell, true);
        if (!landings.empty() && landings.front().cell.pageId == targetCell.pageId)
            return landings.front().cell;
        return targetCell;
    }
    return snowdesktop::selected_desktop_move::FindBest({items_, widgets_, gridPages_, &pendingLandingCaches_},
        {[this](const auto& item) { return IsItemInAnyWidget(item); }, [this](const auto& widget) { return IsGroupedWidget(widget); }},
        sourceList, std::move(targetCell), bestDropCellCache_,
        {!containers_.empty() && sourceList.origin == containers_.front().get(), dragSession_.IsActive(),
            dragSession_.CurrentPoint(), dragSession_.MouseDownPoint(), dragSession_.StaticSceneRevision()});
}

/**
 * @brief 将选中的项目移动到目标网格单元格。
 * @param targetCell 目标单元格。
 */
void DesktopApp::MoveSelectedItemsToCell(GridCell targetCell)
{
    std::vector<PendingGridMove> moves = BuildSelectedMove(std::move(targetCell));
    if (moves.empty()) return;
    for (const auto& move : moves)
    {
        if (move.widget)
        {
            widgets_[move.index].gridCell = move.cell;
            continue;
        }
        items_[move.index].gridCell = move.cell;
        items_[move.index].slot = SlotFromCell(gridPages_, move.cell);
    }
    LayoutItems();
    SaveLayoutSlots();
}

/**
 * @brief 更新拖拽组的原点位置（用于计算拖拽时的偏移）。
 */
void DesktopApp::UpdateDragGroupOrigin()
{
    int minCol = INT_MAX, minRow = INT_MAX;
    std::wstring anchorPageId;
    for (const auto& item : items_)
    {
        if (item.selected)
        {
            if (anchorPageId.empty()) anchorPageId = item.gridCell.pageId;
            minCol = std::min(minCol, item.gridCell.column);
            minRow = std::min(minRow, item.gridCell.row);
        }
    }
    for (const auto& widget : widgets_)
        if (widget.selected && snowdesktop::single_cell_widget::IsIconMode(widget) &&
            !IsGroupedWidget(widget))
        {
            if (anchorPageId.empty()) anchorPageId = widget.gridCell.pageId;
            minCol = std::min(minCol, widget.gridCell.column);
            minRow = std::min(minRow, widget.gridCell.row);
        }
    GridCell groupOrigin;
    const GridPage* firstPage = GetFirstPageGridPage();
    groupOrigin.pageId = anchorPageId.empty()
        ? (firstPage ? firstPage->id : L"")
        : anchorPageId;
    groupOrigin.column = minCol != INT_MAX ? minCol : 0;
    groupOrigin.row = minRow != INT_MAX ? minRow : 0;
    RECT groupRect = GetGridRect(gridPages_, groupOrigin, GridSpan{});
    dragGroupOriginX_ = groupRect.left;
    dragGroupOriginY_ = groupRect.top;
}
