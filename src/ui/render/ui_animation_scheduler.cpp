#include "ui_animation_scheduler.h"
#include "settings/animation_settings.h"
#include "ui_animation_scheduler_rules.h"
#include "ui_presentation_scope.h"
#include "diagnostics/performance_trace.h"
#include "diagnostics/performance_trace_control.h"
#include "diagnostics/performance_animation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace snowdesktop
{
namespace
{
using namespace ui_animation_scheduler_rules;
const char* SurfaceName(UiAnimationSurface surface) noexcept
{
    constexpr const char* names[]{"desktop", "floating-dock", "quick-navigation", "popup", "window-transition", "unknown"};
    return names[(std::min)(static_cast<std::size_t>(surface), std::size(names) - 1)];
}
std::uint64_t AnimationKey(const void* scheduler, UiScheduleToken token) noexcept
{ return reinterpret_cast<std::uintptr_t>(scheduler) ^ (token * 0x9e3779b97f4a7c15ULL); }

BOOL CALLBACK AccumulateMonitorRefreshRate(
    HMONITOR monitor, HDC, LPRECT, LPARAM parameter)
{
    auto* maximum = reinterpret_cast<double*>(parameter);
    MONITORINFOEXW monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(monitor, &monitorInfo))
        return TRUE;

    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsExW(
            monitorInfo.szDevice, ENUM_CURRENT_SETTINGS,
            &mode, 0) &&
        mode.dmDisplayFrequency >= 30 &&
        mode.dmDisplayFrequency <= 1000)
    {
        *maximum = std::max(
            *maximum,
            static_cast<double>(mode.dmDisplayFrequency));
    }
    return TRUE;
}
} // namespace

UiAnimationScheduler::MessagePumpScope::MessagePumpScope(
    UiAnimationScheduler& scheduler,
    std::function<void()> flushPresentation)
    : scheduler_(scheduler),
      flushPresentation_(std::move(flushPresentation))
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    constexpr wchar_t className[] = L"SnowDesktopShellAnimationPump";
    WNDCLASSW windowClass{};
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = className;
    if (!RegisterClassW(&windowClass) &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;
    window_ = CreateWindowExW(0, className, L"", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
    if (window_ && !SetTimer(window_, 1, USER_TIMER_MINIMUM, nullptr))
    {
        DestroyWindow(window_);
        window_ = nullptr;
    }
    // The outer MsgWait can consume the auto-reset signal before dispatching
    // the message that opens this modal loop. Re-arm the existing deadline so
    // the bridge can take over without waiting for that outer loop to return.
    // An active callback still owns its snapshot and will re-arm on exit.
    if (window_ && !scheduler_.dispatching_)
        scheduler_.ArmNextWakeup();
}

UiAnimationScheduler::MessagePumpScope::~MessagePumpScope()
{
    if (window_)
        DestroyWindow(window_);
}

LRESULT CALLBACK UiAnimationScheduler::MessagePumpScope::WindowProc(
    HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto* scope = reinterpret_cast<MessagePumpScope*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        scope = static_cast<MessagePumpScope*>(
            reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(scope));
    }
    if (scope && message == WM_TIMER && wParam == 1)
    {
        // Do not consume a signal from a callback's own nested message loop.
        // The outer dispatch will rearm it after completing its snapshot.
        const HANDLE timer = scope->scheduler_.WaitHandle();
        if (!scope->scheduler_.dispatching_ && timer &&
            WaitForSingleObject(timer, 0) == WAIT_OBJECT_0)
        {
            try
            {
                scope->scheduler_.DispatchDue();
                if (scope->flushPresentation_)
                    scope->flushPresentation_();
            }
            catch (...) {}
        }
        return 0;
    }
    if (message == WM_NCDESTROY)
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    return DefWindowProcW(window, message, wParam, lParam);
}

UiAnimationScheduler::~UiAnimationScheduler()
{
    Shutdown();
}

bool UiAnimationScheduler::Initialize()
{
    if (timer_)
        return true;

#ifdef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
    timer_ = CreateWaitableTimerExW(
        nullptr, nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
#endif
    if (!timer_)
        timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!timer_)
        return false;

    RefreshDisplayRate();
    return true;
}

void UiAnimationScheduler::Shutdown()
{
    CancelAll();
    if (timer_)
    {
        CloseHandle(timer_);
        timer_ = nullptr;
    }
}

