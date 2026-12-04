#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "navigation/navigation_settings.h"
#include "common/utils.h"
#include "settings/settings_controller.h"
#include "quick_navigation_helpers.h"
#include "navigation/quick_navigation_rules.h"

#include <cstdlib>
#include <limits>
#include <utility>

// Quick-navigation geometry, tabs and content hit testing.

namespace
{
constexpr int kListTopInsetDip = 12;
}

RECT DesktopApp::GetQuickNavigationRect() const
{
    RECT work{};
    bool foundWorkArea = false;
    POINT anchor = quickNavigation_->openPoint;
    for (const auto& page : gridPages_)
    {
        if (PtInRect(&page.bounds, anchor) || PtInRect(&page.workArea, anchor))
        {
            work = page.workArea;
            foundWorkArea = true;
            break;
        }
    }

    if (!foundWorkArea)
    {
        POINT screenAnchor{ anchor.x + virtualLeft_, anchor.y + virtualTop_ };
        HMONITOR monitor = MonitorFromPoint(screenAnchor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        if (monitor && GetMonitorInfoW(monitor, &monitorInfo))
        {
            work = MakeRect(
                monitorInfo.rcWork.left - virtualLeft_,
                monitorInfo.rcWork.top - virtualTop_,
                monitorInfo.rcWork.right - virtualLeft_,
                monitorInfo.rcWork.bottom - virtualTop_);
            foundWorkArea = true;
        }
    }

    if (!foundWorkArea)
        work = layoutWorkArea_;
    if (IsRectEmptyRect(work))
        work = MakeRect(0, 0, virtualWidth_, virtualHeight_);

    const int workWidth = std::max(1, static_cast<int>(work.right - work.left));
    const int workHeight = std::max(1, static_cast<int>(work.bottom - work.top));
    const auto& layout = navigationSettings_.layout;
    const int margin = std::min(QuickNavScale(24), std::min(workWidth, workHeight) / 8);
    const int width = std::min(workWidth - margin * 2,
        QuickNavScale(quickNavigation_->collapsed ? layout.collapsedWidth : layout.expandedWidth));
    const int base = QuickNavScale(layout.searchHeight);
    int height = QuickNavScale(layout.maximumHeight);
    int minimumHeight = base + QuickNavScale(48);
    if (quickNavigation_->collapsed && quickNavigation_->menu == QuickNavigationMenu::Types)
    {
        height = base + QuickNavScale(12 + layout.padding + static_cast<int>(kQuickNavigationSearchTypes.size()) * layout.resultRowHeight);
        minimumHeight = base + QuickNavScale(12 + layout.padding + layout.resultRowHeight);
    }
    else if (quickNavigation_->collapsed && UseQuickNavigationList())
    {
        height = base + QuickNavScale(48);
        const auto rows = BuildQuickNavigationListRows();
        if (!rows.empty())
        {
            int contentHeight = 0;
            for (const auto& row : rows)
                contentHeight += QuickNavigationListRowHeight(row);
            const bool shortcutHint = quickNavigation_->searchType == QuickNavigationSearchType::All &&
                quickNavigation_->menu == QuickNavigationMenu::None && GetQuickNavigationEffectiveSearchText().empty();
            const bool standaloneNotice = rows.size() == 1 && rows.front().kind == QuickNavigationListRow::Kind::Notice;
            const int bottomInset = shortcutHint ? QuickNavigationHintHeightDip(layout.secondaryFontSize) :
                standaloneNotice ? kListTopInsetDip : layout.padding;
            const int chromeHeight = base + QuickNavScale(kListTopInsetDip) + QuickNavScale(bottomInset);
            minimumHeight = chromeHeight;
            for (const auto& row : rows)
            {
                minimumHeight += QuickNavigationListRowHeight(row);
                if (row.kind != QuickNavigationListRow::Kind::Header) break;
            }
            height = chromeHeight + std::min(contentHeight,
                std::max(minimumHeight - chromeHeight, QuickNavScale(layout.visibleRows * layout.resultRowHeight)));
        }
    }
    height = std::min({height, QuickNavScale(layout.maximumHeight), workHeight - margin * 2});
    // Center the actual opening height; subsequent searches retain the header anchor.
    return snowdesktop::quick_navigation_rules::PlacePanel(work, width, height, margin,
        quickNavigation_->fixedTop ? std::optional<int>(quickNavigation_->anchorTop) : std::nullopt, minimumHeight);
}

RECT DesktopApp::GetQuickNavigationSearchRect(const RECT& overlay) const
{
    return MakeRect(overlay.left, overlay.top, overlay.right,
        overlay.top + QuickNavScale(navigationSettings_.layout.searchHeight));
}

RECT DesktopApp::GetQuickNavigationTabsRect(const RECT& overlay) const
{
    const RECT search = GetQuickNavigationSearchRect(overlay);
    const int padding = QuickNavScale(navigationSettings_.layout.padding);
    return MakeRect(search.left + padding, search.bottom + QuickNavScale(12), search.right - padding, search.bottom + QuickNavScale(44));
}

RECT DesktopApp::GetQuickNavigationViewModeButtonRect(
    const RECT& overlay) const
{
    return GetQuickNavigationViewModeSlotRect(overlay);
}

RECT DesktopApp::GetQuickNavigationViewModeSlotRect(
    const RECT& overlay) const
{
    if (UseQuickNavigationList() || !GetQuickNavigationEffectiveSearchText().empty())
        return MakeRect(0, 0, 0, 0);

    const RECT tabs =
        GetQuickNavigationTabsRect(overlay);
    const int buttonSize = QuickNavScale(28);
    // The cache follows the active tab's current sorting label.
    const int width = std::max(QuickNavScale(60), quickNavigation_->viewModeSlotWidth);
    const int top = tabs.top +
        std::max(0,
            static_cast<int>(
                tabs.bottom - tabs.top -
                buttonSize)) / 2;
    return MakeRect(
        tabs.left, top,
        tabs.left + width,
        top + buttonSize);
}

int DesktopApp::GetQuickNavigationTabsStart(
    const RECT& overlay) const
{
    const RECT tabs =
        GetQuickNavigationTabsRect(overlay);
    const RECT slot =
        GetQuickNavigationViewModeSlotRect(
            overlay);
    return snowdesktop::
        quick_navigation_rules::
            TabStripLabelStart(
                tabs.left,
                !IsRectEmpty(&slot),
                static_cast<int>(slot.right - slot.left),
                QuickNavScale(8));
}

void DesktopApp::SetQuickNavigationViewMode(
    QuickNavigationDesktopViewMode mode)
{
    const auto options = GetQuickNavigationViewModeOptions();
    if (std::find(options.begin(), options.end(), mode) == options.end()) return;
    if (GetQuickNavigationViewMode() == mode)
        return;
    if (quickNavigation_->activeWidgetIndex == static_cast<size_t>(-1))
        navigationSettings_.desktopViewMode = mode;
    else if (quickNavigation_->activeWidgetIndex == static_cast<size_t>(-2))
        navigationSettings_.mappingViewMode = mode;
    else if (quickNavigation_->activeWidgetIndex < widgets_.size())
    {
        if (mode == QuickNavigationDesktopViewMode::Source) return;
        navigationSettings_.widgetSortByInitial[WideToUtf8(widgets_[quickNavigation_->activeWidgetIndex].id)] =
            mode == QuickNavigationDesktopViewMode::Initial;
    }
    else return;
    SaveNavigationSettings(
        GetNavigationSettingsPath().c_str(),
        navigationSettings_);
    if (settingsController_)
        (void)settingsController_->SynchronizeNavigation(
            navigationSettings_);
    quickNavigation_->scrollOffset = 0;
    quickNavigation_->initialJumpOpen = false;
    UpdateQuickNavTabWidths();
    ResetQuickNavigationKeyboardTarget();
    InvalidateQuickNavigationWindow();
}

bool DesktopApp::
TrySetQuickNavigationViewModeAtPoint(
    POINT point)
{
    if (UseQuickNavigationList() || !GetQuickNavigationEffectiveSearchText().empty())
        return false;

    const RECT button =
        GetQuickNavigationViewModeButtonRect(
            quickNavigation_->rect);
    if (PtInRect(&button, point))
    {
        quickNavigation_->menu = quickNavigation_->menu == QuickNavigationMenu::Views ? QuickNavigationMenu::None : QuickNavigationMenu::Views;
        const auto modes = GetQuickNavigationViewModeOptions();
        const auto selected = std::find(modes.begin(), modes.end(), GetQuickNavigationViewMode());
        quickNavigation_->menuSelection = selected == modes.end() ? 0 : static_cast<int>(selected - modes.begin());
        PositionQuickNavigationWindow();
        InvalidateQuickNavigationWindow();
        return true;
    }
    return false;
}

RECT DesktopApp::GetQuickNavigationContentRect(const RECT& overlay) const
{
    const RECT search = GetQuickNavigationSearchRect(overlay);
    const bool browsing = !UseQuickNavigationList() && GetQuickNavigationEffectiveSearchText().empty() && quickNavigation_->menu != QuickNavigationMenu::Types;
    const int padding = QuickNavScale(UseQuickNavigationList() || quickNavigation_->menu == QuickNavigationMenu::Types ?
        std::max(4, navigationSettings_.layout.padding - 8) : navigationSettings_.layout.padding);
    const bool shortcutHint = quickNavigation_->collapsed && quickNavigation_->searchType == QuickNavigationSearchType::All &&
        quickNavigation_->menu == QuickNavigationMenu::None && GetQuickNavigationEffectiveSearchText().empty();
    const int bottomInset = shortcutHint
        ? QuickNavScale(QuickNavigationHintHeightDip(navigationSettings_.layout.secondaryFontSize))
        : QuickNavScale(2);
    return MakeRect(search.left + padding, search.bottom + QuickNavScale(browsing ? 56 : kListTopInsetDip),
        search.right - padding, overlay.bottom - bottomInset);
}

int DesktopApp::GetQuickNavigationTabStripContentWidth(const RECT& /*overlay*/) const
{
    const size_t n = quickNavigation_->tabWidths.size();
    if (n <= 2) return 0;
    const int gap = QuickNavScale(8);
    int total = 0;
    for (size_t i = 2; i < n; ++i)
        total += quickNavigation_->tabWidths[i] + gap;
    return total - gap; // remove trailing gap
}

int DesktopApp::GetQuickNavigationMaxTabScrollOffset(const RECT& overlay) const
{
    RECT tabs = GetQuickNavigationTabsRect(overlay);
    const int tabsStart =
        GetQuickNavigationTabsStart(overlay);
    const auto& tw = quickNavigation_->tabWidths;
    const int gap = QuickNavScale(8);
    const int sepGap = QuickNavScale(6);
    // 可滚动区起始于固定标签（0:桌面, 1:映射）+ 分隔线之后。
    const int fixedWidth = (tw.size() >= 2) ? (tw[0] + gap + tw[1]) : 0;
    const int scrollPad = sepGap + QuickNavScale(1) + gap;
    const int scrollLeft =
        tabsStart + fixedWidth + scrollPad;
    return snowdesktop::
        quick_navigation_rules::
            TabStripMaxScrollOffset(
                GetQuickNavigationTabStripContentWidth(
                    overlay),
                scrollLeft,
                tabs.right);
}

int DesktopApp::GetQuickNavigationTabWidth() const
{
    if (!quickNavigation_->tabWidths.empty())
        return quickNavigation_->tabWidths[0];
    return QuickNavScale(72);
}

void DesktopApp::EnsureNavTabOrder()
{
    snowdesktop::quick_navigation_rules::
        NormalizeTabOrder(quickNavigation_->tabOrder, widgets_);
}

RECT DesktopApp::GetQuickNavigationTabRect(const RECT& overlay, size_t tabIndex) const
{
    RECT tabs = GetQuickNavigationTabsRect(overlay);
    const int tabsStart =
        GetQuickNavigationTabsStart(overlay);
    const int gap = QuickNavScale(8);
    const int sepGap = QuickNavScale(6);
    const int scrollPad = sepGap + QuickNavScale(1) + gap; // separator + gap after

    const size_t n = quickNavigation_->tabWidths.size();
    if (n == 0)
        return MakeRect(
            tabsStart, tabs.top,
            tabsStart + QuickNavScale(72),
            tabs.bottom);

    int left = tabsStart;
    int width = QuickNavScale(72);
    if (tabIndex == 0)
    {
        if (n > 0) width = quickNavigation_->tabWidths[0];
    }
    else if (tabIndex == 1)
    {
        if (n > 1)
        {
            left = tabsStart +
                quickNavigation_->tabWidths[0] + gap;
            width = quickNavigation_->tabWidths[1];
        }
    }
    else if (tabIndex >= 2)
    {
        left = tabsStart;
        if (n > 1)
            left = tabsStart +
                quickNavigation_->tabWidths[0] + gap +
                quickNavigation_->tabWidths[1] +
                scrollPad;
        for (size_t i = 2; i < tabIndex && i < n; ++i)
            left += quickNavigation_->tabWidths[i] + gap;
        left -= quickNavigation_->tabScrollOffset;
        if (tabIndex < n) width = quickNavigation_->tabWidths[tabIndex];
    }
    return MakeRect(left, tabs.top, left + width, tabs.bottom);
}

std::optional<size_t> DesktopApp::GetQuickNavigationTabAtPoint(POINT point) const
{
    if (!quickNavigation_->open || UseQuickNavigationList() ||
        !GetQuickNavigationEffectiveSearchText().empty() ||
        quickNavigation_->menu != QuickNavigationMenu::None)
        return std::nullopt;

    const RECT tabs = GetQuickNavigationTabsRect(quickNavigation_->rect);
    if (!PtInRect(&tabs, point))
        return std::nullopt;
    const size_t count = std::min(quickNavigation_->tabWidths.size(),
        GetQuickNavigationCollectionIndices().size() + 2);
    for (size_t tab = 0; tab < count; ++tab)
    {
        const RECT bounds = GetQuickNavigationTabRect(quickNavigation_->rect, tab);
        RECT viewport = tabs;
        if (tab >= 2)
            viewport.left = GetQuickNavigationTabRect(quickNavigation_->rect, 2).left +
                quickNavigation_->tabScrollOffset;
        RECT visible{};
        if (IntersectRect(&visible, &bounds, &viewport) && PtInRect(&visible, point))
            return tab;
    }
    return std::nullopt;
}

int DesktopApp::GetQuickNavigationColumnCount(const RECT& overlay) const
{
    RECT content = GetQuickNavigationContentRect(overlay);
    const int cellW = QuickNavScale(QuickNavigationGridCellWidth());
    const int contentWidth = std::max(1, static_cast<int>(content.right - content.left));
    return snowdesktop::quick_navigation_rules::GridColumnCount(
        contentWidth, cellW, QuickNavScale(navigationSettings_.layout.gridGap));
}

int DesktopApp::GetQuickNavigationGap(const RECT& overlay) const
{
    RECT content = GetQuickNavigationContentRect(overlay);
    const int cellW = QuickNavScale(QuickNavigationGridCellWidth());
    const int columns = GetQuickNavigationColumnCount(overlay);
    if (columns <= 0) return 0;
    const int contentWidth = std::max(1, static_cast<int>(content.right - content.left));
    int totalGaps = contentWidth - columns * cellW;
    return totalGaps / columns;
}

RECT DesktopApp::GetQuickNavigationItemRect(const RECT& overlay, size_t linearIndex) const
{
    const QuickNavigationContentModel model =
        BuildQuickNavigationContentModel();
    const std::vector<RECT> rects =
        GetQuickNavigationItemRects(
            overlay, model);
    if (linearIndex >= rects.size())
        return MakeRect(0, 0, 0, 0);
    return rects[linearIndex];
}

std::vector<RECT> DesktopApp::
GetQuickNavigationItemRects(
    const RECT& overlay,
    const QuickNavigationContentModel& model) const
{
    RECT content = GetQuickNavigationContentRect(overlay);
    const int cellW = QuickNavScale(QuickNavigationGridCellWidth());
    const int cellH = QuickNavScale(QuickNavigationGridCellHeight());
    const int rowGap = QuickNavScale(navigationSettings_.layout.rowGap);
    const int rowPitch = cellH + rowGap;
    const int columns = GetQuickNavigationColumnCount(overlay);
    const bool searching =
        !GetQuickNavigationEffectiveSearchText().empty();
    std::vector<snowdesktop::quick_navigation_rules::
        SectionLayout> sectionLayouts;
    if (!searching && model.IsSectioned())
    {
        std::vector<size_t> counts;
        std::vector<bool> includeEmpty;
        counts.reserve(model.sections.size());
        includeEmpty.reserve(model.sections.size());
        for (const auto& section : model.sections)
        {
            counts.push_back(section.entryCount);
            includeEmpty.push_back(section.showWhenEmpty);
        }
        sectionLayouts =
            snowdesktop::quick_navigation_rules::
                BuildSectionLayouts(
                    counts, columns, cellH, rowGap,
                    QuickNavScale(28),
                    QuickNavScale(8),
                    QuickNavScale(12),
                    includeEmpty);
    }

    const int gap = GetQuickNavigationGap(overlay);
    const int halfPad = gap / 2;
    std::vector<RECT> result;
    result.reserve(model.entries.size());
    for (size_t linearIndex = 0;
        linearIndex < model.entries.size();
        ++linearIndex)
    {
        int col = static_cast<int>(
            linearIndex %
            static_cast<size_t>(columns));
        int row = static_cast<int>(
            linearIndex /
            static_cast<size_t>(columns));
        int itemTop = content.top;
        if (!searching && !sectionLayouts.empty())
        {
            snowdesktop::quick_navigation_rules::
                SectionItemCell cell;
            if (snowdesktop::quick_navigation_rules::
                    TryGetSectionItemCell(
                        sectionLayouts, linearIndex,
                        columns, cellH, rowGap,
                        cell))
            {
                col = cell.column;
                row = cell.row;
                itemTop = content.top +
                    cell.top - row * rowPitch;
            }
        }
        else if (searching)
        {
            itemTop +=
                QuickNavScale(28) +
                QuickNavScale(8);
        }
        result.push_back(MakeRect(
            content.left + halfPad + col * (cellW + gap),
            itemTop + row * rowPitch - quickNavigation_->scrollOffset,
            content.left + halfPad + col * (cellW + gap) + cellW,
            itemTop + row * rowPitch + cellH - quickNavigation_->scrollOffset));
    }
    return result;
}

DesktopApp::QuickNavigationPointerTarget
DesktopApp::HitTestQuickNavigationPointerTarget(
    POINT point) const
{
    for (auto it = quickNavigation_->hoverRegions.rbegin();
        it != quickNavigation_->hoverRegions.rend();
        ++it)
    {
        if (PtInRect(&it->bounds, point))
            return it->target;
    }
    return {};
}

RECT DesktopApp::GetQuickNavigationSectionHeaderRect(
    const RECT& overlay, size_t sectionIndex,
    const QuickNavigationContentModel& model) const
{
    const RECT content =
        GetQuickNavigationContentRect(overlay);
    if (sectionIndex >= model.sections.size())
        return MakeRect(0, 0, 0, 0);

    std::vector<size_t> counts;
    std::vector<bool> includeEmpty;
    counts.reserve(model.sections.size());
    includeEmpty.reserve(model.sections.size());
    for (const auto& section : model.sections)
    {
        counts.push_back(section.entryCount);
        includeEmpty.push_back(section.showWhenEmpty);
    }
    const auto layouts =
        snowdesktop::quick_navigation_rules::
            BuildSectionLayouts(
                counts,
                GetQuickNavigationColumnCount(overlay),
                QuickNavScale(QuickNavigationGridCellHeight()),
                QuickNavScale(navigationSettings_.layout.rowGap),
                QuickNavScale(28),
                QuickNavScale(8),
                QuickNavScale(12),
                includeEmpty);
    if (sectionIndex >= layouts.size())
        return MakeRect(0, 0, 0, 0);

    const int top = content.top +
        layouts[sectionIndex].headerTop -
        quickNavigation_->scrollOffset;
    return MakeRect(
        content.left + QuickNavScale(8), top,
        content.right - QuickNavScale(12),
        top + QuickNavScale(28));
}

RECT DesktopApp::GetQuickNavigationSectionAddRect(
    const RECT& overlay, size_t sectionIndex,
    const QuickNavigationContentModel& model) const
{
    if (sectionIndex >= model.sections.size() ||
        !model.sections[sectionIndex].favoriteSection)
        return MakeRect(0, 0, 0, 0);
    const RECT header =
        GetQuickNavigationSectionHeaderRect(
            overlay, sectionIndex, model);
    if (IsRectEmptyRect(header))
        return header;
    const int size = QuickNavScale(26);
    const int right = header.right;
    const int top = header.top +
        (static_cast<int>(header.bottom - header.top) - size) / 2;
    return MakeRect(
        right - size - QuickNavScale(2), top,
        right, top + size);
}

RECT DesktopApp::
GetQuickNavigationInitialJumpBackRect(
    const RECT& overlay) const
{
    const RECT content =
        GetQuickNavigationContentRect(overlay);
    return MakeRect(
        content.right - QuickNavScale(88),
        content.top,
        content.right - QuickNavScale(8),
        content.top + QuickNavScale(30));
}

RECT DesktopApp::
GetQuickNavigationInitialJumpCellRect(
    const RECT& overlay,
    size_t bucketIndex) const
{
    if (bucketIndex >= 27)
        return MakeRect(0, 0, 0, 0);
    const RECT content =
        GetQuickNavigationContentRect(overlay);
    const int gridTop =
        content.top + QuickNavScale(38);
    const int availableHeight =
        std::max(1,
            static_cast<int>(
                content.bottom - gridTop -
                QuickNavScale(8)));
    const int columns =
        availableHeight >= QuickNavScale(252)
        ? 4
        : 7;
    const int rows =
        (27 + columns - 1) / columns;
    const int availableWidth =
        std::max(
            1,
            static_cast<int>(
                content.right - content.left -
                QuickNavScale(32)));
    const int gridWidth = std::min(
        availableWidth,
        QuickNavScale(columns * 68));
    const int cellWidth =
        std::max(1, gridWidth / columns);
    const int cellHeight = std::clamp(
        availableHeight / rows,
        QuickNavScale(28),
        QuickNavScale(44));
    const int gridLeft = content.left +
        (static_cast<int>(
            content.right - content.left) -
            cellWidth * columns) / 2;
    const int column =
        static_cast<int>(
            bucketIndex %
            static_cast<size_t>(columns));
    const int row =
        static_cast<int>(
            bucketIndex /
            static_cast<size_t>(columns));
    return MakeRect(
        gridLeft + column * cellWidth,
        gridTop + row * cellHeight,
        gridLeft + (column + 1) * cellWidth,
        gridTop + (row + 1) * cellHeight);
}

bool DesktopApp::
ActivateQuickNavigationInitialJumpBucket(
    size_t bucketIndex)
{
    if (bucketIndex >= 27)
        return false;
    const wchar_t bucket =
        snowdesktop::quick_navigation_rules::
            InitialJumpBucketAt(bucketIndex);
    const std::wstring label(1, bucket);
    const QuickNavigationContentModel model =
        BuildQuickNavigationContentModel();
    for (size_t sectionIndex = 0;
        sectionIndex < model.sections.size();
        ++sectionIndex)
    {
        if (model.sections[sectionIndex].label !=
            label)
            continue;
        const RECT header =
            GetQuickNavigationSectionHeaderRect(
                quickNavigation_->rect,
                sectionIndex, model);
        const RECT content =
            GetQuickNavigationContentRect(
                quickNavigation_->rect);
        quickNavigation_->scrollOffset =
            std::clamp(
                quickNavigation_->scrollOffset +
                    static_cast<int>(
                        header.top - content.top),
                0,
                GetQuickNavigationMaxScrollOffset(
                    quickNavigation_->rect));
        quickNavigation_->initialJumpOpen = false;
        quickNavigation_->initialJumpSelection =
            bucketIndex;
        ResetQuickNavigationKeyboardTarget();
        InvalidateQuickNavigationWindow();
        return true;
    }
    return false;
}

bool DesktopApp::
HandleQuickNavigationInitialJumpClick(
    POINT point)
{
    if (!quickNavigation_->initialJumpOpen)
        return false;
    const RECT back =
        GetQuickNavigationInitialJumpBackRect(
            quickNavigation_->rect);
    if (PtInRect(&back, point))
    {
        quickNavigation_->initialJumpOpen = false;
        InvalidateQuickNavigationWindow();
        return true;
    }
    for (size_t bucketIndex = 0;
        bucketIndex < 27; ++bucketIndex)
    {
        const RECT cell =
            GetQuickNavigationInitialJumpCellRect(
                quickNavigation_->rect,
                bucketIndex);
        if (!PtInRect(&cell, point))
            continue;
        ActivateQuickNavigationInitialJumpBucket(
            bucketIndex);
        return true;
    }
    const RECT content =
        GetQuickNavigationContentRect(
            quickNavigation_->rect);
    return PtInRect(&content, point) != FALSE;
}

bool DesktopApp::
HandleQuickNavigationInitialJumpKeyboardInput(
    WPARAM key)
{
    if (!quickNavigation_->initialJumpOpen)
        return false;
    if (key == VK_ESCAPE)
    {
        quickNavigation_->initialJumpOpen = false;
        InvalidateQuickNavigationWindow();
        return true;
    }

    const QuickNavigationContentModel model =
        BuildQuickNavigationContentModel();
    std::array<bool, 27> available{};
    for (const auto& section : model.sections)
    {
        if (section.label.size() != 1)
            continue;
        available[
            snowdesktop::quick_navigation_rules::
                InitialJumpBucketIndex(
                    section.label.front())] = true;
    }
    if (key == VK_RETURN)
        return ActivateQuickNavigationInitialJumpBucket(
            quickNavigation_->initialJumpSelection);
    if (key != VK_LEFT && key != VK_RIGHT &&
        key != VK_UP && key != VK_DOWN)
        return false;

    const RECT currentRect =
        GetQuickNavigationInitialJumpCellRect(
            quickNavigation_->rect,
            quickNavigation_->initialJumpSelection);
    const long long currentX =
        (static_cast<long long>(currentRect.left) +
            currentRect.right) / 2;
    const long long currentY =
        (static_cast<long long>(currentRect.top) +
            currentRect.bottom) / 2;
    long long bestScore =
        std::numeric_limits<long long>::max();
    size_t best = static_cast<size_t>(-1);
    for (size_t bucketIndex = 0;
        bucketIndex < available.size();
        ++bucketIndex)
    {
        if (!available[bucketIndex] ||
            bucketIndex ==
                quickNavigation_->initialJumpSelection)
            continue;
        const RECT candidate =
            GetQuickNavigationInitialJumpCellRect(
                quickNavigation_->rect,
                bucketIndex);
        const long long x =
            (static_cast<long long>(
                candidate.left) +
                candidate.right) / 2;
        const long long y =
            (static_cast<long long>(
                candidate.top) +
                candidate.bottom) / 2;
        const long long dx = x - currentX;
        const long long dy = y - currentY;
        const bool inDirection =
            (key == VK_LEFT && dx < 0) ||
            (key == VK_RIGHT && dx > 0) ||
            (key == VK_UP && dy < 0) ||
            (key == VK_DOWN && dy > 0);
        if (!inDirection) continue;
        const long long primary =
            key == VK_LEFT || key == VK_RIGHT
            ? std::abs(dx)
            : std::abs(dy);
        const long long secondary =
            key == VK_LEFT || key == VK_RIGHT
            ? std::abs(dy)
            : std::abs(dx);
        const long long score =
            primary * 4 + secondary;
        if (score < bestScore)
        {
            bestScore = score;
            best = bucketIndex;
        }
    }
    if (best < available.size())
    {
        quickNavigation_->initialJumpSelection =
            best;
        InvalidateQuickNavigationWindow();
    }
    return true;
}

bool DesktopApp::TryGetQuickNavigationAppEntryAtPoint(
    POINT point, const QuickNavigationAppEntry*& outEntry) const
{
    outEntry = nullptr;
    if (!quickNavigation_->open || GetQuickNavigationEffectiveSearchText().empty())
        return false;
    if (quickNavigation_->appResultIndices.empty())
        return false;

    RECT overlay = quickNavigation_->rect;
    RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return false;

    const int columns = GetQuickNavigationColumnCount(overlay);
    const int desktopCount = static_cast<int>(GetQuickNavigationEntries().size());
    const int desktopRows = desktopCount == 0 ? 0 : (desktopCount + columns - 1) / columns;
    const int headerH = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
    const int firstRowTop = content.top +
        QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap)
        + headerH + gap - quickNavigation_->scrollOffset;
    const size_t visibleAppCount = GetQuickNavigationVisibleAppResultCount();

    for (size_t i = 0; i < visibleAppCount; ++i)
    {
        const int rowTop = firstRowTop + static_cast<int>(i) * rowH;
        RECT itemRect = QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), rowTop,
            content.right - QuickNavScale(12), rowTop + rowH), QuickNavScale(2));
        RECT clipped = itemRect;
        clipped.top = std::max(clipped.top, content.top);
        clipped.bottom = std::min(clipped.bottom, content.bottom);
        if (clipped.bottom <= clipped.top || !PtInRect(&clipped, point))
            continue;
        size_t entryIndex = quickNavigation_->appResultIndices[i];
        if (entryIndex >= quickNavigation_->appEntries.size())
            return false;
        outEntry = &quickNavigation_->appEntries[entryIndex];
        return true;
    }

    return false;
}

