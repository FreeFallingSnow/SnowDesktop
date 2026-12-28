#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include "popup_motion_curve.h"

namespace snowdesktop::popup_animation_rules
{
constexpr std::uint64_t kOpenDurationMs = 90;
constexpr std::uint64_t kCloseDurationMs = 90;
// The shared QPC scheduler advances directly to the current time, so a delayed
// frame never causes catch-up rendering or stretches the transition.
constexpr float kMinimumScale = 0.18f;

inline float ClampUnit(float value)
{
    return std::clamp(value, 0.0f, 1.0f);
}

inline float EaseInOutSmooth(float progress)
{
    const float value = ClampUnit(progress);
    return value * value *
        (3.0f - 2.0f * value);
}

inline float ScaleForProgress(float progress)
{
    return kMinimumScale +
        (1.0f - kMinimumScale) *
            EaseInOutSmooth(progress);
}

/**
 * @brief 返回从当前全局 smoothstep 进度到目标端点的归一化初始斜率。
 *
 * 原生合成动画只运行剩余片段。使用该斜率构造局部三次曲线，可令任意次数
 * 的开关反向都继续沿同一条全局 smoothstep 曲线，而不是从当前缩放重新起步。
 */
inline float ScaleSegmentNormalizedStartSlope(
    float progress, bool opening)
{
    const float value = ClampUnit(progress);
    const float slope = opening
        ? 6.0f * value / (1.0f + 2.0f * value)
        : 6.0f * (1.0f - value) /
            (3.0f - 2.0f * value);
    return std::clamp(slope, 0.0f, 2.0f);
}

struct Visual
{
    float progress = 0.0f;
    float scale = kMinimumScale;
    bool visible = false;
    float opacity = 1.0f;
};

enum class ExistingSourceAction
{
    OpenAtRequestedAnchor,
    OpenAfterExistingCloses,
    CloseExisting,
    KeepClosing,
    ReopenExisting,
};

inline ExistingSourceAction ResolveExistingSourceAction(
    bool sameSource,
    bool interactive,
    bool closingStartedByCurrentPress = false,
    bool existingSourceClosing = false)
{
    if (!sameSource)
    {
        return interactive || closingStartedByCurrentPress ||
                existingSourceClosing
            ? ExistingSourceAction::OpenAfterExistingCloses
            : ExistingSourceAction::OpenAtRequestedAnchor;
    }
    if (interactive)
        return ExistingSourceAction::CloseExisting;
    return closingStartedByCurrentPress
        ? ExistingSourceAction::KeepClosing
        : ExistingSourceAction::ReopenExisting;
}

/**
 * @brief 判断集合按钮的双击消息是否应重放为第二次普通按下。
 *
 * Windows 会用 WM_LBUTTONDBLCLK 替代第二个 WM_LBUTTONDOWN。集合开关需要
 * 收到这次按下才能在关闭动画中立即反向；若点位由已打开弹窗占用，则仍交给
 * 弹窗原有的双击处理。
 */
constexpr bool ShouldDispatchCollectionDoubleClickPress(
    bool collectionOpenButtonHit,
    bool pointerInsideInteractivePopup)
{
    return collectionOpenButtonHit &&
        !pointerInsideInteractivePopup;
}

inline bool ShouldUsePopupItemBounds(
    bool popupSourceExists,
    bool popupInteractive)
{
    return popupSourceExists && popupInteractive;
}

// A native track starts at the current pose, including a close/open reversal.
// Share its exact duration and tangents across content and glass.
struct CompositionTrack
{
    Visual from;
    float toScale;
    float toOpacity;
    float startSlope;
    std::uint32_t duration;
    popup_motion_curve::Timeline spring;