bool UiAnimationScheduler::HasScheduledWork() const noexcept
{
    return !frameEntries_.empty() || !timerEntries_.empty();
}

UiScheduleToken UiAnimationScheduler::NextToken()
{
    while (nextToken_ == 0 ||
        frameEntries_.contains(nextToken_) ||
        timerEntries_.contains(nextToken_))
    {
        ++nextToken_;
    }
    return nextToken_++;
}

UiScheduleToken UiAnimationScheduler::StartAnimation(
    UiAnimationSurface surface, FrameCallback callback, std::source_location source)
{
    if (!callback || (!timer_ && !Initialize()))
        return 0;

    const UiScheduleToken token = NextToken();
    frameEntries_.emplace(
        token, FrameEntry{ surface, std::move(callback), source.function_name() });
    if (const auto generation = performance::CaptureGeneration())
    {
        auto& entry = frameEntries_.at(token);
        entry.traceGeneration = generation;
        entry.traceId = performance::AnimationBegin(AnimationKey(this, token), entry.type, SurfaceName(surface),
            1000.0 / targetRefreshHz_, EffectiveFrameIntervalMs(), false);
    }
    if (frameEntries_.size() == 1)
    {
        const double now = MonotonicMilliseconds();
        nextFrameMilliseconds_ = NextFrameDeadline(
            now, lastPresentationMilliseconds_,
            EffectiveFrameIntervalMs());
    }
    ArmNextWakeup();
    return token;
}

UiScheduleToken UiAnimationScheduler::ScheduleInterval(
    UINT intervalMilliseconds, TimerCallback callback, IntervalOwner owner)
{
    if (!callback || (!timer_ && !Initialize()))
        return 0;

    const double interval = static_cast<double>(
        std::max<UINT>(1, intervalMilliseconds));
    const UiScheduleToken token = NextToken();
    timerEntries_.emplace(token, TimerEntry{
        MonotonicMilliseconds() + interval,
        interval,
        true,
        std::move(callback),
        false,
        owner,
    });
    ArmNextWakeup();
    return token;
}

UiScheduleToken UiAnimationScheduler::ScheduleOnce(
    UINT delayMilliseconds, TimerCallback callback)
{
    if (!callback || (!timer_ && !Initialize()))
        return 0;

    const UiScheduleToken token = NextToken();
    timerEntries_.emplace(token, TimerEntry{
        MonotonicMilliseconds() + static_cast<double>(delayMilliseconds),
        0.0,
        false,
        std::move(callback),
    });
    ArmNextWakeup();
    return token;
}

UiScheduleToken UiAnimationScheduler::ScheduleAnimationFrame(
    UINT minimumDelayMilliseconds, TimerCallback callback)
{
    if (!callback || (!timer_ && !Initialize()))
        return 0;

    const UiScheduleToken token = NextToken();
    timerEntries_.emplace(token, TimerEntry{
        MonotonicMilliseconds() + static_cast<double>(
            std::max<UINT>(1, minimumDelayMilliseconds)),
        0.0,
        false,
        std::move(callback),
        true,
    });
    ArmNextWakeup();
    return token;
}

void UiAnimationScheduler::Cancel(UiScheduleToken token)
{
    if (!token)
        return;
    if (const auto entry = frameEntries_.find(token); entry != frameEntries_.end() && entry->second.traceGeneration == performance::CaptureGeneration())
        performance::AnimationEnd(entry->second.traceId, true);
    frameEntries_.erase(token);
    timerEntries_.erase(token);
    if (frameEntries_.empty())
    {
        nextFrameMilliseconds_ = 0.0;
        lastDeliveredFrameMilliseconds_ = 0.0;
        consecutiveOverBudgetFrames_ = 0;
        recoveryStartMilliseconds_ = 0.0;
        adaptiveDivisor_ = 1;
    }
    ArmNextWakeup();
}

void UiAnimationScheduler::CancelAll()
{
    for (const auto& [token, entry] : frameEntries_)
    {
        (void)token;
        if (entry.traceGeneration == performance::CaptureGeneration()) performance::AnimationEnd(entry.traceId, true);
    }
    frameEntries_.clear();
    timerEntries_.clear();
    pendingPresentations_.clear();
    ++presentationCancellation_;
    nextFrameMilliseconds_ = 0.0;
    lastDeliveredFrameMilliseconds_ = 0.0;
    lastPresentationMilliseconds_ = 0.0;
    nextComponentFrameMilliseconds_ = 0.0;
    yieldedComponentWork_ = false;
    consecutiveOverBudgetFrames_ = 0;
    recoveryStartMilliseconds_ = 0.0;
    adaptiveDivisor_ = 1;
    if (timer_)
        CancelWaitableTimer(timer_);
}

