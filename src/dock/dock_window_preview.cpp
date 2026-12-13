#include "ui/render/app_font.h"
#include "dock_window_preview.h"
#include "ui/input/touch_input.h"
#include "dock_window_preview_layout.h"
#include "dock_window_shared_thumbnail.h"

#include "ui/menu/menu_fluent_glyphs.h"
#include "ui/render/ui_animation_scheduler.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include "settings/animation_settings.h"
#include <commctrl.h>

#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>
#include <unordered_set>

const std::wstring& DockPreviewHoverController::CurrentTarget() const
{ return currentTarget_; }

const std::wstring& DockPreviewHoverController::SuppressedTarget() const
{ return suppressedTarget_; }

bool DockPreviewHoverController::TimerArmed() const
{ return timerDueTick_ != 0; }

bool DockPreviewHoverController::IsIdle() const
{
    return currentTarget_.empty() &&
        shownTarget_.empty() &&
        suppressedTarget_.empty() &&
        !TimerArmed();
}

namespace
{

constexpr wchar_t kDockWindowPreviewClassName[] =
    L"SnowDesktopDockWindowPreview";
// Action glyphs from the same pinned Fluent Regular font as kPin.
constexpr wchar_t kCloseGlyph[] = L"\uF369"; // dismiss_20_regular
constexpr wchar_t kRestoreDisplayGlyph[] = L"\uE5F2"; // eye_20_regular

int ScaleForDpi(int value, UINT dpi)
{
    return MulDiv(value, static_cast<int>(dpi), 96);
}

int PreviewActionGap(const RECT& cardRect, UINT dpi)
{
    const int width = std::max(0L, cardRect.right - cardRect.left);
    return std::min(std::max(1, ScaleForDpi(4, dpi)), std::max(1, width / 4));
}

void DrawCenteredActionGlyph(HDC dc, HFONT font, const wchar_t* glyph, const RECT& bounds)
{
    const HGDIOBJ previousFont = SelectObject(dc, font);
    MAT2 transform{};
    transform.eM11.value = 1;
    transform.eM22.value = 1;
    GLYPHMETRICS metrics{};
    // Center the visible ink, not the font's advance width and line box.
    if (GetGlyphOutlineW(dc, glyph[0], GGO_METRICS, &metrics, 0, nullptr, &transform) != GDI_ERROR)
    {
        const int x = bounds.left + (bounds.right - bounds.left -
            static_cast<int>(metrics.gmBlackBoxX)) / 2 - metrics.gmptGlyphOrigin.x;
        const int baseline = bounds.top + (bounds.bottom - bounds.top -
            static_cast<int>(metrics.gmBlackBoxY)) / 2 + metrics.gmptGlyphOrigin.y;
        const UINT previousAlign = SetTextAlign(dc, TA_LEFT | TA_BASELINE);
        ExtTextOutW(dc, x, baseline, ETO_CLIPPED, &bounds, glyph, 1, nullptr);
        SetTextAlign(dc, previousAlign);
    }
    SelectObject(dc, previousFont);
}

bool RectContainsScreenPoint(const RECT& rect, POINT point)
{
    return PtInRect(&rect, point) != FALSE;
}

bool IsPointInTriangle(
    POINT point, POINT first, POINT second, POINT third)
{
    const auto cross = [](POINT lineStart, POINT lineEnd, POINT target) {
        return static_cast<int64_t>(lineEnd.x - lineStart.x) *
                static_cast<int64_t>(target.y - lineStart.y) -
            static_cast<int64_t>(lineEnd.y - lineStart.y) *
                static_cast<int64_t>(target.x - lineStart.x);
    };
    const int64_t firstSide = cross(first, second, point);
    const int64_t secondSide = cross(second, third, point);
    const int64_t thirdSide = cross(third, first, point);
    const bool hasNegative =
        firstSide < 0 || secondSide < 0 || thirdSide < 0;
    const bool hasPositive =
        firstSide > 0 || secondSide > 0 || thirdSide > 0;
    return !(hasNegative && hasPositive);
}

RECT FitThumbnailRect(RECT bounds, SIZE sourceSize)
{
    const int availableWidth = std::max(1L, bounds.right - bounds.left);
    const int availableHeight = std::max(1L, bounds.bottom - bounds.top);
    if (sourceSize.cx <= 0 || sourceSize.cy <= 0)
        return bounds;

    const double scale = std::min(
        static_cast<double>(availableWidth) / sourceSize.cx,
        static_cast<double>(availableHeight) / sourceSize.cy);
    const int width = std::max(1, static_cast<int>(
        std::round(sourceSize.cx * scale)));
    const int height = std::max(1, static_cast<int>(
        std::round(sourceSize.cy * scale)));
    const int left = bounds.left + (availableWidth - width) / 2;
    const int top = bounds.top + (availableHeight - height) / 2;
    return { left, top, left + width, top + height };
}

void ReleaseThumbnail(HTHUMBNAIL& thumbnail)
{
    if (thumbnail) DwmUnregisterThumbnail(thumbnail);
    thumbnail = nullptr;
}

void ReleaseThumbnails(std::vector<HTHUMBNAIL>& thumbnails)
{
    for (auto& thumbnail : thumbnails) ReleaseThumbnail(thumbnail);
    thumbnails.clear();
}

struct DockWindowPreviewMonitorContext
{
    UINT dpi = 96;
    RECT workArea{};
};

DockWindowPreviewMonitorContext ResolveDockWindowPreviewMonitorContext(
    POINT anchorCenter)
{
    DockWindowPreviewMonitorContext context;
    const HMONITOR monitor = MonitorFromPoint(
        anchorCenter, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (!GetMonitorInfoW(monitor, &monitorInfo))
        monitorInfo.rcWork = {
            0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)
        };

    UINT dpiX = 96;
    UINT dpiY = 96;
    if (FAILED(GetDpiForMonitor(
            monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
        dpiX = 96;
    context.dpi = std::max<UINT>(96, dpiX);
    context.workArea = monitorInfo.rcWork;
    return context;
}

size_t DockWindowPreviewTouchPageSize(const DockWindowPreviewMonitorContext& monitor)
{
    const int cardWidth = ScaleForDpi(200, monitor.dpi);
    const int cardHeight = ScaleForDpi(155, monitor.dpi);
    const LONG width = monitor.workArea.right - monitor.workArea.left;
    const LONG height = monitor.workArea.bottom - monitor.workArea.top;
    const int columns = std::clamp(static_cast<int>(width * 0.90) / cardWidth, 1, 4);
    const int rows = std::clamp(static_cast<int>(height * 0.78) / cardHeight, 1, 2);
    return static_cast<size_t>(columns * rows);
}

RECT ResolveDockWindowPreviewPanelPlacement(
    RECT anchorScreen, DockPosition dockPosition, SIZE panelSize,
    const RECT& workArea, UINT dpi)
{
    if (IsRectEmpty(&anchorScreen) ||
        panelSize.cx <= 0 || panelSize.cy <= 0)
        return {};

    const int panelWidth = std::max(1L, panelSize.cx);
    const int panelHeight = std::max(1L, panelSize.cy);
    const POINT anchorCenter{
        (anchorScreen.left + anchorScreen.right) / 2,
        (anchorScreen.top + anchorScreen.bottom) / 2
    };
    const int gap = ScaleForDpi(10, dpi);
    int left = anchorCenter.x - panelWidth / 2;
    int top = anchorScreen.top - gap - panelHeight;
    switch (dockPosition)
    {
    case DockPosition::Top:
        top = anchorScreen.bottom + gap;
        break;
    case DockPosition::Left:
        left = anchorScreen.right + gap;
        top = anchorCenter.y - panelHeight / 2;
        break;
    case DockPosition::Right:
        left = anchorScreen.left - gap - panelWidth;
        top = anchorCenter.y - panelHeight / 2;
        break;
    case DockPosition::Bottom:
    default:
        break;
    }
    top += ScaleForDpi(4, dpi);
    left = std::clamp(left, static_cast<int>(workArea.left),
        static_cast<int>(std::max<LONG>(
            workArea.left, workArea.right - panelWidth)));
    top = std::clamp(top, static_cast<int>(workArea.top),
        static_cast<int>(std::max<LONG>(
            workArea.top, workArea.bottom - panelHeight)));
    return { left, top, left + panelWidth, top + panelHeight };
}

POINT PreviewOffsetTowardDock(DockPosition position, UINT dpi)
{
    const LONG distance = ScaleForDpi(16, dpi);
    switch (position)
    {
    case DockPosition::Top: return {0, -distance};
    case DockPosition::Left: return {-distance, 0};
    case DockPosition::Right: return {distance, 0};
    default: return {0, distance};
    }
}

POINT PreviewSlideOutOffset(const RECT& panel, POINT origin, DockPosition position, UINT dpi)
{
    const POINT offset = PreviewOffsetTowardDock(position, dpi);
    // Leave the pointer on the Dock when the first frame is revealed.
    return {
        std::clamp(offset.x, -std::max(0L, panel.left - origin.x - 1), std::max(0L, origin.x - panel.right)),
        std::clamp(offset.y, -std::max(0L, panel.top - origin.y - 1), std::max(0L, origin.y - panel.bottom))
    };
}

POINT PreviewSwitchOffset(const RECT& previous, const RECT& next, DockPosition position)
{
    // Align along the Dock-facing edge when a switch changes the grid size.
    const LONG dx = (previous.left + previous.right - next.left - next.right) / 2;
    const LONG dy = (previous.top + previous.bottom - next.top - next.bottom) / 2;
    switch (position)
    {
    case DockPosition::Top: return {dx, previous.top - next.top};
    case DockPosition::Left: return {previous.left - next.left, dy};
    case DockPosition::Right: return {previous.right - next.right, dy};
    default: return {dx, previous.bottom - next.bottom};
    }
}

} // namespace

DockWindowPreviewZOrderPolicy
ResolveDockWindowPreviewZOrderPolicy(
    bool useDockLayer, bool wasVisible)
{
    DockWindowPreviewZOrderPolicy policy;
    policy.insertAfter = HWND_TOPMOST;
    policy.flags = SWP_NOACTIVATE |
        (wasVisible ? 0 : SWP_NOREDRAW);
    if (useDockLayer)
        policy.flags |= SWP_NOOWNERZORDER;
    return policy;
}

DockWindowPreviewGrid CalculateDockWindowPreviewGrid(
    size_t itemCount, int maximumWidth, int maximumHeight, UINT dpi)
{
    DockWindowPreviewGrid result;
    if (itemCount == 0 || maximumWidth <= 0 || maximumHeight <= 0)
        return result;

    const int padding = 0;
    const int gap = std::max(1, ScaleForDpi(8, dpi));
    const int desiredCardWidth = std::max(1, ScaleForDpi(210, dpi));
    const int desiredCardHeight = std::max(1, ScaleForDpi(156, dpi));
    const int count = static_cast<int>(std::min<size_t>(
        itemCount, static_cast<size_t>(std::numeric_limits<int>::max())));

    double bestScale = -1.0;
    int bestRows = std::numeric_limits<int>::max();
    int bestColumns = 1;
    for (int columns = 1; columns <= count; ++columns)
    {
        const int rows = (count + columns - 1) / columns;
        const int horizontalChrome =
            padding * 2 + gap * std::max(0, columns - 1);
        const int verticalChrome =
            padding * 2 + gap * std::max(0, rows - 1);
        if (horizontalChrome >= maximumWidth ||
            verticalChrome >= maximumHeight)
            continue;

        const double widthScale =
            static_cast<double>(maximumWidth - horizontalChrome) /
            (desiredCardWidth * columns);
        const double heightScale =
            static_cast<double>(maximumHeight - verticalChrome) /
            (desiredCardHeight * rows);
        const double scale = std::min({ 1.0, widthScale, heightScale });
        if (scale <= 0.0)
            continue;

        if (scale > bestScale + 0.001 ||
            (std::abs(scale - bestScale) <= 0.001 && rows < bestRows))
        {
            bestScale = scale;
            bestRows = rows;
            bestColumns = columns;
        }
    }

    if (bestScale <= 0.0)
        bestScale = 0.1;
    result.columns = bestColumns;
    result.rows = (count + bestColumns - 1) / bestColumns;
    result.cardWidth = std::max(1, static_cast<int>(
        std::floor(desiredCardWidth * bestScale)));
    result.cardHeight = std::max(1, static_cast<int>(
        std::floor(desiredCardHeight * bestScale)));
    result.panelWidth = padding * 2 +
        result.cardWidth * result.columns +
        gap * std::max(0, result.columns - 1);
    result.panelHeight = padding * 2 +
        result.cardHeight * result.rows +
        gap * std::max(0, result.rows - 1);
    return result;
}

static std::vector<size_t> FindEvenPreviewRowEnds(
    const std::vector<int>& widths, size_t rows, int maximumWidth, int gap)
{
    if (rows == 1) return {widths.size()};
    const size_t shortCount = widths.size() / rows;
    const size_t extraRows = widths.size() % rows;
    std::vector<std::int64_t> offsets(widths.size() + 1);
    for (size_t index = 0; index < widths.size(); ++index)
        offsets[index + 1] = offsets[index] + widths[index] + gap;
    const auto fits = [&](size_t start, size_t end) {
        return offsets[end] - offsets[start] - gap <= maximumWidth;
    };

    // A row contains shortCount or shortCount + 1 cards. Work backward so
    // adding a card to an early row cannot leave an uneven suffix.
    std::vector<std::vector<bool>> canFinish(rows + 1, std::vector<bool>(extraRows + 1));
    canFinish[rows][extraRows] = true;
    for (size_t remaining = rows; remaining > 0; --remaining)
    {
        const size_t row = remaining - 1;
        for (size_t extra = 0; extra <= extraRows; ++extra)
        {
            const size_t start = row * shortCount + extra;
            const size_t end = start + shortCount;
            canFinish[row][extra] = (canFinish[row + 1][extra] && fits(start, end)) ||
                (extra < extraRows && canFinish[row + 1][extra + 1] && fits(start, end + 1));
        }
    }
    if (!canFinish[0][0]) return {};

    std::vector<size_t> ends(rows);
    size_t extra = 0;
    size_t start = 0;
    for (size_t row = 0; row < rows; ++row)
    {
        size_t end = start + shortCount;
        if (extra < extraRows && canFinish[row + 1][extra + 1] && fits(start, end + 1))
        {
            ++end;
            ++extra;
        }
        ends[row] = end;
        start = end;
    }
    return ends;
}

static void ArrangeDockWindowPreviewCards(DockWindowPreviewLayout& layout, int maximumWidth, int gap)
{
    const auto rows = static_cast<size_t>(layout.rows);
    const size_t count = layout.cardWidths.size();
    const auto evenRowEnds = FindEvenPreviewRowEnds(layout.cardWidths, rows, maximumWidth, gap);
    std::vector<size_t> earliestRowStarts;
    if (evenRowEnds.empty())
    {
        // If the widths prevent an even split, pack from the right to find
        // how early each suffix can start and still fit in the remaining rows.
        earliestRowStarts.resize(rows);
        int rowWidth = 0;
        size_t suffixRow = rows - 1;
        for (size_t index = count; index > 0; --index)
        {
            const int width = layout.cardWidths[index - 1];
            if (rowWidth && width > maximumWidth - rowWidth - gap)
            {
                earliestRowStarts[suffixRow--] = index;
                rowWidth = 0;
            }
            rowWidth += rowWidth ? gap + width : width;
        }
    }

    layout.cardRects.reserve(count);
    size_t rowStart = 0;
    for (size_t row = 0; row < rows; ++row)
    {
        size_t end = count;
        if (!evenRowEnds.empty()) end = evenRowEnds[row];
        else if (row + 1 < rows)
        {
            const size_t remainingRows = rows - row;
            const size_t balancedCount = (count - rowStart + remainingRows - 1) / remainingRows;
            end = std::max(rowStart + balancedCount, earliestRowStarts[row + 1]);
        }

        const int top = static_cast<int>(row) * (layout.cardHeight + gap);
        int right = 0;
        size_t index = rowStart;
        for (; index < end; ++index)
        {
            const int width = layout.cardWidths[index];
            if (right && width > maximumWidth - right - gap) break;
            const int left = right ? right + gap : 0;
            right = left + width;
            layout.cardRects.push_back({left, top, right, top + layout.cardHeight});
        }
        layout.columns = std::max(layout.columns, static_cast<int>(index - rowStart));
        layout.panelWidth = std::max(layout.panelWidth, right);
        rowStart = index;
    }

    for (size_t first = 0; first < layout.cardRects.size();)
    {
        size_t end = first + 1;
        while (end < layout.cardRects.size() &&
                layout.cardRects[end].top == layout.cardRects[first].top) ++end;
        const int offset = (layout.panelWidth - layout.cardRects[end - 1].right) / 2;
        for (size_t index = first; index < end; ++index)
            OffsetRect(&layout.cardRects[index], offset, 0);
        first = end;
    }
}

DockWindowPreviewLayout CalculateDockWindowPreviewLayout(
    const std::vector<SIZE>& sourceSizes, int maximumWidth, int maximumHeight, UINT dpi,
    const std::vector<size_t>& toolbarButtons)
{
    if (sourceSizes.empty() || maximumWidth <= 0 || maximumHeight <= 0) return {};
    const int gap = std::max(1, ScaleForDpi(8, dpi));
    const int padding = std::max(1, ScaleForDpi(5, dpi));
    const int title = std::max(1, ScaleForDpi(34, dpi));
    const int desiredHeight = std::max(1, ScaleForDpi(113, dpi));
    const auto atHeight = [&](int height) {
        DockWindowPreviewLayout layout;
        layout.cardHeight = title + padding + height;
        layout.rows = 1;
        layout.cardWidths.reserve(sourceSizes.size());
        int rowWidth = 0;
        for (size_t index = 0; index < sourceSizes.size(); ++index)
        {
            const SIZE size = sourceSizes[index];
            const double ratio = size.cx > 0 && size.cy > 0
                ? static_cast<double>(size.cx) / size.cy : 16.0 / 9.0;
            const size_t buttons = index < toolbarButtons.size() ? std::min<size_t>(7, toolbarButtons[index]) : 0;
            const int minimumWidth = buttons ? static_cast<int>(buttons) * ScaleForDpi(dock_preview_toolbar::kButtonSize, dpi) +
                static_cast<int>(buttons - 1) * ScaleForDpi(dock_preview_toolbar::kButtonGap, dpi) : 0;
            const int width = padding * 2 + std::max(minimumWidth, static_cast<int>(std::min<double>(
                maximumWidth + 1.0, std::max(1.0, std::round(height * ratio)))));
            if (width > maximumWidth) return DockWindowPreviewLayout{};
            if (rowWidth && width > maximumWidth - rowWidth - gap)
            {
                rowWidth = 0;
                ++layout.rows;
            }
            layout.cardWidths.push_back(width);
            layout.cardWidth = std::max(layout.cardWidth, width);
            rowWidth += rowWidth ? gap + width : width;
        }
        layout.panelHeight = layout.rows * layout.cardHeight + (layout.rows - 1) * gap;
        return layout;
    };
    DockWindowPreviewLayout best;
    int low = 1;
    int high = std::min(desiredHeight, maximumHeight - title - padding);
    while (low <= high)
    {
        const int middle = low + (high - low) / 2;
        auto candidate = atHeight(middle);
        if (!candidate.cardWidths.empty() && candidate.panelHeight <= maximumHeight)
        {
            best = std::move(candidate);
            low = middle + 1;
        }
        else high = middle - 1;
    }
    if (best.cardWidths.empty())
    {
        static_cast<DockWindowPreviewGrid&>(best) = CalculateDockWindowPreviewGrid(
            sourceSizes.size(), maximumWidth, maximumHeight, dpi);
        best.cardWidths.assign(sourceSizes.size(), best.cardWidth);
        best.cardRects = CalculateDockWindowPreviewCardRects(sourceSizes.size(), best, dpi);
    }
    else ArrangeDockWindowPreviewCards(best, maximumWidth, gap);
    return best;
}

static std::vector<RECT> CalculatePreviewCardRects(
    size_t itemCount, const DockWindowPreviewGrid& grid, UINT dpi,
    const std::vector<int>& heights)
{
    std::vector<RECT> cards;
    if (itemCount == 0 || grid.columns <= 0 || grid.rows <= 0 ||
        grid.cardWidth <= 0 || grid.cardHeight <= 0 ||
        grid.panelWidth <= 0 || grid.panelHeight <= 0)
        return cards;

    const int gap = std::max(1, ScaleForDpi(8, dpi));
    const int padding = 0;
    cards.reserve(itemCount);
    size_t rowStartIndex = 0;
    int top = padding;
    for (int row = 0; row < grid.rows &&
        rowStartIndex < itemCount; ++row)
    {
        const auto remainingRows = static_cast<size_t>(grid.rows - row);
        const size_t balancedCount = (itemCount - rowStartIndex + remainingRows - 1) / remainingRows;
        const int itemsInRow = static_cast<int>(std::min<size_t>(
            static_cast<size_t>(grid.columns), balancedCount));
        const int rowWidth = itemsInRow * grid.cardWidth +
            std::max(0, itemsInRow - 1) * gap;
        const int rowLeft = std::max(
            padding, (grid.panelWidth - rowWidth) / 2);
        int rowHeight = 0;
        for (int column = 0; column < itemsInRow; ++column)
        {
            const int left =
                rowLeft + column * (grid.cardWidth + gap);
            const size_t index = rowStartIndex + static_cast<size_t>(column);
            const int height = index < heights.size() ? heights[index] : grid.cardHeight;
            rowHeight = std::max(rowHeight, height);
            cards.push_back({
                left, top,
                left + grid.cardWidth,
                top + height
            });
        }
        rowStartIndex += static_cast<size_t>(itemsInRow);
        top += rowHeight + gap;
    }
    return cards;
}

std::vector<RECT> CalculateDockWindowPreviewCardRects(
    size_t itemCount, const DockWindowPreviewGrid& grid, UINT dpi)
{
    return CalculatePreviewCardRects(itemCount, grid, dpi, {});
}

std::vector<RECT> CalculateDockWindowPreviewLayoutCardRects(
    const DockWindowPreviewLayout& layout, UINT)
{
    return layout.cardRects;
}

RECT CalculateDockWindowPreviewCloseButtonRect(
    const RECT& cardRect, UINT dpi)
{
    const int width = std::max(
        0L, cardRect.right - cardRect.left);
    const int height = std::max(
        0L, cardRect.bottom - cardRect.top);
    if (width <= 0 || height <= 0)
        return {};

    const int titleHeight = std::min(
        ScaleForDpi(34, dpi),
        height);
    const int inset = std::min(
        std::max(1, ScaleForDpi(6, dpi)),
        std::max(1, width / 4));
    const int verticalPadding =
        std::max(1, ScaleForDpi(6, dpi));
    // Budget both square actions before choosing their size. Portrait cards
    // keep their proportional width rather than gaining extra side padding.
    const int actionWidth = std::max(
        1, (width - inset * 2 - PreviewActionGap(cardRect, dpi)) / 2);
    const int buttonSize = std::max(
        1, std::min({
            ScaleForDpi(20, dpi),
            std::max(1, titleHeight -
                verticalPadding * 2),
            actionWidth
        }));
    const int right =
        static_cast<int>(cardRect.right) - inset;
    const int left = std::max(
        static_cast<int>(cardRect.left) + inset,
        right - buttonSize);
    const int top =
        static_cast<int>(cardRect.top) +
        std::max(0, (titleHeight - buttonSize) / 2);
    return {
        left, top,
        std::min(
            static_cast<int>(cardRect.right),
            left + buttonSize),
        std::min(
            static_cast<int>(cardRect.bottom),
            top + buttonSize)
    };
}

RECT CalculateDockWindowPreviewPinButtonRect(
    const RECT& cardRect, UINT dpi)
{
    RECT pin = CalculateDockWindowPreviewCloseButtonRect(cardRect, dpi);
    const int width = pin.right - pin.left;
    if (width <= 0) return {};
    const int inset = cardRect.right - pin.right;
    OffsetRect(&pin, -width - PreviewActionGap(cardRect, dpi), 0);
    if (pin.left < cardRect.left + inset) return {};
    return pin;
}

RECT CalculateDockWindowPreviewRecoveryButtonRect(const RECT& cardRect, UINT dpi)
{
    RECT recovery = CalculateDockWindowPreviewPinButtonRect(cardRect, dpi);
    if (IsRectEmpty(&recovery)) return {};
    OffsetRect(&recovery, recovery.left - recovery.right - PreviewActionGap(cardRect, dpi), 0);
    return recovery.left >= cardRect.left ? recovery : RECT{};
}

bool IsPointInDockWindowPreviewCloseButton(
    POINT point, const RECT& cardRect, UINT dpi)
{
    const RECT closeButton =
        CalculateDockWindowPreviewCloseButtonRect(
            cardRect, dpi);
    return !IsRectEmpty(&closeButton) &&
        PtInRect(&closeButton, point) != FALSE;
}

bool IsPointInDockPreviewTransitionRegion(
    POINT screenPoint, POINT transitionOriginScreen,
    const RECT& anchorScreen,
    const RECT& previewScreen, DockPosition dockPosition,
    int tolerance)
{
    if (IsRectEmpty(&anchorScreen) || IsRectEmpty(&previewScreen))
        return false;

    tolerance = std::max(0, tolerance);
    const POINT apex = transitionOriginScreen;
    POINT baseStart{};
    POINT baseEnd{};
    POINT anchorEdgeStart{};
    POINT anchorEdgeEnd{};
    switch (dockPosition)
    {
    case DockPosition::Top:
        anchorEdgeStart = {
            anchorScreen.left - tolerance,
            anchorScreen.bottom + tolerance
        };
        anchorEdgeEnd = {
            anchorScreen.right + tolerance,
            anchorScreen.bottom + tolerance
        };
        baseStart = {
            previewScreen.left - tolerance,
            previewScreen.top - tolerance
        };
        baseEnd = {
            previewScreen.right + tolerance,
            previewScreen.top - tolerance
        };
        break;
    case DockPosition::Left:
        anchorEdgeStart = {
            anchorScreen.right + tolerance,
            anchorScreen.top - tolerance
        };
        anchorEdgeEnd = {
            anchorScreen.right + tolerance,
            anchorScreen.bottom + tolerance
        };
        baseStart = {
            previewScreen.left - tolerance,
            previewScreen.top - tolerance
        };
        baseEnd = {
            previewScreen.left - tolerance,
            previewScreen.bottom + tolerance
        };
        break;
    case DockPosition::Right:
        anchorEdgeStart = {
            anchorScreen.left - tolerance,
            anchorScreen.top - tolerance
        };
        anchorEdgeEnd = {
            anchorScreen.left - tolerance,
            anchorScreen.bottom + tolerance
        };
        baseStart = {
            previewScreen.right + tolerance,
            previewScreen.top - tolerance
        };
        baseEnd = {
            previewScreen.right + tolerance,
            previewScreen.bottom + tolerance
        };
        break;
    case DockPosition::Bottom:
    default:
        anchorEdgeStart = {
            anchorScreen.left - tolerance,
            anchorScreen.top - tolerance
        };
        anchorEdgeEnd = {
            anchorScreen.right + tolerance,
            anchorScreen.top - tolerance
        };
        baseStart = {
            previewScreen.left - tolerance,
            previewScreen.bottom + tolerance
        };
        baseEnd = {
            previewScreen.right + tolerance,
            previewScreen.bottom + tolerance
        };
        break;
    }

    // Keep the cursor-to-preview aim triangle, then cover the complete
    // icon-facing edge with two additional triangles. Windows can coalesce
    // WM_MOUSEMOVE messages, so a single sampled apex is not a reliable
    // representation of the point where the pointer actually left the icon.
    return IsPointInTriangle(
            screenPoint, apex, baseStart, baseEnd) ||
        IsPointInTriangle(
            screenPoint, anchorEdgeStart, baseStart, baseEnd) ||
        IsPointInTriangle(
            screenPoint, anchorEdgeStart, baseEnd, anchorEdgeEnd);
}

DockPreviewHoverTransition DockPreviewHoverController::UpdateTarget(
    const std::wstring& targetToken,
    bool previewVisible,
    bool previewMatchesTarget,
    POINT pointer)
{
    DockPreviewHoverTransition transition;
    const bool targetChanged = targetToken != currentTarget_;
    transition.keepPreviewVisible = !targetToken.empty() && targetToken != suppressedTarget_ &&
        previewVisible && previewMatchesTarget;
    transition.restartForTravel = !targetChanged && !transition.keepPreviewVisible && PointerLeftTimerBounds(pointer);
    if (!previewVisible) shownTarget_.clear();
    if (targetChanged || transition.restartForTravel)
    {
        transition.cancelTimer = TimerArmed();
        timerDueTick_ = 0;
    }
    if (targetChanged)
    {
        if (targetToken != suppressedTarget_) suppressedTarget_.clear();
        currentTarget_ = targetToken;
    }

    if (targetToken.empty() || targetToken == suppressedTarget_)
        return transition;
    transition.armTimer = !transition.keepPreviewVisible && !TimerArmed() &&
        (!previewVisible || targetChanged || transition.restartForTravel);
    return transition;
}

void DockPreviewHoverController::TrackTimer(ULONGLONG dueTick, RECT dwellBounds)
{
    timerDueTick_ = dueTick;
    timerDwellBounds_ = dwellBounds;
}

bool DockPreviewHoverController::PointerLeftTimerBounds(POINT pointer) const
{
    return TimerArmed() && !IsRectEmpty(&timerDwellBounds_) && !PtInRect(&timerDwellBounds_, pointer);
}

UINT DockPreviewHoverController::TimerDelayRemaining(ULONGLONG now) const
{
    return now < timerDueTick_ ? static_cast<UINT>(timerDueTick_ - now) : 0;
}

bool DockPreviewHoverController::ConsumeTimer(
    const std::wstring& observedTargetToken)
{
    const bool accepted = TimerArmed() &&
        currentTarget_ == observedTargetToken &&
        currentTarget_ != suppressedTarget_;
    timerDueTick_ = 0;
    return accepted;
}

bool DockPreviewHoverController::SuppressForActivation()
{
    const bool cancelTimer = TimerArmed();
    timerDueTick_ = 0;
    suppressedTarget_ = !shownTarget_.empty()
        ? shownTarget_ : currentTarget_;
    shownTarget_.clear();
    return cancelTimer;
}

void DockPreviewHoverController::MarkPreviewShown(
    const std::wstring& targetToken)
{
    shownTarget_ = targetToken;
}

void DockPreviewHoverController::Reset()
{
    currentTarget_.clear();
    shownTarget_.clear();
    suppressedTarget_.clear();
    timerDueTick_ = 0;
    timerDwellBounds_ = {};
}

bool IsPointInDockPreviewEntryRegion(POINT point, POINT origin, const RECT& preview, int tolerance)
{
    if (IsRectEmpty(&preview)) return false;
    tolerance = std::max(0, tolerance);
    RECT expanded = preview;
    InflateRect(&expanded, tolerance, tolerance);
    if (PtInRect(&expanded, point) ||
        (std::abs(point.x - origin.x) <= tolerance && std::abs(point.y - origin.y) <= tolerance)) return true;
    const std::array<POINT, 4> corners{{{expanded.left, expanded.top}, {expanded.right, expanded.top},
        {expanded.right, expanded.bottom}, {expanded.left, expanded.bottom}}};
    for (size_t index = 0; index < corners.size(); ++index)
    {
        const POINT a = corners[index], b = corners[(index + 1) % corners.size()];
        const auto area = static_cast<long long>(a.x - origin.x) * (b.y - origin.y) -
            static_cast<long long>(a.y - origin.y) * (b.x - origin.x);
        if (area != 0 && IsPointInTriangle(point, origin, a, b)) return true;
    }
    return false;
}

DockWindowPreview::~DockWindowPreview()
{
    StopSlide();
    toolbarClient_.reset();
    ClearToolbarTooltips();
    CancelPeek();
    UnregisterThumbnails();
    for (const HWND window : windows_)
        if (window) DestroyWindow(window);
    windows_.clear();
    hwnd_ = nullptr;
    if (instance_)
        UnregisterClassW(kDockWindowPreviewClassName, instance_);
}

bool DockWindowPreview::Initialize(
    HINSTANCE instance, snowdesktop::UiAnimationScheduler& scheduler,
    ActivateCallback activateCallback,
    CloseCallback closeCallback, std::function<void()> visibilityChanged,
    std::function<bool(POINT)> pointerOnDock)
{
    instance_ = instance;
    scheduler_ = &scheduler;
    activateCallback_ = std::move(activateCallback);
    closeCallback_ = std::move(closeCallback);
    visibilityChanged_ = std::move(visibilityChanged);
    pointerOnDock_ = std::move(pointerOnDock);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_DBLCLKS;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance_;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kDockWindowPreviewClassName;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // Resolve the Shell adapter during initialization, before the user opens
    // a preview. The worker does not sample windows until hover prepares them.
    toolbarClient_ = std::make_unique<snowdesktop::thumbnail_toolbar::Client>();
    return true;
}

bool DockWindowPreview::EnsureWindows(size_t count)
{
    if (!instance_ || !count)
        return false;
    if (count == windows_.size() && std::all_of(windows_.begin(), windows_.end(),
            [](HWND window) { return window && IsWindow(window); }))
    {
        hwnd_ = windows_.front();
        return true;
    }
    ReleaseThumbnails(measuredThumbnails_);
    while (windows_.size() > count)
    {
        const size_t index = windows_.size() - 1;
        if (index < thumbnails_.size()) ReleaseThumbnail(thumbnails_[index]);
        if (windows_.back()) DestroyWindow(windows_.back());
        windows_.pop_back();
    }
    thumbnails_.resize(std::min(thumbnails_.size(), count));
    windows_.resize(count, nullptr);
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        HWND& window = windows_[index];
        if (window && IsWindow(window)) continue;
        if (index < thumbnails_.size()) ReleaseThumbnail(thumbnails_[index]);
        window = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kDockWindowPreviewClassName, L"Dock Window Preview",
            WS_POPUP | WS_CLIPCHILDREN,
            0, 0, 1, 1, nullptr, nullptr, instance_, this);
        if (!window)
        {
            UnregisterThumbnails();
            return false;
        }
    }
    hwnd_ = windows_.empty() ? nullptr : windows_.front();
    return hwnd_ != nullptr;
}

void DockWindowPreview::Show(
    const std::vector<DockWindowPreviewItem>& items,
    RECT anchorScreen, DockPosition dockPosition, bool lightTheme,
    HWND dockLayerOwner, bool touchOpened, HWND hoveredTitleWindow)
{
    snowdesktop::performance::Scope trace("dock.preview", "show");
    const bool wasVisible = IsVisible();
    const bool newAnchor = dockPosition_ != dockPosition ||
        !EqualRect(&anchorScreen_, &anchorScreen);
    const bool takeFocus = touchOpened && (!wasVisible || !touchOpened_ || newAnchor);
    const bool keepTouchPage = touchOpened && touchOpened_ && wasVisible && !newAnchor;
    touchOpened_ = touchOpened;
    touchContact_.Reset();
    touchMoved_ = false;
    const bool startSlide = !wasVisible || newAnchor || slideClosing_;
    const bool slideWithinMonitor = wasVisible && startSlide && dockPosition_ == dockPosition &&
        MonitorFromRect(&anchorScreen_, MONITOR_DEFAULTTONEAREST) ==
        MonitorFromRect(&anchorScreen, MONITOR_DEFAULTTONEAREST);
    const RECT previousBounds = slideWithinMonitor ? GetBounds() : RECT{};
    SetSlideClosing(false);
    ClearToolbarTooltips();
    pressedToolbar_.reset();
    hoveredToolbar_ = {-1, -1};
    const bool sameGroup = wasVisible && std::any_of(items.begin(), items.end(),
        [this](const auto& item) { return IsShowingWindow(item.window); });
    if (!sameGroup) { pointerSession_ = PointerSession::AwaitingEntry; entryOriginKnown_ = false; }
    const HWND peekTarget = windowPeek_.Active() ? windowPeek_.Target() : peekCandidate_.window;
    if (!sameGroup || std::none_of(items.begin(), items.end(),
            [peekTarget](const auto& item) { return item.window == peekTarget; })) CancelPeek();
    peekSurfacesReady_ = false;
    std::unordered_set<HWND> seen;
    items_.clear();
    items_.reserve(items.size());
    for (const DockWindowPreviewItem& item : items)
    {
        if (!item.window || !IsWindow(item.window) ||
            !seen.insert(item.window).second)
            continue;
        items_.push_back(item);
    }
    if (items_.empty())
    {
        Hide();
        return;
    }

    // An item refresh supplies the live hit anchor, which can move while
    // the preview remains at its opening position.
    if (!sameGroup || newAnchor) placementAnchorScreen_ = anchorScreen;
    anchorScreen_ = anchorScreen;
    dockPosition_ = dockPosition;
    lightTheme_ = lightTheme;
    hoveredTitleWindow_ = hoveredTitleWindow;
    hoveredIndex_ = -1;
    hoveredCloseIndex_ = -1;
    hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
    const POINT anchorCenter{
        (placementAnchorScreen_.left + placementAnchorScreen_.right) / 2,
        (placementAnchorScreen_.top + placementAnchorScreen_.bottom) / 2
    };
    transitionOriginScreen_ = anchorCenter;
    hasTransitionOrigin_ = true;
    POINT pointer{};
    if (GetCursorPos(&pointer) &&
        RectContainsScreenPoint(anchorScreen_, pointer))
    {
        transitionOriginScreen_ = pointer;
    }
    if (startSlide || !sameGroup) KeepVisible();

    const DockWindowPreviewMonitorContext context =
        ResolveDockWindowPreviewMonitorContext(anchorCenter);
    dpi_ = context.dpi;
    if (touchOpened_)
    {
        touchItems_ = std::move(items_);
        touchPageSize_ = DockWindowPreviewTouchPageSize(context);
        touchPage_ = keepTouchPage && sameGroup ?
            std::min(touchPage_, (touchItems_.size() - 1) / touchPageSize_) : 0;
        const size_t start = touchPage_ * touchPageSize_;
        const size_t end = std::min(touchItems_.size(), start + touchPageSize_);
        items_.assign(touchItems_.begin() + start, touchItems_.begin() + end);
    }
    else
    {
        touchItems_.clear();
        touchPage_ = 0;
    }
    if (!EnsureWindows(items_.size()))
    {
        Hide();
        return;
    }
    StartToolbarTracking();
    Layout(context.workArea, dpi_);
    panelRect_ = ResolveDockWindowPreviewPanelPlacement(
        placementAnchorScreen_, dockPosition_, panelSize_,
        context.workArea, dpi_);
    if (startSlide)
    {
        StopSlide();
        if (snowdesktop::animation::RuntimeAnimationsEnabled())
            slideOffset_ = slideWithinMonitor
                ? PreviewSwitchOffset(previousBounds, panelRect_, dockPosition_)
                : PreviewSlideOutOffset(panelRect_, transitionOriginScreen_, dockPosition_, dpi_);
    }

    const BOOL darkMode = lightTheme_ ? FALSE : TRUE;
    const DWM_WINDOW_CORNER_PREFERENCE corner =
        DWMWCP_ROUNDSMALL;
    const bool useDockLayer =
        dockLayerOwner &&
        IsWindow(dockLayerOwner);
    const HWND requestedOwner =
        useDockLayer ? dockLayerOwner : nullptr;
    // Every card is excluded explicitly. A desktop Dock has no separate
    // top-level caller; do not bind Peek to a card that is hidden on click.
    peekOwner_ = requestedOwner;
    peekSurfacesReady_ = true;
    const BOOL excludedFromPeek = TRUE;
    if (requestedOwner && FAILED(DwmSetWindowAttribute(requestedOwner,
            DWMWA_EXCLUDED_FROM_PEEK, &excludedFromPeek, sizeof(excludedFromPeek))))
        peekSurfacesReady_ = false;
    // Each card has its own native popup. Prepare owners, geometry and DWM
    // surfaces before revealing any new card, without moving the Dock owner.
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        const HWND window = windows_[index];
        const RECT& card = cardRects_[index];
        if (FAILED(DwmSetWindowAttribute(window, DWMWA_EXCLUDED_FROM_PEEK,
                &excludedFromPeek, sizeof(excludedFromPeek))))
            peekSurfacesReady_ = false;
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE,
            &darkMode, sizeof(darkMode));
        DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE,
            &corner, sizeof(corner));
        const HWND currentOwner = reinterpret_cast<HWND>(
            GetWindowLongPtrW(window, GWLP_HWNDPARENT));
        if (currentOwner != requestedOwner)
        {
            ShowWindow(window, SW_HIDE);
            SetWindowLongPtrW(window, GWLP_HWNDPARENT,
                reinterpret_cast<LONG_PTR>(requestedOwner));
        }
        const bool visibleForUpdate = IsWindowVisible(window) != FALSE;
        const auto zOrder = ResolveDockWindowPreviewZOrderPolicy(useDockLayer, visibleForUpdate);
        const int width = card.right - card.left;
        const int height = card.bottom - card.top;
        SetWindowPos(window, zOrder.insertAfter,
            panelRect_.left + card.left + slideOffset_.x,
            panelRect_.top + card.top + slideOffset_.y,
            width, height, zOrder.flags);
        HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1,
            ScaleForDpi(14, dpi_), ScaleForDpi(14, dpi_));
        if (region && !SetWindowRgn(window, region, visibleForUpdate ? TRUE : FALSE))
            DeleteObject(region);
    }
    RegisterThumbnails();
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        const HWND window = windows_[index];
        InvalidateRect(window, nullptr, TRUE);
        if (!IsWindowVisible(window)) SetWindowPos(window, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                SWP_NOOWNERZORDER | SWP_NOACTIVATE |
                SWP_SHOWWINDOW);
        UpdateWindow(window);
        // The controls own a separate composition surface. A cached or
        // occluded card need not receive WM_PAINT when reopened, so restore
        // its current controls explicitly at the display boundary.
        RECT client{};
        if (GetClientRect(window, &client)) PaintToolbar(nullptr, index, client);
    }
    if (startSlide) StartSlide();
    if (!wasVisible && IsVisible() && visibilityChanged_) visibilityChanged_();
    UpdateToolbarTooltips();
    if (takeFocus && hwnd_ && IsWindowVisible(hwnd_))
        SetForegroundWindow(hwnd_);
    else if (!touchOpened_) RefreshPointerTracking(true);
}

