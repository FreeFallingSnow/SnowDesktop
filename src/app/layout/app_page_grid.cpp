#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "layout/page_management_rules.h"
#include "common/l10n.h"
#include "layout/page_navigation_rules.h"
#include "layout/page_mapping.h"
#include "widget/runtime/widget_engine.h"
#include "widget/packages/widget_package_manager.h"
#include "common/utils.h"
#include "widgets/collection_group_rules.h"
#include "widgets/guide_widget_rules.h"
#include <commctrl.h>

// Desktop page topology, grid settings and page-to-monitor mapping.

namespace
{
constexpr std::uint64_t kPageLayoutHashOffset = 1469598103934665603ull;
constexpr std::uint64_t kPageLayoutHashPrime = 1099511628211ull;

bool ReferencesDesktopPage(const PendingLandingCache& cache,
    const std::unordered_set<std::wstring>* pageIds = nullptr)
{
    if (!cache.active) return false;
    const auto holdsPage = [&](const std::wstring& pageId) {
        return !pageId.empty() && (!pageIds || pageIds->contains(pageId));
    };
    return (cache.desktopInsertion && holdsPage(cache.desktopInsertion->cell.pageId)) ||
        std::ranges::any_of(cache.entries, [&](const auto& entry) {
            return entry.kind == DropLandingKind::DesktopCell && holdsPage(entry.cell.pageId);
        });
}

void MixPageLayoutHash(std::uint64_t& hash, std::uint64_t value) noexcept
{
    for (int shift = 0; shift < 64; shift += 8)
    {
        hash ^= (value >> shift) & 0xffu;
        hash *= kPageLayoutHashPrime;
    }
}

void MixPageLayoutHash(
    std::uint64_t& hash, std::wstring_view value) noexcept
{
    MixPageLayoutHash(hash, value.size());
    for (const wchar_t character : value)
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(character));
}

std::uint64_t PageLayoutRevision(
    const snowdesktop::PageLayoutSnapshot& snapshot) noexcept
{
    std::uint64_t hash = kPageLayoutHashOffset;
    MixPageLayoutHash(hash, snapshot.monitorCount);
    MixPageLayoutHash(hash, snapshot.pages.size());
    MixPageLayoutHash(hash, snapshot.editable ? 1u : 0u);
    for (const auto& page : snapshot.nativePages)
    {
        MixPageLayoutHash(hash, page.id);
        MixPageLayoutHash(hash, page.name);
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.columns));
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.rows));
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.maxColumns));
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.maxRows));
        MixPageLayoutHash(hash, page.gridConfigured ? 1u : 0u);
        MixPageLayoutHash(hash, page.visible ? 1u : 0u);
        MixPageLayoutHash(hash, page.widgetCount);
    }
    for (const auto& page : snapshot.pages)
    {
        MixPageLayoutHash(hash, page.id);
        MixPageLayoutHash(hash, page.name);
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.columns));
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.rows));
        MixPageLayoutHash(hash, page.itemCount);
        MixPageLayoutHash(hash, page.widgetCount);
        MixPageLayoutHash(hash, page.guideCount);
        MixPageLayoutHash(hash, static_cast<std::uint64_t>(page.role));
        MixPageLayoutHash(hash, page.monitorOrdinal);
        MixPageLayoutHash(hash, page.visible ? 1u : 0u);
        MixPageLayoutHash(hash, page.activeOnLastMonitor ? 1u : 0u);
    }
    return hash == 0 ? 1 : hash;
}
}

const GridPage* DesktopApp::GridPageFromPoint(POINT point) const
{
    const GridPage* fallback = GetFirstPageGridPage();
    for (const auto& page : gridPages_)
    {
        if (PtInRect(&page.bounds, point) || PtInRect(&page.workArea, point))
            return &page;
    }
    return fallback;
}

/**
 * @brief 根据屏幕坐标通过 MonitorFromPoint 查找所在的网格页面。
 * @param screenPoint 屏幕坐标（非客户区坐标）。
 * @return 指向对应 GridPage 的指针，未找到时返回第一个页面或 nullptr。
 */
const GridPage* DesktopApp::GridPageFromScreenPoint(POINT screenPoint) const
{
    HMONITOR hMonitor = MonitorFromPoint(screenPoint, MONITOR_DEFAULTTONEAREST);
    if (!hMonitor)
        return GetFirstPageGridPage();
    MONITORINFOEXW monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(hMonitor, &monitorInfo))
        return GetFirstPageGridPage();
    std::wstring monitorId = monitorInfo.szDevice[0] != L'\0'
        ? monitorInfo.szDevice
        : L"";
    for (const auto& page : gridPages_)
    {
        if (page.monitorId == monitorId)
            return &page;
    }
    return GetFirstPageGridPage();
}

snowdesktop::PageLayoutSnapshot DesktopApp::CapturePageLayoutSnapshot() const
{
    snowdesktop::PageLayoutSnapshot snapshot;
    const std::vector<size_t> monitorOrder = BuildMonitorRenderOrder();
    snapshot.monitorCount = monitorOrder.size();
    snapshot.editable = desktopItemsReady_ && !gridPages_.empty() &&
        !layoutReload_.Pending() && !pageMutationActive_ &&
        !dragSession_.IsActive() && !draggingWidget_ && !resizingWidget_ &&
        widgetAction_ == WidgetAction::None && !barWidgetDesktopPreview_;
    snapshot.pages.reserve(savedPageIds_.size());

    std::wstring activeLastPageId;
    if (!monitorOrder.empty() && monitorOrder.back() < gridPages_.size())
        activeLastPageId = gridPages_[monitorOrder.back()].id;

    const std::size_t fixedPageCount = snapshot.monitorCount == 0
        ? 0 : snapshot.monitorCount - 1;
    for (std::size_t index = 0; index < savedPageIds_.size(); ++index)
    {
        snowdesktop::PageLayoutEntry entry;
        entry.id = savedPageIds_[index];
        if (const auto name = savedPageNames_.find(entry.id); name != savedPageNames_.end())
            entry.name = name->second;

        if (const GridPage* visible = FindGridPage(gridPages_, entry.id))
        {
            entry.columns = std::max(1, visible->columns);
            entry.rows = std::max(1, visible->rows);
            entry.visible = true;
        }
        else
        {
            const auto dimensions = SavedOrDefaultPageGridDimensions(entry.id);
            entry.columns = dimensions.columns;
            entry.rows = dimensions.rows;
        }

        if (index < fixedPageCount)
        {
            entry.role = snowdesktop::PageLayoutRole::FixedMonitor;
            entry.monitorOrdinal = index + 1;
        }
        else if (snapshot.monitorCount != 0 && index == fixedPageCount)
        {
            entry.role = snowdesktop::PageLayoutRole::LastMonitorDefault;
            entry.monitorOrdinal = snapshot.monitorCount;
        }
        else
        {
            entry.role = snowdesktop::PageLayoutRole::Overflow;
        }
        entry.activeOnLastMonitor = !activeLastPageId.empty() &&
            entry.id == activeLastPageId;

        for (const auto& item : items_)
        {
            if (!item.name.empty() && item.gridCell.pageId == entry.id &&
                !IsItemInAnyWidget(item))
            {
                ++entry.itemCount;
            }
        }
        for (const auto& widget : widgets_)
        {
            if (widget.gridCell.pageId == entry.id &&
                !IsGroupedWidget(widget) &&
                !IsDockExclusiveWidgetId(widget.id))
            {
                ++entry.widgetCount;
                if (widget.type == DesktopWidgetType::Guide) ++entry.guideCount;
            }
        }
        snapshot.pages.push_back(std::move(entry));
    }
    snapshot.nativePages = CaptureNativeWidgetPages();
    snapshot.revision = PageLayoutRevision(snapshot);
    MixPageLayoutHash(snapshot.revision, pageMutationRevision_);
    // Counts alone cannot distinguish a replaced item or a move during a
    // confirmation. Include identity, ownership and occupied cells as well.
    const auto mixCell = [&](const auto& object) {
        MixPageLayoutHash(snapshot.revision, object.gridCell.pageId);
        MixPageLayoutHash(snapshot.revision, static_cast<std::uint64_t>(object.gridCell.column));
        MixPageLayoutHash(snapshot.revision, static_cast<std::uint64_t>(object.gridCell.row));
        MixPageLayoutHash(snapshot.revision, static_cast<std::uint64_t>(object.gridSpan.columns));
        MixPageLayoutHash(snapshot.revision, static_cast<std::uint64_t>(object.gridSpan.rows));
    };
    for (const auto& item : items_)
    {
        MixPageLayoutHash(snapshot.revision, item.layoutKey);
        mixCell(item);
    }
    for (const auto& widget : widgets_)
    {
        MixPageLayoutHash(snapshot.revision, widget.id);
        MixPageLayoutHash(snapshot.revision, widget.nativePlacement.display);
        mixCell(widget);
        for (const auto& key : widget.itemKeys) MixPageLayoutHash(snapshot.revision, key);
        for (const auto& id : widget.childWidgetIds) MixPageLayoutHash(snapshot.revision, id);
    }
    for (const auto index : monitorOrder)
        MixPageLayoutHash(snapshot.revision, gridPages_[index].monitorId);
    return snapshot;
}