void UiAnimationScheduler::DispatchDue()
{
    if (!timer_ || dispatching_)
        return;

    dispatching_ = true;
    struct DispatchGuard
    {
        bool& active;
        bool& advancing;
        bool& timers;
        ~DispatchGuard() { timers = false; advancing = false; active = false; }
    } guard{dispatching_, advancingFrame_, dispatchingTimers_};

    const double now = MonotonicMilliseconds();
    const auto cancellation = presentationCancellation_;
    bool componentFrameDispatched = false;
    performance::Scope dispatchTrace("animation.scheduler", "dispatch");
    std::vector<UiScheduleToken> hostTimers;
    std::vector<std::pair<double, UiScheduleToken>> componentTimers;
    for (const auto& [token, entry] : timerEntries_)
    {
        if (entry.dueMilliseconds > now + 0.05 ||
            (entry.componentFrame && nextComponentFrameMilliseconds_ > now + 0.05))
            continue;
        if (entry.componentFrame || entry.intervalOwner == IntervalOwner::Widget)
            componentTimers.emplace_back(entry.dueMilliseconds, token);
        else
            hostTimers.push_back(token);
    }
    const auto dispatchTimer = [&](UiScheduleToken token) {
        auto found = timerEntries_.find(token);
        if (found == timerEntries_.end())
            return;

        TimerCallback callback = found->second.callback;
        componentFrameDispatched |= found->second.componentFrame;
        if (found->second.repeating)
        {
            const double interval = std::max(
                1.0, found->second.intervalMilliseconds);
            found->second.dueMilliseconds =
                AdvanceRepeatingDeadline(
                    found->second.dueMilliseconds,
                    interval, MonotonicMilliseconds());
        }
        else
        {
            timerEntries_.erase(found);
        }

        try
        {
            performance::Scope timerTrace("timer.callback", "scheduler", {}, AnimationKey(this, token));
            callback(token);
        }
        catch (...)
        {
            Cancel(token);
        }
    };
    dispatchingTimers_ = true;
    for (UiScheduleToken token : hostTimers) dispatchTimer(token);
    dispatchingTimers_ = false;

    // A host deadline can open, cancel or retarget an animation.
    const double frameNow = MonotonicMilliseconds();
    const bool frameDue = !frameEntries_.empty() && frameNow + 0.05 >= nextFrameMilliseconds_;
    if (frameDue)
    {
        const double interval = EffectiveFrameIntervalMs();
        std::uint64_t missed = 0;
        if (nextFrameMilliseconds_ > 0.0 && frameNow > nextFrameMilliseconds_)
        {
            missed = MissedFrameCount(
                nextFrameMilliseconds_, frameNow, interval);
            skippedFrames_ += missed;
        }
        requestedFrames_ += missed + 1;
        traceFrame_ = performance::Enabled() ? performance::OperationId(AnimationKey(this, ++traceFrameSequence_)) : 0;

        if (diagnosticsEnabled_ &&
            lastDeliveredFrameMilliseconds_ > 0.0)
        {
            PushSample(
                frameIntervalSamples_,
                frameNow - lastDeliveredFrameMilliseconds_);
        }
        lastDeliveredFrameMilliseconds_ = frameNow;
        lastPresentationMilliseconds_ = frameNow;

        std::vector<UiScheduleToken> frameTokens;
        frameTokens.reserve(frameEntries_.size());
        for (const auto& [token, _] : frameEntries_)
            frameTokens.push_back(token);

        const double workStart = MonotonicMilliseconds();
        advancingFrame_ = true;
        for (UiScheduleToken token : frameTokens)
        {
            auto found = frameEntries_.find(token);
            if (found == frameEntries_.end())
                continue;

            FrameCallback callback = found->second.callback;
            if (const auto generation = performance::CaptureGeneration())
            {
                auto& entry = found->second;
                if (entry.traceGeneration != generation)
                {
                    entry.traceGeneration = generation;
                    entry.traceId = performance::AnimationBegin(AnimationKey(this, token), entry.type, SurfaceName(entry.surface),
                        1000.0 / targetRefreshHz_, interval, true);
                }
                performance::AnimationUpdate(entry.traceId, traceFrame_, interval,
                    (std::max)(0.0, frameNow - nextFrameMilliseconds_), missed);
            }
            bool keep = false;
            try
            {
                performance::Scope callbackTrace("animation.callback", SurfaceName(found->second.surface), {}, AnimationKey(this, token));
                keep = callback(frameNow);
            }
            catch (...)
            {
                keep = false;
            }
            if (!keep)
            {
                if (const auto completed = frameEntries_.find(token); completed != frameEntries_.end() &&
                    completed->second.traceGeneration == performance::CaptureGeneration()) performance::AnimationEnd(completed->second.traceId, false);
                frameEntries_.erase(token);
            }
        }
        advancingFrame_ = false;
        // Keep dispatching_ guarded while presenting: a paint or native menu
        // can run a nested message loop, but cannot reenter this snapshot.
        FlushPresentations();
        const double frameWork =
            MonotonicMilliseconds() - workStart;
        ++deliveredFrames_;
        if (diagnosticsEnabled_)
            PushSample(uiWorkSamples_, frameWork);

        if (frameEntries_.empty())
        {
            // As in Cancel(), the last animation ends this run. A slow final
            // paint must not throttle an unrelated animation after an idle gap.
            // Keep lastPresentationMilliseconds_ for the next frame deadline.
            nextFrameMilliseconds_ = 0.0;
            lastDeliveredFrameMilliseconds_ = 0.0;
            consecutiveOverBudgetFrames_ = 0;
            recoveryStartMilliseconds_ = 0.0;
            adaptiveDivisor_ = 1;
        }
        else
        {
            UpdateAdaptiveRate(frameWork);
            const double nextInterval = EffectiveFrameIntervalMs();
            nextFrameMilliseconds_ += nextInterval;
            while (nextFrameMilliseconds_ <= frameNow)
                nextFrameMilliseconds_ += nextInterval;
        }
    }

    FlushPresentations();
    // Give the message pump a commit and input boundary before starting Lua.
    // A saturated foreground may yield a given component batch only once.
    if (!componentTimers.empty() && (frameDue || !hostTimers.empty()) && !yieldedComponentWork_)
    {
        yieldedComponentWork_ = true;
        ArmNextWakeup();
        traceFrame_ = 0;
        return;
    }
    yieldedComponentWork_ = false;
    const double componentStarted = MonotonicMilliseconds();
    const double componentBudget = EffectiveFrameIntervalMs() * 0.25;
    std::sort(componentTimers.begin(), componentTimers.end());
    dispatchingTimers_ = true;
    unsigned componentCount = 0;
    for (const auto& due : componentTimers)
    {
        dispatchTimer(due.second);
        // Limit the number of potentially expensive owner paints accumulated
        // even when the Lua callbacks themselves only mark surfaces dirty.
        if (++componentCount >= 4 || MonotonicMilliseconds() - componentStarted >= componentBudget)
            break;
    }
    dispatchingTimers_ = false;
    FlushPresentations();
    if (componentFrameDispatched &&
        presentationCancellation_ == cancellation)
    {
        // Several visible components can fill the UI thread even when each
        // callback is short. Leave as much time for input as this batch spent
        // updating/drawing, capped at one minimum-rate frame after a modal or
        // unusually slow callback. Named timers and native animations remain
        // independently runnable during this component-only cooldown.
        const double completed = MonotonicMilliseconds();
        const double inputWindow = std::clamp(completed - componentStarted,
            0.0, 1000.0 / kMinimumRefreshHz);
        nextComponentFrameMilliseconds_ = completed + inputWindow;
    }
    ArmNextWakeup();
    traceFrame_ = 0;
}

