#include "dock_magnification.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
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
    float start, end, visibleStart, visibleEnd;
    size_t index;
    float endShift = 0.f;
    float balancedEndShift = 0.f;
};

float WaveBodyWidth(const TrackCell& cell, const VariableTrackOptions& options)
{
    return std::max(static_cast<float>(options.iconSize), cell.visibleEnd - cell.visibleStart);
}

constexpr float kWaveReach = 2.4f;
constexpr float kWaveAngle = std::numbers::pi_v<float> / (2.f * kWaveReach);

float CompactWaveKernel(float distance)
{
    const float t = distance / kWaveReach;
    const float weight = std::max(0.f, 1.f - t * t);
    return weight * weight;
}

class CompactWaveShares
{
public:
    CompactWaveShares(std::span<const TrackCell> cells, const VariableTrackOptions& options, float location)
    {
        location = std::clamp(location, 0.f, static_cast<float>(cells.size() - 1));
        first_ = std::max(0, static_cast<int>(std::ceil(location - kWaveReach)));
        last_ = std::min(static_cast<int>(cells.size()),
            static_cast<int>(std::floor(location + kWaveReach)) + 1);
        for (int i = first_; i < last_; ++i)
        {
            const auto index = static_cast<size_t>(i - first_);
            prefix_[index + 1] = prefix_[index] +
                WaveBodyWidth(cells[static_cast<size_t>(i)], options) *
                CompactWaveKernel(static_cast<float>(i) - location);
        }
    }

    float Before(size_t boundary) const
    {
        const auto index = std::clamp(static_cast<int>(boundary), first_, last_) - first_;
        return prefix_[index] / prefix_[last_ - first_];
    }

private:
    // A radius of 2.4 covers at most five cells.
    std::array<float, 6> prefix_{};
    int first_ = 0, last_ = 0;
};

constexpr double kLegacyPeak = kFocusScale - 1.f;
constexpr double kLegacyShoulder = kFirstNeighborScale - 1.f;
constexpr double kLegacyTail = kSecondNeighborScale - 1.f;
constexpr double kLegacyShoulderRatio = kLegacyShoulder / kLegacyPeak;
constexpr std::array kLegacyGains{kLegacyPeak, kLegacyShoulder, kLegacyTail};
constexpr std::array kLegacyTotals{0., kLegacyPeak, kLegacyPeak + kLegacyShoulder,
    kLegacyPeak + 2 * kLegacyShoulder, kLegacyPeak + 2 * kLegacyShoulder + kLegacyTail,
    kLegacyPeak + 2 * (kLegacyShoulder + kLegacyTail)};

struct WaveProfile
{
    size_t first, last;
    std::array<float, 6> prefix{};

    float Before(size_t boundary) const
    {
        return prefix[std::clamp(boundary, first, last) - first];
    }
};

struct WaveConstraint
{
    struct Term { size_t index; double coefficient; };
    std::array<Term, 10> terms{};
    size_t count = 0;
    double limit = 0., norm = 0.;
    bool equality = false;

    double Project(std::span<double> shares) const
    {
        double error = -limit;
        for (size_t i = 0; i < count; ++i)
            error += terms[i].coefficient * shares[terms[i].index];
        if (!equality && error <= 0.) return 0.;
        const double step = error / norm;
        for (size_t i = 0; i < count; ++i)
            shares[terms[i].index] -= step * terms[i].coefficient;
        return std::abs(error);
    }
};

class LegacyWaveProfiles
{
public:
    bool Resolve(std::span<const TrackCell> cells, const VariableTrackOptions& options)
    {
        const auto width = [&](const TrackCell& cell) { return WaveBodyWidth(cell, options); };
        if (icon_ != options.iconSize || !std::ranges::equal(cells, widths_, {}, width))
        {
            icon_ = options.iconSize;
            widths_.clear();
            for (const auto& cell : cells) widths_.push_back(width(cell));
            ready_ = Fit();
        }
        return ready_;
    }