snowdesktop::page_management::RemovalPlan DesktopApp::PlanPageRemoval(
    const std::wstring& pageId) const
{
    // Analysis and commit both recheck the live queue, including after a
    // confirmation dialog. Other pages remain editable during a transfer.
    const std::unordered_set<std::wstring> removing{pageId};
    if (std::ranges::any_of(pendingLandingCaches_, [&](const auto& cache) {
            return ReferencesDesktopPage(cache, &removing);
        })) return {};

    std::vector<snowdesktop::page_management::Placement> content;
    for (std::size_t i = 0; i < items_.size(); ++i)
    {
        const auto& item = items_[i];
        if (item.name.empty() || IsItemInAnyWidget(item) || item.gridCell.pageId == kDockPageId)
            continue;
        content.push_back({i, false, false, item.gridCell.pageId,
            item.gridCell.column, item.gridCell.row, item.gridSpan.columns, item.gridSpan.rows});
    }
    for (std::size_t i = 0; i < widgets_.size(); ++i)
    {
        const auto& widget = widgets_[i];
        if (IsGroupedWidget(widget) || IsDockExclusiveWidgetId(widget.id)) continue;
        content.push_back({i, true, widget.type == DesktopWidgetType::Guide, widget.gridCell.pageId,
            widget.gridCell.column, widget.gridCell.row, widget.gridSpan.columns, widget.gridSpan.rows});
    }
    return snowdesktop::page_management::PlanRemoval(CapturePageLayoutSnapshot(), pageId, content);
}

snowdesktop::PageRemovalImpact DesktopApp::AnalyzePageRemoval(const std::wstring& pageId) const
{
    return PlanPageRemoval(pageId).impact;
}

bool DesktopApp::CommitPageMutation(const std::function<void()>& change,
    const std::vector<std::size_t>& removedGuideIndices)
{
    // Save first so recovery/upgrade prompts run before candidate state exists.
    const auto expectedRevision = CapturePageLayoutSnapshot().revision;
    if (!SaveLayoutSlots(false)) return false;
    if (CapturePageLayoutSnapshot().revision != expectedRevision) return false;
    const auto oldIds = savedPageIds_;
    const auto oldIdentities = pageIdentities_;
    const auto oldNames = savedPageNames_;
    const auto oldColumns = savedPageColumns_;
    const auto oldRows = savedPageRows_;
    // Preserve resource-owning objects in place; only layout state changes.
    std::vector<LayoutRecord> oldItems;
    oldItems.reserve(items_.size());
    for (const auto& item : items_)
        oldItems.push_back({item.gridCell, item.gridSpan, item.largeIcon, true, item.slot});
    std::vector<GridCell> oldWidgetCells;
    oldWidgetCells.reserve(widgets_.size());
    for (const auto& widget : widgets_) oldWidgetCells.push_back(widget.gridCell);
    std::vector<std::pair<std::size_t, DesktopWidget>> removedGuides;
    removedGuides.reserve(removedGuideIndices.size());
    const auto oldRecords = layoutRecords_;
    const auto oldGrid = gridPages_;
    const auto oldTopologyHidden = displayTopologyHiddenPageIds_;
    const auto oldLastPage = lastMonitorPageId_;
    const int oldOffset = pageOffset_;
    const auto oldRevision = pageMutationRevision_;
    pageMutationActive_ = true;
    const bool saved = snowdesktop::page_management::Commit([&] {
        change();
        for (auto it = removedGuideIndices.rbegin(); it != removedGuideIndices.rend(); ++it)
        {
            removedGuides.emplace_back(*it, std::move(widgets_[*it]));
            widgets_.erase(widgets_.begin() + static_cast<std::ptrdiff_t>(*it));
        }
        // Do not publish a page notification for uncommitted candidate state.
        lastMonitorPageId_.clear();
        PruneEmptyOverflowPages();
        PadPagesToMonitorCount();
        CompactPageIds();
        MapPagesToMonitors();
        ApplySavedGridDimensions();
    }, [&] { return SaveLayoutSlots(false); }, [&] {
        savedPageIds_ = oldIds;
        pageIdentities_ = oldIdentities;
        savedPageNames_ = oldNames;
        savedPageColumns_ = oldColumns;
        savedPageRows_ = oldRows;
        for (std::size_t i = 0; i < items_.size(); ++i)
        {
            items_[i].gridCell = std::move(oldItems[i].cell);
            items_[i].gridSpan = oldItems[i].span;
            items_[i].largeIcon = std::move(oldItems[i].largeIcon);
            items_[i].slot = oldItems[i].legacySlot;
        }
        for (auto it = removedGuides.rbegin(); it != removedGuides.rend(); ++it)
            widgets_.insert(widgets_.begin() + static_cast<std::ptrdiff_t>(it->first),
                std::move(it->second));
        for (std::size_t i = 0; i < widgets_.size(); ++i)
            widgets_[i].gridCell = std::move(oldWidgetCells[i]);
        layoutRecords_ = oldRecords;
        gridPages_ = oldGrid;
        displayTopologyHiddenPageIds_ = oldTopologyHidden;
        lastMonitorPageId_ = oldLastPage;
        pageOffset_ = oldOffset;
        pageMutationRevision_ = oldRevision;
        layoutSavePending_ = false;
    });
    if (saved)
    {
        ++pageMutationRevision_;
    }
    pageMutationActive_ = false;
    ApplyDockWorkAreaReservation();
    RebuildContainersAndItems();
    LayoutItems();
    PublishDesktopPages();
    RefreshIconBitmapResolution();
    InvalidateDragStaticScene();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
    if (saved && (pageNotifyActive_ || oldLastPage != lastMonitorPageId_))
    {
        const auto order = BuildMonitorRenderOrder();
        if (!order.empty())
        {
            const auto current = std::ranges::find(savedPageIds_, gridPages_[order.back()].id);
            if (current != savedPageIds_.end())
                ShowPageNotify(GetPageDisplayName(static_cast<int>(current - savedPageIds_.begin())));
        }
    }
    return saved;
}

snowdesktop::PageLayoutOperationResult DesktopApp::RenamePage(
    std::uint64_t expectedRevision, const std::wstring& pageId, const std::wstring& name)
{
    using snowdesktop::PageLayoutOperationStatus;
    auto current = CapturePageLayoutSnapshot();
    if (current.revision != expectedRevision)
        return {PageLayoutOperationStatus::Stale, {}, std::move(current)};
    const auto normalized = snowdesktop::page_management::NormalizeName(name);
    if (!normalized)
        return {PageLayoutOperationStatus::Invalid, _LW("settings.pages.nameInvalid"), std::move(current)};
    if (!current.editable || std::ranges::find(savedPageIds_, pageId) == savedPageIds_.end())
        return {PageLayoutOperationStatus::Invalid, _LW("settings.pages.busy"), std::move(current)};
    const bool saved = CommitPageMutation([&] {
        if (normalized->empty()) savedPageNames_.erase(pageId);
        else savedPageNames_[pageId] = *normalized;
    });
    return {saved ? PageLayoutOperationStatus::Succeeded : PageLayoutOperationStatus::Failed,
        {}, CapturePageLayoutSnapshot()};
}

snowdesktop::PageLayoutOperationResult DesktopApp::RemovePage(
    std::uint64_t expectedRevision, const std::wstring& pageId)
{
    using snowdesktop::PageLayoutOperationStatus;
    auto current = CapturePageLayoutSnapshot();
    if (current.revision != expectedRevision)
        return {PageLayoutOperationStatus::Stale, {}, std::move(current)};
    const auto plan = PlanPageRemoval(pageId);
    if (!plan.impact.valid)
        return {PageLayoutOperationStatus::Invalid, _LW("settings.pages.deleteUnavailable"), std::move(current)};
    const bool saved = CommitPageMutation([&] {
        for (const auto& move : plan.moved)
        {
            const GridCell cell{move.pageId, move.column, move.row};
            if (move.widget) widgets_[move.index].gridCell = cell;
            else
            {
                items_[move.index].gridCell = cell;
                const auto target = std::ranges::find(plan.pages, move.pageId, &snowdesktop::PageLayoutEntry::id);
                items_[move.index].slot = move.column * target->rows + move.row;
            }
        }
        // Hidden members retain their ownership and data, but their return
        // positions must not refer to a deleted/reused page identity.
        for (auto& item : items_)
            if (item.gridCell.pageId == pageId)
                item.gridCell = {plan.destinationId, 0, 0};
        for (auto& widget : widgets_)
            if (widget.gridCell.pageId == pageId && widget.type != DesktopWidgetType::Guide)
                widget.gridCell = {plan.destinationId, 0, 0};
        pageIdentities_.erase(pageId);
        savedPageIds_.clear();
        for (const auto& page : plan.pages)
        {
            savedPageIds_.push_back(page.id);
            savedPageColumns_[page.id] = page.columns;
            savedPageRows_[page.id] = page.rows;
        }
        savedPageColumns_.erase(pageId);
        savedPageRows_.erase(pageId);
        savedPageNames_.erase(pageId);
        const auto destination = std::ranges::find(savedPageIds_, plan.destinationId);
        pageOffset_ = std::max(0, static_cast<int>(destination - savedPageIds_.begin()) -
            static_cast<int>(gridPages_.size()) + 1);
    }, plan.removedGuides);
    return {saved ? PageLayoutOperationStatus::Succeeded : PageLayoutOperationStatus::Failed,
        {}, CapturePageLayoutSnapshot()};
}