void UiAnimationScheduler::RequestFramePresentation(
    const void* owner, std::function<void()> callback)
{
    if (!callback) return;
    if (!advancingFrame_)
    {
        callback();
        return;
    }
    QueuePresentation(owner, std::move(callback));
}

bool UiAnimationScheduler::IsBatchingPresentations() const noexcept
{
    return (dispatchingTimers_ || advancingFrame_) && !UiImmediatePresentationScope::IsActive();
}

bool UiAnimationScheduler::RequestScheduledPresentation(
    const void* owner, std::function<bool()> callback)
{
    if (!callback) return false;
    if (!IsBatchingPresentations())
    {
        // Immediate feedback publishes the current owner state, superseding
        // any presentation queued before the native message was dispatched.
        std::erase_if(pendingPresentations_, [owner](const auto& entry) {
            return entry.owner == owner;
        });
        return callback();
    }
    QueuePresentation(owner, [callback = std::move(callback)] { (void)callback(); });
    return true;
}

void UiAnimationScheduler::QueuePresentation(
    const void* owner, std::function<void()> callback)
{
    auto existing = std::find_if(pendingPresentations_.begin(),
        pendingPresentations_.end(), [owner](const auto& entry) {
            return entry.owner == owner;
        });
    if (existing == pendingPresentations_.end())
        pendingPresentations_.push_back({owner, std::move(callback)});
    else
        existing->callback = std::move(callback);
}

