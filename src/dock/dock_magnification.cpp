#include "dock_magnification.h"
#include "dock_window_thumbnail.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>

namespace snowdesktop::dock_magnification
{
float ResolveFocusScale(
    int effect, float configuredScale, bool animationsEnabled) noexcept
{
    if (!animationsEnabled || effect == 0)
        return 1.0f;
    if (effect == 1)
        return kSingleFocusScale;
    return std::isfinite(configuredScale)
        ? std::clamp(configuredScale, 1.0f, 2.0f)
        : kFocusScale;
}

float ScaleGrowthMultiplier(float focusScale) noexcept
{
    return (ResolveFocusScale(2, focusScale, true) - 1.0f) /
        (kFocusScale - 1.0f);
}

int FocusSwitchHysteresisPixels(int itemPitch)
{
    return std::clamp(
        std::max(1, itemPitch) / 16,
        kMinimumFocusSwitchHysteresisPixels,
        kMaximumFocusSwitchHysteresisPixels);
}

bool HasCrossedFocusSwitchBoundary(
    int previousCenter, int nextCenter,
    int pointerAxis, int itemPitch)
{
    if (previousCenter == nextCenter)
        return true;
    const int midpoint =
        previousCenter + (nextCenter - previousCenter) / 2;
    const int hysteresis =
        FocusSwitchHysteresisPixels(itemPitch);
    return nextCenter > previousCenter
        ? pointerAxis >= midpoint + hysteresis
        : pointerAxis <= midpoint - hysteresis;
}

RECT ExpandFocusRetentionBounds(RECT visualBounds)
{
    InflateRect(
        &visualBounds,
        kFocusExitHysteresisPixels,
        kFocusExitHysteresisPixels);
    return visualBounds;
}

RECT ExpandHoverPresentationBounds(RECT interactionBounds)
{
    return ExpandFocusRetentionBounds(interactionBounds);
}

bool ShouldTrackHoverPresentation(
    RECT interactionBounds, POINT previous, POINT current)
{
    const RECT presentationBounds =
        ExpandHoverPresentationBounds(interactionBounds);
    return PtInRect(&presentationBounds, previous) != FALSE ||
        PtInRect(&presentationBounds, current) != FALSE;
}

float SmoothStep(float progress)
{
    progress = std::clamp(progress, 0.0f, 1.0f);
    return progress * progress *
        (3.0f - 2.0f * progress);
}

float InterpolateScale(
    float from, float to, float progress)
{
    const float eased = SmoothStep(progress);
    return from + (to - from) * eased;
}

int GrowthForScale(float scale, int baseIconSize)
{
    return std::max(0, static_cast<int>(std::round(
        std::max(1, baseIconSize) * (std::max(1.0f, scale) - 1.0f))));
}

SingleFocusGeometry ResolveSingleFocusGeometry(
    const std::vector<RECT>& candidates, bool vertical,
    int pointerAxis, int baseIconSize, float focusScale, std::span<const RECT> wideItems)
{
    SingleFocusGeometry result;
    result.vertical = vertical;
    for (const RECT& candidate : candidates)
    {
        if (IsRectEmpty(&candidate)) continue;
        const int center = result.Center(candidate);
        if (center <= pointerAxis)
        {
            if (IsRectEmpty(&result.leading) || center > result.Center(result.leading))
                result.leading = candidate;
        }
        else if (IsRectEmpty(&result.trailing) || center < result.Center(result.trailing))
            result.trailing = candidate;
    }
    const int growth = GrowthForScale(focusScale, baseIconSize);
    if (IsRectEmpty(&result.leading))
    {
        result.leading = result.trailing;
        result.trailing = {};
    }
    else if (!IsRectEmpty(&result.trailing))
    {
        const auto hasWideItem = [&](const RECT& cell) {
            return std::ranges::any_of(wideItems, [&](const RECT& title) { return EqualRect(&cell, &title); });
        };
        int start = result.Center(result.leading);
        int end = result.Center(result.trailing);
        if (hasWideItem(result.leading))
            start = std::max(start, static_cast<int>(vertical ? result.leading.bottom : result.leading.right) - baseIconSize / 3);
        if (hasWideItem(result.trailing))
            end = std::min(end, static_cast<int>(vertical ? result.trailing.top : result.trailing.left) + baseIconSize / 3);
        const float progress = static_cast<float>(pointerAxis - start) / std::max(1, end - start);
        result.trailingGrowth = static_cast<int>(std::lround(
            static_cast<float>(growth) * SmoothStep(progress)));
    }
    if (!IsRectEmpty(&result.leading)) result.leadingGrowth = growth - result.trailingGrowth;
    return result;
}

namespace
{
struct TrackCell
{
    float start, end, visibleStart;
    size_t index;
    float aspect = 1.f;
    bool titled = false;
};

// Integral of a symmetric, decreasing density. A unit-width cell at
// distances 0, 1 and 2 receives 1, 1/2 and 5/28 of the configured gain.
double WaveIntegral(double offset)
{
    const double distance = std::abs(offset);
    const auto band = [distance](double start, double length, double from, double to) {
        const double t = std::clamp((distance - start) / length, 0., 1.);
        return length * (from * t + (to - from) * t * t * t * (1. - t / 2.));
    };
    return std::copysign(band(0., .5, 19. / 14., 9. / 14.) +
        band(.5, 1., 9. / 14., 5. / 14.) + band(1.5, 1., 5. / 14., 0.), offset);
}

class ContinuousWave
{
public:
    ContinuousWave(std::span<const TrackCell> cells, const VariableTrackOptions& options)
        : cells_(cells), options_(options), peak_(options.iconSize * (options.scale - 1.))
    {
        knots_.reserve(2 * cells.size() + 1);
        knots_.push_back(cells.front().start);
        for (size_t i = 0; i < cells.size(); ++i)
        {
            const auto& cell = cells[i];
            const double end = i + 1 < cells.size() ?
                std::midpoint(cell.end, cells[i + 1].start) : cell.end;
            const double start = knots_.back();
            const double inset = std::min(.25, (end - start) / 4.);
            const double center = cell.titled ? cell.visibleStart + options.titleInset + options.iconSize / 2. :
                std::midpoint(cell.start, cell.end);
            knots_.push_back(std::clamp(center, start + inset, end - inset));
            knots_.push_back(end);
            if (cell.aspect > 1.f) wide_.push_back(i);
        }
        const auto secant = [&](size_t i) { return .5 / (knots_[i + 1] - knots_[i]); };
        slopes_.reserve(knots_.size());
        for (size_t i = 0; i < knots_.size(); ++i)
        {
            const double left = secant(i == 0 ? 0 : i - 1);
            const double right = secant(std::min(i, knots_.size() - 2));
            slopes_.push_back(2. * left * right / (left + right));
        }
    }