void DesktopApp::ConfirmPageRemoval(const std::wstring& pageId, POINT point)
{
    const auto snapshot = CapturePageLayoutSnapshot();
    const auto page = std::ranges::find(snapshot.pages, pageId, &snowdesktop::PageLayoutEntry::id);
    const auto impact = AnalyzePageRemoval(pageId);
    if (page == snapshot.pages.end() || !impact.valid) return;
    if (impact.RequiresConfirmation())
    {
        const auto message = _LFW("settings.pages.deleteConfirm.message",
            GetPageDisplayName(static_cast<int>(page - snapshot.pages.begin())),
            std::to_wstring(impact.itemCount), std::to_wstring(impact.widgetCount));
        const TASKDIALOG_BUTTON buttons[] = {
            {IDYES, _LW("settings.pages.delete")}, {IDCANCEL, _LW("app.settings.cancel")}};
        TASKDIALOGCONFIG dialog{};
        dialog.cbSize = sizeof(dialog);
        dialog.hwndParent = controlHwnd_ ? controlHwnd_ : hwnd_;
        dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
        dialog.pszWindowTitle = L"SnowDesktop";
        dialog.pszMainInstruction = _LW("settings.pages.deleteConfirm.title");
        dialog.pszContent = message.c_str();
        dialog.pszMainIcon = TD_WARNING_ICON;
        dialog.pButtons = buttons;
        dialog.cButtons = static_cast<UINT>(std::size(buttons));
        dialog.nDefaultButton = IDCANCEL;
        dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&point);
        dialog.pfCallback = +[](HWND window, UINT notification, WPARAM, LPARAM, LONG_PTR data) -> HRESULT {
            if (notification != TDN_CREATED) return S_OK;
            const auto anchor = *reinterpret_cast<const POINT*>(data);
            MONITORINFO monitor{sizeof(monitor)};
            RECT bounds{};
            if (GetWindowRect(window, &bounds) && GetMonitorInfoW(
                    MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor))
                SetWindowPos(window, nullptr,
                    monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - (bounds.right - bounds.left)) / 2,
                    monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - (bounds.bottom - bounds.top)) / 2,
                    0, 0, SWP_NOSIZE | SWP_NOZORDER);
            return S_OK;
        };
        int selected = IDCANCEL;
        if (FAILED(snowdesktop::operation_feedback::ShowTaskDialog(&dialog, &selected, nullptr, nullptr)) || selected != IDYES) return;
    }
    const auto result = RemovePage(snapshot.revision, pageId);
    if (!result.Succeeded())
        snowdesktop::operation_feedback::ShowMessageBox(controlHwnd_ ? controlHwnd_ : hwnd_,
            result.status == snowdesktop::PageLayoutOperationStatus::Stale
                ? _LW("settings.pages.status.stale")
                : (result.message.empty() ? _LW("settings.pages.status.failed") : result.message.c_str()),
            _LW("settings.pages.delete"), MB_OK | MB_ICONWARNING);
}

snowdesktop::PageGridChangeImpact DesktopApp::AnalyzePageGridChange(
    const std::wstring& pageId, int columns, int rows) const
{
    snowdesktop::PageGridChangeImpact impact;
    impact.pageId = pageId;
    impact.columns = columns;
    impact.rows = rows;
    if (snowdesktop::native_widgets::PageNumber(pageId))
    {
        const auto pages = CaptureNativeWidgetPages();
        const auto page = std::ranges::find(pages, pageId, &snowdesktop::PageLayoutEntry::id);
        if (page == pages.end()) return impact;
        impact.previousColumns = page->columns;
        impact.previousRows = page->rows;
        impact.valid = columns >= 1 && columns <= page->maxColumns && rows >= 1 && rows <= page->maxRows;
        return impact;
    }
    if (pageId.empty() || columns < 1 || columns > 50 ||
        rows < 1 || rows > 50 ||
        std::ranges::find(savedPageIds_, pageId) == savedPageIds_.end())
    {
        return impact;
    }

    if (const GridPage* page = FindGridPage(gridPages_, pageId))
    {
        impact.previousColumns = std::max(1, page->columns);
        impact.previousRows = std::max(1, page->rows);
    }
    else
    {
        const auto dimensions = SavedOrDefaultPageGridDimensions(pageId);
        impact.previousColumns = dimensions.columns;
        impact.previousRows = dimensions.rows;
    }
    impact.valid = true;

    for (const auto& widget : widgets_)
    {
        if (widget.gridCell.pageId != pageId || IsGroupedWidget(widget) ||
            IsDockExclusiveWidgetId(widget.id))
        {
            continue;
        }
        const GridSpan clamped = ClampWidgetGridSpan(
            widget, widget.gridSpan, columns, rows);
        if (clamped.columns != widget.gridSpan.columns ||
            clamped.rows != widget.gridSpan.rows)
        {
            ++impact.resizedWidgetCount;
        }
        if (widget.gridCell.column < 0 || widget.gridCell.row < 0 ||
            widget.gridCell.column + clamped.columns > columns ||
            widget.gridCell.row + clamped.rows > rows)
        {
            ++impact.displacedWidgetCount;
        }
    }
    for (const auto& item : items_)
    {
        if (item.name.empty() || item.gridCell.pageId != pageId ||
            IsItemInAnyWidget(item))
        {
            continue;
        }
        const int itemColumns = std::clamp(
            item.gridSpan.columns, 1, std::max(1, columns));
        const int itemRows = std::clamp(
            item.gridSpan.rows, 1, std::max(1, rows));
        if (item.gridCell.column < 0 || item.gridCell.row < 0 ||
            item.gridCell.column + itemColumns > columns ||
            item.gridCell.row + itemRows > rows)
        {
            ++impact.displacedItemCount;
        }
    }
    return impact;
}

snowdesktop::PageLayoutOperationResult
DesktopApp::ApplyPageOrderFromSettings(
    std::uint64_t expectedRevision,
    const std::vector<std::wstring>& pageIds)
{
    snowdesktop::PageLayoutOperationResult result;
    const auto current = CapturePageLayoutSnapshot();
    if (current.revision != expectedRevision)
    {
        result.status = snowdesktop::PageLayoutOperationStatus::Stale;
        result.snapshot = current;
        return result;
    }
    if (!snowdesktop::IsValidPageOrder(savedPageIds_, pageIds))
    {
        result.status = snowdesktop::PageLayoutOperationStatus::Invalid;
        result.snapshot = current;
        return result;
    }
    if (savedPageIds_ == pageIds)
    {
        result.status = (!layoutSavePending_ || SaveLayoutSlots(false))
            ? snowdesktop::PageLayoutOperationStatus::Succeeded
            : snowdesktop::PageLayoutOperationStatus::Failed;
        result.snapshot = current;
        return result;
    }

    std::wstring activeLastPageId;
    const std::vector<size_t> monitorOrder = BuildMonitorRenderOrder();
    if (!monitorOrder.empty() && monitorOrder.back() < gridPages_.size())
        activeLastPageId = gridPages_[monitorOrder.back()].id;

    savedPageIds_ = pageIds;
    ++pageMutationRevision_;
    if (!activeLastPageId.empty())
    {
        const auto active = std::ranges::find(savedPageIds_, activeLastPageId);
        if (active != savedPageIds_.end())
        {
            const std::size_t activeIndex = static_cast<std::size_t>(
                std::distance(savedPageIds_.begin(), active));
            const std::size_t lastDefaultIndex = monitorOrder.empty()
                ? 0 : monitorOrder.size() - 1;
            pageOffset_ = activeIndex >= lastDefaultIndex
                ? static_cast<int>(activeIndex - lastDefaultIndex)
                : 0;
        }
    }

    CompactPageIds();
    ApplyPageMapping();
    const bool saved = SaveLayoutSlots(false);
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateDragStaticScene();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);

    result.status = saved ? snowdesktop::PageLayoutOperationStatus::Succeeded
        : snowdesktop::PageLayoutOperationStatus::Failed;
    result.snapshot = CapturePageLayoutSnapshot();
    return result;
}

snowdesktop::PageLayoutOperationResult
DesktopApp::ApplyPageGridFromSettings(
    std::uint64_t expectedRevision,
    const std::wstring& pageId, int columns, int rows)
{
    snowdesktop::PageLayoutOperationResult result;
    const auto current = CapturePageLayoutSnapshot();
    if (current.revision != expectedRevision)
    {
        result.status = snowdesktop::PageLayoutOperationStatus::Stale;
        result.snapshot = current;
        return result;
    }
    if (snowdesktop::native_widgets::PageNumber(pageId))
    {
        const auto& pages = current.nativePages;
        const auto page = std::ranges::find(pages, pageId, &snowdesktop::PageLayoutEntry::id);
        const bool reset = columns == 0 && rows == 0;
        if (!current.editable || page == pages.end() ||
            (!reset && (columns < 1 || columns > page->maxColumns || rows < 1 || rows > page->maxRows)))
            return {snowdesktop::PageLayoutOperationStatus::Invalid, {}, current};

        // Do not run software page displacement, rewrite spans or change anchors.
        const auto previous = nativePageGrids_;
        if (reset) nativePageGrids_.erase(pageId);
        else nativePageGrids_[pageId] = {columns, rows};
        const bool saved = SaveLayoutSlots(false);
        if (!saved) nativePageGrids_ = previous;
        else RefreshNativeWidgets();
        return {saved ? snowdesktop::PageLayoutOperationStatus::Succeeded :
            snowdesktop::PageLayoutOperationStatus::Failed, {}, CapturePageLayoutSnapshot()};
    }
    const auto impact = AnalyzePageGridChange(pageId, columns, rows);
    if (!impact.valid)
    {
        result.status = snowdesktop::PageLayoutOperationStatus::Invalid;
        result.snapshot = current;
        return result;
    }
    if (impact.previousColumns == columns && impact.previousRows == rows)
    {
        result.status = (!layoutSavePending_ || SaveLayoutSlots(false))
            ? snowdesktop::PageLayoutOperationStatus::Succeeded
            : snowdesktop::PageLayoutOperationStatus::Failed;
        result.snapshot = current;
        return result;
    }

    savedPageColumns_[pageId] = columns;
    savedPageRows_[pageId] = rows;
    for (auto& page : gridPages_)
    {
        if (page.id != pageId)
            continue;
        page.columns = columns;
        page.rows = rows;
        ApplyIconSpacingToPage(page);
        break;
    }
    ApplyDockWorkAreaReservation();
    RelayoutDisplacedItems();
    ApplyPageMapping();
    const bool saved = SaveLayoutSlots(false);
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateDragStaticScene();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);

    result.status = saved ? snowdesktop::PageLayoutOperationStatus::Succeeded
        : snowdesktop::PageLayoutOperationStatus::Failed;
    result.snapshot = CapturePageLayoutSnapshot();
    return result;
}