    const popup_motion_curve::Timeline* Spring() const
    {
        return spring.segments.empty() ? nullptr : &spring;
    }
};

class State
{
public:
    void Configure(bool fade, double durationScale, bool spring = false)
    {
        fade_ = fade;
        if (spring && !fade && !spring_) motion_ = {progress_, 0.0};
        spring_ = spring && !fade;
        durationScale_ = std::clamp(durationScale, 0.1, 10.0);
    }
    [[nodiscard]] double DurationMilliseconds(bool opening) const
    {
        if (spring_)
            return std::ceil((opening ? 160.0 : 110.0) * durationScale_);
        return (opening ? kOpenDurationMs : kCloseDurationMs) * durationScale_;
    }
    [[nodiscard]] float HiddenScale() const { return fade_ ? 1.0f : spring_ ? 0.0f : kMinimumScale; }
    [[nodiscard]] float EndpointOpacity(bool opening) const { return fade_ && !opening ? 0.0f : 1.0f; }
    [[nodiscard]] bool UsesSpring() const { return spring_; }
    [[nodiscard]] double Velocity() const { return motion_.velocity; }
    // Hit testing may query a moving compositor visual without advancing
    // the owner's clock or changing its pending completion.
    [[nodiscard]] float SpringPositionAt(std::uint64_t now) const
    {
        if (!spring_ || !animating_ || now <= lastTick_) return GetVisual().scale;
        const double elapsed = springElapsed_ + static_cast<double>(now - lastTick_);
        return static_cast<float>(popup_motion_curve::Evaluate(springTimeline_, elapsed / 1000.0).position);
    }
    [[nodiscard]] popup_motion_curve::Timeline RemainingTimeline() const
    {
        return popup_motion_curve::Remainder(springTimeline_, springElapsed_);
    }
    void RebaseAnimationClock(std::uint64_t now) { lastTick_ = now; }
    void Open(std::uint64_t now)
    {
        Advance(now);
        if (spring_) { RetargetSpring(true, now); return; }
        targetVisible_ = true;
        animating_ = progress_ < 1.0f;
        lastTick_ = now;
    }

    void Close(std::uint64_t now)
    {
        Advance(now);
        if (spring_) { RetargetSpring(false, now); return; }
        targetVisible_ = false;
        animating_ = progress_ > 0.0f;
        lastTick_ = now;
    }

    bool Advance(std::uint64_t now)
    {
        if (!animating_)
        {
            lastTick_ = now;
            return false;
        }

        const std::uint64_t elapsed =
            now >= lastTick_ ? now - lastTick_ : 0;
        lastTick_ = now;
        if (elapsed == 0)
            return false;

        if (spring_)
        {
            springElapsed_ += static_cast<double>(elapsed);
            motion_ = popup_motion_curve::Evaluate(springTimeline_, springElapsed_ / 1000.0);
            if (springElapsed_ >= springDuration_)
            {
                motion_ = {targetVisible_ ? 1.0 : 0.0, 0.0};
                animating_ = false;
            }
            progress_ = ClampUnit(static_cast<float>(motion_.position));
            return true;
        }

        const float duration = static_cast<float>(
            DurationMilliseconds(targetVisible_));
        const float delta =
            static_cast<float>(elapsed) / duration;
        const float previous = progress_;
        progress_ = ClampUnit(
            progress_ + (targetVisible_ ? delta : -delta));
        if ((targetVisible_ && progress_ >= 1.0f) ||
            (!targetVisible_ && progress_ <= 0.0f))
        {
            animating_ = false;
        }
        return progress_ != previous;
    }

    void ResetHidden()
    {
        progress_ = 0.0f;
        targetVisible_ = false;
        animating_ = false;
        lastTick_ = 0;
        motion_ = {};
        springElapsed_ = springDuration_ = 0.0;
        springTimeline_ = {};
    }

    void ShowImmediately()
    {
        progress_ = 1.0f;
        targetVisible_ = true;
        animating_ = false;
        lastTick_ = 0;
        motion_ = {1.0, 0.0};
        springElapsed_ = springDuration_ = 0.0;
        springTimeline_ = {};
    }

    [[nodiscard]] Visual GetVisual() const
    {
        return {
            progress_,
            fade_ ? 1.0f : spring_ ? static_cast<float>(motion_.position) : ScaleForProgress(progress_),
            progress_ > 0.0f,
            fade_ ? EaseInOutSmooth(progress_) : 1.0f
        };
    }

    [[nodiscard]] bool IsAnimating() const
    {
        return animating_;
    }

    [[nodiscard]] CompositionTrack RemainingTrack() const
    {
        const auto from = GetVisual();
        const float remaining = targetVisible_ ? 1.f - from.progress : from.progress;
        auto curve = spring_ ? RemainingTimeline() : popup_motion_curve::Timeline{};
        const auto duration = spring_ ? static_cast<std::uint32_t>(curve.durationMilliseconds) :
            static_cast<std::uint32_t>(std::lround(remaining * static_cast<float>(DurationMilliseconds(targetVisible_))));
        return {from, targetVisible_ ? 1.f : HiddenScale(), EndpointOpacity(targetVisible_),
            ScaleSegmentNormalizedStartSlope(from.progress, targetVisible_),
            std::max<std::uint32_t>(1, duration), std::move(curve)};
    }

    [[nodiscard]] bool IsInteractive() const
    {
        return targetVisible_;
    }