    void Paint(bool vertical, std::span<RECT> output) const
    {
        if (options_.waveAnchor != WaveTrackAnchor::Pointer)
        {
            PaintFixed(vertical, output);
            return;
        }

        double offset = 0.;
        double peak = peak_;
        const auto displacementAt = [&](size_t boundary, double location) {
            const double edge = static_cast<double>(boundary);
            return WaveIntegral(edge - location) + ExtraBefore(edge, location) - ExtraBefore(location, location);
        };
        const auto entry = std::ranges::find_if(cells_, [&](const TrackCell& cell) {
            return EqualRect(&output[cell.index], &options_.entryCell) != FALSE &&
                options_.entryPointer >= cell.start && options_.entryPointer < cell.end;
        });
        const double leadingRoom = std::max(0.f, cells_.front().start - options_.safeStart);
        const double trailingRoom = std::max(0.f, options_.safeEnd - cells_.back().end);
        if (options_.scrolls)
        {
            // Keep clipping at a fixed viewport. Ease the displacement needed
            // to reveal a complete first/last card into nearby scroll offsets.
            const double span = std::min(3. * options_.iconSize,
                .35 * (options_.scrollBefore + options_.scrollAfter));
            if (span > 0. && options_.scrollBefore < span)
                offset += EndpointAdjustment(false) * (1. - SmoothStep(options_.scrollBefore / static_cast<float>(span)));
            if (span > 0. && options_.scrollAfter < span)
                offset += EndpointAdjustment(true) * (1. - SmoothStep(options_.scrollAfter / static_cast<float>(span)));
        }
        else
        {
            const double reach = MaximumOffset();
            peak *= std::min(1., (leadingRoom + trailingRoom) / (2. * reach));
            if (entry != cells_.end())
            {
                const auto index = static_cast<size_t>(entry - cells_.begin());
                const double location = Location(options_.entryPointer);
                const auto reserve = [&](double room, double rate) {
                    if (rate > 0.) peak = std::min(peak, room / rate);
                };
                // Leave enough travel on each side that the resting target
                // remains under the entry point even at full amplitude.
                reserve(leadingRoom + options_.entryPointer - entry->start,
                    displacementAt(index, location) - displacementAt(0, location));
                reserve(trailingRoom + entry->end - 1. - options_.entryPointer,
                    displacementAt(cells_.size(), location) - displacementAt(index + 1, location));
                peak = std::max(0., peak);
            }
        }

        const double location = Location(options_.pointer - offset);
        const double anchor = ExtraBefore(location, location);
        const auto displacement = [&](size_t edge) {
            return peak * (WaveIntegral(static_cast<double>(edge) - location) +
                ExtraBefore(static_cast<double>(edge), location) - anchor);
        };
        if (!options_.scrolls)
        {
            double leading = -leadingRoom - displacement(0);
            double trailing = trailingRoom - displacement(cells_.size());
            if (entry != cells_.end() && options_.pointer == options_.entryPointer)
            {
                const auto index = static_cast<size_t>(entry - cells_.begin());
                leading = std::max(leading, options_.entryPointer + 1. - entry->end - displacement(index + 1));
                trailing = std::min(trailing, options_.entryPointer - entry->start - displacement(index));
            }
            offset = std::clamp(0., leading, std::max(leading, trailing));
        }
        double previous = displacement(0);
        for (size_t i = 0; i < cells_.size(); ++i)
        {
            const auto& cell = cells_[i];
            const double next = displacement(i + 1);
            PaintCell(output[cell.index], cell, vertical, offset + previous, offset + next);
            previous = next;
        }
    }

private:
    double Location(double axis) const
    {
        if (axis <= knots_.front()) return (axis - knots_.front()) * slopes_.front();
        if (axis >= knots_.back()) return static_cast<double>(cells_.size()) + (axis - knots_.back()) * slopes_.back();
        const auto right = std::upper_bound(knots_.begin(), knots_.end(), axis);
        const size_t i = static_cast<size_t>(right - knots_.begin() - 1);
        const double span = knots_[i + 1] - knots_[i];
        const double t = (axis - knots_[i]) / span;
        // The harmonic-mean slopes retain monotonicity without an abrupt
        // speed change when the pointer leaves a long title or thumbnail.
        return static_cast<double>(i) / 2. + .5 * t * t * (3. - 2. * t) +
            span * t * (1. - t) * ((1. - t) * slopes_[i] - t * slopes_[i + 1]);
    }