void DockWindowPreview::UpdateItems(const std::vector<DockWindowPreviewItem>& items)
{
    if (slideClosing_ || !IsVisible()) return;
    std::vector<DockWindowPreviewItem> current;
    std::unordered_set<HWND> seen;
    for (const auto& item : items)
        if (item.window && IsWindow(item.window) && seen.insert(item.window).second) current.push_back(item);
    if (current.empty())
    {
        Dismiss();
        return;
    }
    const auto& previous = touchOpened_ ? touchItems_ : items_;
    if (current.size() == previous.size() && std::equal(current.begin(), current.end(), previous.begin(),
            [](const auto& left, const auto& right) {
                return left.window == right.window && left.title == right.title &&
                    left.canRecoverDisplay == right.canRecoverDisplay;
            }))
        return;
    const HWND owner = peekOwner_;
    Show(current, anchorScreen_, dockPosition_, lightTheme_, owner, touchOpened_, hoveredTitleWindow_);
}

void DockWindowPreview::SetDockTitleHover(HWND window)
{
    if (hoveredTitleWindow_ == window) return;
    const HWND previous = std::exchange(hoveredTitleWindow_, window);
    for (size_t index = 0; index < items_.size() && index < windows_.size(); ++index)
    {
        const HWND source = items_[index].window;
        if (windows_[index] && (source == previous || source == window))
            InvalidateRect(windows_[index], nullptr, FALSE);
    }
}