    float Before(float location, size_t boundary) const
    {
        location = std::clamp(location, 0.f, static_cast<float>(profiles_.size() - 1));
        const auto first = static_cast<size_t>(location);
        const auto second = std::min(first + 1, profiles_.size() - 1);
        if (first == second) return profiles_[first].Before(boundary);
        const float progress = location - static_cast<float>(first);
        const float middle = handoffMix_[first];
        const float tangent = 3.f * middle * (1.f - middle);
        const bool after = progress >= .5f;
        const float phase = after ? 2.f * progress - 1.f : 2.f * progress;
        const float rest = 1.f - phase;
        // Meet at equal height with a shared tangent. Symmetric profiles still
        // use the original SmoothStep as the pointer crosses their boundary.
        const float blend = after
            ? std::lerp(middle, 1.f, SmoothStep(phase)) + tangent * phase * rest * rest
            : middle * SmoothStep(phase) - tangent * phase * phase * rest;
        return std::lerp(profiles_[first].Before(boundary), profiles_[second].Before(boundary), blend);
    }

private:
    bool Fit()
    {
        constexpr size_t cellsPerProfile = 5;
        constexpr double tolerance = 1.e-9;
        const size_t count = widths_.size();
        const double budget = kLegacyTotals[std::min(count, cellsPerProfile)];
        profiles_.clear();
        handoffMix_.clear();
        for (size_t focus = 0; focus < count; ++focus)
            profiles_.push_back({focus < 2 ? 0 : focus - 2, std::min(count, focus + 3)});

        std::vector<double> shares(count * cellsPerProfile);
        std::vector<bool> fixed(shares.size(), false);
        const auto index = [&](size_t focus, size_t cell) {
            return focus * cellsPerProfile + cell - profiles_[focus].first;
        };
        const auto relativeWidth = [&](size_t cell) { return static_cast<double>(widths_[cell]) / icon_; };
        const auto growth = [](size_t focus, size_t cell) {
            return kLegacyGains[std::max(cell, focus) - std::min(cell, focus)];
        };

        for (size_t focus = 0; focus < count; ++focus)
        {
            const auto first = profiles_[focus].first, last = profiles_[focus].last;
            const double body = relativeWidth(focus);
            double shoulderWidth = 0.;
            // A wide title shares its available growth with its immediate neighbours.
            if (body > 1.)
            {
                if (focus > 0) shoulderWidth += relativeWidth(focus - 1);
                if (focus + 1 < count) shoulderWidth += relativeWidth(focus + 1);
            }
            const double peak = std::min(kLegacyPeak * body / budget,
                body / (body + kLegacyShoulderRatio * shoulderWidth));
            const bool shortRun = last - first == cellsPerProfile &&
                std::all_of(widths_.begin() + first, widths_.begin() + last,
                    [&](float value) { return value == static_cast<float>(icon_); });
            if (shortRun || peak == 1.)
            {
                for (size_t cell = first; cell < last; ++cell)
                {
                    const auto i = index(focus, cell);
                    shares[i] = shortRun ? growth(focus, cell) / budget : (cell == focus ? 1. : 0.);
                    fixed[i] = true;
                }
                continue;
            }

            // Start with the old shoulders. Narrow them when wider cards use more of the
            // width budget, then fit the neighbouring profiles to the same boundaries.
            const auto weight = [&](size_t cell, double power) {
                return relativeWidth(cell) * std::pow(growth(focus, cell) / kLegacyPeak, power);
            };
            const auto mass = [&](double power) {
                double total = 0.;
                for (size_t cell = first; cell < last; ++cell) total += weight(cell, power);
                return total;
            };
            double low = .1, high = 24.;
            for (int step = 0; step < 16; ++step)
            {
                const double middle = std::midpoint(low, high);
                if (mass(middle) > budget / kLegacyPeak) low = middle;
                else high = middle;
            }
            const double power = std::midpoint(low, high), total = mass(power);
            for (size_t cell = first; cell < last; ++cell)
                shares[index(focus, cell)] = weight(cell, power) / total;
            shares[index(focus, focus)] = peak;
            fixed[index(focus, focus)] = true;
        }

        std::vector<WaveConstraint> constraints;
        constraints.reserve(count * 17);
        bool valid = true;
        const auto addTerm = [&](WaveConstraint& constraint, size_t i, double coefficient) {
            if (fixed[i]) constraint.limit -= coefficient * shares[i];
            else
            {
                constraint.terms[constraint.count++] = {i, coefficient};
                constraint.norm += coefficient * coefficient;
            }
        };
        const auto addConstraint = [&](const WaveConstraint& constraint) {
            if (constraint.count) constraints.push_back(constraint);
            else if ((constraint.equality ? std::abs(constraint.limit) : -constraint.limit) > tolerance)
                valid = false;
        };
        for (size_t focus = 0; focus < count; ++focus)
        {
            const auto first = profiles_[focus].first, last = profiles_[focus].last;
            WaveConstraint total{.limit = 1., .equality = true};
            for (size_t cell = first; cell < last; ++cell)
            {
                const auto i = index(focus, cell);
                addTerm(total, i, 1.);

                WaveConstraint positive;
                addTerm(positive, i, -1.);
                addConstraint(positive);
                if (cell == focus) continue;
                const size_t closer = cell < focus ? cell + 1 : cell - 1;
                WaveConstraint shoulder;
                addTerm(shoulder, i, 1. / relativeWidth(cell));
                addTerm(shoulder, index(focus, closer), -1. / relativeWidth(closer));
                addConstraint(shoulder);
                if (closer == focus && relativeWidth(focus) > 1.)
                {
                    WaveConstraint visibleShoulder;
                    addTerm(visibleShoulder, index(focus, focus), kLegacyShoulderRatio / relativeWidth(focus));
                    addTerm(visibleShoulder, i, -1. / relativeWidth(cell));
                    addConstraint(visibleShoulder);
                }
            }
            addConstraint(total);

            if (focus == 0) continue;
            const auto previous = focus - 1;
            // Each shared edge can move in only one direction while focus moves right.
            for (size_t boundary = std::max<size_t>(1, first); boundary < std::min(count, last); ++boundary)
            {
                WaveConstraint edge;
                for (size_t cell = first; cell < boundary; ++cell)
                    addTerm(edge, index(focus, cell), 1.);
                for (size_t cell = profiles_[previous].first; cell < std::min(boundary, profiles_[previous].last); ++cell)
                    addTerm(edge, index(previous, cell), -1.);
                addConstraint(edge);
            }
        }
        if (!valid) return false;

        // Each projection touches only neighbouring shares. Pinned peaks eliminate
        // most constraints in ordinary runs and in the middle of broad titles.
        for (int pass = 0; pass < 512; ++pass)
        {
            double error = 0.;
            for (const auto& constraint : constraints)
                error = std::max(error, constraint.Project(shares));
            if (error > tolerance) continue;
            for (size_t focus = 0; focus < count; ++focus)
            {
                auto& profile = profiles_[focus];
                double prefix = 0.;
                for (size_t cell = profile.first; cell < profile.last; ++cell)
                {
                    prefix += std::max(0., shares[index(focus, cell)]);
                    const size_t boundary = cell + 1;
                    float value = static_cast<float>(std::clamp(prefix, 0., 1.));
                    if (focus > 0) value = std::min(value, profiles_[focus - 1].Before(boundary));
                    profile.prefix[boundary - profile.first] = value;
                }
                profile.prefix[profile.last - profile.first] = 1.f;
            }
            const auto height = [&](size_t focus, size_t cell) {
                const auto& profile = profiles_[focus];
                return (profile.Before(cell + 1) - profile.Before(cell)) / widths_[cell];
            };
            for (size_t right = 1; right < count; ++right)
            {
                const size_t left = right - 1;
                const float leftLead = std::max(0.f, height(left, left) - height(left, right));
                const float rightLead = std::max(0.f, height(right, right) - height(right, left));
                const float difference = leftLead + rightLead;
                handoffMix_.push_back(difference > 0.f ? leftLead / difference : .5f);
            }
            return true;
        }
        return false;
    }