    double FixedLocation(double axis, bool leading) const
    {
        const double count = static_cast<double>(cells_.size());
        const auto acrossSeam = [&](double distance) {
            const double half = options_.pitch / 2. + options_.seam;
            return distance <= half ? .5 * distance / half : (distance - options_.seam) / options_.pitch;
        };
        const auto restLocation = [&](double rest) {
            if (leading && rest > knots_.back()) return count + acrossSeam(rest - knots_.back());
            if (!leading && rest < knots_.front()) return -acrossSeam(knots_.front() - rest);
            return Location(rest);
        };
        const double anchor = leading ? 0. : count;
        double lo = axis - MaximumOffset(), hi = axis + MaximumOffset();
        for (int step = 0; step < 24; ++step)
        {
            const double middle = std::midpoint(lo, hi);
            const double position = middle - peak_ * WaveIntegral(anchor - restLocation(middle));
            if (position < axis) lo = middle;
            else hi = middle;
        }
        return restLocation(std::midpoint(lo, hi));
    }

    void PaintFixed(bool vertical, std::span<RECT> output) const
    {
        const bool leading = options_.waveAnchor == WaveTrackAnchor::Leading;
        const double location = FixedLocation(options_.pointer, leading);
        const size_t seamItem = leading ? cells_.size() - 1 : 0;
        const double nearCenter = static_cast<double>(seamItem) + .5;
        const double border = leading ? cells_.back().end : cells_.front().start;
        const double direction = leading ? 1. : -1.;
        const double blend = SmoothStep(options_.scrollFromSeam / std::max(1, options_.pitch - options_.iconSize));
        const auto gain = [&](size_t i) {
            double height = HeightAt(i, location);
            if (i == seamItem && direction * (location - nearCenter) > 0.)
            {
                const auto anchored = leading ? 0. : static_cast<double>(cells_.size());
                const auto boundary = leading ? static_cast<double>(cells_.size()) : 0.;
                const double offset = peak_ * direction *
                    (WaveIntegral(boundary - nearCenter) - WaveIntegral(anchored - nearCenter));
                const double outerGrowth = std::max(0., offset - peak_);
                const double delta = direction * (options_.pointer - border) - peak_ - outerGrowth;
                const double nearDistance = options_.seam + options_.iconSize / 2.;
                constexpr double shoulder = .675;
                const double clippedGrowth = (1. - shoulder) *
                    (1. - SmoothStep(static_cast<float>(delta / std::max(1., options_.seam * .6)))) +
                    shoulder * (1. - SmoothStep(static_cast<float>(delta / (3. * nearDistance))));
                height = std::lerp(height, clippedGrowth, blend);
            }
            return peak_ * height;
        };
        double edge = 0.;
        for (size_t step = 0; step < cells_.size(); ++step)
        {
            const size_t i = leading ? step : cells_.size() - 1 - step;
            const auto& cell = cells_[i];
            const double height = gain(i);
            const double next = edge + direction * height * cell.aspect;
            PaintCell(output[cell.index], cell, vertical, leading ? edge : next, leading ? next : edge);
            edge = next;
        }
    }