    [[nodiscard]] bool IsClosing() const
    {
        return !targetVisible_ && (animating_ || progress_ > 0.0f);
    }

    [[nodiscard]] bool IsHidden() const
    {
        return (!spring_ || !animating_) && progress_ <= 0.0f;
    }

private:
    void StartSpringSegment(bool opening)
    {
        springElapsed_ = 0.0;
        springDuration_ = popup_motion_curve::AtRest(motion_, opening ? 1.0 : 0.0)
            ? 0.0 : DurationMilliseconds(opening);
        const double frequency = popup_motion_curve::TargetBoundedFrequency(
            motion_, opening ? 1.0 : 0.0,
            popup_motion_curve::ScaleFrequency(opening, springDuration_));
        springTimeline_ = popup_motion_curve::Build(motion_, opening ? 1.0 : 0.0,
            frequency, springDuration_);
        animating_ = springDuration_ > 0.0;
        if (!animating_)
        {
            motion_ = {opening ? 1.0 : 0.0, 0.0};
            progress_ = opening ? 1.0f : 0.0f;
        }
    }
    void RetargetSpring(bool opening, std::uint64_t now)
    {
        if (targetVisible_ == opening && animating_) return;
        targetVisible_ = opening;
        StartSpringSegment(opening);
        lastTick_ = now;
    }
    bool fade_ = false;
    bool spring_ = false;
    popup_motion_curve::Sample motion_;
    double springElapsed_ = 0.0, springDuration_ = 0.0;
    popup_motion_curve::Timeline springTimeline_;
    double durationScale_ = 1.0;
    float progress_ = 0.0f;
    bool targetVisible_ = false;
    bool animating_ = false;
    std::uint64_t lastTick_ = 0;
};

// Passive switching must preserve the outgoing content until its real close
// finishes. The caller revalidates hover on every attempt, so no stale target
// is queued into the close-completion callback. A synchronous close (effects
// disabled) can open the replacement immediately.
template<class CloseExisting, class OpenRequested>
bool OpenAfterClose(const State& state, bool hasExistingPopup,
    CloseExisting closeExisting, OpenRequested openRequested)
{
    if (hasExistingPopup)
    {
        if (state.IsInteractive()) closeExisting();
        if (state.IsInteractive() || !state.IsHidden()) return false;
    }
    openRequested();
    return true;
}

enum class ContentRefreshAction { Stable, ContinueAnimation, ContinueCompositor, FinalizeClose };

// Keep a native track intact. The UI fallback publishes replacement pixels
// before retiring its cache, without replaying the opening timeline.
template<class QueueSnapshot, class PrepareLive, class RetireSnapshot>
ContentRefreshAction RefreshContent(State& state, std::uint64_t now,
    bool compositorDriven, QueueSnapshot queueSnapshot,
    PrepareLive prepareLive, RetireSnapshot retire)
{
    // Content arrivals do not own the native clock or its completion token.
    // Keep that track even when its completion callback is waiting on the UI
    // thread; switching to UI frames here can skip the rest of a short open.
    if (compositorDriven)
    {
        queueSnapshot();
        return ContentRefreshAction::ContinueCompositor;
    }
    const bool wasClosing = state.IsClosing();
    state.Advance(now);
    if (!(wasClosing && state.IsHidden())) prepareLive();
    retire();
    if (wasClosing && state.IsHidden()) return ContentRefreshAction::FinalizeClose;
    return state.IsAnimating() ? ContentRefreshAction::ContinueAnimation : ContentRefreshAction::Stable;
}

/**
 * @brief 弹窗是否仍占据屏幕区域并遮挡下层元素。
 * 以"已打开或仍可见"为准：Open() 一经调用桌面层即开始绘制全尺寸弹窗
 * （此时 progress 可能仍为 0），关闭动画期间弹窗也仍在绘制上层，被遮挡
 * 元素的 hover/右键/双击都不得穿透；仅完全隐藏后才解除遮挡。
 */
inline bool OccludesSurface(const State& state)
{
    return state.IsInteractive() || !state.IsHidden();
}

/**
 * @brief 可见弹窗遮挡坐标点时，该输入应被弹窗消费而不是穿透到下层元素。
 * @param popupVisible    弹窗仍可见（含开/关动画）
 * @param pointInsidePopup 坐标点位于弹窗矩形内
 */
inline bool ShouldConsumePointerInsidePopup(
    bool popupVisible, bool pointInsidePopup)
{
    return popupVisible && pointInsidePopup;
}
}