    int icon_ = 0;
    bool ready_ = false;
    std::vector<float> widths_;
    std::vector<WaveProfile> profiles_;
    std::vector<float> handoffMix_;
};

void PaintCompactWave(std::span<const TrackCell> cells, const VariableTrackOptions& options,
    bool vertical, std::span<RECT> output)
{
    const float peak = std::max(options.maximumScale, options.scale) - 1.f;
    const float strength = std::clamp((options.scale - 1.f) / peak, 0.f, 1.f);
    const float leadingRoom = std::max(0.f, cells.front().start - options.safeStart);
    const float trailingRoom = std::max(0.f, options.safeEnd - cells.back().end);
    const size_t count = cells.size();
    const float icon = static_cast<float>(options.iconSize);

    thread_local LegacyWaveProfiles profiles;
    const bool legacy = profiles.Resolve(cells, options);
    const auto shareAt = [&](float location, size_t boundary) {
        return legacy ? profiles.Before(location, boundary) :
            CompactWaveShares(cells, options, location).Before(boundary);
    };
    float widthPerPeak = static_cast<float>(kLegacyTotals[std::min<size_t>(count, 5)] / kLegacyPeak);
    if (!legacy)
    {
        widthPerPeak = 0.f;
        for (size_t i = 0; i < std::min(count, size_t{3}); ++i)
            widthPerPeak += CompactWaveKernel(static_cast<float>(i));
    }
    float budget = std::min(icon * peak * widthPerPeak, leadingRoom + trailingRoom);

    const auto edge = [&](size_t i) {
        if (i == 0) return cells.front().start;
        if (i == count) return cells.back().end;
        return std::midpoint(cells[i - 1].end, cells[i].start);
    };
    // Calculate the screen coordinate of each handoff with the wave centered
    // on that handoff. A shared budget keeps their order even with wide titles.
    std::vector<float> handoffShares(count + 1);
    for (size_t i = 0; i <= count; ++i)
    {
        handoffShares[i] = shareAt(static_cast<float>(i) - .5f, i);
        if (i > 0 && handoffShares[i - 1] > handoffShares[i])
        {
            const float span = edge(i) - edge(i - 1);
            // A short card between broad titles needs room to transfer the
            // wave. Merely ordering the handoffs can leave a one-pixel span.
            const float travel = .5f * std::min(icon, span);
            budget = std::min(budget, std::max(0.f, span - travel) /
                (handoffShares[i - 1] - handoffShares[i]));
        }
    }

    float preferredLeading = budget / 2.f;
    float lowerLeading = 0.f, upperLeading = leadingRoom;
    if (!IsRectEmpty(&options.entryCell))
    {
        const float start = static_cast<float>(vertical ? options.entryCell.top : options.entryCell.left);
        const float end = static_cast<float>(vertical ? options.entryCell.bottom : options.entryCell.right);
        const auto entry = std::ranges::find_if(cells, [&](const TrackCell& cell) {
            return cell.start == start && cell.end == end;
        });
        if (entry != cells.end() && options.entryPointer >= start && options.entryPointer < end)
        {
            const size_t i = static_cast<size_t>(entry - cells.begin());
            const float left = options.entryPointer - start;
            const float right = end - 1.f - options.entryPointer;
            if (handoffShares[i] > 0.f)
                budget = std::min(budget, (leadingRoom + left) / handoffShares[i]);
            if (handoffShares[i + 1] < 1.f)
                budget = std::min(budget, (trailingRoom + right) / (1.f - handoffShares[i + 1]));
            const float fraction = left / (end - start);
            const float location = static_cast<float>(i) + fraction - .5f;
            preferredLeading = budget * std::lerp(shareAt(location, i), shareAt(location, i + 1), fraction);
            lowerLeading = std::max(0.f, budget * handoffShares[i] - left);
            upperLeading = std::min(leadingRoom, budget * handoffShares[i + 1] + right);
        }
    }

    lowerLeading = std::max(lowerLeading, budget - trailingRoom);
    upperLeading = std::min(upperLeading, budget);
    const float leading = strength * std::clamp(preferredLeading, lowerLeading, std::max(lowerLeading, upperLeading));
    budget *= strength;
    const auto handoff = [&](size_t i) { return edge(i) - leading + budget * handoffShares[i]; };
    size_t peakIndex = 0;
    while (peakIndex + 1 < count && options.pointer >= handoff(peakIndex + 1))
        ++peakIndex;
    const float focus = static_cast<float>(peakIndex);
    const float left = handoff(peakIndex), right = handoff(peakIndex + 1);
    const auto& cell = cells[peakIndex];
    const float restCenter = std::midpoint(cell.start, cell.end);
    const float centerShift = budget * std::midpoint(shareAt(focus, peakIndex), shareAt(focus, peakIndex + 1));
    const float inset = (right - left) * .25f;
    const float center = std::clamp(restCenter - leading + centerShift, left + inset, right - inset);
    const float location = options.pointer < center
        ? focus - .5f * std::clamp((center - options.pointer) / std::max(.001f, center - left), 0.f, 1.f)
        : focus + .5f * std::clamp((options.pointer - center) / std::max(.001f, right - center), 0.f, 1.f);

    // One rounded coordinate for each shared gap. Resolve the vertical growth
    // from the unrounded scale, then keep pixel rounding from shifting the
    // calibrated crest into the neighbouring hit region.
    std::vector<LONG> growth(count);
    LONG startShift = std::lround(-leading);
    float previousShare = 0.f;
    for (size_t i = 0; i < count; ++i)
    {
        const float share = shareAt(location, i + 1);
        const LONG endShift = std::lround(-leading + budget * share);
        auto& rect = output[cells[i].index];
        if (vertical) { rect.top += startShift; rect.bottom += endShift; }
        else { rect.left += startShift; rect.right += endShift; }
        growth[i] = std::clamp(std::lround(budget * (share - previousShare) *
            icon / WaveBodyWidth(cells[i], options)), 0L, endShift - startShift);
        previousShare = share;
        startShift = endShift;
    }
    const size_t crest = legacy ? peakIndex :
        static_cast<size_t>(std::ranges::max_element(growth) - growth.begin());
    for (size_t i = crest; i > 0; --i)
        growth[i - 1] = std::min(growth[i - 1], growth[i]);
    for (size_t i = crest + 1; i < count; ++i)
        growth[i] = std::min(growth[i], growth[i - 1]);
    for (size_t i = 0; i < count; ++i)
    {
        auto& rect = output[cells[i].index];
        switch (options.position)
        {
        case DockPosition::Left: rect.right += growth[i]; break;
        case DockPosition::Right: rect.left -= growth[i]; break;
        case DockPosition::Top: rect.bottom += growth[i]; break;
        case DockPosition::Bottom: rect.top -= growth[i]; break;
        }
    }
}