    double ExtraBefore(double edge, double location) const
    {
        double extra = 0.;
        for (const size_t i : wide_)
        {
            const double start = static_cast<double>(i);
            if (edge <= start || start >= location + 2.5) break;
            if (start + 1. <= location - 2.5) continue;
            extra += (cells_[i].aspect - 1.) *
                (WaveIntegral(std::min(edge, start + 1.) - location) - WaveIntegral(start - location));
        }
        return extra;
    }

    static double HeightAt(size_t index, double location)
    {
        const double left = static_cast<double>(index) - location;
        return WaveIntegral(left + 1.) - WaveIntegral(left);
    }

    double MaximumOffset() const
    {
        return peak_ * WaveIntegral(2.5) * (wide_.empty() ? 1. : 2.2);
    }

    double EndpointAdjustment(bool tail) const
    {
        const double atLimit = tail ? -options_.scrollAfter : options_.scrollBefore;
        const double desired = tail ? options_.scrollEndShift : options_.scrollStartShift;
        const double index = tail ? static_cast<double>(cells_.size()) : 0.;
        const double room = MaximumOffset();
        double lo = desired - room, hi = desired + room;
        for (int step = 0; step < 24; ++step)
        {
            const double middle = std::midpoint(lo, hi);
            const double location = Location(options_.pointer - atLimit - middle);
            const double move = middle + peak_ * (WaveIntegral(index - location) +
                ExtraBefore(index, location) - ExtraBefore(location, location));
            if (move < desired) lo = middle;
            else hi = middle;
        }
        return std::midpoint(lo, hi);
    }

    void PaintCell(RECT& rect, const TrackCell& cell, bool vertical,
        double shiftStart, double shiftEnd) const
    {
        const LONG start = std::lround(cell.start + shiftStart), end = std::lround(cell.end + shiftEnd);
        // Round axial growth coherently with the shared boundary. A one-pixel
        // discrepancy must not leak into the constant title width.
        const LONG axisGrowth = std::max(0L, end - start -
            (static_cast<LONG>(cell.end) - static_cast<LONG>(cell.start)));
        const LONG growth = std::lround(static_cast<double>(axisGrowth) / cell.aspect);
        if (vertical) { rect.top = start; rect.bottom = end; }
        else { rect.left = start; rect.right = end; }
        // The wave grows toward the desktop from the resting outside edge.
        switch (options_.position)
        {
        case DockPosition::Left: rect.right += growth; break;
        case DockPosition::Right: rect.left -= growth; break;
        case DockPosition::Top: rect.bottom += growth; break;
        case DockPosition::Bottom: rect.top -= growth; break;
        }
    }

    std::span<const TrackCell> cells_;
    const VariableTrackOptions& options_;
    double peak_;
    std::vector<double> knots_, slopes_;
    std::vector<size_t> wide_;
};
}

int MaximumWaveAxisShift(int iconSize, LONG titleExtra, float scale)
{
    const float gain = ResolveFocusScale(2, scale, true) - 1.f;
    const double reach = iconSize * WaveIntegral(2.5) *
        dock_window_thumbnail::kHorizontalCardAspectRatio;
    return static_cast<int>(std::ceil(gain * std::max(reach, titleExtra * .5)));
}

std::vector<RECT> ResolveVariableTrack(std::span<const RECT> input, const VariableTrackOptions& options)
{
    std::vector<RECT> output(input.begin(), input.end());
    if (input.empty() || options.scale <= 1.f || options.iconSize <= 0 || options.pitch <= 0) return output;
    const bool vertical = options.position == DockPosition::Left || options.position == DockPosition::Right;
    const int spacing = std::max(0, options.pitch - options.iconSize);
    std::vector<TrackCell> cells;
    cells.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i)
    {
        const RECT& rect = input[i];
        if (IsRectEmpty(&rect)) continue;
        const float start = static_cast<float>(vertical ? rect.top : rect.left);
        const float end = static_cast<float>(vertical ? rect.bottom : rect.right);
        const auto contains = [&](std::span<const RECT> candidates) {
            return std::ranges::any_of(candidates, [&](const RECT& candidate) {
                return EqualRect(&candidate, &rect) != FALSE;
            });
        };
        const float aspect = !vertical && contains(options.thumbnails) ?
            dock_window_thumbnail::kHorizontalCardAspectRatio : 1.f;
        cells.push_back({start, end, start + spacing / 2,
            i, aspect, contains(options.titles)});
    }
    if (cells.empty()) return output;
    std::ranges::stable_sort(cells, {}, &TrackCell::start);
    if (std::adjacent_find(cells.begin(), cells.end(), [](const TrackCell& a, const TrackCell& b) {
            return b.start < a.end;
        }) != cells.end()) return output;
    ContinuousWave(cells, options).Paint(vertical, output);
    return output;
}