void UiAnimationScheduler::FlushPresentations()
{
    auto presentations = std::move(pendingPresentations_);
    pendingPresentations_.clear();
    const auto cancellation = presentationCancellation_;
    for (auto& presentation : presentations)
    {
        if (presentationCancellation_ != cancellation) break;
        try
        {
            performance::Presentation(traceFrame_, reinterpret_cast<std::uintptr_t>(presentation.owner), true);
            performance::Scope presentTrace("composition.shared", "scheduled.presentation");
            presentation.callback();
        }
        catch (...) {}
    }
}

void UiAnimationScheduler::SetSoftwareRendering(bool softwareRendering)
{
    softwareRendering_ = softwareRendering;
    RefreshDisplayRate();
}

void UiAnimationScheduler::RefreshDisplayRate()
{
    double maximum = 0.0;
    EnumDisplayMonitors(
        nullptr, nullptr,
        AccumulateMonitorRefreshRate,
        reinterpret_cast<LPARAM>(&maximum));
    targetRefreshHz_ = ClampTargetRefresh(
        maximum,
        softwareRendering_ ||
            GetSystemMetrics(SM_REMOTESESSION));
    adaptiveDivisor_ = 1;
    consecutiveOverBudgetFrames_ = 0;
    recoveryStartMilliseconds_ = 0.0;
    lastPresentationMilliseconds_ = 0.0;
    if (!frameEntries_.empty())
        nextFrameMilliseconds_ = MonotonicMilliseconds();
    ArmNextWakeup();
}

void UiAnimationScheduler::SetDiagnosticsEnabled(bool enabled)
{
    diagnosticsEnabled_ = enabled;
    frameIntervalSamples_.clear();
    uiWorkSamples_.clear();
    commitSamples_.clear();
    requestedFrames_ = 0;
    deliveredFrames_ = 0;
    skippedFrames_ = 0;
}

UiAnimationMetricsSnapshot UiAnimationScheduler::Metrics() const
{
    UiAnimationMetricsSnapshot result;
    result.enabled = diagnosticsEnabled_;
    result.targetRefreshHz = targetRefreshHz_;
    result.effectiveRefreshHz =
        1000.0 / EffectiveFrameIntervalMs();
    result.requestedFrames = requestedFrames_;
    result.deliveredFrames = deliveredFrames_;
    result.skippedFrames = skippedFrames_;
    result.activeAnimations = frameEntries_.size();
    result.activeTimers = timerEntries_.size();
    if (diagnosticsEnabled_)
    {
        result.frameIntervalP50Ms =
            Percentile(frameIntervalSamples_, 0.50);
        result.frameIntervalP95Ms =
            Percentile(frameIntervalSamples_, 0.95);
        result.frameIntervalP99Ms =
            Percentile(frameIntervalSamples_, 0.99);
        result.uiWorkP50Ms = Percentile(uiWorkSamples_, 0.50);
        result.uiWorkP95Ms = Percentile(uiWorkSamples_, 0.95);
        result.uiWorkP99Ms = Percentile(uiWorkSamples_, 0.99);
        result.commitP50Ms = Percentile(commitSamples_, 0.50);
        result.commitP95Ms = Percentile(commitSamples_, 0.95);
        result.commitP99Ms = Percentile(commitSamples_, 0.99);
    }
    return result;
}