snowdesktop::PageLayoutOperationResult DesktopApp::AddPageFromSettings(
    std::uint64_t expectedRevision)
{
    snowdesktop::PageLayoutOperationResult result;
    const auto current = CapturePageLayoutSnapshot();
    if (current.revision != expectedRevision)
    {
        result.status = snowdesktop::PageLayoutOperationStatus::Stale;
        result.snapshot = current;
        return result;
    }

    AddNewPage(false);
    result.snapshot = CapturePageLayoutSnapshot();
    result.status = layoutSavePending_ || result.snapshot.revision == current.revision
        ? snowdesktop::PageLayoutOperationStatus::Failed
        : snowdesktop::PageLayoutOperationStatus::Succeeded;
    return result;
}

/**
 * @brief 在右键菜单所在页面调整行数（增/减）。
 * @param delta 行数变化量（正数增加，负数减少）。
 */
void DesktopApp::AdjustGridRows(int delta)
{
    if (gridPages_.empty()) return;
    POINT clientPoint = lastContextMenuScreenPoint_;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* found = GridPageFromPoint(clientPoint);
    if (!found) return;
    GridPage* targetPage = nullptr;
    for (auto& page : gridPages_)
        if (page.id == found->id) { targetPage = &page; break; }
    if (!targetPage) return;

    constexpr int kMinRows = 1;
    constexpr int kMaxRows = 50;
    const int newRows = std::clamp(targetPage->rows + delta, kMinRows, kMaxRows);
    if (newRows == targetPage->rows) return;

    targetPage->rows = newRows;
    ApplyIconSpacingToPage(*targetPage);
    savedPageColumns_[targetPage->id] = targetPage->columns;
    savedPageRows_[targetPage->id] = targetPage->rows;
    ApplyDockWorkAreaReservation();
    RelayoutDisplacedItems();
    SaveLayoutSlots();
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

/**
 * @brief 在右键菜单所在页面调整列数（增/减）。
 * @param delta 列数变化量（正数增加，负数减少）。
 */
void DesktopApp::AdjustGridColumns(int delta)
{
    if (gridPages_.empty()) return;
    POINT clientPoint = lastContextMenuScreenPoint_;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* found = GridPageFromPoint(clientPoint);
    if (!found) return;
    GridPage* targetPage = nullptr;
    for (auto& page : gridPages_)
        if (page.id == found->id) { targetPage = &page; break; }
    if (!targetPage) return;

    constexpr int kMinColumns = 1;
    constexpr int kMaxColumns = 50;
    const int newColumns = std::clamp(targetPage->columns + delta, kMinColumns, kMaxColumns);
    if (newColumns == targetPage->columns) return;

    targetPage->columns = newColumns;
    ApplyIconSpacingToPage(*targetPage);
    savedPageColumns_[targetPage->id] = targetPage->columns;
    savedPageRows_[targetPage->id] = targetPage->rows;
    ApplyDockWorkAreaReservation();
    RelayoutDisplacedItems();
    SaveLayoutSlots();
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

/**
 * @brief 将右键所在页面一次性设置为指定列数和行数。
 * @param columns 目标列数。
 * @param rows 目标行数。
 */
void DesktopApp::SetGridDimensions(int columns, int rows)
{
    if (gridPages_.empty()) return;

    POINT clientPoint = lastContextMenuScreenPoint_;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* found = GridPageFromPoint(clientPoint);
    if (!found) return;

    GridPage* targetPage = nullptr;
    for (auto& page : gridPages_)
    {
        if (page.id == found->id)
        {
            targetPage = &page;
            break;
        }
    }
    if (!targetPage) return;

    constexpr int kMinGridSize = 1;
    constexpr int kMaxGridSize = 50;
    const int newColumns = std::clamp(columns, kMinGridSize, kMaxGridSize);
    const int newRows = std::clamp(rows, kMinGridSize, kMaxGridSize);
    if (targetPage->columns == newColumns && targetPage->rows == newRows)
        return;

    targetPage->columns = newColumns;
    targetPage->rows = newRows;
    ApplyIconSpacingToPage(*targetPage);
    savedPageColumns_[targetPage->id] = targetPage->columns;
    savedPageRows_[targetPage->id] = targetPage->rows;
    ApplyDockWorkAreaReservation();
    RelayoutDisplacedItems();
    SaveLayoutSlots();
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

/**
 * @brief 根据显示器物理尺寸估算舒适的桌面网格行列数。
 *
 * 以 27 英寸为舒适密度基准，并对物理尺寸采用平方根弱缩放。
 * 因此小屏只适度减少行列，不会因对角线较小而把图标放得过大；
 * 27 英寸 16:9 显示器仍得到约 27 列 × 11 行。
 */
GridSpan DesktopApp::CalculateRecommendedGridDimensions(
    int aspectWidth, int aspectHeight, float diagonalInches) const
{
    if (aspectWidth <= 0 || aspectHeight <= 0 || diagonalInches <= 0.0f)
        return {1, 1};

    constexpr float kReferenceDiagonalInches = 27.0f;
    constexpr float kComfortableCellWidthInches = 0.87f;
    constexpr float kComfortableCellHeightInches = 1.20f;
    const float effectiveDiagonal = kReferenceDiagonalInches * std::sqrt(
        diagonalInches / kReferenceDiagonalInches);
    const float aspectDiagonal = std::sqrt(
        static_cast<float>(aspectWidth * aspectWidth + aspectHeight * aspectHeight));
    const float physicalWidth =
        effectiveDiagonal * static_cast<float>(aspectWidth) / aspectDiagonal;
    const float physicalHeight =
        effectiveDiagonal * static_cast<float>(aspectHeight) / aspectDiagonal;

    GridSpan result;
    result.columns = std::clamp(
        static_cast<int>(std::round(physicalWidth / kComfortableCellWidthInches)),
        4, 50);
    result.rows = std::clamp(
        static_cast<int>(std::round(physicalHeight / kComfortableCellHeightInches)),
        3, 50);
    return result;
}

/**
 * @brief 从坐标点所在显示器切换首屏锁定（持久化，与末屏锁互斥平移）。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::ToggleFirstPagePin(POINT screenPoint)
{
    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* page = GridPageFromPoint(clientPoint);
    if (!page || page->monitorId.empty()) return;

    if (firstPageMonitorId_ == page->monitorId)
    {
        firstPageMonitorId_.clear();          // toggle off → 取消锁定
    }
    else
    {
        firstPageMonitorId_ = page->monitorId;
        if (lastPageMonitorId_ == page->monitorId)  // 互斥平移
            lastPageMonitorId_.clear();
    }
    pageOffset_ = 0;
    UpdateLayoutWorkArea();
    LayoutItems();
    SaveLayoutSlots();
    InvalidateRect(hwnd_, nullptr, TRUE);
    RestoreDesktopWindowLayer();
}

/**
 * @brief 从坐标点所在显示器切换末屏锁定（持久化，与首屏锁互斥平移）。
 * @param screenPoint 屏幕坐标点。
 */
void DesktopApp::ToggleLastPagePin(POINT screenPoint)
{
    POINT clientPoint = screenPoint;
    ScreenToClient(hwnd_, &clientPoint);
    const GridPage* page = GridPageFromPoint(clientPoint);
    if (!page || page->monitorId.empty()) return;

    if (lastPageMonitorId_ == page->monitorId)
    {
        lastPageMonitorId_.clear();           // toggle off → 取消锁定
    }
    else
    {
        lastPageMonitorId_ = page->monitorId;
        if (firstPageMonitorId_ == page->monitorId)  // 互斥平移
            firstPageMonitorId_.clear();
    }
    pageOffset_ = 0;
    UpdateLayoutWorkArea();
    LayoutItems();
    SaveLayoutSlots();
    InvalidateRect(hwnd_, nullptr, TRUE);
    RestoreDesktopWindowLayer();
}

/**
 * @brief 设置图标间距比例（0.5 ~ 2.0），并重新布局。
 * @param value 新的间距倍率。
 */
void DesktopApp::PreviewIconSpacing(float value)
{
    const float clamped = snowdesktop::layout_spacing_rules::
        ClampScale(value);
    if (clamped == iconSpacingScale_) return;
    iconSpacingScale_ = clamped;
    for (auto& page : gridPages_)
        ApplyIconSpacingToPage(page);

    // A spacing preview changes only geometry. Existing runtime desktop items
    // point at these model records, so update their bounds directly. Widget
    // item rectangles are cached by their containers, so invalidate those
    // caches after updating widget bounds; the synchronous preview paint below
    // then rebuilds drawing, hit testing, and mosaic geometry from one layout.
    for (auto& item : items_)
    {
        if (item.name.empty()) continue;
        item.bounds = GetGridRect(
            gridPages_, item.gridCell, item.gridSpan);
    }
    for (auto& widget : widgets_)
    {
        if (IsGroupedWidget(widget)) continue;
        const GridPage* page = FindGridPage(
            gridPages_, widget.gridCell.pageId);
        if (page)
            widget.cellScale = GetGridPageCuScale(*page);
        widget.bounds = GetGridRect(
            gridPages_, widget.gridCell, widget.gridSpan);
    }
    for (auto& container : containers_)
    {
        if (auto* widgetContainer =
                dynamic_cast<WidgetContainer*>(container.get()))
            widgetContainer->InvalidateSlots();
    }
    iconSpacingPreviewActive_ = true;
    InvalidateDragStaticScene();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        // Settings-slider mouse moves can continuously occupy the queue, and
        // WM_PAINT is generated only after higher-priority input drains. Paint
        // and submit this preview synchronously so the retained DComp surface
        // cannot alternate between the committed value and a delayed preview.
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
}

void DesktopApp::SetIconSpacing(float value)
{
    const float clamped = snowdesktop::layout_spacing_rules::
        ClampScale(value);
    const bool changed = clamped != iconSpacingScale_;
    if (!changed && !iconSpacingPreviewActive_) return;
    iconSpacingScale_ = clamped;
    for (auto& page : gridPages_)
        ApplyIconSpacingToPage(page);
    ApplyDockWorkAreaReservation();
    LayoutItems();
    RefreshIconBitmapResolution();
    SaveLayoutSlots();
    iconSpacingPreviewActive_ = false;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DesktopApp::PreviewContentSpacing(float vertical, float listRows)
{
    using snowdesktop::layout_spacing_rules::ClampRowSpacingScale;
    vertical = ClampRowSpacingScale(vertical);
    listRows = ClampRowSpacingScale(listRows);
    if (vertical == scrollingIconSpacingYScale_ && listRows == listRowSpacingScale_)
        return;
    scrollingIconSpacingYScale_ = vertical;
    listRowSpacingScale_ = listRows;
    contentSpacingPreviewActive_ = true;
    InvalidateAllWidgetSlots();
    for (const auto& container : containers_)
    {
        if (auto* group = dynamic_cast<FileGroup*>(container.get()))
            group->InvalidateHostedView();
    }
    if (dockFolderPopupContainer_) dockFolderPopupContainer_->InvalidateSlots();
    InvalidateCollectionPopupContent();
    RefreshOpenCollectionPopupGeometry();
    InvalidateDragStaticScene();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
}

void DesktopApp::SetContentSpacing(float vertical, float listRows)
{
    PreviewContentSpacing(vertical, listRows);
    if (!contentSpacingPreviewActive_) return;
    LayoutItems();
    SaveLayoutSlots();
    contentSpacingPreviewActive_ = false;
}

/**
 * @brief 轻量预览页面级图标大小。
 *
 * 标题字号、两行标题高度、标题间距和本地标题宽度均保持不变；
 * 仅页面视觉度量中的图标边长以及由它决定的项目总高度发生变化。
 */
void DesktopApp::PreviewItemIconSize(float value)
{
    const float clamped = std::clamp(value,
        kMinimumItemIconSizeScale, kMaximumItemIconSizeScale);
    if (clamped == itemIconSizeScale_) return;
    itemIconSizeScale_ = clamped;
    for (auto& page : gridPages_)
        ApplyIconSpacingToPage(page);
    ApplyDockWorkAreaReservation();

    for (auto& item : items_)
    {
        if (item.name.empty()) continue;
        item.bounds = GetGridRect(
            gridPages_, item.gridCell, item.gridSpan);
    }
    for (auto& widget : widgets_)
    {
        if (IsGroupedWidget(widget)) continue;
        const GridPage* page = FindGridPage(
            gridPages_, widget.gridCell.pageId);
        if (page)
            widget.cellScale = GetGridPageCuScale(*page);
        widget.bounds = GetGridRect(
            gridPages_, widget.gridCell, widget.gridSpan);
    }
    if (!SynchronizeDockContainerAreas())
        LayoutItems();
    else
    {
        for (auto& container : containers_)
            container->InvalidateSlots();
    }
    itemIconSizePreviewActive_ = true;
    InvalidateDragStaticScene();
    if (floatingDockHostActive_)
        UpdateFloatingDockWindowBounds();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, FALSE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
}

/**
 * @brief 提交页面级图标大小并刷新相关布局与位图分辨率。
 */
void DesktopApp::SetItemIconSize(float value)
{
    const float clamped = std::clamp(value,
        kMinimumItemIconSizeScale, kMaximumItemIconSizeScale);
    const bool changed = clamped != itemIconSizeScale_;
    if (!changed && !itemIconSizePreviewActive_) return;
    itemIconSizeScale_ = clamped;
    for (auto& page : gridPages_)
        ApplyIconSpacingToPage(page);
    ApplyDockWorkAreaReservation();
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateDockContainers();
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    itemIconSizePreviewActive_ = false;
    if (floatingDockHostActive_)
        UpdateFloatingDockWindowBounds();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateDockRects(TRUE);
}

/**
 * @brief 以增量方式调整图标间距比例。
 * @param delta 间距变化量。
 */
void DesktopApp::AdjustIconSpacing(float delta)
{
    const float newValue = snowdesktop::layout_spacing_rules::
        ClampScale(iconSpacingScale_ + delta);
    SetIconSpacing(newValue);
}

/**
 * @brief 设置图标标题字号，重新创建文本格式并刷新。
 * @param value 新的字号。
 */
void DesktopApp::SetItemFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    const bool changed = valueCu != itemFontSizeCu_;
    if (!changed && !itemFontSizePreviewActive_) return;
    itemFontSizeCu_ = valueCu;
    RecreateItemTextFormat();

    // Dock icon geometry is derived from the grid icon size, which in turn
    // reserves space for the current two-line title height. Rebuild both the
    // work-area reservation and cached Dock slots before repainting; otherwise
    // the Dock keeps drawing its previous-size slots until another interaction.
    ApplyDockWorkAreaReservation();
    LayoutItems();
    RefreshIconBitmapResolution();
    InvalidateDockContainers();
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    itemFontSizePreviewActive_ = false;
    if (floatingDockHostActive_)
        UpdateFloatingDockWindowBounds();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateDockRects(TRUE);
}

void DesktopApp::PreviewItemFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    if (valueCu == itemFontSizeCu_) return;
    itemFontSizeCu_ = valueCu;
    itemFontSizePreviewActive_ = true;
    RecreateItemTextFormat();
    ApplyDockWorkAreaReservation();
    LayoutItems();
    InvalidateDockContainers();
    InvalidateDragStaticScene();
    if (floatingDockHostActive_)
        UpdateFloatingDockWindowBounds();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, TRUE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
    InvalidateDockRects(TRUE);
}

void DesktopApp::SetListItemFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    const bool changed = valueCu != listItemFontSizeCu_;
    if (!changed && !listItemFontSizePreviewActive_) return;
    listItemFontSizeCu_ = valueCu;
    RecreateComponentListTextFormat();
    for (auto& container : containers_)
    {
        if (auto* widget =
                dynamic_cast<WidgetContainer*>(container.get()))
            widget->InvalidateSlots();
    }
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    listItemFontSizePreviewActive_ = false;
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateFloatingDockWindow(false);
}

void DesktopApp::PreviewListItemFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    if (valueCu == listItemFontSizeCu_) return;
    listItemFontSizeCu_ = valueCu;
    listItemFontSizePreviewActive_ = true;
    RecreateComponentListTextFormat();
    for (auto& container : containers_)
    {
        if (auto* widget = dynamic_cast<WidgetContainer*>(container.get()))
            widget->InvalidateSlots();
    }
    InvalidateDragStaticScene();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, TRUE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
    InvalidateFloatingDockWindow(false);
}