size_t DesktopApp::FindDockItemIndexForQuickNavigationApp(
    const QuickNavigationAppEntry& entry)
{
    const std::wstring parsingKey =
        ToUpperInvariant(entry.parsingName);
    if (!parsingKey.empty())
    {
        const size_t direct =
            FindItemIndexByKey(parsingKey);
        if (direct < items_.size())
            return direct;
        for (size_t i = 0; i < items_.size(); ++i)
        {
            if (ToUpperInvariant(items_[i].parsingName) ==
                parsingKey)
                return i;
        }
    }

    std::wstring appUserModelId = parsingKey;
    constexpr std::wstring_view appsFolderMarker =
        L"APPSFOLDER\\";
    const size_t appsFolder =
        appUserModelId.rfind(appsFolderMarker);
    if (appsFolder != std::wstring::npos)
    {
        appUserModelId = appUserModelId.substr(
            appsFolder + appsFolderMarker.size());
    }

    std::vector<size_t> candidates;
    candidates.reserve(
        dockEntries_.size() +
        static_cast<size_t>(
            std::max(
                0,
                dockSettings_.frequentItemCount)));
    for (const DockEntry& dockEntry : dockEntries_)
    {
        if (dockEntry.type !=
            DockEntryType::DesktopItem)
            continue;
        const size_t itemIndex =
            FindItemIndexByKey(
                dockEntry.reference);
        if (itemIndex < items_.size())
            candidates.push_back(itemIndex);
    }
    for (const size_t itemIndex :
        GetFrequentDockItemIndices())
    {
        if (std::find(
                candidates.begin(),
                candidates.end(),
                itemIndex) == candidates.end())
            candidates.push_back(itemIndex);
    }

    size_t nameMatch = static_cast<size_t>(-1);
    bool nameMatchAmbiguous = false;
    for (const size_t i : candidates)
    {
        const DockAppIdentity identity =
            ResolveDockAppIdentity(i);
        if (identity.kind ==
                DockAppIdentityKind::Applications &&
            !appUserModelId.empty() &&
            identity.appUserModelId ==
                appUserModelId)
        {
            return i;
        }
        if (identity.kind != DockAppIdentityKind::None &&
            !entry.name.empty() &&
            _wcsicmp(
                items_[i].name.c_str(),
                entry.name.c_str()) == 0)
        {
            if (nameMatch !=
                static_cast<size_t>(-1))
                nameMatchAmbiguous = true;
            nameMatch = i;
        }
    }
    return nameMatchAmbiguous
        ? static_cast<size_t>(-1)
        : nameMatch;
}