void DockWindowPreview::StepTouchPage(int direction)
{
    if (!TouchOpened() || touchItems_.size() <= touchPageSize_) return;
    const size_t last = (touchItems_.size() - 1) / touchPageSize_;
    const size_t next = direction > 0 ? std::min(touchPage_ + 1, last) :
        touchPage_ - (touchPage_ > 0);
    if (next == touchPage_) return;
    touchPage_ = next;
    // Show rebuilds the visible card windows and retains the current page.
    const auto all = touchItems_;
    Show(all, anchorScreen_, dockPosition_, lightTheme_, peekOwner_, true);
}

void DockWindowPreview::Layout(RECT monitorWorkArea, UINT dpi, bool reuseThumbnails)
{
    snowdesktop::performance::Scope trace("dock.preview", "layout");
    const int workWidth = std::max(1L,
        monitorWorkArea.right - monitorWorkArea.left);
    const int workHeight = std::max(1L,
        monitorWorkArea.bottom - monitorWorkArea.top);
    const int maximumWidth = std::max(1,
        static_cast<int>(std::floor(workWidth * 0.90)));
    const int maximumHeight = std::max(1,
        static_cast<int>(std::floor(workHeight * 0.78)));
    std::vector<SIZE> sourceSizes;
    sourceSizes.reserve(items_.size());
    // Keep the displayed generation alive throughout measurement and popup
    // preparation, retiring it at the same display boundary as before.
    ReleaseThumbnails(measuredThumbnails_);
    // Removing a card preserves every surviving source/destination pair.
    // Transfer those live relationships instead of registering them again.
    if (reuseThumbnails) measuredThumbnails_.swap(thumbnails_);
    measuredThumbnails_.resize(items_.size(), nullptr);
    for (size_t index = 0; index < items_.size(); ++index)
    {
        const auto& item = items_[index];
        SIZE size{};
        HTHUMBNAIL thumbnail = measuredThumbnails_[index];
        if (thumbnail && FAILED(DwmQueryThumbnailSourceSize(thumbnail, &size)))
        {
            ReleaseThumbnail(measuredThumbnails_[index]);
            thumbnail = nullptr;
        }
        // Registration alone does not render anything. Measure through the
        // final card's relationship and retain it until properties are ready.
        const HWND destination = windows_[index] ? windows_[index] : hwnd_;
        if (!thumbnail && SUCCEEDED(DwmRegisterThumbnail(destination, item.window, &thumbnail)))
        {
            DwmQueryThumbnailSourceSize(thumbnail, &size);
            if (windows_[index]) measuredThumbnails_[index] = thumbnail;
            // A popup can be destroyed before a DPI anchor update. Preserve
            // measurement through the surviving primary popup in that case.
            else DwmUnregisterThumbnail(thumbnail);
        }
        if (size.cx <= 0 || size.cy <= 0)
        {
            RECT frame{};
            if (GetWindowRect(item.window, &frame))
                size = {frame.right - frame.left, frame.bottom - frame.top};
        }
        sourceSizes.push_back(size);
    }
    std::vector<size_t> toolbarButtons;
    for (const auto& toolbar : toolbars_) toolbarButtons.push_back(snowdesktop::thumbnail_toolbar::VisibleCount(toolbar));
    const DockWindowPreviewLayout grid = CalculateDockWindowPreviewLayout(
        sourceSizes, maximumWidth, maximumHeight, dpi, toolbarButtons);
    panelSize_ = { grid.panelWidth, grid.panelHeight };

    const int titleHeight = ScaleForDpi(34, dpi);
    const int contentPadding = std::max(1, ScaleForDpi(5, dpi));
    cardRects_ = CalculateDockWindowPreviewLayoutCardRects(grid, dpi);
    thumbnailRects_.clear();
    thumbnailRects_.reserve(items_.size());
    for (size_t index = 0; index < cardRects_.size(); ++index)
    {
        const RECT& card = cardRects_[index];
        thumbnailRects_.push_back({
            card.left + contentPadding,
            card.top + titleHeight,
            card.right - contentPadding,
            std::max(card.top + titleHeight + 1, card.bottom - contentPadding)
        });
    }
}