void DesktopApp::SetFanTitleFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    if (valueCu == fanTitleFontSizeCu_ && !fanTitleFontSizePreviewActive_) return;
    fanTitleFontSizeCu_ = valueCu;
    RecreateFanTitleTextFormat();
    InvalidateCollectionPopupContent();
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    fanTitleFontSizePreviewActive_ = false;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateFloatingPopupWindow(false);
}

void DesktopApp::PreviewFanTitleFontSize(float valueCu)
{
    valueCu = std::clamp(valueCu,
        kMinimumItemFontSizeCu, kMaximumItemFontSizeCu);
    if (valueCu == fanTitleFontSizeCu_) return;
    fanTitleFontSizeCu_ = valueCu;
    fanTitleFontSizePreviewActive_ = true;
    RecreateFanTitleTextFormat();
    InvalidateCollectionPopupContent();
    InvalidateDragStaticScene();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, TRUE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
    InvalidateFloatingPopupWindow(false);
}

DWRITE_FONT_WEIGHT DesktopApp::GetItemFontWeight() const
{
    return itemFontWeight_;
}

void DesktopApp::SetItemFontWeight(DWRITE_FONT_WEIGHT weight)
{
    const bool changed = weight != itemFontWeight_;
    if (!changed && !itemFontWeightPreviewActive_) return;
    itemFontWeight_ = weight;
    RecreateItemTextFormat();
    RecreateComponentListTextFormat();
    RecreateFanTitleTextFormat();
    InvalidateCollectionPopupContent();
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    itemFontWeightPreviewActive_ = false;
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateDockRects(TRUE);
}