bool DesktopApp::LaunchQuickNavigationAppEntry(
    const QuickNavigationAppEntry& entry)
{
    if (!entry.absolutePidl.get())
        return false;

    const size_t dockItemIndex =
        FindDockItemIndexForQuickNavigationApp(entry);
    const bool wasClosed =
        dockItemIndex < items_.size() &&
        GetDockWindowVisualState(dockItemIndex) ==
            DockWindowVisualState::Closed;

    if (!snowdesktop::ShellLaunchWorker::ExecuteInteractive(
            ShellLaunchOwnerHwnd(), entry.parsingName, entry.absolutePidl.get()))
        return false;

    if (dockItemIndex < items_.size())
    {
        RecordDockItemUsage(dockItemIndex);
        if (wasClosed)
            StartDockLaunchBounce(dockItemIndex);
    }
    return true;
}

bool DesktopApp::CloseQuickNavigationThenLaunchApp(
    const QuickNavigationAppEntry& entry)
{
    if (!entry.absolutePidl.get())
        return false;

    auto pending =
        std::make_shared<QuickNavigationAppEntry>();
    pending->name = entry.name;
    pending->parsingName = entry.parsingName;
    pending->systemIconIndex = entry.systemIconIndex;
    pending->absolutePidl.reset(
        ILClone(entry.absolutePidl.get()));
    if (!pending->absolutePidl.get())
        return false;

    CloseQuickNavigationThenLaunch(
        [this, pending]() {
            LaunchQuickNavigationAppEntry(*pending);
        });
    return true;
}