void DockWindowPreview::RegisterThumbnails()
{
    snowdesktop::performance::Scope trace("dock.preview", "thumbnails.register");
    ReleaseThumbnails(thumbnails_);
    thumbnails_.swap(measuredThumbnails_);
    for (size_t index = 0; index < items_.size(); ++index)
    {
        HTHUMBNAIL thumbnail = thumbnails_[index];
        // Retry a failed measurement registration at the original display
        // boundary, but reuse successful registrations from Layout.
        if (!thumbnail && (FAILED(DwmRegisterThumbnail(
                windows_[index], items_[index].window, &thumbnail)) ||
            !thumbnail))
            continue;

        // The source may have resized since measurement; preserve the fresh
        // display-time size observation rather than caching its earlier size.
        SIZE sourceSize{};
        DwmQueryThumbnailSourceSize(thumbnail, &sourceSize);
        RECT destination = FitThumbnailRect(
            thumbnailRects_[index], sourceSize);
        OffsetRect(&destination, -cardRects_[index].left, -cardRects_[index].top);
        if (FAILED(snowdesktop::dock_thumbnail::UpdateWholeWindowThumbnail(
                thumbnail, destination, sourceSize)))
        {
            DwmUnregisterThumbnail(thumbnail);
            thumbnails_[index] = nullptr;
            continue;
        }
        thumbnails_[index] = thumbnail;
    }
}

void DockWindowPreview::UnregisterThumbnails()
{
    ReleaseThumbnails(thumbnails_);
    ReleaseThumbnails(measuredThumbnails_);
}

void DockWindowPreview::UpdateAnchor(
    RECT anchorScreen, DockPosition dockPosition, bool keepPlacement)
{
    snowdesktop::performance::Scope trace("dock.preview", "anchor");
    if (!hwnd_ || !IsWindowVisible(hwnd_) ||
        IsRectEmpty(&anchorScreen) ||
        panelSize_.cx <= 0 || panelSize_.cy <= 0)
        return;

    const bool placementFixed = keepPlacement && dockPosition_ == dockPosition;
    anchorScreen_ = anchorScreen;
    dockPosition_ = dockPosition;
    POINT pointer{};
    if (GetCursorPos(&pointer) &&
        RectContainsScreenPoint(anchorScreen_, pointer))
    {
        transitionOriginScreen_ = pointer;
        hasTransitionOrigin_ = true;
        if (placementFixed && pointerSession_ == PointerSession::AwaitingEntry)
        {
            entryOriginScreen_ = pointer;
            entryOriginKnown_ = true;
        }
    }
    // Magnification still moves the Dock hit region and the path into the
    // preview. Its cards stay where they opened during this pointer move.
    if (placementFixed) return;
    placementAnchorScreen_ = anchorScreen;

    const POINT anchorCenter{
        (placementAnchorScreen_.left + placementAnchorScreen_.right) / 2,
        (placementAnchorScreen_.top + placementAnchorScreen_.bottom) / 2
    };
    const DockWindowPreviewMonitorContext context =
        ResolveDockWindowPreviewMonitorContext(anchorCenter);
    const bool layoutChanged = context.dpi != dpi_;
    if (layoutChanged)
    {
        // 跨监视器 DPI 变化：卡片与缩略图目标必须按新 DPI 重新布局。
        dpi_ = context.dpi;
        Layout(context.workArea, dpi_);
        RegisterThumbnails();
    }
    PositionCards(context.workArea, layoutChanged);
}

