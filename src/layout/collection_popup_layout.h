#pragma once

#include "collection_popup_types.h"
#include "dock/dock_layout_settings.h"
#include "layout_spacing_rules.h"
#include "ui/render/font_cu_rules.h"
#include "list_detail_rules.h"
#include "widgets/collection_group_rules.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace snowdesktop::collection_popup_layout
{

inline constexpr int kMaximumColumns = 5;
inline constexpr int kEmptyColumns = 3;
inline constexpr int kEmptyRows = 2;
inline constexpr int kMinimumListRows = 5;
inline constexpr float kControlGapCu = 6.0f;
inline constexpr float kHostedBodyInsetCu = 4.0f;
inline constexpr float kTabSegmentInsetCu = 2.0f;

// Popup chrome must remain readable even on a very dense desktop grid.
inline float ResolveChromeScale(float pageScale)
{
    return std::isfinite(pageScale) ? std::clamp(pageScale, 0.75f, 8.0f) : 1.0f;
}

inline float ResolveTitleFontSize(float scale)
{
    return 16.0f * ResolveChromeScale(scale);
}

inline float ResolveControlFontSize(float scale)
{
    return 14.0f * ResolveChromeScale(scale);
}

inline constexpr bool SupportsFanOnDock(DockPosition position)
{
    return position == DockPosition::Top || position == DockPosition::Bottom;
}





inline int ScaleDimension(float value, float scale)
{
    if (!std::isfinite(scale))
        scale = 1.0f;
    return std::max(1, static_cast<int>(std::round(
        static_cast<float>(value) * std::clamp(scale, 0.1f, 8.0f))));
}

inline int ResolveControlRowHeight(float tabHeightCu, float scale)
{
    return ScaleDimension(collection_group_rules::ResolveCategorizedControlMetrics(tabHeightCu).searchBoxHeightCu, scale);
}

inline RECT ResolveBodyRect(const RECT& popup, const Metrics& metrics)
{
    const LONG left = std::min<LONG>(popup.left + metrics.paddingX, (popup.left + popup.right) / 2);
    const LONG right = std::max<LONG>(left, popup.right - metrics.paddingX);
    const LONG top = std::min<LONG>(popup.bottom, popup.top + metrics.headerHeight);
    return {left, top, right, std::max<LONG>(top, popup.bottom - metrics.bottomPadding)};
}

inline RECT ResolveHostedContentRect(RECT frame, float scale)
{
    const int inset = ScaleDimension(kHostedBodyInsetCu, scale);
    frame.left = std::min<LONG>(frame.right, frame.left + inset);
    frame.right = std::max<LONG>(frame.left, frame.right - inset);
    return frame;
}

// Painting, commands and title editing share the first control row.
inline RECT ResolveTitleRect(const RECT& popup, const Metrics& metrics,
    LONG trailingLimit = (std::numeric_limits<LONG>::max)())
{
    const RECT body = ResolveBodyRect(popup, metrics);
    const LONG top = std::min<LONG>(popup.bottom, popup.top + metrics.topPadding);
    return {body.left, top, std::max(body.left, std::min(body.right, trailingLimit)),
        std::min<LONG>(popup.bottom, top + metrics.controlRowHeight)};
}

/**
 * @brief Resolve popup geometry from the visual metrics of its owning page.
 *
 * Page cells can become smaller than the icon-and-title visual block when old
 * layout data or custom spacing is restored. Popup cells must preserve at
 * least that complete block, while enlarged pages must not be capped back to
 * the 92x116 baseline.
 */
inline Metrics ResolveMetrics(
    int pageCellWidth,
    int pageCellHeight,
    int minimumVisualWidth,
    int minimumVisualHeight,
    float pageScale,
    int minimumListHeight = 1,
    float categorizedTabHeightCu = 34.0f)
{
    Metrics result;
    result.scale = ResolveChromeScale(pageScale);
    result.cellWidth = std::max({
        1, pageCellWidth, minimumVisualWidth });
    result.cellHeight = std::max({
        1, pageCellHeight, minimumVisualHeight });
    result.minimumListHeight = std::max(1, minimumListHeight);
    result.paddingX = ScaleDimension(
        kCollectionPopupPaddingX, result.scale);
    result.topPadding = ScaleDimension(12.0f, result.scale);
    result.controlRowHeight = ResolveControlRowHeight(categorizedTabHeightCu, result.scale);
    result.controlGap = ScaleDimension(kControlGapCu, result.scale);
    result.headerHeight = result.topPadding + result.controlRowHeight + result.controlGap;
    result.bottomPadding = ScaleDimension(
        kCollectionPopupBottomPadding, result.scale);
    result.gapX = ScaleDimension(
        kCollectionPopupGapX, result.scale);
    result.gapY = ScaleDimension(
        kCollectionPopupGapY, result.scale);
    result.edgeMargin = ScaleDimension(12, result.scale);
    result.anchorGap = ScaleDimension(12, result.scale);
    result.maximumWidth = ScaleDimension(560, result.scale);
    result.maximumHeight = ScaleDimension(640, result.scale);
    return result;
}

inline int ResolveMaximumHeight(
    const Metrics& metrics,
    int workHeight,
    int controlsHeight = 0)
{
    const int availableHeight = std::max(
        1, workHeight - metrics.edgeMargin * 2);
    const int baselineHeight = std::min(
        availableHeight,
        std::max(1, metrics.maximumHeight));
    // Visible controls may enlarge the frame instead of taking height from
    // the scroll viewport. The work area remains the hard limit.
    return baselineHeight + std::min(
        std::max(0, controlsHeight), availableHeight - baselineHeight);
}

inline bool DetailsVisible(
    bool listMode,
    bool showModified,
    bool showType,
    bool showSize)
{
    return listMode && list_detail_rules::HasMetadataColumns(
        showModified, showType, showSize);
}

inline int ResolveListRowHeight(
    const Metrics& metrics,
    float listItemFontSizeCu)
{
    const float currentFont = font_cu_rules::Scale(
        listItemFontSizeCu, metrics.scale);
    const float defaultFont = font_cu_rules::Scale(
        kItemFontSize, metrics.scale);
    return std::max(
        metrics.minimumListHeight,
        list_detail_rules::RowHeight(
            ScaleDimension(36, metrics.scale),
            ScaleDimension(38, metrics.scale),
            currentFont,
            defaultFont));
}

inline int ResolveDetailsHeaderHeight(const Metrics& metrics,
    float categorizedTabHeight = 34.0f)
{
    return ScaleDimension(collection_group_rules::ResolveCategorizedControlMetrics(
        categorizedTabHeight).detailsHeaderHeightCu, metrics.scale);
}

// Keep a known folder's footprint through loading and empty/error status.
// This count is for geometry only; drawing/hit testing still use actual items.
inline std::size_t LayoutItemCount(bool loading, std::size_t actual, std::size_t known)
{
    return loading || actual == 0 ? std::max(actual, known) : actual;
}

inline int PreferredColumnCount(
    std::size_t itemCount, int maximumColumns)
{
    maximumColumns = std::max(1, maximumColumns);
    const int minimumColumns = std::min(
        kEmptyColumns, maximumColumns);
    if (itemCount == 0)
        return minimumColumns;
    return std::clamp(
        std::max(
            minimumColumns,
            static_cast<int>(std::min<std::size_t>(
                itemCount, kMaximumColumns))),
        minimumColumns, maximumColumns);
}

inline int ResolveGridColumnCount(
    int viewportWidth, int minimumCellWidth)
{
    const int cell = std::max(1, minimumCellWidth);
    // Horizontal spacing changes title gaps, not popup column capacity.
    const int gap = std::max(0, static_cast<int>(std::round(cell * kGapPercentX)));
    return std::clamp(std::max(1, viewportWidth) / (cell + gap), 1, kMaximumColumns);
}

inline int ResolveFixedGridColumnCount(const Metrics& metrics, int viewportWidth)
{
    return std::clamp(
        (std::max(1, viewportWidth) + metrics.gapX) /
            std::max(1, metrics.cellWidth + metrics.gapX),
        1, kMaximumColumns);
}

// The frame follows whole grid tracks; controls adapt to its width.
inline int ResolveFixedGridFrameWidth(const Metrics& metrics, int columns)
{
    columns = std::clamp(columns, 1, kMaximumColumns);
    return metrics.paddingX * 2 + columns * metrics.cellWidth +
        (columns - 1) * metrics.gapX;
}

inline RECT ResolveFixedGridItemRect(const Metrics& metrics, const RECT& viewport,
    std::size_t index, int scrollOffset = 0)
{
    const int width = std::max(1, static_cast<int>(viewport.right - viewport.left));
    const int columns = ResolveFixedGridColumnCount(metrics, width);
    const int column = static_cast<int>(index % static_cast<std::size_t>(columns));
    const int row = static_cast<int>(index / static_cast<std::size_t>(columns));
    const LONG left = viewport.left + column * (metrics.cellWidth + metrics.gapX);
    const LONG top = viewport.top + row * (metrics.cellHeight + metrics.gapY) - scrollOffset;
    return {left, top, left + metrics.cellWidth, top + metrics.cellHeight};
}

inline int RequiredRowCount(
    std::size_t itemCount, int columns)
{
    columns = std::max(1, columns);
    if (itemCount == 0)
        return kEmptyRows;
    return std::max(
        kEmptyRows, (static_cast<int>(itemCount) +
               columns - 1) /
            columns);
}

// Measure the complete frame, including visible controls. Prefer a balanced
// footprint among layouts that fit; never add scrolling solely to improve shape.
template <typename Measure>
inline int ResolveBalancedColumnCount(std::size_t itemCount,
    int maximumColumns, int maximumHeight, Measure&& measure)
{
    const int upper = PreferredColumnCount(itemCount,
        std::clamp(maximumColumns, 1, kMaximumColumns));
    if (itemCount == 0) return upper;
    const int lower = std::min(kEmptyColumns, upper);
    const int heightLimit = std::max(1, maximumHeight);
    int selected = upper;
    int bestOverflow = std::numeric_limits<int>::max();
    double bestAspect = std::numeric_limits<double>::infinity();
    for (int columns = lower; columns <= upper; ++columns)
    {
        const auto size = measure(columns);
        const int width = std::max(1, size.first);
        const int height = std::max(1, size.second);
        const int overflow = std::max(0, height - heightLimit);
        const double aspect = std::abs(std::log(
            static_cast<double>(width) / std::min(height, heightLimit)));
        if (overflow < bestOverflow ||
            (overflow == bestOverflow && aspect < bestAspect))
        {
            selected = columns;
            bestOverflow = overflow;
            bestAspect = aspect;
        }
    }
    return selected;
}

inline int RequiredListRowCount(std::size_t itemCount)
{
    return std::max(
        kMinimumListRows,
        static_cast<int>(itemCount));
}

// A compact fan reserves its last slot for "Show all". File indices move along
// a fixed curve; painting and hit testing share its fractional slot positions.
inline int FanRowHeight(const Metrics& metrics)
{
    return std::max(ScaleDimension(72, metrics.scale),
        metrics.minimumListHeight + ScaleDimension(24, metrics.scale));
}

inline int FanFrameHeight(const Metrics& metrics, std::size_t slots)
{
    const auto pitch = static_cast<std::size_t>(FanRowHeight(metrics));
    return ScaleDimension(128, metrics.scale) + static_cast<int>(std::min(
        slots > 0 ? slots - 1 : 0,
        static_cast<std::size_t>(std::numeric_limits<int>::max() / 4) / pitch) * pitch);
}

inline std::size_t FanSlotCapacity(const Metrics& metrics, int height)
{
    return height < FanFrameHeight(metrics, 1) ? 0 :
        1 + static_cast<std::size_t>((height - FanFrameHeight(metrics, 1)) / FanRowHeight(metrics));
}

inline std::size_t FanVisibleItemCount(const Metrics& metrics, int height, std::size_t count)
{
    const auto slots = FanSlotCapacity(metrics, height);
    return std::min(count, slots > 0 ? slots - 1 : 0);
}




inline int FanLabelPadding(float scale)
{
    return ScaleDimension(8, scale);
}

inline RECT FitFanLabelToText(RECT label, float textWidth, float scale, bool mirrored)
{
    // Round each inset exactly as drawing does. Rounding the combined padding
    // can leave a fitting title one pixel too narrow at fractional scales.
    const int width = std::clamp(static_cast<int>(std::ceil(textWidth)) +
        2 * FanLabelPadding(scale), ScaleDimension(36, scale),
        static_cast<int>(label.right - label.left));
    if (mirrored) label.right = label.left + width;
    else label.left = label.right - width;
    return label;
}

inline RECT FanLabelTextRect(RECT label, float scale)
{
    InflateRect(&label, -FanLabelPadding(scale), 0);
    return label;
}

inline FanPoint RotateFanPoint(FanPoint point, FanPoint center, float angle)
{
    const double radians = angle * 3.14159265358979323846 / 180.0;
    const double c = std::cos(radians), s = std::sin(radians);
    const double x = point.x - center.x, y = point.y - center.y;
    return {static_cast<float>(center.x + x * c - y * s),
        static_cast<float>(center.y + x * s + y * c)};
}

inline RECT FanRotatedBounds(const RECT& rect, const FanItem& item)
{
    float left = std::numeric_limits<float>::max(), top = left;
    float right = -left, bottom = -left;
    for (const auto x : {rect.left, rect.right})
    for (const auto y : {rect.top, rect.bottom})
    {
        const auto point = RotateFanPoint(
            {static_cast<float>(x), static_cast<float>(y)}, item.center, item.angle);
        left = std::min(left, point.x); right = std::max(right, point.x);
        top = std::min(top, point.y); bottom = std::max(bottom, point.y);
    }
    return {static_cast<LONG>(std::floor(left)), static_cast<LONG>(std::floor(top)),
        static_cast<LONG>(std::ceil(right)), static_cast<LONG>(std::ceil(bottom))};
}

inline RECT FanItemBounds(const FanItem& item)
{
    const auto icon = FanRotatedBounds(item.icon, item);
    const auto label = FanRotatedBounds(item.label, item);
    return {std::min(icon.left, label.left), std::min(icon.top, label.top),
        std::max(icon.right, label.right), std::max(icon.bottom, label.bottom)};
}

inline bool FanRectContains(const FanItem& item, const RECT& rect, POINT point)
{
    const auto local = RotateFanPoint(
        {static_cast<float>(point.x), static_cast<float>(point.y)}, item.center, -item.angle);
    return local.x >= rect.left && local.x < rect.right &&
        local.y >= rect.top && local.y < rect.bottom;
}

inline bool FanItemContains(const FanItem& item, POINT point)
{
    return FanRectContains(item, item.icon, point) || FanRectContains(item, item.label, point);
}

inline RECT FanHandoffBounds(const FanItem& item, const Metrics& metrics)
{
    const int pad = ScaleDimension(4, metrics.scale);
    return {item.icon.left - pad, item.icon.top - pad,
        item.icon.right + pad, item.icon.bottom + pad};
}


inline bool FanIsAfterInsertion(const FanItem& item, POINT point, bool rootAbove)
{
    const auto local = RotateFanPoint({static_cast<float>(point.x), static_cast<float>(point.y)},
        item.center, -item.angle);
    return rootAbove ? local.y >= item.center.y : local.y < item.center.y;
}

inline long long FanInsertionDistanceSquared(const FanLine& line, POINT point)
{
    const double dx = line.end.x - line.start.x, dy = line.end.y - line.start.y;
    const double length = dx * dx + dy * dy;
    const double t = length > 0 ? std::clamp(
        ((point.x - line.start.x) * dx + (point.y - line.start.y) * dy) / length, 0.0, 1.0) : 0;
    const double x = point.x - (line.start.x + t * dx), y = point.y - (line.start.y + t * dy);
    return static_cast<long long>(std::llround(x * x + y * y));
}

inline int FanRootX(const Metrics& metrics, int width, bool mirrored)
{
    const int inset = ScaleDimension(110, metrics.scale);
    return mirrored ? inset : width - inset;
}

inline FanItem ResolveFanItem(const Metrics& metrics, const RECT& popup,
    double position, bool rootAbove, bool mirrored)
{
    const float t = std::clamp(static_cast<float>(position) / 7.0f, 0.0f, 1.0f);
    const int bend = static_cast<int>(std::round(ScaleDimension(64, metrics.scale) * t * t));
    const int halfIcon = ScaleDimension(28, metrics.scale);
    const int x = popup.left + FanRootX(metrics, popup.right - popup.left, mirrored) +
        (mirrored ? -bend : bend);
    const int fromRoot = ScaleDimension(46, metrics.scale) +
        static_cast<int>(std::round(position * FanRowHeight(metrics)));
    const int y = rootAbove ? popup.top + fromRoot : popup.bottom - fromRoot;
    FanItem result;
    result.position = position;
    result.mirrored = mirrored;
    result.center = {static_cast<float>(x), static_cast<float>(y)};
    result.angle = 14.0f * t * (mirrored ? -1.0f : 1.0f) * (rootAbove ? -1.0f : 1.0f);
    result.icon = {x - halfIcon, y - halfIcon, x + halfIcon, y + halfIcon};
    const int gap = ScaleDimension(10, metrics.scale);
    const int width = ScaleDimension(230, metrics.scale);
    const int halfLabel = ScaleDimension(16, metrics.scale);
    result.label = mirrored
        ? RECT{result.icon.right + gap, y - halfLabel,
            result.icon.right + gap + width, y + halfLabel}
        : RECT{result.icon.left - gap - width, y - halfLabel,
            result.icon.left - gap, y + halfLabel};
    return result;
}

inline FanLine FanInsertionLine(const FanItem& item, const RECT& popup, const Metrics& metrics,
    bool rootAbove, bool after)
{
    // Sample the curve at the gap, so "after i" and "before i+1" share
    // a single pose even when the two labels have different widths.
    const double gap = item.position + (after ? 0.5 : -0.5);
    const auto pose = ResolveFanItem(metrics, popup, gap, rootAbove, item.mirrored);
    const float length = static_cast<float>(ScaleDimension(196, metrics.scale));
    const float left = item.mirrored ? static_cast<float>(pose.icon.left) : static_cast<float>(pose.icon.right) - length;
    return {RotateFanPoint({left, pose.center.y}, pose.center, pose.angle),
        RotateFanPoint({left + length, pose.center.y}, pose.center, pose.angle)};
}

inline double FanMaximumScroll(std::size_t count, std::size_t visible)
{
    return static_cast<double>(count > visible ? count - visible : 0);
}

inline float FanItemOpacity(double position, std::size_t visible)
{
    if (!visible) return 0;
    // Fade inside the small end margins instead of clipping a fully opaque icon.
    constexpr double edge = 0.25;
    return static_cast<float>(std::clamp(std::min((position + edge) / edge,
        (static_cast<double>(visible) - 1.0 + edge - position) / edge), 0.0, 1.0));
}


inline FanRange FanVisibleRange(double offset, std::size_t visible, std::size_t count)
{
    offset = std::clamp(offset, 0.0, FanMaximumScroll(count, visible));
    return {static_cast<std::size_t>(std::floor(offset)),
        std::min(count, static_cast<std::size_t>(std::ceil(offset)) + visible)};
}

inline FanPoint FanUnfoldCenter(FanPoint origin, FanPoint destination, float progress)
{
    const float t = std::clamp(progress, 0.0f, 1.0f);
    // Rise out of the stack before bending sideways. Icon size stays constant.
    return {origin.x + (destination.x - origin.x) * t * t,
        origin.y + (destination.y - origin.y) * t};
}



inline float FanRevealProgress(float progress, float distanceFromRoot)
{
    // Using the same pose for both directions preserves continuity on reversal.
    const float delay = 0.22f * std::clamp(distanceFromRoot, 0.0f, 1.0f);
    const float t = std::clamp((progress - delay) / (1.0f - delay), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/**
 * @brief 判断弹窗中的按下位置能否作为框选起点。
 *
 * 弹窗留白、标题栏和圆角内边缘都属于可用起点；条目和按钮等交互控件
 * 保留自身操作，不启动框选。
 */
inline constexpr bool AllowsMarqueeStart(
    bool pointInsidePopup,
    bool pointOnItem,
    bool pointOnControl)
{
    return pointInsidePopup &&
        !pointOnItem &&
        !pointOnControl;
}

} // namespace snowdesktop::collection_popup_layout