size_t DesktopApp::GetQuickNavigationVisibleAppResultCount() const
{
    if (quickNavigation_->appsExpanded)
        return quickNavigation_->appResultIndices.size();
    return std::min(quickNavigation_->appResultIndices.size(), kQuickNavigationAppCollapsedResultCount);
}

bool DesktopApp::HasQuickNavigationAppExpandButton() const
{
    return !quickNavigation_->appsExpanded &&
        quickNavigation_->appResultIndices.size() > kQuickNavigationAppCollapsedResultCount;
}

bool DesktopApp::TryExpandQuickNavigationAppsAtPoint(POINT point)
{
    if (!quickNavigation_->open || GetQuickNavigationEffectiveSearchText().empty() ||
        !HasQuickNavigationAppExpandButton())
        return false;

    RECT overlay = quickNavigation_->rect;
    RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return false;

    const int columns = GetQuickNavigationColumnCount(overlay);
    const int desktopCount = static_cast<int>(GetQuickNavigationEntries().size());
    const int desktopRows = desktopCount == 0 ? 0 : (desktopCount + columns - 1) / columns;
    const int headerH = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
    const int buttonTop = content.top +
        QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap)
        + headerH + gap
        + static_cast<int>(GetQuickNavigationVisibleAppResultCount()) * rowH
        - quickNavigation_->scrollOffset;
    RECT buttonRect = QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), buttonTop,
        content.right - QuickNavScale(12), buttonTop + rowH), QuickNavScale(2));
    RECT clipped = buttonRect;
    clipped.top = std::max(clipped.top, content.top);
    clipped.bottom = std::min(clipped.bottom, content.bottom);
    if (clipped.bottom <= clipped.top || !PtInRect(&clipped, point))
        return false;

    quickNavigation_->appsExpanded = true;
    quickNavigation_->scrollOffset = std::clamp(quickNavigation_->scrollOffset, 0,
        GetQuickNavigationMaxScrollOffset(quickNavigation_->rect));
    InvalidateQuickNavigationWindow();
    return true;
}