void DockWindowPreview::PositionCards(RECT monitorWorkArea, bool layoutChanged)
{
    panelRect_ = ResolveDockWindowPreviewPanelPlacement(
        placementAnchorScreen_, dockPosition_, panelSize_,
        monitorWorkArea, dpi_);
    const LONG left = panelRect_.left + slideOffset_.x;
    const LONG top = panelRect_.top + slideOffset_.y;
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        const RECT& card = cardRects_[index];
        const RECT desired{left + card.left, top + card.top,
            left + card.right, top + card.bottom};
        RECT previous{};
        const bool known = GetWindowRect(windows_[index], &previous) != FALSE;
        if (known && EqualRect(&previous, &desired)) continue;
        const bool sizeChanged = !known ||
            previous.right - previous.left != card.right - card.left ||
            previous.bottom - previous.top != card.bottom - card.top;
        layoutChanged = layoutChanged || sizeChanged;
        // Translate the existing card surfaces to the new placement.
        // A resize needs a new region and tooltip layout.
        SetWindowPos(windows_[index], nullptr,
            desired.left, desired.top,
            card.right - card.left, card.bottom - card.top,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                SWP_NOSENDCHANGING | SWP_NOREDRAW | (sizeChanged ? 0 : SWP_NOSIZE));
        if (sizeChanged)
        {
            HRGN region = CreateRoundRectRgn(0, 0,
                card.right - card.left + 1, card.bottom - card.top + 1,
                ScaleForDpi(14, dpi_), ScaleForDpi(14, dpi_));
            if (region && !SetWindowRgn(windows_[index], region, FALSE)) DeleteObject(region);
        }
    }
    if (layoutChanged) UpdateToolbarTooltips();
    RefreshPointerTracking(layoutChanged);
}

void DockWindowPreview::StartSlide(POINT destination)
{
    if (slideToken_) scheduler_->Cancel(std::exchange(slideToken_, 0));
    slideArrived_ = false;
    if (slideOffset_.x == destination.x && slideOffset_.y == destination.y)
    {
        if (slideClosing_) Hide();
        return;
    }
    const double started = snowdesktop::UiAnimationScheduler::MonotonicMilliseconds();
    const double duration = 150.0 * snowdesktop::animation::RuntimeDurationScale();
    const POINT origin = slideOffset_;
    slideToken_ = scheduler_->StartAnimation(snowdesktop::UiAnimationSurface::Popup,
        [this, started, duration, origin, destination](double now) {
            const double progress = snowdesktop::animation::RuntimeAnimationsEnabled()
                ? std::clamp((now - started) / duration, 0.0, 1.0) : 1.0;
            const double remaining = 1.0 - progress;
            // Run the opening curve backward when moving back toward the Dock.
            const double eased = slideClosing_
                ? 1.0 - progress * progress * progress
                : remaining * remaining * remaining;
            const POINT offset{
                destination.x + std::lround((origin.x - destination.x) * eased),
                destination.y + std::lround((origin.y - destination.y) * eased)
            };
            if (offset.x != slideOffset_.x || offset.y != slideOffset_.y)
            {
                slideOffset_ = offset;
                MoveSlideCards();
            }
            if (progress < 1.0) return true;
            // The scheduler copies callbacks before dispatch. The endpoint
            // belongs to the preview and must persist across those copies.
            if (slideClosing_ && !std::exchange(slideArrived_, true)) return true;
            slideToken_ = 0;
            if (slideClosing_)
            {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                    L"Dock preview: closing slide finished", DiagnosticLogLevel::Debug);
                Hide();
            }
            else RefreshPointerTracking();
            return false;
        });
    if (!slideToken_)
    {
        if (slideClosing_)
        {
            Hide();
            return;
        }
        slideOffset_ = {};
        MoveSlideCards();
    }
}

void DockWindowPreview::StopSlide()
{
    if (slideToken_) scheduler_->Cancel(std::exchange(slideToken_, 0));
    slideOffset_ = {};
    slideArrived_ = false;
}

void DockWindowPreview::SetSlideClosing(bool closing)
{
    if (slideClosing_ == closing) return;
    slideClosing_ = closing;
    // The departing cards must not take hover or clicks from the Dock.
    for (const HWND window : windows_)
        if (window) EnableWindow(window, !closing);
}

void DockWindowPreview::MoveSlideCards()
{
    // Moving the native windows keeps DWM thumbnails and the owned toolbar
    // overlays aligned with their interactive geometry.
    constexpr UINT flags = SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER |
        SWP_NOOWNERZORDER | SWP_NOSENDCHANGING;
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        const RECT& card = cardRects_[index];
        SetWindowPos(windows_[index], nullptr, panelRect_.left + card.left + slideOffset_.x,
            panelRect_.top + card.top + slideOffset_.y, 0, 0, flags);
    }
}

void DockWindowPreview::RemoveWindow(HWND window)
{
    if (TouchOpened())
    {
        auto remaining = touchItems_;
        const auto removed = std::erase_if(remaining, [window](const auto& item) { return item.window == window; });
        if (!removed) return;
        if (remaining.empty()) Dismiss();
        else Show(remaining, anchorScreen_, dockPosition_, lightTheme_, peekOwner_, true);
        return;
    }
    const auto found = std::find_if(items_.begin(), items_.end(),
        [window](const auto& item) { return item.window == window; });
    if (found == items_.end()) return;
    if (items_.size() == 1)
    {
        Dismiss();
        return;
    }

    CancelPeek(true);
    KeepVisible();
    const size_t index = static_cast<size_t>(found - items_.begin());
    if (trackingWindow_)
    {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_CANCEL | TME_LEAVE, trackingWindow_, 0};
        TrackMouseEvent(&tracking);
    }
    trackingMouse_ = false;
    trackingWindow_ = nullptr;
    retainedLeaveWindow_ = nullptr;
    retainedLeaveRearmed_ = false;
    hoveredIndex_ = hoveredCloseIndex_ = hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
    ClearToolbarTooltips();
    pressedToolbar_.reset();
    hoveredToolbar_ = {-1, -1};
    const HWND popup = windows_[index];
    if (hoveredTitleWindow_ == window) hoveredTitleWindow_ = nullptr;
    // Detach before destruction so WM_NCDESTROY cannot clear the new timer owner.
    windows_.erase(windows_.begin() + index);
    hwnd_ = windows_.front();
    items_.erase(found);
    cardRects_.erase(cardRects_.begin() + index);
    thumbnailRects_.erase(thumbnailRects_.begin() + index);
    if (index < thumbnails_.size())
    {
        ReleaseThumbnail(thumbnails_[index]);
        thumbnails_.erase(thumbnails_.begin() + index);
    }
    ReleaseThumbnails(measuredThumbnails_);
    if (popup) DestroyWindow(popup);
    const POINT anchorCenter{(placementAnchorScreen_.left + placementAnchorScreen_.right) / 2,
        (placementAnchorScreen_.top + placementAnchorScreen_.bottom) / 2};
    const auto context = ResolveDockWindowPreviewMonitorContext(anchorCenter);
    dpi_ = context.dpi;
    StartToolbarTracking();
    Layout(context.workArea, dpi_, true);
    RegisterThumbnails();
    // Reuse the surviving native cards and their Dock owner. Moving in the
    // current Z band must not renegotiate or lower the owner's promotion.
    PositionCards(context.workArea, true);
}

void DockWindowPreview::Hide()
{
    StopSlide();
    touchContact_.Reset();
    touchItems_.clear();
    touchPage_ = 0;
    dockHideDue_ = 0;
    if (toolbarClient_) toolbarClient_->SetTargets({});
    ClearToolbarTooltips();
    pressedToolbar_.reset();
    hoveredToolbar_ = {-1, -1};
    pointerReconcilePending_ = false;
    pointerSession_ = PointerSession::AwaitingEntry;
    entryOriginKnown_ = false;
    hoveredTitleWindow_ = nullptr;
    if (IsCleared())
    {
        SetSlideClosing(false);
        return;
    }
    const bool wasVisible = IsVisible();
    if (!peekCommitting_) CancelPeek();
    peekOwner_ = nullptr;
    peekSurfacesReady_ = false;
    if (hwnd_)
        KillTimer(hwnd_, kHideTimerId);
    for (const HWND window : windows_)
        if (window) ShowWindow(window, SW_HIDE);
    SetSlideClosing(false);
    hideTimerArmed_ = false;
    UnregisterThumbnails();
    items_.clear();
    cardRects_.clear();
    thumbnailRects_.clear();
    panelSize_ = {};
    panelRect_ = {};
    placementAnchorScreen_ = {};
    hoveredIndex_ = -1;
    hoveredCloseIndex_ = -1;
    hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
    trackingMouse_ = false;
    trackingWindow_ = nullptr;
    retainedLeaveWindow_ = nullptr;
    retainedLeaveRearmed_ = false;
    hasTransitionOrigin_ = false;
    if (wasVisible && visibilityChanged_) visibilityChanged_();
}

void DockWindowPreview::Dismiss()
{
    if (slideClosing_) return;
    if (!IsVisible() || !snowdesktop::animation::RuntimeAnimationsEnabled())
    {
        Hide();
        return;
    }
    KeepVisible(); // Cancel any pending hover dismissal before starting the slide.
    SetDockTitleHover(nullptr);
    SetSlideClosing(true);
    if (!peekCommitting_) CancelPeek();
    if (trackingWindow_)
    {
        TRACKMOUSEEVENT cancel{sizeof(cancel), TME_CANCEL | TME_LEAVE, trackingWindow_, 0};
        TrackMouseEvent(&cancel);
    }
    trackingMouse_ = false;
    trackingWindow_ = retainedLeaveWindow_ = nullptr;
    retainedLeaveRearmed_ = false;
    ClearToolbarTooltips();
    pressedToolbar_.reset();
    const POINT towardDock = PreviewOffsetTowardDock(dockPosition_, dpi_);
    // Closing cards no longer take input, so they can complete the full
    // distance toward the Dock without the opening pointer clearance.
    StartSlide({towardDock.x ? towardDock.x : slideOffset_.x,
        towardDock.y ? towardDock.y : slideOffset_.y});
}

void DockWindowPreview::ScheduleHide()
{
    HideIfPointerOutside(false);
}

void DockWindowPreview::ScheduleDockHide()
{
    if (slideClosing_ || !IsVisible()) return;
    if (!dockHideDue_) dockHideDue_ = GetTickCount64() + kDockHideDelayMs;
    ScheduleHide();
}

void DockWindowPreview::KeepVisible()
{
    if (hwnd_)
        KillTimer(hwnd_, kHideTimerId);
    hideTimerArmed_ = false;
    dockHideDue_ = 0;
    POINT pointer{};
    if (GetCursorPos(&pointer) &&
        RectContainsScreenPoint(anchorScreen_, pointer))
    {
        transitionOriginScreen_ = pointer;
        hasTransitionOrigin_ = true;
    }
    if (slideClosing_)
    {
        SetSlideClosing(false);
        StartSlide();
        UpdateToolbarTooltips();
        PostMessageW(hwnd_, kToolbarUpdateMessage, 0, 0);
    }
}

bool DockWindowPreview::IsVisible() const
{
    return std::any_of(windows_.begin(), windows_.end(),
        [](HWND window) { return window && IsWindowVisible(window); });
}

RECT DockWindowPreview::GetBounds() const
{
    RECT bounds{};
    for (const HWND window : windows_)
    {
        RECT rect{};
        if (window && IsWindowVisible(window) && GetWindowRect(window, &rect))
            UnionRect(&bounds, &bounds, &rect);
    }
    return bounds;
}

bool DockWindowPreview::IsCleared() const
{
    return !IsVisible() &&
        items_.empty() &&
        cardRects_.empty() &&
        thumbnailRects_.empty() &&
        thumbnails_.empty() &&
        measuredThumbnails_.empty() &&
        !windowPeek_.Active() && !peekCandidate_.window &&
        !peekTimerWindow_ && !peekSuppressedWindow_ && !peekOwner_ &&
        !peekPendingForeground_ &&
        !peekDue_ && !peekLeaveDue_ && !peekSurfacesReady_ &&
        !peekCommitting_ && !peekCommitDeadline_ &&
        panelSize_.cx == 0 &&
        panelSize_.cy == 0 &&
        hoveredIndex_ == -1 &&
        hoveredCloseIndex_ == -1 &&
        hoveredPinIndex_ == -1 && hoveredRecoveryIndex_ == -1 &&
        !trackingMouse_ &&
        !hasTransitionOrigin_ &&
        !hideTimerArmed_;
}

bool DockWindowPreview::IsShowingWindow(HWND window) const
{
    const auto& items = TouchOpened() ? touchItems_ : items_;
    return std::any_of(items.begin(), items.end(),
        [window](const DockWindowPreviewItem& item) {
            return item.window == window;
        });
}