void UiAnimationScheduler::RecordCommitDuration(double milliseconds)
{
    if (performance::Enabled() && milliseconds >= 0.0)
        performance::CompositionCommit(traceFrame_, AnimationKey(this, ++traceCommitSequence_), milliseconds);
    if (diagnosticsEnabled_ && milliseconds >= 0.0)
        PushSample(commitSamples_, milliseconds);
}

double UiAnimationScheduler::MonotonicMilliseconds() noexcept
{
    static const LONGLONG frequency = [] {
        LARGE_INTEGER value{};
        return QueryPerformanceFrequency(&value)
            ? value.QuadPart : 0LL;
    }();
    LARGE_INTEGER counter{};
    if (frequency <= 0 ||
        !QueryPerformanceCounter(&counter))
    {
        return static_cast<double>(GetTickCount64());
    }
    return static_cast<double>(counter.QuadPart) * 1000.0 /
        static_cast<double>(frequency);
}

void UiAnimationScheduler::ArmNextWakeup()
{
    if (!timer_)
        return;

    double next = std::numeric_limits<double>::infinity();
    if (!frameEntries_.empty())
        next = nextFrameMilliseconds_;
    for (const auto& [_, entry] : timerEntries_)
        next = std::min(next, entry.componentFrame
            ? std::max(entry.dueMilliseconds,
                nextComponentFrameMilliseconds_)
            : entry.dueMilliseconds);

    if (!std::isfinite(next))
    {
        CancelWaitableTimer(timer_);
        return;
    }

    const double delayMilliseconds = std::max(
        0.0, next - MonotonicMilliseconds());
    LARGE_INTEGER due{};
    due.QuadPart = -std::max<LONGLONG>(
        1,
        static_cast<LONGLONG>(
            std::ceil(delayMilliseconds * 10000.0)));
    SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
}

void UiAnimationScheduler::UpdateAdaptiveRate(
    double frameWorkMilliseconds)
{
    const double now = MonotonicMilliseconds();
    const double budget = EffectiveFrameIntervalMs();
    if (frameWorkMilliseconds > budget)
    {
        recoveryStartMilliseconds_ = 0.0;
        if (++consecutiveOverBudgetFrames_ >= 3)
        {
            adaptiveDivisor_ = ReduceAdaptiveDivisor(
                targetRefreshHz_, adaptiveDivisor_);
            consecutiveOverBudgetFrames_ = 0;
        }
        return;
    }

    consecutiveOverBudgetFrames_ = 0;
    if (adaptiveDivisor_ <= 1 ||
        frameWorkMilliseconds >= budget * 0.70)
    {
        recoveryStartMilliseconds_ = 0.0;
        return;
    }

    if (recoveryStartMilliseconds_ <= 0.0)
        recoveryStartMilliseconds_ = now;
    else if (RecoveryWindowSatisfied(
        now - recoveryStartMilliseconds_,
        frameWorkMilliseconds, budget))
    {
        adaptiveDivisor_ = std::max(1U, adaptiveDivisor_ / 2);
        recoveryStartMilliseconds_ = 0.0;
    }
}

double UiAnimationScheduler::EffectiveFrameIntervalMs() const noexcept
{
    const double effectiveRefresh = std::max(
        kMinimumRefreshHz,
        targetRefreshHz_ /
            static_cast<double>(std::max(1U, adaptiveDivisor_)));
    const int limit = animation::RuntimeFrameLimit();
    return 1000.0 / (limit > 0 ? std::min(effectiveRefresh,
        static_cast<double>(limit)) : effectiveRefresh);
}

void UiAnimationScheduler::PushSample(
    std::vector<double>& samples, double value)
{
    if (samples.size() >= kMetricSampleCapacity)
        samples.erase(samples.begin());
    samples.push_back(value);
}

double UiAnimationScheduler::Percentile(
    const std::vector<double>& samples, double percentile)
{
    if (samples.empty())
        return 0.0;
    std::vector<double> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    const double position = std::clamp(
        percentile, 0.0, 1.0) *
        static_cast<double>(sorted.size() - 1);
    const std::size_t lower = static_cast<std::size_t>(
        std::floor(position));
    const std::size_t upper = static_cast<std::size_t>(
        std::ceil(position));
    const double fraction = position - static_cast<double>(lower);
    return sorted[lower] +
        (sorted[upper] - sorted[lower]) * fraction;
}

} // namespace snowdesktop