bool DesktopApp::HasQuickNavigationEverythingLoadMoreButton() const
{
    return quickNavigation_->everythingSearchAvailable &&
        !quickNavigation_->everythingSearchPending &&
        quickNavigation_->everythingHasMore &&
        !quickNavigation_->everythingResults.empty() &&
        !GetQuickNavigationEffectiveSearchText().empty();
}

bool DesktopApp::TryLoadMoreQuickNavigationEverythingResultsAtPoint(POINT point)
{
    if (!quickNavigation_->open || !HasQuickNavigationEverythingLoadMoreButton())
        return false;

    RECT overlay = quickNavigation_->rect;
    RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return false;

    const int columns = GetQuickNavigationColumnCount(overlay);
    const int desktopCount = static_cast<int>(GetQuickNavigationEntries().size());
    const int desktopRows = desktopCount == 0 ? 0 : (desktopCount + columns - 1) / columns;
    const int headerH = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const size_t visibleAppCount = GetQuickNavigationVisibleAppResultCount();
    const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
    const int appSectionHeight = quickNavigation_->appResultIndices.empty()
        ? 0
        : headerH + gap + static_cast<int>(visibleAppCount) * rowH +
            (HasQuickNavigationAppExpandButton() ? rowH : 0) + gap;
    const int buttonTop = content.top +
        QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap)
        + appSectionHeight + headerH + gap
        + static_cast<int>(quickNavigation_->everythingResults.size()) * rowH
        - quickNavigation_->scrollOffset;
    RECT buttonRect = QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), buttonTop,
        content.right - QuickNavScale(12), buttonTop + rowH), QuickNavScale(2));
    RECT clipped = buttonRect;
    clipped.top = std::max(clipped.top, content.top);
    clipped.bottom = std::min(clipped.bottom, content.bottom);
    if (clipped.bottom <= clipped.top || !PtInRect(&clipped, point))
        return false;

    const int oldResultCount = static_cast<int>(quickNavigation_->everythingResults.size());
    const int buttonTopBefore = buttonRect.top;
    const DWORD maxLimit = std::numeric_limits<DWORD>::max();
    if (quickNavigation_->everythingResultLimit > maxLimit - kQuickNavigationEverythingResultBatchSize)
        quickNavigation_->everythingResultLimit = maxLimit;
    else
        quickNavigation_->everythingResultLimit += kQuickNavigationEverythingResultBatchSize;

    const bool appsExpanded = quickNavigation_->appsExpanded;
    RefreshQuickNavigationEverythingResults();
    StartQueuedQuickNavigationEverythingSearch();
    quickNavigation_->appsExpanded = appsExpanded;
    const int maxScroll = GetQuickNavigationMaxScrollOffset(quickNavigation_->rect);
    if (static_cast<int>(quickNavigation_->everythingResults.size()) > oldResultCount)
    {
        const int newDesktopCount = static_cast<int>(GetQuickNavigationEntries().size());
        const int newDesktopRows = newDesktopCount == 0 ? 0 :
            (newDesktopCount + columns - 1) / columns;
        const size_t newVisibleAppCount = GetQuickNavigationVisibleAppResultCount();
        const int newDesktopGridH = QuickNavigationRowsHeight(newDesktopRows,
            QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
        const int newAppSectionHeight = quickNavigation_->appResultIndices.empty()
            ? 0
            : headerH + gap + static_cast<int>(newVisibleAppCount) * rowH +
                (HasQuickNavigationAppExpandButton() ? rowH : 0) + gap;
        const int firstNewRowTop = content.top +
            QuickNavigationSearchDesktopSectionHeight(newDesktopRows, newDesktopGridH, headerH, gap)
            + newAppSectionHeight + headerH + gap
            + oldResultCount * rowH;
        quickNavigation_->scrollOffset = std::clamp(firstNewRowTop - buttonTopBefore, 0, maxScroll);
    }
    else
    {
        quickNavigation_->scrollOffset = std::clamp(quickNavigation_->scrollOffset, 0, maxScroll);
    }
    InvalidateQuickNavigationWindow();
    return true;
}