bool DockWindowPreview::ContainsInteractionPoint(
    POINT screenPoint) const
{
    if (slideClosing_ || !IsVisible())
        return false;
    const RECT preview = GetBounds();
    return RectContainsScreenPoint(anchorScreen_, screenPoint) ||
        RectContainsScreenPoint(preview, screenPoint) ||
        IsPointerInTransitionRegion(screenPoint);
}

void DockWindowPreview::Paint(HWND window)
{
    snowdesktop::performance::Scope trace("dock.preview", "paint");
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    if (!dc)
        return;

    RECT client{};
    GetClientRect(window, &client);
    const COLORREF background = lightTheme_
        ? RGB(244, 246, 249) : RGB(30, 32, 37);
    const COLORREF card = lightTheme_
        ? RGB(255, 255, 255) : RGB(45, 48, 55);
    const COLORREF hovered = lightTheme_
        ? RGB(224, 235, 250) : RGB(58, 76, 99);
    const COLORREF border = lightTheme_
        ? RGB(190, 197, 208) : RGB(84, 89, 99);
    const COLORREF text = lightTheme_
        ? RGB(28, 31, 36) : RGB(246, 247, 249);
    const COLORREF closeIdle = lightTheme_
        ? RGB(92, 98, 108) : RGB(202, 207, 216);
    const COLORREF closeHovered = RGB(221, 62, 72);

    HBRUSH backgroundBrush = CreateSolidBrush(background);
    FillRect(dc, &client, backgroundBrush);
    DeleteObject(backgroundBrush);

    const int corner = std::max(4, ScaleForDpi(8, dpi_));
    const int titleInset = ScaleForDpi(10, dpi_);
    const int titleHeight = ScaleForDpi(34, dpi_);
    const RECT closeRect = CalculateDockWindowPreviewCloseButtonRect(client, dpi_);
    const int actionFontSize = std::min(ScaleForDpi(16, dpi_),
        std::max(1, static_cast<int>(closeRect.right - closeRect.left) - ScaleForDpi(4, dpi_)));
    HFONT font = CreateFontW(
        -ScaleForDpi(14, dpi_), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, snowdesktop::app_fonts::GdiFamily().c_str());
    HFONT actionFont = CreateFontW(
        -actionFontSize, 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"FluentSystemIcons-Regular");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);

    const auto found = std::find(windows_.begin(), windows_.end(), window);
    const size_t index = static_cast<size_t>(found - windows_.begin());
    if (index < cardRects_.size() && index < items_.size())
    {
        const RECT& bounds = client;
        const bool titleHovered = items_[index].window == hoveredTitleWindow_;
        HBRUSH fill = CreateSolidBrush(titleHovered || static_cast<int>(index) == hoveredIndex_ ? hovered : card);
        const COLORREF highlight = lightTheme_ ? RGB(0, 93, 186) : RGB(114, 181, 255);
        const int highlightWidth = std::max(2, ScaleForDpi(2, dpi_));
        HPEN outline = CreatePen(PS_SOLID, titleHovered ? highlightWidth : 1, titleHovered ? highlight : border);
        HGDIOBJ oldBrush = SelectObject(dc, fill);
        HGDIOBJ oldPen = SelectObject(dc, outline);
        RECT frame = bounds;
        if (titleHovered) InflateRect(&frame, -highlightWidth / 2, -highlightWidth / 2);
        RoundRect(dc, frame.left, frame.top, frame.right, frame.bottom,
            corner, corner);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(outline);
        DeleteObject(fill);

        RECT titleRect{
            bounds.left + titleInset,
            bounds.top,
            bounds.right - titleInset,
            std::min(bounds.bottom, bounds.top + titleHeight)
        };
        RECT pinRect = CalculateDockWindowPreviewPinButtonRect(bounds, dpi_);
        const RECT recoveryRect = items_[index].canRecoverDisplay
            ? CalculateDockWindowPreviewRecoveryButtonRect(bounds, dpi_) : RECT{};
        const LONG firstAction = !IsRectEmpty(&recoveryRect) ? recoveryRect.left :
            (IsRectEmpty(&pinRect) ? closeRect.left : pinRect.left);
        titleRect.right = std::max(titleRect.left, firstAction - std::max(2, ScaleForDpi(4, dpi_)));
        SetTextColor(dc, text);
        DrawTextW(dc, items_[index].title.c_str(), -1, &titleRect,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS |
            DT_NOPREFIX);

        if (!IsRectEmpty(&recoveryRect))
        {
            if (static_cast<int>(index) == hoveredRecoveryIndex_)
            {
                HBRUSH recoveryFill = CreateSolidBrush(hovered);
                FillRect(dc, &recoveryRect, recoveryFill);
                DeleteObject(recoveryFill);
            }
            SetTextColor(dc, highlight);
            DrawCenteredActionGlyph(dc, actionFont, kRestoreDisplayGlyph, recoveryRect);
        }

        const bool pinned = DockWindowPin::IsPinned(items_[index].window);
        const bool pinHovered = static_cast<int>(index) == hoveredPinIndex_;
        if (!IsRectEmpty(&pinRect))
        {
            if (pinned || pinHovered)
            {
                const COLORREF pinColor = pinned
                    ? (pinHovered ? RGB(0, 95, 180) : RGB(0, 120, 215))
                    : (lightTheme_ ? RGB(190, 215, 245) : RGB(70, 105, 145));
                HBRUSH pinFill = CreateSolidBrush(pinColor);
                HGDIOBJ previousBrush = SelectObject(dc, pinFill);
                HGDIOBJ previousPen = SelectObject(dc, GetStockObject(NULL_PEN));
                RoundRect(dc, pinRect.left, pinRect.top, pinRect.right, pinRect.bottom,
                    ScaleForDpi(5, dpi_), ScaleForDpi(5, dpi_));
                SelectObject(dc, previousPen);
                SelectObject(dc, previousBrush);
                DeleteObject(pinFill);
            }
            SetTextColor(dc, pinned ? RGB(255, 255, 255) : closeIdle);
            DrawCenteredActionGlyph(dc, actionFont, snowdesktop::menu_fluent_glyphs::kPin, pinRect);
        }

        const bool closeHoveredForItem =
            static_cast<int>(index) ==
                hoveredCloseIndex_;
        if (closeHoveredForItem)
        {
            HBRUSH closeFill =
                CreateSolidBrush(closeHovered);
            HGDIOBJ oldCloseBrush =
                SelectObject(dc, closeFill);
            HGDIOBJ oldClosePen =
                SelectObject(dc, GetStockObject(NULL_PEN));
            RoundRect(
                dc, closeRect.left, closeRect.top,
                closeRect.right, closeRect.bottom,
                std::max(2, ScaleForDpi(5, dpi_)),
                std::max(2, ScaleForDpi(5, dpi_)));
            SelectObject(dc, oldClosePen);
            SelectObject(dc, oldCloseBrush);
            DeleteObject(closeFill);
        }

        const COLORREF closeColor =
            closeHoveredForItem
            ? RGB(255, 255, 255)
            : closeIdle;
        SetTextColor(dc, closeColor);
        DrawCenteredActionGlyph(dc, actionFont, kCloseGlyph, closeRect);
    }

    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteObject(actionFont);
    EndPaint(window, &paint);
}

void DockWindowPreview::InvalidatePopups()
{
    for (size_t index = 0; index < windows_.size(); ++index)
    {
        const HWND window = windows_[index];
        if (!window) continue;
        InvalidateRect(window, nullptr, FALSE);
        RECT client{};
        if (IsWindowVisible(window) && GetClientRect(window, &client)) PaintToolbar(nullptr, index, client);
    }
}

POINT DockWindowPreview::ToLayoutPoint(HWND window, POINT point) const
{
    const auto found = std::find(windows_.begin(), windows_.end(), window);
    if (found == windows_.end()) return {-1, -1};
    const size_t index = static_cast<size_t>(found - windows_.begin());
    if (index >= cardRects_.size()) return {-1, -1};
    point.x += cardRects_[index].left;
    point.y += cardRects_[index].top;
    return point;
}

int DockWindowPreview::CardIndexAtPoint(POINT point) const
{
    for (size_t index = 0; index < cardRects_.size(); ++index)
        if (PtInRect(&cardRects_[index], point))
            return static_cast<int>(index);
    return -1;
}

int DockWindowPreview::CloseButtonIndexAtPoint(
    POINT point) const
{
    for (size_t index = 0;
         index < cardRects_.size(); ++index)
    {
        if (IsPointInDockWindowPreviewCloseButton(
                point, cardRects_[index], dpi_))
            return static_cast<int>(index);
    }
    return -1;
}

int DockWindowPreview::PinButtonIndexAtPoint(POINT point) const
{
    for (size_t index = 0; index < cardRects_.size(); ++index)
    {
        const RECT pin = CalculateDockWindowPreviewPinButtonRect(cardRects_[index], dpi_);
        if (PtInRect(&pin, point)) return static_cast<int>(index);
    }
    return -1;
}

int DockWindowPreview::RecoveryButtonIndexAtPoint(POINT point) const
{
    for (size_t index = 0; index < cardRects_.size() && index < items_.size(); ++index)
    {
        if (!items_[index].canRecoverDisplay) continue;
        const RECT button = CalculateDockWindowPreviewRecoveryButtonRect(cardRects_[index], dpi_);
        if (PtInRect(&button, point)) return static_cast<int>(index);
    }
    return -1;
}

void DockWindowPreview::CancelPeek(bool suppressUntilLeave)
{
    peekCommitting_ = false;
    peekCommitDeadline_ = 0;
    peekSuppressedWindow_ = suppressUntilLeave
        ? (peekCandidate_.window ? peekCandidate_.window : windowPeek_.Target())
        : nullptr;
    peekCandidate_ = {};
    peekPendingForeground_ = nullptr;
    peekDue_ = peekLeaveDue_ = 0;
    bool stopped = false;
    {
        snowdesktop::performance::Scope trace("dock.preview", "peek.stop");
        stopped = windowPeek_.Stop();
    }
    {
        snowdesktop::performance::Scope trace("dock.preview", "peek.pins");
        windowPins_.SetPeekTarget(stopped ? nullptr : windowPeek_.Target());
    }
    if (peekTimerWindow_) KillTimer(peekTimerWindow_, kPeekTimerId);
    peekTimerWindow_ = nullptr;
    // Even an invisible panel retains its cleanup timer after a rejected stop.
    if (!stopped)
    {
        const auto live = std::find_if(windows_.begin(), windows_.end(),
            [](HWND window) { return window && IsWindow(window); });
        if (live != windows_.end() &&
            SetTimer(*live, kPeekTimerId, kPeekTimerIntervalMs, nullptr))
            peekTimerWindow_ = *live;
    }
}

void DockWindowPreview::UpdatePeekTarget(HWND target)
{
    if (!target)
    {
        peekCandidate_ = {};
        peekDue_ = 0;
        peekSuppressedWindow_ = nullptr;
        if (windowPeek_.Active())
        {
            if (!peekLeaveDue_) peekLeaveDue_ = GetTickCount64() + 100;
        }
        else CancelPeek();
        return;
    }
    if (!windowPeek_.Available() || !peekSurfacesReady_ || peekSuppressedWindow_ == target)
        return;
    peekSuppressedWindow_ = nullptr;
    if (peekCandidate_.window == target && peekCandidate_.IsCurrent()) return;
    peekCandidate_ = snowdesktop::dock_peek::WindowIdentity::Capture(target);
    peekPendingForeground_ = GetForegroundWindow();
    peekLeaveDue_ = 0;
    UINT delay = 400;
    if (!SystemParametersInfoW(SPI_GETMOUSEHOVERTIME, 0, &delay, 0)) delay = 400;
    // Only the first preview waits. Switching within an existing Peek is immediate.
    peekDue_ = GetTickCount64() + (windowPeek_.Active() ? 0 : std::clamp<UINT>(delay, 100, 1000));
    if (!peekTimerWindow_)
    {
        if (!hwnd_ || !SetTimer(hwnd_, kPeekTimerId, kPeekTimerIntervalMs, nullptr))
        {
            CancelPeek();
            return;
        }
        peekTimerWindow_ = hwnd_;
    }
    if (windowPeek_.Active()) OnPeekTimer();
}