float ScaleForAxisDistance(
    float centerDistance, int itemPitch, float focusScale)
{
    focusScale = ResolveFocusScale(2, focusScale, true);
    const float multiplier = ScaleGrowthMultiplier(focusScale);
    const float firstNeighborScale =
        1.0f + (kFirstNeighborScale - 1.0f) * multiplier;
    const float secondNeighborScale =
        1.0f + (kSecondNeighborScale - 1.0f) * multiplier;
    const int pitch = std::max(1, itemPitch);
    const float distanceInItems =
        static_cast<float>(std::abs(centerDistance)) /
        static_cast<float>(pitch);
    if (distanceInItems < 1.0f)
        return InterpolateScale(
            focusScale, firstNeighborScale,
            distanceInItems);
    if (distanceInItems < 2.0f)
        return InterpolateScale(
            firstNeighborScale,
            secondNeighborScale,
            distanceInItems - 1.0f);
    if (distanceInItems < kInfluenceRadiusInItems)
        return InterpolateScale(
            secondNeighborScale, 1.0f,
            distanceInItems - 2.0f);
    return 1.0f;
}

float ScaleForEffect(
    int effect, bool focused, float centerDistance, int itemPitch,
    float focusScale)
{
    if (effect == 0)
        return 1.0f;
    if (effect == 1)
        return focused ? (std::isfinite(focusScale) ?
            std::clamp(focusScale, 1.0f, kSingleFocusScale) : kSingleFocusScale) : 1.0f;
    return ScaleForAxisDistance(centerDistance, itemPitch, focusScale);
}

double IntegratedGrowthInItems(
    double distanceInItems, float focusScale)
{
    const double distance = std::clamp(
        distanceInItems, 0.0,
        static_cast<double>(
            kInfluenceRadiusInItems));
    constexpr double growth[] = {
        static_cast<double>(kFocusScale - 1.0f),
        static_cast<double>(
            kFirstNeighborScale - 1.0f),
        static_cast<double>(
            kSecondNeighborScale - 1.0f),
        0.0
    };

    double integral = 0.0;
    const int wholeSegments =
        std::min(3, static_cast<int>(
            std::floor(distance)));
    for (int segment = 0;
        segment < wholeSegments; ++segment)
    {
        integral +=
            (growth[segment] +
                growth[segment + 1]) *
            0.5;
    }

    if (wholeSegments < 3 &&
        distance > wholeSegments)
    {
        const double progress =
            distance - wholeSegments;
        const double smoothStepIntegral =
            progress * progress * progress -
            0.5 * progress * progress *
                progress * progress;
        integral += growth[wholeSegments] *
            progress +
            (growth[wholeSegments + 1] -
                growth[wholeSegments]) *
            smoothStepIntegral;
    }
    return integral * ScaleGrowthMultiplier(focusScale);
}

int AxisShiftForDistance(
    int centerDistance, int itemPitch, int baseIconSize,
    float focusScale)
{
    if (centerDistance == 0)
        return 0;

    const double distanceInItems =
        static_cast<double>(
            std::abs(centerDistance)) /
        static_cast<double>(
            std::max(1, itemPitch));
    const int magnitude = static_cast<int>(
        std::lround(
            std::max(1, baseIconSize) *
            IntegratedGrowthInItems(
                distanceInItems, focusScale)));
    return centerDistance < 0 ? -magnitude : magnitude;
}

int MaximumAxisShift(
    int baseIconSize, float focusScale)
{
    return AxisShiftForDistance(3, 1, baseIconSize, focusScale);
}

int SingleFocusAxisShift(
    int centerDistanceFromFocus, int baseIconSize, float focusScale)
{
    if (centerDistanceFromFocus == 0)
        return 0;
    const int growth = GrowthForScale(focusScale, baseIconSize);
    return centerDistanceFromFocus < 0
        ? -(growth / 2) : growth - growth / 2;
}

int IslandAxisShift(
    int effect, int baseCenter, int focusCenter, int pointerAxis,
    int itemPitch, int baseIconSize, float focusScale)
{
    if (effect == 0)
        return 0;
    if (effect == 1)
        return SingleFocusAxisShift(
            baseCenter - focusCenter, baseIconSize, focusScale);
    return AxisShiftForDistance(
        baseCenter - pointerAxis, itemPitch, baseIconSize, focusScale);
}