float WavePush(float iconSize)
{
    return iconSize / (2.f * std::sin(kWaveAngle * .5f));
}

class WaveTrack
{
public:
    WaveTrack(std::span<const TrackCell> cells, const VariableTrackOptions& options)
        : cells_(cells), options_(options), push_(WavePush(static_cast<float>(options.iconSize))),
          minimum_(std::min(0.f, options.safeStart - cells.front().start)),
          maximum_(std::max(0.f, options.safeEnd - cells.back().end)),
          limitStart_(!options.scrolls || options.atScrollStart),
          limitEnd_(!options.scrolls || options.atScrollEnd)
    {
        extraPrefix_.reserve(cells.size() + 1);
        extraPrefix_.push_back(0.f);
        for (const auto& cell : cells)
            extraPrefix_.push_back(extraPrefix_.back() + WaveBodyWidth(cell, options) - options.iconSize);
        if (options.separateLane || IsRectEmpty(&options.entryCell)) return;
        const bool vertical = options.position == DockPosition::Left || options.position == DockPosition::Right;
        const float start = static_cast<float>(vertical ? options.entryCell.top : options.entryCell.left);
        const float end = static_cast<float>(vertical ? options.entryCell.bottom : options.entryCell.right);
        if (options.entryPointer < start || options.entryPointer >= end) return;
        const auto anchor = std::ranges::find_if(cells, [&](const TrackCell& cell) {
            return cell.start == start && cell.end == end;
        });
        if (anchor == cells.end()) return;
        const size_t index = static_cast<size_t>(anchor - cells.begin());
        const float location = static_cast<float>(index);
        const float fraction = (options.entryPointer - start) / (end - start);
        entryIndex_ = index;
        // One origin for the whole hover session. At entry the occupied
        // fraction of the target is the preferred reference.
        entryStartShift_ = Boundary(location, index);
        entryEndShift_ = Boundary(location, index + 1);
        entryBias_ = -std::lerp(entryStartShift_, entryEndShift_, fraction);
    }