void DockWindowPreview::OnPeekTimer()
{
    if (std::exchange(peekUpdating_, true)) return;
    struct UpdateScope { bool& active; ~UpdateScope() { active = false; } } updateScope{peekUpdating_};
    if (peekCommitting_)
    {
        const HWND target = windowPeek_.Target();
        if (!windowPeek_.TargetIsCurrent() || GetTickCount64() >= peekCommitDeadline_ ||
            (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
        {
            CancelPeek();
        }
        else if (!IsIconic(target))
        {
            const HWND foreground = GetForegroundWindow();
            if (foreground == target || (foreground &&
                GetAncestor(foreground, GA_ROOTOWNER) == GetAncestor(target, GA_ROOTOWNER)))
            {
                // Keep the full-sized Peek until the real restored window has
                // taken over. No icon-to-window animation is submitted here.
                DwmFlush();
                CancelPeek();
            }
        }
        return;
    }
    if (slideClosing_ || !IsVisible())
    {
        CancelPeek();
        return;
    }
    POINT pointer = touchContact_.last;
    if (touchContact_.Active() || GetCursorPos(&pointer))
        if (const HWND card = PointerWindowAt(pointer); card && ScreenToClient(card, &pointer) &&
            ToolbarRegionAtPoint(ToLayoutPoint(card, pointer)) >= 0)
        {
            // A queued Peek timer or a newly arrived toolbar must not expose
            // the source window while the pointer is anywhere in the bar.
            CancelPeek();
            return;
        }
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) ||
        (windowPeek_.Active() && (!windowPeek_.TargetIsCurrent() ||
            !windowPeek_.ForegroundUnchanged())) ||
        (!windowPeek_.Active() && peekCandidate_.window &&
            GetForegroundWindow() != peekPendingForeground_))
    {
        CancelPeek(true);
        return;
    }
    if (!peekCandidate_.window)
    {
        if (!windowPeek_.Active() || !peekLeaveDue_ || GetTickCount64() >= peekLeaveDue_)
            CancelPeek();
        return;
    }
    DWORD cloaked = 0;
    if (!peekCandidate_.IsCurrent() ||
        (SUCCEEDED(DwmGetWindowAttribute(peekCandidate_.window,
            DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked))
    {
        CancelPeek(true);
        return;
    }
    if (GetTickCount64() < peekDue_) return;
    HWND insertBefore = peekOwner_;
    if (peekOwner_ && peekAnchorResolver_)
    {
        snowdesktop::performance::Scope trace("dock.preview", "peek.anchor");
        insertBefore = peekAnchorResolver_(peekOwner_);
        if (!insertBefore) { CancelPeek(true); return; }
    }
    {
        snowdesktop::performance::Scope trace("dock.preview", "peek.pins");
        windowPins_.SetPeekTarget(peekCandidate_.window);
    }
    bool began = false;
    {
        snowdesktop::performance::Scope trace("dock.preview", "peek.begin");
        began = windowPeek_.Begin(peekCandidate_.window, insertBefore);
    }
    if (!began) CancelPeek(true);
}

void DockWindowPreview::OnMouseMove(HWND window, POINT point)
{
    snowdesktop::performance::Scope trace("dock.input", "preview.move");
    if (CardIndexAtPoint(point) >= 0) pointerSession_ = PointerSession::Entered;
    SetDockTitleHover(nullptr);
    KeepVisible();
    POINT screen = point;
    const auto index = std::find(windows_.begin(), windows_.end(), window);
    if (index != windows_.end())
    {
        const auto& card = cardRects_[static_cast<size_t>(index - windows_.begin())];
        screen.x -= card.left;
        screen.y -= card.top;
        ClientToScreen(window, &screen);
    }
    if (retainedLeaveWindow_ != window || retainedLeavePoint_.x != screen.x || retainedLeavePoint_.y != screen.y)
    {
        retainedLeaveWindow_ = window;
        retainedLeavePoint_ = screen;
        retainedLeaveRearmed_ = false;
    }
    if ((!trackingMouse_ || trackingWindow_ != window) && !retainedLeaveRearmed_)
        ArmPointerTracking(window, screen);
    if (!trackingMouse_) ArmHideTimer();
    const int hovered = CardIndexAtPoint(point);
    const int hoveredClose =
        CloseButtonIndexAtPoint(point);
    const int hoveredPin = PinButtonIndexAtPoint(point);
    const int hoveredRecovery = RecoveryButtonIndexAtPoint(point);
    const auto hoveredToolbar = ToolbarButtonAtPoint(point);
    if (hoveredClose >= 0 || hoveredPin >= 0 || hoveredRecovery >= 0 || ToolbarRegionAtPoint(point) >= 0) CancelPeek();
    else UpdatePeekTarget(hovered >= 0 ? items_[hovered].window : nullptr);
    if (hovered != hoveredIndex_ ||
        hoveredClose != hoveredCloseIndex_ || hoveredPin != hoveredPinIndex_ ||
        hoveredRecovery != hoveredRecoveryIndex_ || hoveredToolbar != hoveredToolbar_)
    {
        hoveredIndex_ = hovered;
        hoveredCloseIndex_ = hoveredClose;
        hoveredPinIndex_ = hoveredPin;
        hoveredRecoveryIndex_ = hoveredRecovery;
        hoveredToolbar_ = hoveredToolbar;
        InvalidatePopups();
    }
}

HWND DockWindowPreview::PointerWindowAt(POINT screenPoint) const
{
    const HWND hit = WindowFromPoint(screenPoint);
    for (const HWND window : windows_)
    {
        if (!window || !IsWindowVisible(window)) continue;
        // The input-transparent control surface is owned by this card and
        // shares its hit geometry, including the entire non-Peek bar region.
        const LONG_PTR transparentLayer = WS_EX_LAYERED | WS_EX_TRANSPARENT;
        if (hit != window && (::GetWindow(hit, GW_OWNER) != window ||
            (GetWindowLongPtrW(hit, GWL_EXSTYLE) & transparentLayer) != transparentLayer)) continue;
        POINT client = screenPoint;
        RECT bounds{};
        if (ScreenToClient(window, &client) && GetClientRect(window, &bounds) && PtInRect(&bounds, client))
            return window;
    }
    return nullptr;
}

void DockWindowPreview::ArmPointerTracking(HWND window, POINT screenPoint)
{
    if (trackingWindow_ && trackingWindow_ != window)
    {
        TRACKMOUSEEVENT cancel{sizeof(cancel), TME_CANCEL | TME_LEAVE, trackingWindow_, 0};
        TrackMouseEvent(&cancel);
    }
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
    trackingMouse_ = TrackMouseEvent(&tracking) != FALSE;
    trackingWindow_ = trackingMouse_ ? window : nullptr;
    retainedLeaveWindow_ = window;
    retainedLeavePoint_ = screenPoint;
}

void DockWindowPreview::RefreshPointerTracking(bool layoutChanged)
{
    if (slideClosing_) return;
    snowdesktop::performance::Scope trace("dock.input", "preview.reconcile");
    if (layoutChanged)
    {
        if (pointerSession_ != PointerSession::AwaitingEntry || !entryOriginKnown_)
            entryOriginKnown_ = GetCursorPos(&entryOriginScreen_) != FALSE;
        pointerSession_ = PointerSession::AwaitingEntry;
        if (trackingWindow_)
        {
            TRACKMOUSEEVENT cancel{sizeof(cancel), TME_CANCEL | TME_LEAVE, trackingWindow_, 0};
            TrackMouseEvent(&cancel);
        }
        trackingMouse_ = false;
        trackingWindow_ = retainedLeaveWindow_ = nullptr;
        retainedLeaveRearmed_ = false;
        hoveredIndex_ = hoveredCloseIndex_ = hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
        // The geometry can change before User32 finishes its hit-test handoff.
        // Sample now for a stationary initial entry, then once after this
        // native dispatch turn. A stale old-layout leave cannot win that race.
        pointerReconcilePending_ = PostMessageW(hwnd_, kPointerReconcileMessage, 0, 0) != FALSE;
    }
    POINT screen{};
    if (GetCursorPos(&screen))
    {
        if (const HWND window = PointerWindowAt(screen))
        {
            POINT client = screen;
            ScreenToClient(window, &client);
            OnMouseMove(window, ToLayoutPoint(window, client));
            return;
        }
    }
    if (trackingWindow_)
    {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_CANCEL | TME_LEAVE, trackingWindow_, 0};
        TrackMouseEvent(&tracking);
    }
    trackingMouse_ = false;
    trackingWindow_ = nullptr;
    const bool hoverChanged = hoveredIndex_ >= 0 || hoveredCloseIndex_ >= 0 ||
        hoveredPinIndex_ >= 0 || hoveredRecoveryIndex_ >= 0 || hoveredToolbar_.first >= 0;
    hoveredIndex_ = hoveredCloseIndex_ = hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
    hoveredToolbar_ = {-1, -1};
    UpdatePeekTarget(nullptr);
    if (layoutChanged || hoverChanged) InvalidatePopups();
    // Relayout can move a card away from a stationary pointer without a new
    // native mouse message. Recheck the new geometry after the normal delay.
    ArmHideTimer();
}

void DockWindowPreview::RecordPointerInteraction(UINT message)
{
    pointerInteractionMonitor_ = MonitorFromRect(&anchorScreen_, MONITOR_DEFAULTTONEAREST);
    pointerReceipts_[nextPointerReceipt_++ % pointerReceipts_.size()] =
        {message, static_cast<DWORD>(GetMessageTime()), pointerInteractionMonitor_, GetTickCount64()};
}

void DockWindowPreview::ObserveForwardedPointer(UINT message, DWORD time)
{
    // Helper input can arrive after native button-up has reflowed/hidden the
    // cards, or after another sampler consumed the one-shot native receipt.
    // Match the original message's timestamp, never today's card rectangle.
    for (const auto& receipt : pointerReceipts_)
        if (receipt.monitor && receipt.message == message && receipt.time == time &&
            GetTickCount64() - receipt.recordedAt <= 2000)
        {
            pointerInteractionMonitor_ = receipt.monitor;
            return;
        }
}

bool DockWindowPreview::RetainsCloseForeground(HWND foreground)
{
    if (!closeRetentionUntil_ || GetTickCount64() >= closeRetentionUntil_) return false;
    if (closingWindow_.IsCurrent() && IsWindowVisible(closingWindow_.window)) return false;
    if (!foreground || foreground == closeForeground_) return false;
    if (!closeSuccessor_) closeSuccessor_ = foreground;
    // Only the first activation following this close belongs to its handoff.
    // A later independent activation and every outside press remain effective.
    if (foreground == closeSuccessor_) return true;
    closeRetentionUntil_ = 0;
    return false;
}

void DockWindowPreview::OnMouseLeave(HWND window)
{
    if (pointerReconcilePending_) return;
    if (trackingWindow_ != window) return;
    POINT screen{};
    if (GetCursorPos(&screen) && PointerWindowAt(screen) == window)
    {
        trackingMouse_ = false;
        trackingWindow_ = nullptr;
        // Region/nonclient changes can immediately post another leave. Rearm
        // at most once at this stationary point, without replaying hover/Peek
        // or invalidating the windows from their own leave notification.
        if (!retainedLeaveRearmed_)
        {
            ArmPointerTracking(window, screen);
            retainedLeaveRearmed_ = true;
        }
        ArmHideTimer();
        return;
    }
    UpdatePeekTarget(nullptr);
    trackingMouse_ = false;
    trackingWindow_ = nullptr;
    hoveredIndex_ = -1;
    hoveredCloseIndex_ = -1;
    hoveredPinIndex_ = hoveredRecoveryIndex_ = -1;
    hoveredToolbar_ = {-1, -1};
    pressedToolbar_.reset();
    InvalidatePopups();
    ScheduleHide();
}

void DockWindowPreview::OnLeftButtonUp(POINT point)
{
    const auto pressed = std::exchange(pressedToolbar_, std::nullopt);
    if (pressed || ToolbarRegionAtPoint(point) >= 0)
    {
        InvalidatePopups();
        CancelPeek(true);
        KeepVisible();
        const auto [card, button] = ToolbarButtonAtPoint(point);
        if (pressed && card >= 0 && button >= 0 && toolbarClient_)
        {
            const auto& toolbar = toolbars_[card];
            const auto& native = toolbar.buttons[button].native;
            if (toolbar.target == pressed->target && toolbar.identity == pressed->identity &&
                native.id == pressed->button && snowdesktop::thumbnail_toolbar::Interactive(native))
                toolbarClient_->Invoke(*pressed);
        }
        return;
    }
    if (const int index = RecoveryButtonIndexAtPoint(point); index >= 0)
    {
        const HWND target = items_[index].window;
        CancelPeek(true);
        if (cloakRecoveryCallback_) cloakRecoveryCallback_(target);
        return;
    }
    const int pinIndex = PinButtonIndexAtPoint(point);
    if (pinIndex >= 0 && static_cast<size_t>(pinIndex) < items_.size())
    {
        CancelPeek(true);
        KeepVisible();
        if (windowPins_.Toggle(items_[pinIndex].window))
        {
            // Promoting the target inserts it above other topmost windows.
            // Keep its still-open controls available without activating either
            // the preview or its floating Dock owner.
            for (const HWND window : windows_)
                SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        InvalidatePopups();
        return;
    }
    const int closeIndex =
        CloseButtonIndexAtPoint(point);
    if (closeIndex >= 0 &&
        static_cast<size_t>(closeIndex) <
            items_.size())
    {
        CloseWindowAtIndex(closeIndex);
        return;
    }

    const int index = CardIndexAtPoint(point);
    if (index < 0 || static_cast<size_t>(index) >= items_.size())
        return;
    const HWND target = items_[index].window;
    const bool commitPeek = windowPeek_.Active() && windowPeek_.Target() == target &&
        windowPeek_.TargetIsCurrent() && peekActivateCallback_;
    if (commitPeek)
    {
        peekCommitting_ = true;
        peekCommitDeadline_ = GetTickCount64() + 1500;
    }
    Dismiss();
    if (target && IsWindow(target))
    {
        if (commitPeek)
        {
            peekActivateCallback_(target);
            OnPeekTimer();
        }
        else if (activateCallback_)
            activateCallback_(target);
    }
}

void DockWindowPreview::OnMiddleButtonUp(POINT point)
{
    if (ToolbarRegionAtPoint(point) >= 0 || RecoveryButtonIndexAtPoint(point) >= 0) return;
    CloseWindowAtIndex(CardIndexAtPoint(point));
}

void DockWindowPreview::CloseWindowAtIndex(int index)
{
    CancelPeek(true);
    if (index < 0 || static_cast<size_t>(index) >= items_.size()) return;
    pointerSession_ = PointerSession::Entered; // Reflow starts a new entry generation after this interaction.
    const HWND target = items_[index].window;
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &process);
    closingWindow_ = snowdesktop::dock_peek::WindowIdentity::Capture(target);
    closeForeground_ = foreground;
    closeSuccessor_ = nullptr;
    closeRetentionUntil_ = (foreground == target || process == GetCurrentProcessId()) ? GetTickCount64() + 2000 : 0;
    KeepVisible();
    if (closeCallback_ && target && IsWindow(target)) closeCallback_(target);
}

void DockWindowPreview::ArmHideTimer(UINT delay)
{
    if (!hideTimerArmed_ && hwnd_)
        hideTimerArmed_ = SetTimer(hwnd_, kHideTimerId, delay, nullptr) != 0;
}

void DockWindowPreview::HideIfPointerOutside(bool fromTimer)
{
    if (TouchOpened() || slideClosing_ || !IsVisible()) return;
    POINT pointer{};
    if (!GetCursorPos(&pointer))
    {
        Dismiss();
        return;
    }
    const bool onAnchor = RectContainsScreenPoint(anchorScreen_, pointer);
    // The preview's native leave can arrive before the Dock receives its
    // move. Give the Dock time to resolve a new target, using one deadline
    // across successive gaps or icons without previews.
    if ((!onAnchor || dockHideDue_) && pointerOnDock_ && pointerOnDock_(pointer))
    {
        const ULONGLONG now = GetTickCount64();
        if (!dockHideDue_) dockHideDue_ = now + kDockHideDelayMs;
        if (now >= dockHideDue_) Dismiss();
        else ArmHideTimer(static_cast<UINT>(
            std::min<ULONGLONG>(dockHideDue_ - now, kTransitionHideDelayMs)));
        return;
    }
    dockHideDue_ = 0;
    if (pointerSession_ == PointerSession::AwaitingEntry)
    {
        if (IsPointerInEntryRegion(pointer)) RefreshPointerTracking();
        else Dismiss();
        return;
    }
    const RECT preview = GetBounds();
    if (fromTimer && RectContainsScreenPoint(preview, pointer) && !PointerWindowAt(pointer))
    {
        const bool coveredCard = std::any_of(windows_.begin(), windows_.end(), [pointer](HWND window) {
            RECT bounds{};
            return window && GetWindowRect(window, &bounds) && PtInRect(&bounds, pointer);
        });
        if (coveredCard) Dismiss();
        else RefreshPointerTracking(); // The gap belongs to the logical panel.
        return;
    }
    if (onAnchor || RectContainsScreenPoint(preview, pointer))
    {
        if (onAnchor) KeepVisible();
        else RefreshPointerTracking();
        return;
    }
    if (IsPointerInTransitionRegion(pointer))
    {
        ArmHideTimer();
        return;
    }
    Dismiss();
}

bool DockWindowPreview::IsPointerInTransitionRegion(
    POINT screenPoint) const
{
    if (!hwnd_ || IsRectEmpty(&anchorScreen_))
        return false;
    const RECT preview = GetBounds();
    if (IsRectEmpty(&preview)) return false;
    const POINT origin = hasTransitionOrigin_
        ? transitionOriginScreen_
        : POINT{
            (anchorScreen_.left + anchorScreen_.right) / 2,
            (anchorScreen_.top + anchorScreen_.bottom) / 2
        };
    const int tolerance = std::max(4, ScaleForDpi(12, dpi_));
    return IsPointInDockPreviewTransitionRegion(
        screenPoint, origin, anchorScreen_, preview,
        dockPosition_, tolerance);
}

bool DockWindowPreview::IsPointerInEntryRegion(POINT screenPoint) const
{
    if (RectContainsScreenPoint(anchorScreen_, screenPoint)) return true;
    return entryOriginKnown_ && IsPointInDockPreviewEntryRegion(screenPoint, entryOriginScreen_, GetBounds(),
        std::max(4, ScaleForDpi(12, dpi_)));
}

LRESULT CALLBACK DockWindowPreview::WindowProc(
    HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    DockWindowPreview* preview = nullptr;
    if (message == WM_NCCREATE)
    {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        preview = static_cast<DockWindowPreview*>(
            create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(preview));
    }
    else
    {
        preview = reinterpret_cast<DockWindowPreview*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
    }

    if (!preview)
        return DefWindowProcW(window, message, wParam, lParam);
    if (preview->slideClosing_ &&
        ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) || message == WM_MOUSELEAVE))
        return 0;

    switch (message)
    {
    case kToolbarUpdateMessage:
        if (!preview->slideClosing_) preview->RefreshToolbar();
        return 0;
    case kPointerReconcileMessage:
        preview->pointerReconcilePending_ = false;
        if (preview->IsVisible()) preview->RefreshPointerTracking();
        return 0;
    case WM_PAINT:
        preview->Paint(window);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && window == preview->hwnd_ && preview->TouchOpened())
            PostMessageW(window, WM_APP + 0x33D, 0, 0);
        break;
    case WM_APP + 0x33D:
    {
        const HWND foreground = GetForegroundWindow();
        DWORD process = 0;
        if (foreground && foreground != window && GetWindowThreadProcessId(foreground, &process) &&
            process != GetCurrentProcessId() && preview->TouchOpened() &&
            !preview->RetainsCloseForeground(foreground))
            preview->Dismiss();
        return 0;
    }
    case WM_POINTERACTIVATE:
        return PA_NOACTIVATE;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED:
    case WM_POINTERENTER:
    case WM_POINTERLEAVE:
    {
        namespace touch = snowdesktop::touch_input;
        const bool touched = touch::Observe(message, wParam);
        auto& contact = preview->touchContact_;
        const POINT screen = touch::ScreenPoint(lParam);
        POINT client = screen;
        ScreenToClient(window, &client);
        const POINT point = preview->ToLayoutPoint(window, client);
        if (message == WM_POINTERDOWN && touched && IS_POINTER_PRIMARY_WPARAM(wParam))
        {
            const int index = preview->CardIndexAtPoint(point);
            if (index < 0 || preview->CloseButtonIndexAtPoint(point) >= 0 ||
                preview->PinButtonIndexAtPoint(point) >= 0 || preview->RecoveryButtonIndexAtPoint(point) >= 0 ||
                preview->ToolbarRegionAtPoint(point) >= 0)
                break;
            contact.Begin(wParam, screen);
            preview->touchMoved_ = false;
            preview->CancelPeek();
            preview->UpdatePeekTarget(preview->items_[index].window);
            return 0;
        }
        if (!contact.Owns(wParam)) break;
        if (message == WM_POINTERCAPTURECHANGED || touch::IsCanceled(wParam))
        {
            contact.Reset();
            preview->CancelPeek(true);
            return 0;
        }
        if (message == WM_POINTERUPDATE || message == WM_POINTERUP)
        {
            contact.last = screen;
            preview->touchMoved_ |= contact.Moved(screen, touch::Dips(8, GetDpiForWindow(window)));
            if (preview->touchMoved_ && (preview->peekCandidate_.window || preview->windowPeek_.Active()))
                preview->CancelPeek(true);
            if (message == WM_POINTERUP)
            {
                const int dx = screen.x - contact.start.x;
                const int dy = screen.y - contact.start.y;
                const int travel = std::abs(dx) >= std::abs(dy) ? dx : dy;
                const bool held = contact.Held() || preview->windowPeek_.Active();
                const bool moved = preview->touchMoved_;
                contact.Reset();
                preview->CancelPeek(true);
                if (moved && std::abs(travel) >= touch::Dips(28, GetDpiForWindow(window)))
                    preview->StepTouchPage(travel < 0 ? 1 : -1);
                else if (!moved && !held)
                {
                    preview->RecordPointerInteraction(WM_LBUTTONUP);
                    preview->OnLeftButtonUp(point);
                }
            }
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        if (!preview->TouchOpened()) break;
        preview->StepTouchPage(GET_WHEEL_DELTA_WPARAM(wParam) < 0 ? 1 : -1);
        return 0;
    case WM_MOUSEMOVE:
    {
        if (snowdesktop::touch_input::Observe(message) || !snowdesktop::touch_input::CanHover()) return 0;
        if (preview->TouchOpened() && preview->touchItems_.size() > preview->items_.size())
        {
            const auto all = preview->touchItems_;
            preview->Show(all, preview->anchorScreen_, preview->dockPosition_,
                preview->lightTheme_, preview->peekOwner_);
            return 0;
        }
        preview->touchOpened_ = false;
        preview->pointerReconcilePending_ = false;
        // Reflow can leave queued client coordinates from the old geometry.
        // Only a live hit may complete the new generation's initial entry.
        POINT screen{};
        if (GetCursorPos(&screen) && preview->PointerWindowAt(screen) == window && ScreenToClient(window, &screen))
            preview->OnMouseMove(window, preview->ToLayoutPoint(window, screen));
        else preview->RefreshPointerTracking();
        return 0;
    }
    case WM_MOUSELEAVE:
        preview->OnMouseLeave(window);
        return 0;
    case WM_LBUTTONDOWN:
    {
        if (snowdesktop::touch_input::Observe(message)) preview->CancelPeek(true);
        preview->RecordPointerInteraction(message);
        const POINT point = preview->ToLayoutPoint(window, {
            GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        preview->pressedToolbar_.reset();
        const auto [card, button] = preview->ToolbarButtonAtPoint(point);
        if (card >= 0 && button >= 0)
        {
            const auto& toolbar = preview->toolbars_[card];
            const auto& native = toolbar.buttons[button].native;
            if (snowdesktop::thumbnail_toolbar::Interactive(native))
                preview->pressedToolbar_ = snowdesktop::thumbnail_toolbar::Click{toolbar.target, toolbar.identity, native.id};
            preview->InvalidatePopups();
        }
        const int index = preview->CardIndexAtPoint(point);
        if (index < 0 || preview->ToolbarRegionAtPoint(point) >= 0 ||
            static_cast<size_t>(index) >= preview->thumbnailRects_.size() ||
            !PtInRect(&preview->thumbnailRects_[index], point) ||
            !preview->windowPeek_.Active() ||
            preview->windowPeek_.Target() != preview->items_[index].window)
            preview->CancelPeek(true);
        return 0;
    }
    case WM_MBUTTONDOWN:
    case WM_RBUTTONDOWN:
        preview->RecordPointerInteraction(message);
        preview->CancelPeek(true);
        return 0;
    case WM_LBUTTONUP:
        snowdesktop::touch_input::Observe(message);
        preview->RecordPointerInteraction(message);
        preview->OnLeftButtonUp(preview->ToLayoutPoint(window, {
            GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)
        }));
        return 0;
    case WM_MBUTTONUP:
        preview->RecordPointerInteraction(message);
        preview->OnMiddleButtonUp(preview->ToLayoutPoint(window, {
            GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)
        }));
        return 0;
    case WM_TIMER:
        if (wParam == kPeekTimerId)
        {
            preview->OnPeekTimer();
            return 0;
        }
        if (wParam == kHideTimerId && window == preview->hwnd_)
        {
            if (preview->hideTimerArmed_)
            {
                KillTimer(window, kHideTimerId);
                preview->hideTimerArmed_ = false;
                preview->HideIfPointerOutside(true);
            }
            return 0;
        }
        break;
    case WM_NCDESTROY:
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        for (HWND& popup : preview->windows_)
            if (popup == window) popup = nullptr;
        if (preview->hwnd_ == window)
        {
            preview->hwnd_ = nullptr;
            preview->hideTimerArmed_ = false;
            preview->peekTimerWindow_ = nullptr;
        }
        // Remove the dying HWND before choosing a cleanup timer destination.
        // A surviving card can retry a temporarily rejected DWM stop.
        preview->CancelPeek();
        break;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