static int PackedAxisShift(size_t count, size_t index, bool towardPositiveAxis,
    const auto& growthAt)
{
    if (index >= count) return 0;
    const int currentGrowth = growthAt(index);
    if (towardPositiveAxis)
    {
        int previousGrowth = 0;
        for (size_t candidate = 0; candidate < index; ++candidate)
            previousGrowth += growthAt(candidate);
        return previousGrowth + currentGrowth / 2;
    }

    int followingGrowth = 0;
    for (size_t candidate = index + 1; candidate < count; ++candidate)
    {
        followingGrowth += growthAt(candidate);
    }
    return -(followingGrowth +
        (currentGrowth - currentGrowth / 2));
}

int PackedAxisShift(
    const std::vector<float>& scales, size_t index,
    int baseIconSize, bool towardPositiveAxis)
{
    return PackedAxisShift(scales.size(), index, towardPositiveAxis,
        [&](size_t candidate) { return GrowthForScale(scales[candidate], baseIconSize); });
}

int PackedAxisShift(std::span<const int> growth, size_t index, bool towardPositiveAxis)
{
    return PackedAxisShift(growth.size(), index, towardPositiveAxis,
        [&](size_t candidate) { return growth[candidate]; });
}

RECT MagnifyRect(
    RECT base, DockPosition position, float scale, int baseIconSize,
    int axisShift, bool centered, int axisGrowth)
{
    const bool vertical = position == DockPosition::Left ||
        position == DockPosition::Right;
    OffsetRect(&base, vertical ? 0 : axisShift,
        vertical ? axisShift : 0);

    const int growth = GrowthForScale(scale, baseIconSize);
    if (growth == 0)
        return base;

    if (axisGrowth < 0) axisGrowth = growth;
    const int leadingGrowth = axisGrowth / 2;
    const int trailingGrowth = axisGrowth - leadingGrowth;
    if (centered)
    {
        const int crossLeading = growth / 2;
        const int crossTrailing = growth - crossLeading;
        base.left -= vertical ? crossLeading : leadingGrowth;
        base.right += vertical ? crossTrailing : trailingGrowth;
        base.top -= vertical ? leadingGrowth : crossLeading;
        base.bottom += vertical ? trailingGrowth : crossTrailing;
        return base;
    }
    switch (position)
    {
    case DockPosition::Top:
        base.left -= leadingGrowth;
        base.right += trailingGrowth;
        base.bottom += growth;
        break;
    case DockPosition::Left:
        base.top -= leadingGrowth;
        base.bottom += trailingGrowth;
        base.right += growth;
        break;
    case DockPosition::Right:
        base.top -= leadingGrowth;
        base.bottom += trailingGrowth;
        base.left -= growth;
        break;
    case DockPosition::Bottom:
    default:
        base.left -= leadingGrowth;
        base.right += trailingGrowth;
        base.top -= growth;
        break;
    }
    return base;
}

int IconSizeForVisualRect(const RECT& base, const RECT& visual, int baseIconSize)
{
    const LONG growth = std::max(0L, std::min(
        (visual.right - visual.left) - (base.right - base.left),
        (visual.bottom - visual.top) - (base.bottom - base.top)));
    return std::max(1, baseIconSize + static_cast<int>(growth));
}

RECT AnchorTooltipBounds(
    const RECT& visualBounds, DockPosition position,
    int tooltipWidth, int tooltipHeight, int gap)
{
    tooltipWidth = std::max(0, tooltipWidth);
    tooltipHeight = std::max(0, tooltipHeight);
    gap = std::max(0, gap);

    RECT tooltip{};
    switch (position)
    {
    case DockPosition::Top:
        tooltip.left =
            (visualBounds.left + visualBounds.right -
                tooltipWidth) / 2;
        tooltip.top = visualBounds.bottom + gap;
        break;
    case DockPosition::Left:
        tooltip.left = visualBounds.right + gap;
        tooltip.top =
            (visualBounds.top + visualBounds.bottom -
                tooltipHeight) / 2;
        break;
    case DockPosition::Right:
        tooltip.left =
            visualBounds.left - gap - tooltipWidth;
        tooltip.top =
            (visualBounds.top + visualBounds.bottom -
                tooltipHeight) / 2;
        break;
    case DockPosition::Bottom:
    default:
        tooltip.left =
            (visualBounds.left + visualBounds.right -
                tooltipWidth) / 2;
        tooltip.top =
            visualBounds.top - gap - tooltipHeight;
        break;
    }
    tooltip.right = tooltip.left + tooltipWidth;
    tooltip.bottom = tooltip.top + tooltipHeight;
    return tooltip;
}