    void Paint(bool vertical, std::span<RECT> output) const
    {
        const float peakGain = std::max(options_.maximumScale, options_.scale) - 1.f;
        float strength = (options_.scale - 1.f) / peakGain;
        if (options_.scrolls)
        {
            // The full wave shifts the scroll lane even after all its icons
            // flatten. Release that shift as the pointer leaves the viewport.
            const float distance = std::max(options_.safeStart - options_.pointer,
                options_.pointer - options_.safeEnd);
            strength *= 1.f - SmoothStep(distance / options_.pitch);
        }
        else if (options_.separateLane && options_.waveAnchor == WaveTrackAnchor::Pointer)
        {
            const float distance = std::max(cells_.front().start - options_.pointer, options_.pointer - cells_.back().end);
            strength *= 1.f - SmoothStep(distance / (options_.pitch * kWaveReach));
        }
        if (strength <= 0.f) return;
        const float location = PointerLocation(peakGain);
        const auto pose = Fit(location, peakGain);
        const float gain = strength * pose.gain;
        const float offset = strength * pose.offset;
        LONG startShift = std::lround(offset + gain * Boundary(location, 0));
        for (size_t i = 0; i < cells_.size(); ++i)
        {
            // One rounded displacement per gap preserves spacing and the
            // direction of travel even at fractional pixel boundaries.
            const LONG endShift = std::lround(offset + gain * Boundary(location, i + 1));
            const auto& cell = cells_[i];
            const LONG width = std::max(0L, endShift - startShift);
            const LONG height = WaveBodyWidth(cell, options_) == options_.iconSize ? width :
                std::min(width, std::lround(gain * UnitGrowth(location, i)));
            auto& rect = output[cell.index];
            if (vertical) { rect.top += startShift; rect.bottom += endShift; }
            else { rect.left += startShift; rect.right += endShift; }
            switch (options_.position)
            {
            case DockPosition::Left: rect.right += height; break;
            case DockPosition::Right: rect.left -= height; break;
            case DockPosition::Top: rect.bottom += height; break;
            case DockPosition::Bottom: rect.top -= height; break;
            }
            startShift = endShift;
        }
    }

private:
    float Field(float boundary, float location) const
    {
        return push_ * std::sin(kWaveAngle * std::clamp(boundary - location, -kWaveReach, kWaveReach));
    }