bool DesktopApp::TryGetQuickNavigationEverythingEntryAtPoint(
    POINT point, QuickNavigationEverythingEntry& outEntry) const
{
    if (!quickNavigation_->open || GetQuickNavigationEffectiveSearchText().empty())
        return false;

    RECT overlay = quickNavigation_->rect;
    RECT content = GetQuickNavigationContentRect(overlay);
    if (!PtInRect(&content, point))
        return false;

    const int columns = GetQuickNavigationColumnCount(overlay);
    const int desktopCount = static_cast<int>(GetQuickNavigationEntries().size());
    const int desktopRows = desktopCount == 0 ? 0 : (desktopCount + columns - 1) / columns;
    const int headerH = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const size_t visibleAppCount = GetQuickNavigationVisibleAppResultCount();
    const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
    const int appSectionHeight = quickNavigation_->appResultIndices.empty()
        ? 0
        : headerH + gap + static_cast<int>(visibleAppCount) * rowH +
            (HasQuickNavigationAppExpandButton() ? rowH : 0) + gap;
    const int firstRowTop = content.top +
        QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap)
        + appSectionHeight + headerH + gap - quickNavigation_->scrollOffset;

    for (size_t i = 0; i < quickNavigation_->everythingResults.size(); ++i)
    {
        const int rowTop = firstRowTop + static_cast<int>(i) * rowH;
        RECT itemRect = QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), rowTop,
            content.right - QuickNavScale(12), rowTop + rowH), QuickNavScale(2));
        RECT clipped = itemRect;
        clipped.top = std::max(clipped.top, content.top);
        clipped.bottom = std::min(clipped.bottom, content.bottom);
        if (clipped.bottom <= clipped.top || !PtInRect(&clipped, point))
            continue;
        outEntry = quickNavigation_->everythingResults[i];
        return true;
    }

    return false;
}