void DesktopApp::PreviewItemFontWeight(DWRITE_FONT_WEIGHT weight)
{
    if (weight == itemFontWeight_) return;
    itemFontWeight_ = weight;
    itemFontWeightPreviewActive_ = true;
    RecreateItemTextFormat();
    RecreateComponentListTextFormat();
    RecreateFanTitleTextFormat();
    InvalidateCollectionPopupContent();
    InvalidateDragStaticScene();
    if (hwnd_)
    {
        InvalidateRect(hwnd_, nullptr, TRUE);
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
    InvalidateDockRects(TRUE);
}

void DesktopApp::SetGroupComponentBadges(bool enabled)
{
    if (enabled == groupComponentBadges_) return;
    groupComponentBadges_ = enabled;
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateDockRects(TRUE);
}

void DesktopApp::SetShortcutArrowMode(int mode)
{
    mode = std::clamp(mode, 0, 2);
    if (mode == shortcutArrowMode_) return;
    shortcutArrowMode_ = mode;
    InvalidateDragStaticScene();
    SaveLayoutSlots();
    InvalidateRect(hwnd_, nullptr, TRUE);
    if (quickNavigation_->open)
        InvalidateQuickNavigationWindow();
}

bool DesktopApp::ShouldDrawShortcutArrow(bool isShortcut, bool isApplicationShortcut) const
{
    if (!isShortcut)
        return false;

    switch (shortcutArrowMode_)
    {
    case 1:
        return false;
    case 2:
        return true;
    default:
        return !isApplicationShortcut;
    }
}

void DesktopApp::SetIconBeautifyEnabled(bool enabled)
{
    auto settings = iconBeautifySettings_;
    settings.enabled = enabled;
    SetIconBeautifySettings(settings, beautifyFileThumbnails_);
}

void DesktopApp::SetIconShadows(snowdesktop::IconShadowSettings settings)
{
    settings.Normalize();
    if (settings == iconShadows_) return;

    const bool subjectAvailabilityChanged = settings.subject != iconShadows_.subject;
    const bool subjectChanged = subjectAvailabilityChanged ||
        settings.subjectStrength != iconShadows_.subjectStrength;
    const bool dockChanged = subjectChanged || settings.dock != iconShadows_.dock ||
        settings.dockStrength != iconShadows_.dockStrength ||
        settings.DockThumbnailBadgeStrength() != iconShadows_.DockThumbnailBadgeStrength();
    const bool popupChanged = subjectChanged || settings.fan != iconShadows_.fan ||
        settings.fanStrength != iconShadows_.fanStrength || settings.popup != iconShadows_.popup ||
        settings.popupStrength != iconShadows_.popupStrength;
    const bool navigationChanged = subjectChanged || settings.quickNavigation != iconShadows_.quickNavigation ||
        settings.quickNavigationStrength != iconShadows_.quickNavigationStrength;
    iconShadows_ = settings;
    if (subjectAvailabilityChanged)
    {
        ClearStyledIconCache();
        d2dIconCache_.clear();
        iconGlassBackdrop_.clear();
        iconBitmapStyles_.clear();
        quickNavigation_->sysIconCache.clear();
        quickNavigation_->appIconCache.clear();
    }
    InvalidateDragStaticScene();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    if (popupChanged)
    {
        InvalidateCollectionPopupContent();
        InvalidateFloatingPopupWindow(false);
    }
    if (dockChanged)
        InvalidateDockRects(TRUE);
    if (navigationChanged)
        InvalidateQuickNavigationWindow();
}

void DesktopApp::SetIconBeautifySettings(
    const snowdesktop::IconBeautifySettings& rawSettings,
    bool beautifyFileThumbnails,
    snowdesktop::IconBeautifyUpdateKind updateKind)
{
    const auto settings = snowdesktop::icon_beautify::NormalizeGlobal(rawSettings);
    if (snowdesktop::icon_beautify::Equal(settings, iconBeautifySettings_) &&
        beautifyFileThumbnails == beautifyFileThumbnails_)
    {
        if (updateKind == snowdesktop::IconBeautifyUpdateKind::Commit)
            SaveLayoutSlots();
        return;
    }

    iconBeautifySettings_ = settings;
    beautifyFileThumbnails_ = beautifyFileThumbnails;
    desktopBackdropFullCollectionPending_ = true;

    ClearStyledIconCache();
    d2dIconCache_.clear();
    iconGlassBackdrop_.clear();
    iconReflectionCache_.Clear();
    ResetDemoIconLoader();
    placeholderIconCache_.clear();
    // Dock folder sources are uploaded without beautification and can be
    // reused when only their derived appearance changes.
    quickNavigation_->sysIconCache.clear();
    quickNavigation_->appIconCache.clear();
    privacyFileIconBitmap_.Reset();
    privacyFolderIconBitmap_.Reset();
    // Retained Lua storage surfaces own their icon glass requests. Refresh
    // them alongside the desktop cache when the shared material changes.
    for (const auto& widget : widgets_)
        if (widget.HasCollectionRenderer())
            (void)QueueDesktopWidgetComposition(widget.id);
    InvalidateDragStaticScene();
    if (updateKind == snowdesktop::IconBeautifyUpdateKind::Commit)
        SaveLayoutSlots();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, TRUE);
    if (floatingPopupHwnd_)
        InvalidateRect(floatingPopupHwnd_, nullptr, FALSE);
    // Dock entries share the icon bitmap cache but may render in independent
    // persistent host windows. Invalidating only the desktop leaves those
    // surfaces on the previous style until pointer input happens to repaint
    // them. Queue every Dock surface explicitly before presenting a preview.
    InvalidateDockRects(TRUE);
    if (hwnd_ &&
        updateKind == snowdesktop::IconBeautifyUpdateKind::Preview)
    {
        PresentDesktopPointerUpdate();
        FlushPendingCompositionCommit();
    }
    if (quickNavigation_->open)
        InvalidateQuickNavigationWindow();
}

/**
 * @brief 获取系统主显示器在 gridPages_ 中的索引（回退到 0）。
 * @return 页面索引。
 */
size_t DesktopApp::FirstMonitorOrderIndex() const
{
    if (gridPages_.empty()) return 0;
    for (size_t i = 0; i < gridPages_.size(); ++i)
        if (!primaryMonitorId_.empty() && gridPages_[i].monitorId == primaryMonitorId_)
            return i;
    for (size_t i = 0; i < gridPages_.size(); ++i)
        if (gridPages_[i].isPrimary) return i;
    return 0;
}

/**
 * @brief 构建监控器渲染顺序（双锚点线性：首屏锁 → 中间按 left 升序 → 末屏锁）。
 *
 * 双锚点解析：先看持久化的 firstPageMonitorId_/lastPageMonitorId_ 是否在线；
 * 离线/无效时回退——首屏首选主屏，末屏首选最右屏；被对方占用时向左找最近替代。
 * 单屏时该屏同时担首屏与末屏。离线不清锁，重连自动恢复。
 * @return gridPages_ 索引的顺序列表。
 */
std::vector<size_t> DesktopApp::BuildMonitorRenderOrder() const
{
    std::vector<size_t> order;
    if (gridPages_.empty()) return order;
    const size_t N = gridPages_.size();
    order.reserve(N);

    // 按 bounds.left 升序的 gridPages_ 索引列表
    std::vector<size_t> sorted;
    sorted.reserve(N);
    for (size_t i = 0; i < N; ++i) sorted.push_back(i);
    std::sort(sorted.begin(), sorted.end(),
        [&](size_t a, size_t b) { return gridPages_[a].bounds.left < gridPages_[b].bounds.left; });

    auto findById = [&](const std::wstring& id) -> int {
        if (id.empty()) return -1;
        for (size_t k = 0; k < sorted.size(); ++k)
            if (gridPages_[sorted[k]].monitorId == id) return static_cast<int>(k);
        return -1;
    };

    int firstIdx = findById(firstPageMonitorId_);
    int lastIdx  = findById(lastPageMonitorId_);

    // 防御：两锁指向同一屏（旧/坏配置），令末屏锁休眠
    if (firstIdx >= 0 && lastIdx >= 0 && firstIdx == lastIdx) lastIdx = -1;

    const int primaryPos = static_cast<int>(FirstMonitorOrderIndex());
    const int rightmostPos = static_cast<int>(sorted.size()) - 1;

    // 从 prefer 开始，如果被 avoidIdx 占用则向左找最近的替代（符合"向左找"语义）
    auto resolveFallback = [&](int prefer, int avoidIdx) -> int {
        if (prefer != avoidIdx) return prefer;
        for (int d = 1; d < static_cast<int>(sorted.size()); ++d)
        {
            int left = prefer - d;
            int right = prefer + d;
            if (left >= 0 && left != avoidIdx) return left;
            if (right < static_cast<int>(sorted.size()) && right != avoidIdx) return right;
        }
        return avoidIdx;   // N>=2 时不会走到，仅兜底
    };

    if (N == 1)
    {
        order.push_back(sorted[0]);
        return order;
    }

    if (firstIdx >= 0 && lastIdx >= 0)
    {
        // case A：两锁均在线且不同屏
    }
    else if (firstIdx >= 0)
    {
        // case B：首屏锁在线，末屏回退到最右屏（被首屏锁占用则向左找替代）
        lastIdx = resolveFallback(rightmostPos, firstIdx);
    }
    else if (lastIdx >= 0)
    {
        // case C：末屏锁在线，首屏回退到主屏（被末屏锁占用则向左找替代）
        firstIdx = resolveFallback(primaryPos, lastIdx);
    }
    else
    {
        // case D：两锁均离线/空，首屏=主屏，末屏=最右屏
        firstIdx = resolveFallback(primaryPos, -1);
        lastIdx  = resolveFallback(rightmostPos, firstIdx);
    }

    order.push_back(sorted[firstIdx]);
    if (firstIdx != lastIdx)
    {
        for (size_t k = 0; k < sorted.size(); ++k)
            if (static_cast<int>(k) != firstIdx && static_cast<int>(k) != lastIdx)
                order.push_back(sorted[k]);
        order.push_back(sorted[lastIdx]);
    }
    else
    {
        // 合并分支（N>=2 时理论上不会走到，仅作兜底）
        for (size_t k = 0; k < sorted.size(); ++k)
            if (static_cast<int>(k) != firstIdx) order.push_back(sorted[k]);
    }
    return order;
}

const GridPage* DesktopApp::GetFirstPageGridPage() const
{
    if (gridPages_.empty()) return nullptr;

    if (!savedPageIds_.empty())
    {
        const std::wstring& firstPageId = savedPageIds_.front();
        for (const auto& page : gridPages_)
            if (page.id == firstPageId)
                return &page;
    }

    std::vector<size_t> order = BuildMonitorRenderOrder();
    if (!order.empty() && order.front() < gridPages_.size())
        return &gridPages_[order.front()];

    return &gridPages_.front();
}

/**
 * @brief 检查指定页面是否包含任何内容（项目或组件）。
 * @param pageId 页面 ID。
 * @return 有内容返回 true，否则 false。
 */