    float UnitGrowth(float location, size_t index) const
    {
        const float middle = static_cast<float>(index);
        return Field(middle + .5f, location) - Field(middle - .5f, location);
    }

    float Boundary(float location, size_t boundary) const
    {
        const int count = static_cast<int>(cells_.size());
        const int passed = std::clamp(static_cast<int>(std::ceil(location)), 0, count);
        // Every crossed title contributes the same offset to both sides once
        // it is outside the wave. Only titles inside the wave change the
        // width between their edges, so evaluating a boundary is bounded.
        float shift = Field(static_cast<float>(boundary) - .5f, location) +
            extraPrefix_.back() * .5f - extraPrefix_[passed];
        const int first = std::max(0, static_cast<int>(std::ceil(location - kWaveReach - .5f)));
        const int last = std::min(count - 1, static_cast<int>(std::floor(location + kWaveReach + .5f)));
        for (int i = first; i <= last; ++i)
        {
            const float title = extraPrefix_[i + 1] - extraPrefix_[i];
            if (title <= 0.f) continue;
            const bool beforeBoundary = static_cast<size_t>(i) < boundary;
            if (beforeBoundary == (i < passed))
            {
                const float extra = title * UnitGrowth(location, static_cast<size_t>(i)) / options_.iconSize;
                shift += beforeBoundary ? extra : -extra;
            }
        }
        return shift;
    }

    struct Pose { float gain, offset; };
    Pose Fit(float location, float gain) const
    {
        if (options_.waveAnchor == WaveTrackAnchor::Pointer && limitStart_ && limitEnd_)
        {
            // Fix the available scale and origin for the full sweep. Fitting
            // each frame separately would move the far ends back and forth.
            const float reach = push_ + extraPrefix_.back() * .5f;
            gain = std::min(gain, (maximum_ - minimum_) / (2.f * reach));
            if (entryIndex_)
            {
                const auto& cell = cells_[*entryIndex_];
                const float left = options_.entryPointer - cell.start;
                const float right = cell.end - 1.f - options_.entryPointer;
                // With a tight work area, let the pointer move within the
                // same target before reducing the wave's peak any further.
                if (reach + entryStartShift_ > 0.f)
                    gain = std::min(gain, (left - minimum_) / (reach + entryStartShift_));
                if (reach - entryEndShift_ > 0.f)
                    gain = std::min(gain, (right + maximum_) / (reach - entryEndShift_));
                const float low = std::max(minimum_ + gain * reach, -right - gain * entryEndShift_);
                const float high = std::min(maximum_ - gain * reach, left - gain * entryStartShift_);
                return {gain, std::clamp(entryBias_ * gain, low, std::max(low, high))};
            }
            const float low = minimum_ + gain * reach;
            return {gain, std::clamp(0.f, low, std::max(low, maximum_ - gain * reach))};
        }

        const float from = Boundary(location, 0);
        const float to = Boundary(location, cells_.size());
        if (limitStart_ && limitEnd_ && from < to)
            gain = std::min(gain, (maximum_ - minimum_) / (to - from));
        float offset = 0.f;
        if (options_.waveAnchor == WaveTrackAnchor::Leading) offset = -from * gain;
        if (options_.waveAnchor == WaveTrackAnchor::Trailing) offset = -to * gain;
        if (limitStart_) offset = std::max(offset, minimum_ - from * gain);
        if (limitEnd_) offset = std::min(offset, maximum_ - to * gain);
        return {gain, offset};
    }