RECT ExpandInteractionBounds(
    RECT bounds, DockPosition position, int baseIconSize,
    float focusScale, bool centered)
{
    const int growth = GrowthForScale(focusScale, baseIconSize);
    if (growth == 0)
        return bounds;
    const int axisPadding = std::max(1,
        MaximumAxisShift(baseIconSize, focusScale) +
        (growth + 1) / 2);
    if (centered)
    {
        const bool vertical = position == DockPosition::Left || position == DockPosition::Right;
        bounds.left -= vertical ? growth / 2 : axisPadding;
        bounds.right += vertical ? growth - growth / 2 : axisPadding;
        bounds.top -= vertical ? axisPadding : growth / 2;
        bounds.bottom += vertical ? axisPadding : growth - growth / 2;
        return bounds;
    }
    switch (position)
    {
    case DockPosition::Top:
        bounds.left -= axisPadding;
        bounds.right += axisPadding;
        bounds.bottom += growth;
        break;
    case DockPosition::Left:
        bounds.top -= axisPadding;
        bounds.bottom += axisPadding;
        bounds.right += growth;
        break;
    case DockPosition::Right:
        bounds.top -= axisPadding;
        bounds.bottom += axisPadding;
        bounds.left -= growth;
        break;
    case DockPosition::Bottom:
    default:
        bounds.left -= axisPadding;
        bounds.right += axisPadding;
        bounds.top -= growth;
        break;
    }
    return bounds;
}

RECT ExpandPerpendicularBounds(
    RECT bounds, DockPosition position, int baseIconSize,
    float focusScale, bool centered)
{
    const int growth = GrowthForScale(focusScale, baseIconSize);
    if (centered)
    {
        const bool vertical = position == DockPosition::Left || position == DockPosition::Right;
        if (vertical) { bounds.left -= growth / 2; bounds.right += growth - growth / 2; }
        else { bounds.top -= growth / 2; bounds.bottom += growth - growth / 2; }
        return bounds;
    }
    switch (position)
    {
    case DockPosition::Top:
        bounds.bottom += growth;
        break;
    case DockPosition::Left:
        bounds.right += growth;
        break;
    case DockPosition::Right:
        bounds.left -= growth;
        break;
    case DockPosition::Bottom:
    default:
        bounds.top -= growth;
        break;
    }
    return bounds;
}

RECT ExpandSeparatorHoverBounds(
    RECT bounds, DockPosition position, int baseIconSize,
    float focusScale)
{
    return ExpandPerpendicularBounds(
        bounds, position, baseIconSize, focusScale);
}

RECT ResolveFocusInteractionBounds(
    RECT bounds, DockPosition position, int baseIconSize,
    bool magnificationActive, float focusScale)
{
    return magnificationActive
        ? ExpandSeparatorHoverBounds(
            bounds, position, baseIconSize, focusScale)
        : bounds;
}

RECT FitOverflowViewportToFixedVisuals(
    RECT viewport, DockPosition position,
    const RECT& leadingVisual, const RECT& trailingVisual,
    int separatorGap)
{
    const int gap = std::max(0, separatorGap);
    const bool vertical = position == DockPosition::Left ||
        position == DockPosition::Right;
    if (vertical)
    {
        if (!IsRectEmpty(&leadingVisual))
            viewport.top = std::max(
                viewport.top, leadingVisual.bottom + gap);
        if (!IsRectEmpty(&trailingVisual))
            viewport.bottom = std::min(
                viewport.bottom, trailingVisual.top - gap);
        viewport.bottom = std::max(
            viewport.top, viewport.bottom);
    }
    else
    {
        if (!IsRectEmpty(&leadingVisual))
            viewport.left = std::max(
                viewport.left, leadingVisual.right + gap);
        if (!IsRectEmpty(&trailingVisual))
            viewport.right = std::min(
                viewport.right, trailingVisual.left - gap);
        viewport.right = std::max(
            viewport.left, viewport.right);
    }
    return viewport;
}

RECT MoveOverflowViewportWithScrollableVisuals(
    RECT viewport, DockPosition position,
    const RECT& firstBase, const RECT& firstVisual,
    const RECT& lastBase, const RECT& lastVisual)
{
    if (IsRectEmpty(&firstBase) ||
        IsRectEmpty(&firstVisual) ||
        IsRectEmpty(&lastBase) ||
        IsRectEmpty(&lastVisual))
    {
        return viewport;
    }

    const bool vertical = position == DockPosition::Left ||
        position == DockPosition::Right;
    if (vertical)
    {
        viewport.top += firstVisual.top - firstBase.top;
        viewport.bottom += lastVisual.bottom - lastBase.bottom;
        viewport.bottom = std::max(
            viewport.top, viewport.bottom);
    }
    else
    {
        viewport.left += firstVisual.left - firstBase.left;
        viewport.right += lastVisual.right - lastBase.right;
        viewport.right = std::max(
            viewport.left, viewport.right);
    }
    return viewport;
}