bool DesktopApp::PageHasContent(const std::wstring& pageId, bool includeGuide) const
{
    if (pageId.empty() || pageId == kDockPageId) return false;
    return snowdesktop::page_navigation_rules::HasContent(
        pageId, items_, widgets_,
        [this](const DesktopItem& item) { return IsItemInAnyWidget(item); },
        [this, includeGuide](const DesktopWidget& widget) {
            return widget.barPlacement.ReplacesDesktop() ||
                IsGroupedWidget(widget) || IsDockExclusiveWidgetId(widget.id) ||
                (!includeGuide && widget.type == DesktopWidgetType::Guide);
        });
}

bool DesktopApp::RemoveRedundantGuideWidgets()
{
    std::unordered_set<std::wstring> pagesWithVisibleItems;
    std::unordered_set<std::wstring> pagesWithOtherWidgets;

    for (const auto& item : items_)
    {
        if (!item.name.empty() &&
            !item.gridCell.pageId.empty() &&
            item.gridCell.pageId != kDockPageId &&
            !IsItemInAnyWidget(item))
        {
            pagesWithVisibleItems.insert(item.gridCell.pageId);
        }
    }
    for (const auto& widget : widgets_)
    {
        if (widget.type != DesktopWidgetType::Guide &&
            !IsGroupedWidget(widget) &&
            !widget.gridCell.pageId.empty() &&
            widget.gridCell.pageId != kDockPageId)
        {
            pagesWithOtherWidgets.insert(widget.gridCell.pageId);
        }
    }

    const size_t previousCount = widgets_.size();
    std::erase_if(widgets_, [&](const DesktopWidget& widget) {
        if (widget.type != DesktopWidgetType::Guide)
            return false;
        return snowdesktop::guide_widget_rules::ShouldRemove(
            pagesWithVisibleItems.contains(widget.gridCell.pageId),
            pagesWithOtherWidgets.contains(widget.gridCell.pageId));
    });
    return widgets_.size() != previousCount;
}

/**
 * @brief 从当前偏移位置沿指定方向查找下一个非空页面的偏移量。
 * @param fromOffset 起始偏移量。
 * @param direction 方向（1 向前 / -1 向后）。
 * @return 找到的偏移量，未找到则返回原偏移量。
 */
int DesktopApp::NextNonEmptyOffset(int fromOffset, int direction) const
{
    return snowdesktop::page_navigation_rules::NextNonEmptyOffset(
        fromOffset, direction,
        savedPageIds_.size(), gridPages_.size(),
        [this](std::size_t pageIndex) {
            return PageIsNavigable(savedPageIds_[pageIndex]);
        });
}

/**
 * @brief 计算最大页面偏移量（最后一个有内容的页面位置）。
 * @return 最大偏移值。
 */
int DesktopApp::MaxPageOffset() const
{
    return snowdesktop::page_navigation_rules::MaximumOffset(
        savedPageIds_.size(), gridPages_.size(),
        [this](std::size_t pageIndex) {
            return PageIsNavigable(savedPageIds_[pageIndex]);
        });
}

std::wstring DesktopApp::GetPageDisplayName(int index) const
{
    const auto label = _LFW("app.grid.page_label", std::to_wstring(index + 1));
    if (index < 0 || static_cast<std::size_t>(index) >= savedPageIds_.size()) return label;
    const auto found = savedPageNames_.find(savedPageIds_[static_cast<std::size_t>(index)]);
    return snowdesktop::page_management::DisplayName(label,
        found == savedPageNames_.end() ? std::wstring_view{} : found->second);
}

bool DesktopApp::PageIsNavigable(const std::wstring& pageId) const
{
    const auto name = savedPageNames_.find(pageId);
    return snowdesktop::page_management::RetainsPage(
        name == savedPageNames_.end() ? std::wstring_view{} : name->second, PageHasContent(pageId));
}

void DesktopApp::NavigatePageOffset(int delta)
{
    if (delta < 0 && pageOffset_ <= 0) return;
    if (delta > 0 && pageOffset_ >= MaxPageOffset()) return;
    pageOffset_ = NextNonEmptyOffset(pageOffset_, delta);
    ApplyPageMapping();
    LayoutItems();
    RefreshPageNavHotEdgeHoverAt(lastMousePoint_);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
    if (!dragSession_.IsActive() && widgetAction_ == WidgetAction::None)
        RestoreDesktopWindowLayer();
}

void DesktopApp::JumpToPageOffset(int targetOffset)
{
    pageOffset_ = std::clamp(targetOffset, 0, MaxPageOffset());
    ApplyPageMapping();
    LayoutItems();
    RefreshPageNavHotEdgeHoverAt(lastMousePoint_);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
    RestoreDesktopWindowLayer();
}

void DesktopApp::PublishDesktopPages()
{
    if (!widgetEngine_) return;
    DesktopPagesSnapshot state;
    const auto order = BuildMonitorRenderOrder();
    if (!order.empty() && savedPageIds_.size() >= order.size())
    {
        const auto active = std::ranges::find(savedPageIds_, gridPages_[order.back()].id);
        if (active != savedPageIds_.end())
        {
            state.fixedCount = order.size() - 1;
            state.activeIndex = static_cast<std::size_t>(active - savedPageIds_.begin());
            state.mappingRevision = pageMutationRevision_;
            for (const auto index : order)
                MixPageLayoutHash(state.mappingRevision, gridPages_[index].monitorId);
            state.pages.reserve(savedPageIds_.size());
            for (const auto& id : savedPageIds_)
            {
                MixPageLayoutHash(state.mappingRevision, id);
                const auto found = savedPageNames_.find(id);
                auto& identity = pageIdentities_[id];
                if (identity.empty()) identity = snowdesktop::widget::WidgetPackageManager::GenerateUuid();
                if (identity.empty())
                {
                    state = {};
                    break;
                }
                state.pages.push_back({identity, found == savedPageNames_.end() ? "" : WideToUtf8(found->second)});
            }
        }
    }
    widgetEngine_->SetDesktopPages(std::move(state));
}

bool DesktopApp::SwitchDesktopPage(std::size_t index, std::string_view id)
{
    // Task dispatch runs on the UI thread after the input callback has returned.
    // Recheck the actual slot as well as the published revision before changing it.
    if (exitRequested_ || !desktopItemsReady_ || layoutReload_.Pending() || pageMutationActive_ ||
        displayTopologyWindowSyncPending_ || dragSession_.HasContext() || draggingWidget_ || resizingWidget_ ||
        widgetAction_ != WidgetAction::None || barWidgetPointer_.dragging ||
        gridPages_.empty() || index >= savedPageIds_.size() || index < gridPages_.size() - 1 ||
        !PageIsNavigable(savedPageIds_[index])) return false;
    const auto current = pageIdentities_.find(savedPageIds_[index]);
    if (current == pageIdentities_.end() || current->second != id) return false;
    const int offset = static_cast<int>(index - (gridPages_.size() - 1));
    if (offset == pageOffset_ || offset > MaxPageOffset()) return false;
    JumpToPageOffset(offset);
    return true;
}

void DesktopApp::AddNewPage(bool notifyFailure, bool appendDuringDrag)
{
    if (gridPages_.empty()) return;
    std::wstring pageId;
    if (!appendDuringDrag)
    {
        const size_t monitorCount = gridPages_.size();
        const size_t lastDisplayedIndex = monitorCount - 1 + static_cast<size_t>(std::max(0, pageOffset_));
        for (size_t i = 0; i < savedPageIds_.size(); ++i)
        {
            const bool displayed = i < monitorCount || i == lastDisplayedIndex;
            if (displayed && !PageIsNavigable(savedPageIds_[i]))
            {
                pageId = savedPageIds_[i];
                break;
            }
        }
    }

    const bool append = pageId.empty();
    GridSpan dimensions;
    if (append)
    {
        if (savedPageIds_.size() >= 9999) return;
        const auto* target = GetPageNavigationGridPage();
        if (!target) return;
        dimensions = !target->id.empty() && target->columns > 0 && target->rows > 0
            ? GridSpan{target->columns, target->rows} : ReadNewPageGridDimensions(*target);
        pageId = GeneratePageId();
        savedPageColumns_[pageId] = dimensions.columns;
        savedPageRows_[pageId] = dimensions.rows;
        RememberSavedPageId(pageId);
    }
    else if (const auto* target = FindGridPage(gridPages_, pageId))
        dimensions = {target->columns, target->rows};
    else
        dimensions = SavedOrDefaultPageGridDimensions(pageId);

    auto guide = MakePageGuide(pageId, dimensions);
    ConfigureWidgetGridLimits(guide);
    if (appendDuringDrag) temporaryDragPageGuides_.insert(guide.id);
    std::vector<DesktopWidget> previousWidgets;
    if (widgets_.size() == widgets_.capacity())
    {
        // Existing containers keep pointers to these records until the layout rebuilds them.
        auto expanded = widgets_;
        expanded.push_back(std::move(guide));
        previousWidgets.swap(widgets_);
        widgets_.swap(expanded);
    }
    else
    {
        widgets_.push_back(std::move(guide));
    }

    if (append) pageOffset_ = MaxPageOffset();
    ApplyPageMapping();
    LayoutItems();
    if (!appendDuringDrag) SaveLayoutSlots(notifyFailure);

    const auto it = std::ranges::find(savedPageIds_, pageId);
    if (it != savedPageIds_.end())
        ShowPageNotify(GetPageDisplayName(static_cast<int>(it - savedPageIds_.begin())));

    if (hwnd_) InvalidateRect(hwnd_, nullptr, TRUE);
}

void DesktopApp::QueueDragPageCleanup(bool pruneEmptyPages)
{
    dragPagePrunePending_ |= pruneEmptyPages;
    if ((!dragPagePrunePending_ && temporaryDragPageGuides_.empty()) || dragPageCleanupToken_) return;
    dragPageCleanupToken_ = uiAnimationScheduler_.ScheduleOnce(0, [this](auto token) {
        if (dragPageCleanupToken_ != token) return;
        dragPageCleanupToken_ = 0;
        ReconcileDragPages();
    });
}