    float PointerLocation(float peakGain) const
    {
        std::vector<float> centers;
        centers.reserve(cells_.size());
        for (size_t i = 0; i < cells_.size(); ++i)
        {
            const auto& cell = cells_[i];
            const float location = static_cast<float>(i);
            const auto pose = Fit(location, peakGain);
            centers.push_back((cell.start + cell.end) * .5f + pose.offset +
                (Boundary(location, i) + Boundary(location, i + 1)) * .5f * pose.gain);
        }
        if (entryIndex_)
        {
            const size_t index = *entryIndex_;
            const float before = index ? centers[index - 1] + 1.f : cells_.front().start;
            const float after = index + 1 < centers.size() ? centers[index + 1] - 1.f : cells_.back().end;
            if (before <= after)
                centers[index] = std::clamp(options_.entryPointer, before, after);
        }

        float axis = options_.pointer;
        for (size_t i = 0; i < cells_.size(); ++i)
        {
            const float width = WaveBodyWidth(cells_[i], options_);
            if (width <= options_.iconSize + 1.f) continue;
            // Use painted centers, keeping adjacent title capture ranges
            // disjoint. This mapping meets raw pointer motion at each edge.
            const float reach = std::min(i ? centers[i] - centers[i - 1] : width,
                i + 1 < centers.size() ? centers[i + 1] - centers[i] : width);
            const float half = .5f * std::min(width * (1.f + peakGain), .98f * reach);
            const float distance = std::abs(axis - centers[i]);
            if (distance >= half) continue;
            const float rest = .42f * half;
            const float t = std::max(0.f, (distance - rest) / (half - rest));
            axis = centers[i] + std::copysign(t * t *
                (half * (3.f - 2.f * t) + (half - rest) * (t - 1.f)), axis - centers[i]);
            break;
        }
        if (axis < centers.front())
        {
            // Fixed Files grow toward the application viewport. Their
            // exposed leading half must remain part of the hover handoff.
            const float reach = options_.waveAnchor == WaveTrackAnchor::Trailing
                ? options_.iconSize * peakGain * .5f : 0.f;
            return std::min(0.f, (axis - centers.front() + reach) / options_.pitch);
        }
        for (size_t i = 1; i < centers.size(); ++i)
            if (axis < centers[i])
                return static_cast<float>(i - 1) + (axis - centers[i - 1]) / std::max(1.f, centers[i] - centers[i - 1]);
        return static_cast<float>(centers.size() - 1) + (axis - centers.back()) / options_.pitch;
    }

    std::span<const TrackCell> cells_;
    const VariableTrackOptions& options_;
    const float push_, minimum_, maximum_;
    const bool limitStart_, limitEnd_;
    std::vector<float> extraPrefix_;
    std::optional<size_t> entryIndex_;
    float entryBias_ = 0.f, entryStartShift_ = 0.f, entryEndShift_ = 0.f;
};
}

int MaximumWaveAxisShift(int iconSize, LONG titleExtra, float scale)
{
    const float gain = ResolveFocusScale(2, scale, true) - 1.f;
    const float compactReach = static_cast<float>(iconSize) * static_cast<float>(kLegacyTotals.back() / (2. * kLegacyPeak));
    const float edgeReach = WavePush(static_cast<float>(iconSize)) + titleExtra * .5f;
    return static_cast<int>(std::ceil(std::max(compactReach, edgeReach) * gain));
}