std::vector<DesktopApp::QuickNavigationKeyboardTarget>
DesktopApp::GetQuickNavigationKeyboardTargets() const
{
    std::vector<QuickNavigationKeyboardTarget> targets;
    if (!quickNavigation_->open) return targets;

    const RECT overlay = quickNavigation_->rect;
    const RECT content = GetQuickNavigationContentRect(overlay);
    const QuickNavigationContentModel model = BuildQuickNavigationContentModel();
    const std::vector<RECT> itemRects = GetQuickNavigationItemRects(overlay, model);
    targets.reserve(itemRects.size() + GetQuickNavigationVisibleAppResultCount() +
        quickNavigation_->everythingResults.size() + 2);
    for (size_t i = 0; i < itemRects.size(); ++i)
        targets.push_back({ QuickNavigationKeyboardTargetKind::Item, i, itemRects[i] });

    if (GetQuickNavigationEffectiveSearchText().empty())
        return targets;

    const int columns = std::max(1, GetQuickNavigationColumnCount(overlay));
    const int desktopRows = (static_cast<int>(itemRects.size()) + columns - 1) / columns;
    const int headerHeight = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowHeight = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const int desktopGridHeight = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()),
        QuickNavScale(navigationSettings_.layout.rowGap));
    const int appHeaderTop = content.top +
        QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridHeight, headerHeight, gap)
        - quickNavigation_->scrollOffset;
    int everythingHeaderTop = appHeaderTop;

    if (!quickNavigation_->appResultIndices.empty())
    {
        const size_t visibleAppCount = GetQuickNavigationVisibleAppResultCount();
        const int appRowsTop = appHeaderTop + headerHeight + gap;
        for (size_t i = 0; i < visibleAppCount; ++i)
        {
            const int top = appRowsTop + static_cast<int>(i) * rowHeight;
            targets.push_back({ QuickNavigationKeyboardTargetKind::App, i,
                QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), top,
                    content.right - QuickNavScale(12), top + rowHeight), QuickNavScale(2)) });
        }

        int appRowsHeight = static_cast<int>(visibleAppCount) * rowHeight;
        if (HasQuickNavigationAppExpandButton())
        {
            const int top = appRowsTop + appRowsHeight;
            targets.push_back({ QuickNavigationKeyboardTargetKind::ExpandApps, 0,
                QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), top,
                    content.right - QuickNavScale(12), top + rowHeight), QuickNavScale(2)) });
            appRowsHeight += rowHeight;
        }
        everythingHeaderTop = appRowsTop + appRowsHeight + gap;
    }

    const int everythingRowsTop = everythingHeaderTop + headerHeight + gap;
    for (size_t i = 0; i < quickNavigation_->everythingResults.size(); ++i)
    {
        const int top = everythingRowsTop + static_cast<int>(i) * rowHeight;
        targets.push_back({ QuickNavigationKeyboardTargetKind::Everything, i,
            QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), top,
                content.right - QuickNavScale(12), top + rowHeight), QuickNavScale(2)) });
    }
    if (HasQuickNavigationEverythingLoadMoreButton())
    {
        const int top = everythingRowsTop +
            static_cast<int>(quickNavigation_->everythingResults.size()) * rowHeight;
        targets.push_back({ QuickNavigationKeyboardTargetKind::LoadMoreEverything, 0,
            QuickNavigationResultRowRect(MakeRect(content.left + QuickNavScale(8), top,
                content.right - QuickNavScale(12), top + rowHeight), QuickNavScale(2)) });
    }
    return targets;
}

bool DesktopApp::IsQuickNavigationKeyboardTarget(
    QuickNavigationKeyboardTargetKind kind, size_t index) const
{
    return quickNavigation_->keyboardTargetKind == kind &&
        quickNavigation_->keyboardTargetIndex == index;
}

void DesktopApp::ResetQuickNavigationKeyboardTarget()
{
    quickNavigation_->keyboardTargetKind = QuickNavigationKeyboardTargetKind::None;
    quickNavigation_->keyboardTargetIndex = 0;
}

void DesktopApp::EnsureQuickNavigationKeyboardTargetVisible(
    const RECT& targetRect)
{
    const RECT content = GetQuickNavigationContentRect(quickNavigation_->rect);
    const int margin = QuickNavScale(4);
    if (targetRect.top < content.top + margin)
        quickNavigation_->scrollOffset -= content.top + margin - targetRect.top;
    else if (targetRect.bottom > content.bottom - margin)
        quickNavigation_->scrollOffset += targetRect.bottom - (content.bottom - margin);
    quickNavigation_->scrollOffset = std::clamp(quickNavigation_->scrollOffset, 0,
        GetQuickNavigationMaxScrollOffset(quickNavigation_->rect));
}

bool DesktopApp::HandleQuickNavigationKeyboardInput(WPARAM key)
{
    if (quickNavigation_->initialJumpOpen)
        return
            HandleQuickNavigationInitialJumpKeyboardInput(
                key);
    const bool directionKey = key == VK_LEFT || key == VK_RIGHT ||
        key == VK_UP || key == VK_DOWN;
    if (!quickNavigation_->open || (!directionKey && key != VK_RETURN) ||
        quickNavigation_->menu != QuickNavigationMenu::None || UseQuickNavigationList())
        return false;

    std::vector<QuickNavigationKeyboardTarget> targets =
        GetQuickNavigationKeyboardTargets();
    if (targets.empty())
        return true;

    auto findCurrent = [&]() -> size_t {
        for (size_t i = 0; i < targets.size(); ++i)
        {
            if (IsQuickNavigationKeyboardTarget(targets[i].kind, targets[i].index))
                return i;
        }
        return static_cast<size_t>(-1);
    };

    size_t current = findCurrent();
    if (key == VK_RETURN)
    {
        if (current >= targets.size()) current = 0;
        quickNavigation_->keyboardTargetKind = targets[current].kind;
        quickNavigation_->keyboardTargetIndex = targets[current].index;
        EnsureQuickNavigationKeyboardTargetVisible(targets[current].rect);

        targets = GetQuickNavigationKeyboardTargets();
        current = findCurrent();
        if (current >= targets.size()) return true;
        const RECT rect = targets[current].rect;
        const POINT point{ (rect.left + rect.right) / 2,
            (rect.top + rect.bottom) / 2 };
        const auto kind = targets[current].kind;
        if (kind == QuickNavigationKeyboardTargetKind::ExpandApps ||
            kind == QuickNavigationKeyboardTargetKind::LoadMoreEverything)
        {
            const bool expandApps = kind == QuickNavigationKeyboardTargetKind::ExpandApps;
            const size_t visibleCount = expandApps ? GetQuickNavigationVisibleAppResultCount()
                : quickNavigation_->everythingResults.size();
            const bool expanded = expandApps ? TryExpandQuickNavigationAppsAtPoint(point)
                : TryLoadMoreQuickNavigationEverythingResultsAtPoint(point);
            if (expanded)
            {
                // The action row disappears. Keep the last existing result
                // selected so Down advances to the first newly exposed one.
                quickNavigation_->keyboardTargetKind = expandApps ? QuickNavigationKeyboardTargetKind::App
                    : QuickNavigationKeyboardTargetKind::Everything;
                quickNavigation_->keyboardTargetIndex = visibleCount - 1;
                targets = GetQuickNavigationKeyboardTargets();
                current = findCurrent();
                if (current < targets.size())
                    EnsureQuickNavigationKeyboardTargetVisible(targets[current].rect);
            }
            return true;
        }
        ResetQuickNavigationKeyboardTarget();
        return HandleQuickNavigationClick(point);
    }

    size_t next = current;
    if (current >= targets.size())
    {
        next = (key == VK_LEFT || key == VK_UP) ? targets.size() - 1 : 0;
    }
    else
    {
        const bool horizontal = key == VK_LEFT || key == VK_RIGHT;
        const bool forward = key == VK_RIGHT || key == VK_DOWN;
        const RECT currentRect = targets[current].rect;
        const long long currentX =
            (static_cast<long long>(currentRect.left) + currentRect.right) / 2;
        const long long currentY =
            (static_cast<long long>(currentRect.top) + currentRect.bottom) / 2;
        const long long farthest = std::numeric_limits<long long>::max();
        std::pair<long long, long long> bestDistance{ farthest, farthest };
        for (size_t i = 0; i < targets.size(); ++i)
        {
            const RECT candidateRect = targets[i].rect;
            const long long dx =
                (static_cast<long long>(candidateRect.left) + candidateRect.right) / 2 - currentX;
            const long long dy =
                (static_cast<long long>(candidateRect.top) + candidateRect.bottom) / 2 - currentY;
            const long long delta = horizontal ? dx : dy;
            const long long distance = forward ? delta : -delta;
            if (distance <= 0 || (horizontal && dy != 0))
                continue;

            // For vertical moves, choose the adjacent row before comparing columns.
            const std::pair<long long, long long> candidateDistance{ distance, std::abs(dx) };
            if (candidateDistance < bestDistance)
            {
                bestDistance = candidateDistance;
                next = i;
            }
        }
    }

    quickNavigation_->keyboardTargetKind = targets[next].kind;
    quickNavigation_->keyboardTargetIndex = targets[next].index;
    EnsureQuickNavigationKeyboardTargetVisible(targets[next].rect);
    InvalidateQuickNavigationWindow();
    return true;
}