RECT ClipPanelToWorkArea(RECT panel, RECT workArea)
{
    RECT clipped{};
    return IntersectRect(&clipped, &panel, &workArea) ? clipped : panel;
}

RECT ExtendPanelAlongDockAxis(
    RECT panel, const RECT& visualElement, DockPosition position,
    int axisMargin)
{
    const int margin = std::max(0, axisMargin);
    const bool vertical = position == DockPosition::Left ||
        position == DockPosition::Right;
    if (vertical)
    {
        panel.top = std::min(panel.top, visualElement.top - margin);
        panel.bottom = std::max(panel.bottom, visualElement.bottom + margin);
    }
    else
    {
        panel.left = std::min(panel.left, visualElement.left - margin);
        panel.right = std::max(panel.right, visualElement.right + margin);
    }
    return panel;
}

void HoverEntryAnimation::SetHovered(bool hovered, double now, double durationScale, bool easeOut)
{
    if (!hovered && !easeOut)
    {
        *this = {};
        return;
    }
    if (hovered_ == hovered) return;
    Advance(now);
    hovered_ = hovered;
    started_ = now;
    from_ = progress_;
    const float target = hovered_ ? 1.0f : 0.0f;
    const double duration = hovered ? kDurationMilliseconds : kExitDurationMilliseconds;
    duration_ = duration * std::max(0.01, durationScale) * std::abs(target - from_);
}

bool HoverEntryAnimation::IsAnimating() const
{ return progress_ != (hovered_ ? 1.0f : 0.0f); }

void HoverEntryAnimation::Advance(double now)
{
    if (!IsAnimating()) return;
    const float amount = static_cast<float>(std::clamp((now - started_) / duration_, 0.0, 1.0));
    const float next = std::lerp(from_, hovered_ ? 1.0f : 0.0f, amount);
    progress_ = hovered_ ? std::max(progress_, next) : std::min(progress_, next);
}

float HoverEntryAnimation::FocusScale(float maximumScale) const
{
    return InterpolateScale(1.0f, maximumScale, progress_);
}

void SingleFocusAnimation::SetTarget(RECT target, double now, double durationScale, int pointerAxis)
{
    if (!IsRectEmpty(&target)) pointerAxis_ = pointerAxis;
    if (EqualRect(&target, &requested_)) return;
    Advance(now);
    requested_ = target;
    const double speed = std::isfinite(durationScale) ? std::max(0.01, durationScale) : 1.0;
    if (!IsRectEmpty(&target))
    {
        current_ = target;
        if (animating_ && to_ == 1.0f) return;
    }
    Begin(IsRectEmpty(&target) ? 0.0f : 1.0f, now, kDurationMilliseconds * speed);
}

void SingleFocusAnimation::Advance(double now)
{
    if (!animating_) return;
    const float progress = static_cast<float>(std::clamp((now - started_) / duration_, 0.0, 1.0));
    amount_ = InterpolateScale(from_, to_, progress);
    if (progress < 1.0f) return;
    animating_ = false;
    if (to_ == 0.0f)
        current_ = requested_;
}

bool SingleFocusAnimation::IsAnimating() const
{ return animating_; }

const RECT& SingleFocusAnimation::CurrentRect() const
{ return current_; }

int SingleFocusAnimation::PointerAxis() const
{ return pointerAxis_; }

float SingleFocusAnimation::Scale() const
{ return 1.0f + (kSingleFocusScale - 1.0f) * amount_; }

void SingleFocusAnimation::Begin(float to, double now, double duration)
{
    from_ = amount_; to_ = to; started_ = now; duration_ = duration;
    animating_ = from_ != to_;
}

int SingleFocusGeometry::Center(const RECT& rect) const
{ return vertical ? (rect.top + rect.bottom) / 2 : (rect.left + rect.right) / 2; }

int SingleFocusGeometry::GrowthFor(const RECT& rect) const
{
    if (!IsRectEmpty(&leading) && EqualRect(&rect, &leading)) return leadingGrowth;
    if (!IsRectEmpty(&trailing) && EqualRect(&rect, &trailing)) return trailingGrowth;
    return 0;
}

float SingleFocusGeometry::ScaleFor(const RECT& rect, int baseIconSize) const
{ return 1.0f + static_cast<float>(GrowthFor(rect)) / std::max(1, baseIconSize); }

int SingleFocusGeometry::AxisShiftFor(const RECT& rect) const
{
    int precedingGrowth = 0;
    const int center = Center(rect);
    if (!IsRectEmpty(&leading) && center > Center(leading)) precedingGrowth += leadingGrowth;
    if (!IsRectEmpty(&trailing) && center > Center(trailing)) precedingGrowth += trailingGrowth;
    return precedingGrowth + GrowthFor(rect) / 2 - (leadingGrowth + trailingGrowth) / 2;
}
}