std::vector<RECT> ResolveVariableTrack(std::span<const RECT> input, const VariableTrackOptions& options)
{
    std::vector<RECT> output(input.begin(), input.end());
    if (input.empty() || options.scale <= 1.f || options.iconSize <= 0 || options.pitch <= 0) return output;
    const bool vertical = options.position == DockPosition::Left || options.position == DockPosition::Right;
    const int spacing = std::max(0, options.pitch - options.iconSize);
    const float iconPeak = options.iconSize * (options.scale - 1.f);
    std::vector<TrackCell> cells;
    cells.reserve(input.size());
    float widest = static_cast<float>(options.pitch);
    const auto isWide = [&](const TrackCell& cell) { return cell.end - cell.start > options.pitch + 1.f; };
    for (size_t i = 0; i < input.size(); ++i)
    {
        if (IsRectEmpty(&input[i])) continue;
        const float start = static_cast<float>(vertical ? input[i].top : input[i].left);
        const float end = static_cast<float>(vertical ? input[i].bottom : input[i].right);
        const float insetScale = std::clamp((end - start - 1.f) / std::max(1, spacing), 0.f, 1.f);
        const float visibleStart = start + (spacing / 2) * insetScale;
        const float visibleEnd = end - ((spacing + 1) / 2) * insetScale;
        cells.push_back({start, end, visibleStart, visibleEnd, i});
        widest = std::max(widest, end - start);
    }
    if (cells.empty()) return output;
    std::ranges::stable_sort(cells, {}, &TrackCell::start);
    if (!options.single)
    {
        if (!options.separateLane && !options.scrolls && options.waveAnchor == WaveTrackAnchor::Pointer)
            PaintCompactWave(cells, options, vertical, output);
        else
            WaveTrack(cells, options).Paint(vertical, output);
        return output;
    }

    const float trackShoulder = SmoothStep((widest - options.pitch) / (2.f * options.pitch));
    // A single signed displacement field keeps its peak at the pointer. Its
    // slope decreases to zero at the radius, so equal-width cells farther out
    // always grow less. Wide cells sample more of the same field rather than
    // introducing new peaks around their edges.
    const auto profile = [](float distance, float shoulder) {
        const float t = std::clamp(distance, 0.f, 1.f);
        const float square = t * t;
        const float regular = t * (1.8f - t * (.6f + .2f * t));
        // Keep more of the wave's slope across a long capsule, which samples
        // both edges farther from the pointer. Both profiles flatten at the
        // same radius and use the same normal-icon peak below.
        const float extended = t * (7.f - square * square * square) / 6.f;
        return std::lerp(regular, extended, shoulder);
    };
    constexpr float radiusInItems = 1.5f;
    const float radius = radiusInItems * options.pitch;
    const float startRoom = options.safeStart - cells.front().start;
    const float endRoom = options.safeEnd - cells.back().end;
    const float farShift = iconPeak / (2.f * profile(.5f / radiusInItems, trackShoulder));
    const float minimum = options.scrolls
        ? (options.atScrollStart ? std::clamp(startRoom, -farShift, farShift) : -farShift) : std::min(0.f, startRoom);
    const float maximum = options.scrolls
        ? (options.atScrollEnd ? std::clamp(endRoom, -farShift, farShift) : farShift) : std::max(0.f, endRoom);
    const auto displacement = [&](float boundary) {
        const float distance = boundary - options.pointer;
        const float shift = std::copysign(farShift * profile(std::abs(distance) / radius, trackShoulder), distance);
        return std::clamp(shift, minimum, maximum);
    };

    // Both sides of each gap share the same sample and retain their spacing.
    const float firstShift = displacement(cells.front().start);
    for (size_t i = 0; i < cells.size(); ++i)
    {
        auto& cell = cells[i];
        const float boundary = i + 1 < cells.size()
            ? std::lerp(cell.visibleEnd, cells[i + 1].visibleStart, .5f) : cell.end;
        cell.endShift = cell.balancedEndShift = displacement(boundary);
    }

    const auto shiftAt = [&](size_t boundary) {
        return boundary ? cells[boundary - 1].endShift : firstShift;
    };
    const auto neighbours = [&](size_t before, size_t after) {
        return cells[after].start - cells[before].end <= .5f * options.pitch;
    };
    const auto visibleExtent = [&](const TrackCell& cell) {
        return std::max(static_cast<float>(options.iconSize), cell.visibleEnd - cell.visibleStart);
    };
    for (size_t i = 0; i < cells.size(); ++i)
    {
        const auto& cell = cells[i];
        if (!isWide(cell)) continue;
        const bool leading = i > 0 && !isWide(cells[i - 1]) && neighbours(i - 1, i);
        const bool trailing = i + 1 < cells.size() && !isWide(cells[i + 1]) && neighbours(i, i + 1);
        const float leadingPart = i > 1 && isWide(cells[i - 2]) && neighbours(i - 2, i - 1) ? .5f : 1.f;
        const float trailingPart = i + 2 < cells.size() && isWide(cells[i + 2]) && neighbours(i + 1, i + 2) ? .5f : 1.f;
        const float leadingExtent = leading ? leadingPart * visibleExtent(cells[i - 1]) : 0.f;
        const float trailingExtent = trailing ? trailingPart * visibleExtent(cells[i + 1]) : 0.f;
        const float extent = leadingExtent + visibleExtent(cell) + trailingExtent;
        const float leadingShift = leading ? std::lerp(shiftAt(i), shiftAt(i - 1), leadingPart) : shiftAt(i);
        const float trailingShift = trailing ? std::lerp(shiftAt(i + 1), shiftAt(i + 2), trailingPart) : shiftAt(i + 1);
        // Partition local growth by painted widths. A square between two
        // titles shares its halves. Fixed geometric weights keep the
        // original direction of motion as the pointer sweeps the track.
        if (leading)
            cells[i - 1].balancedEndShift = std::lerp(leadingShift, trailingShift, leadingExtent / extent);
        if (trailing)
            cells[i].balancedEndShift = std::lerp(trailingShift, leadingShift, trailingExtent / extent);
    }

    LONG startShift = std::lround(firstShift);
    for (const auto& cell : cells)
    {
        auto& rect = output[cell.index];
        const LONG endShift = std::lround(cell.balancedEndShift);
        const LONG start = static_cast<LONG>(cell.start) + startShift;
        const LONG end = static_cast<LONG>(cell.end) + endShift;
        if (vertical) { rect.top = start; rect.bottom = end; }
        else { rect.left = start; rect.right = end; }

        const LONG growth = endShift - startShift;
        const LONG cross = isWide(cell)
            ? std::lround(static_cast<float>(growth) * options.iconSize / visibleExtent(cell))
            : growth;
        startShift = endShift;
        if (vertical) { rect.left -= cross / 2; rect.right += cross - cross / 2; }
        else { rect.top -= cross / 2; rect.bottom += cross - cross / 2; }
    }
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