void DesktopApp::ReconcileDragPages()
{
    if ((!dragPagePrunePending_ && temporaryDragPageGuides_.empty()) || exitRequested_ ||
        dragSession_.HasContext() || widgetAction_ != WidgetAction::None || barWidgetPointer_.dragging) return;
    if (dragPagePrunePending_ && layoutReload_.Pending()) return;

    std::unordered_set<std::wstring> unusedGuides;
    std::unordered_set<std::wstring> emptyPages;
    for (const auto& widget : widgets_)
    {
        if (!temporaryDragPageGuides_.contains(widget.id) ||
            PageHasContent(widget.gridCell.pageId, false) || savedPageNames_.contains(widget.gridCell.pageId))
            continue;
        unusedGuides.insert(widget.id);
        emptyPages.insert(widget.gridCell.pageId);
    }

    // A remap can renumber pages. Let pending desktop placements resolve their
    // captured page IDs and insertion boundary before pruning committed pages.
    if ((dragPagePrunePending_ || !emptyPages.empty()) &&
        std::ranges::any_of(pendingLandingCaches_, [&](const auto& cache) {
            return ReferencesDesktopPage(cache, dragPagePrunePending_ ? nullptr : &emptyPages);
        })) return;

    const bool prune = dragPagePrunePending_;
    dragPagePrunePending_ = false;
    temporaryDragPageGuides_.clear();
    if (unusedGuides.empty() && !prune) return;
    std::vector<DesktopWidget> previousWidgets;
    if (!unusedGuides.empty())
    {
        const std::wstring popupId = popupWidgetIndex_ < widgets_.size() ? widgets_[popupWidgetIndex_].id : L"";
        const std::wstring keyboardWidgetId = keyboardNavWidgetIndex_ < widgets_.size()
            ? widgets_[keyboardNavWidgetIndex_].id : L"";
        // Keep the old widget records alive until the runtime tree has rebuilt.
        previousWidgets = widgets_;
        std::erase_if(previousWidgets, [&](const auto& widget) { return unusedGuides.contains(widget.id); });
        widgets_.swap(previousWidgets);
        if (!popupId.empty()) popupWidgetIndex_ = FindWidgetIndexById(popupId);
        if (!keyboardWidgetId.empty()) keyboardNavWidgetIndex_ = FindWidgetIndexById(keyboardWidgetId);
    }
    ApplyPageMapping();
    LayoutItems();
    RequestLayoutSave();
    InvalidateDragStaticScene();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

GridSpan DesktopApp::SavedOrDefaultPageGridDimensions(const std::wstring& pageId) const
{
    const auto columns = savedPageColumns_.find(pageId);
    const auto rows = savedPageRows_.find(pageId);
    const int savedColumns = columns != savedPageColumns_.end() ? columns->second : 0;
    const int savedRows = rows != savedPageRows_.end() ? rows->second : 0;
    if (savedColumns > 0 && savedRows > 0) return {savedColumns, savedRows};
    const auto* target = GetPageNavigationGridPage();
    const auto defaults = target ? target->defaultDimensions : GridSpan{};
    return {savedColumns > 0 ? savedColumns : defaults.columns,
        savedRows > 0 ? savedRows : defaults.rows};
}

DesktopWidget DesktopApp::MakePageGuide(const std::wstring& pageId, GridSpan dimensions)
{
    DesktopWidget w;
    w.id = MakeNewWidgetId();
    w.type = DesktopWidgetType::Guide;
    w.title = _LW("app.guide.title");
    w.showTitle = false;
    w.bottomBarHover = true;

    const int cols = dimensions.columns;
    const int rows = dimensions.rows;
    w.gridSpan = {
        std::clamp(4, 1, std::max(1, cols)),
        std::clamp(2, 1, std::max(1, rows)),
    };

    std::unordered_set<std::wstring> used;
    for (auto& item : items_)
        if (!item.name.empty() && item.gridCell.pageId == pageId)
            MarkGridArea(used, item.gridCell, item.gridSpan);
    for (auto& ow : widgets_)
        if (snowdesktop::collection_group_rules::
                ShouldOccupyDesktopGrid(
                    IsGroupedWidget(ow)) &&
            ow.gridCell.pageId == pageId)
            MarkGridArea(used, ow.gridCell, ow.gridSpan);

    w.gridCell = {pageId, std::max(0, (cols - w.gridSpan.columns) / 2),
        std::max(0, (rows - w.gridSpan.rows) / 2)};
    if (!AreGridSlotsMarked(used, w.gridCell, w.gridSpan)) return w;
    for (int r = 0; r + w.gridSpan.rows <= rows; ++r)
        for (int c = 0; c + w.gridSpan.columns <= cols; ++c)
        {
            GridCell cell{ pageId, c, r };
            if (!AreGridSlotsMarked(used, cell, w.gridSpan))
            {
                w.gridCell = cell;
                return w;
            }
        }
    w.gridCell = { pageId, 0, 0 };
    return w;
}

/**
 * @brief 将已保存的页面 ID 映射到当前网格页面，并应用保存的列/行数。
 */
snowdesktop::page_mapping::State DesktopApp::PageMappingState()
{
    // Pending file completions use the page IDs captured at release. Mapping
    // may still change which pages are visible while those IDs are in use.
    const bool deferPageCleanup = std::ranges::any_of(pendingLandingCaches_,
        [](const auto& cache) { return ReferencesDesktopPage(cache); });
    return {savedPageIds_, savedPageColumns_, savedPageRows_, savedPageNames_, layoutRecords_, widgets_, items_,
        gridPages_, pageOffset_, lastMonitorPageId_, pageMutationRevision_, displayTopologyHiddenPageIds_, deferPageCleanup, &pageIdentities_};
}

snowdesktop::page_mapping::Services DesktopApp::PageMappingServices()
{
    snowdesktop::page_mapping::Services services;
    // Shell reloads may remap the pages between a disconnect and the
    // follow-up sample. Keep the original slots until that sample agrees.
    services.ready = [this] {
        return desktopItemsReady_ && (pageMutationActive_ ||
            (!ExplorerRecoveryActive() && !displayTopologyWindowSyncPending_));
    };
    services.hasContent = [this](const auto& id) { return PageHasContent(id); };
    services.monitorOrder = [this] { return BuildMonitorRenderOrder(); };
    services.firstPage = [this] { return GetFirstPageGridPage(); };
    services.cancelHover = [this] { CancelPopupHover(); };
    services.refreshOwnership = [this] { RefreshCollectedKeysCache(); };
    services.spacing = [this](auto& page) { ApplyIconSpacingToPage(page); };
    services.notify = [this](int index) { ShowPageNotify(GetPageDisplayName(index)); };
    services.reserveDock = [this] { ApplyDockWorkAreaReservation(); };
    services.refreshIcons = [this] { RefreshIconBitmapResolution(); };
    return services;
}

std::wstring DesktopApp::GeneratePageId() const
{
    return snowdesktop::page_mapping::GenerateId(savedPageIds_);
}

/**
 * @brief 每次加载后按 pages 列表顺序重新规整为 __page:1, __page:2, ...
 */
void DesktopApp::NormalizePageIds()
{
    snowdesktop::page_mapping::Normalize(PageMappingState());
}

/**
 * @brief 清理空页，按三类分别处理：
 *
 *   1. 槽位页（index < N-1）：前 N-1 个显示器各占一个，永远保留（即便空）。
 *   2. 末屏默认页（index == N-1）：末屏 pageOffset=0 时显示的页。
 *      - 非空 → 保留
 *      - 空 + 后面有非空页 → 清理，让后面递补上来
 *      - 空 + 后面无非空页 → 保留作末屏占位（避免末屏空网格）
 *   3. 溢出区其余页（index > N-1）：末屏翻页区。
 *      - 非空 → 保留
 *      - 空 → 一律清理（pageOffset 钳制使末屏回退到前面非空页）
 */
void DesktopApp::PruneEmptyOverflowPages()
{
    const auto state = PageMappingState();
    if (state.deferPageCleanup) QueueDragPageCleanup(true);
    snowdesktop::page_mapping::Prune(state, PageMappingServices());
}

/**
 * @brief 按显示器数量补齐前 N 个槽位页（每个显示器都有一个占位页）。
 */
void DesktopApp::PadPagesToMonitorCount()
{
    snowdesktop::page_mapping::Pad(PageMappingState(), PageMappingServices());
}

/**
 * @brief 若页面编号不连续则重排为 __page:1,2,3...（封装 NormalizePageIds 的早退判断）。
 */
void DesktopApp::CompactPageIds()
{
    snowdesktop::page_mapping::Compact(PageMappingState());
}

/**
 * @brief 将 savedPageIds_ 映射到各显示器：前 N-1 显示器固定，末屏翻页 + pageOffset 钳制。
 */
void DesktopApp::MapPagesToMonitors()
{
    snowdesktop::page_mapping::Map(PageMappingState(), PageMappingServices());
}

/**
 * @brief 应用页面到显示器的映射（编排：清理 → 补齐 → 重排 → 映射 → 应用保存的网格尺寸）。
 */
void DesktopApp::ApplyPageMapping()
{
    const auto state = PageMappingState();
    if (state.deferPageCleanup) QueueDragPageCleanup(true);
    snowdesktop::page_mapping::Apply(state, PageMappingServices());
    PublishDesktopPages();
}

/**
 * @brief 在 usedSlots 集合中标记一个网格区域的所有格子被占用。
 * @param usedSlots 已占用格子集合。
 * @param cell 起始单元格。
 * @param span 跨度。
 */