int DesktopApp::GetQuickNavigationContentHeight(const RECT& overlay) const
{
    return GetQuickNavigationContentHeight(overlay, BuildQuickNavigationContentModel(&overlay));
}

int DesktopApp::GetQuickNavigationContentHeight(const RECT& overlay,
    const QuickNavigationContentModel& model) const
{
    if (UseQuickNavigationList() || quickNavigation_->menu == QuickNavigationMenu::Types)
    {
        if (quickNavigation_->menu == QuickNavigationMenu::Types)
            return QuickNavScale(static_cast<int>(kQuickNavigationSearchTypes.size()) * navigationSettings_.layout.resultRowHeight);
        int height = 0;
        for (const auto& row : BuildQuickNavigationListRows())
            height += QuickNavigationListRowHeight(row);
        return height;
    }
    RECT content = GetQuickNavigationContentRect(overlay);
    const int columns = GetQuickNavigationColumnCount(overlay);
    const int desktopCount =
        static_cast<int>(model.entries.size());
    const int desktopRows = desktopCount == 0 ? 0 : (desktopCount + columns - 1) / columns;
    if (GetQuickNavigationEffectiveSearchText().empty())
    {
        if (model.IsSectioned())
        {
            std::vector<size_t> counts;
            std::vector<bool> includeEmpty;
            counts.reserve(model.sections.size());
            includeEmpty.reserve(model.sections.size());
            for (const auto& section :
                model.sections)
            {
                counts.push_back(
                    section.entryCount);
                includeEmpty.push_back(
                    section.showWhenEmpty);
            }
            const auto layouts =
                snowdesktop::quick_navigation_rules::
                    BuildSectionLayouts(
                        counts, columns,
                        QuickNavScale(QuickNavigationGridCellHeight()),
                        QuickNavScale(navigationSettings_.layout.rowGap),
                        QuickNavScale(28),
                        QuickNavScale(8),
                        QuickNavScale(12),
                        includeEmpty);
            return snowdesktop::
                quick_navigation_rules::
                    SectionedContentHeight(
                        layouts,
                        QuickNavScale(12));
        }
        const int rows = desktopCount == 0 ? 1 : desktopRows;
        return QuickNavigationRowsHeight(rows, QuickNavScale(QuickNavigationGridCellHeight()),
            QuickNavScale(navigationSettings_.layout.rowGap));
    }

    const int headerH = QuickNavScale(28);
    const int gap = QuickNavScale(8);
    const int rowH = QuickNavScale(navigationSettings_.layout.resultRowHeight);
    const int desktopGridH = QuickNavigationRowsHeight(desktopRows,
        QuickNavScale(QuickNavigationGridCellHeight()), QuickNavScale(navigationSettings_.layout.rowGap));
    int height = QuickNavigationSearchDesktopSectionHeight(desktopRows, desktopGridH, headerH, gap);
    if (!quickNavigation_->appResultIndices.empty())
    {
        height += headerH + gap
            + static_cast<int>(GetQuickNavigationVisibleAppResultCount()) * rowH
            + (HasQuickNavigationAppExpandButton() ? rowH : 0)
            + gap;
    }
    if (!quickNavigation_->everythingResults.empty() || quickNavigation_->everythingSearchPending || !quickNavigation_->everythingSearchAvailable)
        height += headerH + gap
            + static_cast<int>(quickNavigation_->everythingResults.size()) * rowH
            + (HasQuickNavigationEverythingLoadMoreButton() ? rowH : 0)
            + QuickNavScale(8);
    return std::max(height, std::max(1, static_cast<int>(content.bottom - content.top)));
}

int DesktopApp::GetQuickNavigationMaxScrollOffset(const RECT& overlay) const
{
    return GetQuickNavigationMaxScrollOffset(overlay, BuildQuickNavigationContentModel());
}

int DesktopApp::GetQuickNavigationMaxScrollOffset(const RECT& overlay,
    const QuickNavigationContentModel& model) const
{
    RECT content = GetQuickNavigationContentRect(overlay);
    const int contentHeight = GetQuickNavigationContentHeight(overlay, model);
    const int visibleHeight = std::max(1, static_cast<int>(content.bottom - content.top));
    return std::max(0, contentHeight - visibleHeight);
}

bool DesktopApp::GetQuickNavigationScrollbarGeometry(
    const RECT& overlay,
    RECT& outTrack, RECT& outThumb, int& outMaxScroll, int& outContentHeight) const
{
    return GetQuickNavigationScrollbarGeometry(overlay, BuildQuickNavigationContentModel(),
        outTrack, outThumb, outMaxScroll, outContentHeight);
}

bool DesktopApp::GetQuickNavigationScrollbarGeometry(
    const RECT& overlay, const QuickNavigationContentModel& model,
    RECT& outTrack, RECT& outThumb, int& outMaxScroll, int& outContentHeight) const
{
    RECT content = GetQuickNavigationContentRect(overlay);
    outContentHeight = GetQuickNavigationContentHeight(overlay, model);
    const int visibleHeight = std::max(1, static_cast<int>(content.bottom - content.top));
    if (outContentHeight <= visibleHeight)
    {
        ZeroMemory(&outTrack, sizeof(outTrack));
        ZeroMemory(&outThumb, sizeof(outThumb));
        outMaxScroll = 0;
        return false;
    }
    const int trackW = QuickNavScale(5);
    outTrack = MakeRect(overlay.right - trackW - QuickNavScale(4), content.top + QuickNavScale(4),
        overlay.right - QuickNavScale(4), content.bottom - QuickNavScale(4));
    const int trackH = std::max<LONG>(1, outTrack.bottom - outTrack.top);
    const int thumbH = std::clamp(visibleHeight * trackH / outContentHeight, QuickNavScale(20), trackH);
    outMaxScroll = std::max(1, outContentHeight - visibleHeight);
    const int thumbTop = outTrack.top + quickNavigation_->scrollOffset * (trackH - thumbH) / outMaxScroll;
    outThumb = MakeRect(outTrack.left, thumbTop, outTrack.right, thumbTop + thumbH);
    return true;
}

/**
 * @brief 注销快捷导航热键
 */

int DesktopApp::QuickNavScale(int px) const
{
    return static_cast<int>(px * quickNavigation_->dpiScale);
}
