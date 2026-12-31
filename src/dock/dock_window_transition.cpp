#include "dock_window_transition.h"
#include "dock_activation_intent.h"
#include "diagnostics/performance_trace.h"
#include "dock_attraction_timeline.h"
#include "dock_genie_timeline.h"
#include "dock_minimize_protocol.h"
#include "dock_minimize_target_policy.h"
#include "dock_window_rules.h"
#include "dock_window_source_cloak.h"
#include "layout/popup_motion_curve.h"
#include "desktop/window_edge_slide_geometry.h"
#include "platform/shell_overlay_window.h"
#include "settings/animation_settings.h"
#include "platform/window_support/window_support_runtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <limits>
#include <new>

namespace
{
namespace motion = snowdesktop::popup_motion_curve;

const motion::Timeline& WindowScaleTimeline(DockWindowTransitionDirection direction)
{
    // Both tracks express progress from the current rectangle to its target.
    // A one-second track can be sampled at normalized progress on either path.
    constexpr double durationMs = 1000.0;
    static const auto minimize = motion::Build({}, 1.0, motion::ScaleFrequency(false, durationMs), durationMs);
    static const auto restore = motion::Build({}, 1.0, motion::ScaleFrequency(true, durationMs), durationMs);
    return direction == DockWindowTransitionDirection::Minimize ? minimize : restore;
}

const motion::Timeline* WindowGeometryTimeline(int effect, DockWindowTransitionDirection direction)
{
    if (effect == 1) return &WindowScaleTimeline(direction);
    if (effect != DockWindowTransition::DesktopEdgeSlideEffect) return nullptr;

    // The reference moves most of the way early and eases into both endpoints.
    // DirectComposition and the CPU handoff sample the same normalized curves.
    static const motion::Timeline minimize{{{0.0, 1.0, 0.0, 1.15, 0.70, -0.85}}, 1000.0, 1.0};
    static const motion::Timeline restore{{{0.0, 1.0, 0.0, 2.55, -2.10, 0.55}}, 1000.0, 1.0};
    return direction == DockWindowTransitionDirection::Minimize ? &minimize : &restore;
}

constexpr wchar_t kDockWindowTransitionClassName[] =
    L"SnowDesktopDockWindowTransition";
std::atomic<unsigned> presentationWaitJobs{0};
std::atomic<unsigned> showDesktopDockPresentationWaitJobs{0};
std::atomic<unsigned> restoreCloakJobs{0};
std::atomic<unsigned> sceneRetirementJobs{0};
std::atomic<unsigned> desktopSlideRetirementJobs{0};
std::atomic<unsigned> showDesktopDockRetirementJobs{0};
constexpr UINT kRetireSceneWindow = WM_APP + 51;
// Every Dock triangle owns a live DWM thumbnail and six compositor curves.
// Use a lighter mesh here than in Quick Navigation's bitmap renderer.
constexpr std::size_t kAttractionGrid = 10;
using AttractionMesh = snowdesktop::dock_attraction::Mesh<kAttractionGrid>;
constexpr unsigned kDockSceneLimit = 4;
constexpr unsigned kShowDesktopSceneLimit = 16;
// Keep the total DWM tiles at the same bound as four full-detail Dock
// effects while allowing a Show Desktop group to animate together.
constexpr std::size_t kShowDesktopGenieStrips = 32;
constexpr std::size_t kShowDesktopAttractionGrid = 5;
using ShowDesktopAttractionMesh = snowdesktop::dock_attraction::Mesh<kShowDesktopAttractionGrid>;
static_assert(kShowDesktopSceneLimit * kShowDesktopGenieStrips <=
    kDockSceneLimit * snowdesktop::dock_genie::StripCount);
static_assert(kShowDesktopSceneLimit * ShowDesktopAttractionMesh::Triangles <=
    kDockSceneLimit * AttractionMesh::Triangles);
constexpr double kRestoreImageBatchBudgetMs = 3.0;

BOOL CALLBACK CollectAnimationMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter)
{
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info)) return FALSE;
    try { reinterpret_cast<std::vector<RECT>*>(parameter)->push_back(info.rcMonitor); }
    catch (...) { return FALSE; }
    return TRUE;
}

bool IsUsableRect(const RECT& rect)
{
    return rect.right - rect.left > 1 &&
        rect.bottom - rect.top > 1;
}

snowdesktop::dock_genie::Rect DeformationRect(RECT rect) noexcept
{
    return {static_cast<double>(rect.left), static_cast<double>(rect.top), static_cast<double>(rect.right),
            static_cast<double>(rect.bottom)};
}

snowdesktop::dock_genie::Rect GenieDockTarget(RECT anchor, const snowdesktop::dock_genie::Rect& window,
    snowdesktop::dock_genie::Edge edge) noexcept
{
    using snowdesktop::dock_genie::Edge;
    auto target = DeformationRect(anchor);
    const bool vertical = snowdesktop::dock_genie::Vertical(edge);
    double& axisStart = vertical ? target.top : target.left;
    double& axisEnd = vertical ? target.bottom : target.right;
    const double windowCenter = vertical ? (window.top + window.bottom) * 0.5
                                         : (window.left + window.right) * 0.5;
    const double anchorCenter = (axisStart + axisEnd) * 0.5;
    const bool entersFromStart = windowCenter < anchorCenter ||
        (windowCenter == anchorCenter && (edge == Edge::Bottom || edge == Edge::Right));

    // Fold from the window's side of the icon and stop 5% short of the
    // opposite edge. The one-pixel mouth fits inside every usable anchor.
    const double farEdgeInset = (axisEnd - axisStart) * 0.05;
    if (entersFromStart)
    {
        axisEnd -= farEdgeInset;
        axisStart = axisEnd - 1.0;
    }
    else
    {
        axisStart += farEdgeInset;
        axisEnd = axisStart + 1.0;
    }
    return target;
}

struct GenieSourceBand
{
    D2D1_RECT_F clip;
    RECT crop;
};

GenieSourceBand ResolveSourceBand(SIZE size, D2D1_RECT_F clip) noexcept
{
    // Preserve the fractional overlap, with integer crops providing its
    // bilinear sampling neighbours and no change to the image's pixel scale.
    RECT crop{static_cast<LONG>(std::floor(clip.left)), static_cast<LONG>(std::floor(clip.top)),
        static_cast<LONG>(std::ceil(clip.right)), static_cast<LONG>(std::ceil(clip.bottom))};
    // The shared-image API requires dimensions above one pixel, even when
    // an individual band of a tiny source window is subpixel-sized.
    crop.right = std::min(size.cx, std::max(crop.right, crop.left + 2));
    crop.bottom = std::min(size.cy, std::max(crop.bottom, crop.top + 2));
    crop.left = std::min(crop.left, crop.right - 2);
    crop.top = std::min(crop.top, crop.bottom - 2);
    return {clip, crop};
}

GenieSourceBand ResolveGenieSourceBand(SIZE size, snowdesktop::dock_genie::Edge edge,
    std::size_t index, std::size_t count) noexcept
{
    const float width = static_cast<float>(size.cx), height = static_cast<float>(size.cy);
    const float begin = static_cast<float>(index) / static_cast<float>(count);
    const float end = static_cast<float>(index + 1) / static_cast<float>(count);
    const auto clip = snowdesktop::dock_genie::Vertical(edge)
        ? D2D1::RectF(0, std::max(0.0f, begin * height - 0.75f), width, std::min(height, end * height + 0.75f))
        : D2D1::RectF(std::max(0.0f, begin * width - 0.75f), 0, std::min(width, end * width + 0.75f), height);
    return ResolveSourceBand(size, clip);
}

bool SystemWindowAnimationsEnabled(int effect)
{
    BOOL compositionEnabled = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&compositionEnabled)) ||
        !compositionEnabled)
        return false;

    return snowdesktop::animation::RuntimeAnimationsEnabled() &&
        effect != 0;
}

double TransitionDuration(int effect) noexcept
{
    return (effect == DockWindowTransition::DesktopEdgeSlideEffect ? 260.0
            : effect == 4 ? 420.0
            : effect == 3 ? 360.0
            : effect == 2 ? 180.0
                          : 240.0) *
           snowdesktop::animation::RuntimeDurationScale(snowdesktop::animation::SpeedScene::WindowTransition);
}

// The elevated transition uses the same performance counter as the host.
// Publish one atomic clock sample on its presentation HWND without changing
// the helper wire layout. Low 32 bits hold the duration and direction.
constexpr wchar_t kThumbnailTimelineProperty[] = L"SnowDesktop.Dock.ThumbnailTimeline";

LARGE_INTEGER NextCompositionFrameTime(IDCompositionDesktopDevice* device, LARGE_INTEGER frequency) noexcept
{
    LARGE_INTEGER begin{};
    if (!QueryPerformanceCounter(&begin)) return {};
    DCOMPOSITION_FRAME_STATISTICS statistics{};
    if (SUCCEEDED(device->GetFrameStatistics(&statistics)) &&
        statistics.nextEstimatedFrameTime.QuadPart > begin.QuadPart &&
        statistics.nextEstimatedFrameTime.QuadPart - begin.QuadPart < frequency.QuadPart / 10)
        return statistics.nextEstimatedFrameTime;
    return begin;
}

double MonotonicTimeMilliseconds() noexcept
{
    LARGE_INTEGER counter{};
    static const double ticksPerMillisecond = [] {
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) ||
            frequency.QuadPart <= 0)
            return 0.0;
        return static_cast<double>(
            frequency.QuadPart) / 1000.0;
    }();
    if (!QueryPerformanceCounter(&counter) ||
        ticksPerMillisecond <= 0.0)
    {
        return static_cast<double>(GetTickCount64());
    }
    return static_cast<double>(
        counter.QuadPart) / ticksPerMillisecond;
}

// A maximized frame under a top appbar can include the top resize border
// even though DWM supplies exactly the work-area pixels. Use the same
// screen rectangle for the destination and the HWND-relative source crop.
struct MaximizedImage
{
    RECT frame;
    RECT crop;
};

std::optional<MaximizedImage> MaximizedWorkImage(HWND source, const SIZE* knownSize = nullptr)
{
    if (!IsZoomed(source) || IsIconic(source)) return std::nullopt;
    MONITORINFO monitor{sizeof(monitor)};
    RECT bounds{};
    if (!GetMonitorInfoW(MonitorFromWindow(source, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !GetWindowRect(source, &bounds)) return std::nullopt;
    const RECT work = monitor.rcWork;
    if (work.left < bounds.left || work.top < bounds.top ||
        work.right > bounds.right || work.bottom > bounds.bottom) return std::nullopt;
    SIZE size{};
    if (knownSize) size = *knownSize;
    else if (FAILED(snowdesktop::dock_thumbnail::SourceSize(source, size))) return std::nullopt;
    if (work.right - work.left != size.cx || work.bottom - work.top != size.cy)
        return std::nullopt;
    RECT crop = work;
    OffsetRect(&crop, -bounds.left, -bounds.top);
    return MaximizedImage{work, crop};
}

RECT TransitionSourceRegion(HWND source, SIZE size)
{
    if (const auto image = MaximizedWorkImage(source, &size)) return image->crop;
    return snowdesktop::dock_thumbnail::SourceRegion(source, size);
}

// Dock and Show Desktop create different transitions on the same UI thread.
// A form that was uniquely visible can be indistinguishable from pre-created
// hidden siblings once its owner minimizes. Keep only an identity hint.
namespace identity = snowdesktop::window_support::protocol;
thread_local std::unordered_map<HWND, identity::WindowIdentity> minimizedForms;

bool MatchesCollapsedPlacement(HWND form, const RECT& task) noexcept
{
    // Both rectangles are in WINDOWPLACEMENT coordinates. A point has no
    // usable edge. Never rank a candidate by proximity or size alone.
    if (task.left == task.right && task.top == task.bottom) return false;
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (!GetWindowPlacement(form, &placement)) return false;
    const RECT& rect = placement.rcNormalPosition;
    return rect.left == task.left && rect.top == task.top &&
        ((task.top == task.bottom && rect.right == task.right) ||
         (task.left == task.right && rect.bottom == task.bottom));
}

} // namespace

HWND DockWindowTransition::ResolveImageWindow(HWND task) noexcept
{
    // A task owner can take on the form's width but keep zero height just
    // before minimization. That empty rectangle persists in normal placement
    // while the live HWND has the non-empty dimensions of a system icon.
    if (!task) return task;
    const bool iconic = IsIconic(task) != FALSE;
    RECT bounds{};
    if (iconic)
    {
        WINDOWPLACEMENT placement{sizeof(placement)};
        if (!GetWindowPlacement(task, &placement)) return task;
        bounds = placement.rcNormalPosition;
    }
    else if (!GetWindowRect(task, &bounds)) return task;
    if (!IsRectEmpty(&bounds) || GetWindow(task, GW_OWNER) || !IsWindowVisible(task)) return task;

    // Last active can be a dialog. Only accept an unambiguous main surface
    // directly owned by the task on its UI thread. Windows normally hides
    // that surface while the owner is iconic; never show it ourselves.
    const DWORD thread = GetWindowThreadProcessId(task, nullptr);
    if (!thread) return task;
    struct Search
    {
        HWND task;
        bool iconic;
        RECT bounds;
        HWND form = nullptr;
        HWND preferred = nullptr;
        HWND matchingEdge = nullptr;
        unsigned candidates = 0;
        unsigned matches = 0;
    } search{task, iconic, bounds};
    if (iconic)
    {
        const auto saved = minimizedForms.find(task);
        search.preferred = saved != minimizedForms.end() && identity::Current(saved->second)
            ? identity::Window(saved->second) : GetLastActivePopup(task);
    }
    const BOOL complete = EnumThreadWindows(thread, [](HWND window, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(data);
        if (GetWindow(window, GW_OWNER) != state.task || IsIconic(window) ||
            (!state.iconic && !IsWindowVisible(window))) return TRUE;
        const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        const LONG_PTR extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
        if ((style & WS_CHILD) || !(style & WS_MINIMIZEBOX) ||
            (extended & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_APPWINDOW | WS_EX_DLGMODALFRAME)))
            return TRUE;
        RECT frame{};
        DWORD cloak = 0;
        if (!GetWindowRect(window, &frame) || !IsUsableRect(frame) ||
            FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloak, sizeof(cloak))) || cloak)
            return TRUE;
        ++state.candidates;
        if (!state.form || window == state.preferred) state.form = window;
        if (state.iconic && state.form != state.preferred && MatchesCollapsedPlacement(window, state.bounds))
        {
            ++state.matches;
            state.matchingEdge = window;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!complete || !search.form) return task;
    if (search.candidates == 1 || search.form == search.preferred) return search.form;
    return search.matches == 1 ? search.matchingEdge : task;
}

struct DockWindowTransition::PresentationBarrier
{
    explicit PresentationBarrier(std::atomic<unsigned>& jobs) : jobCount(jobs) {}
    std::atomic<unsigned>& jobCount;
    Microsoft::WRL::ComPtr<IDCompositionDesktopDevice> device;
    std::function<HRESULT(IDCompositionDesktopDevice*)> wait;
    bool minimize = false;
    std::atomic<bool> completed{false};
    HRESULT result = E_PENDING;
};

// Reserve the complete retirement owner before publishing a scene. No
// allocation or fallible thread-pool submission is needed during cancellation.
struct DockWindowTransition::RetiredScene
{
    explicit RetiredScene(std::atomic<unsigned>& jobs) : jobCount(jobs) {}

    std::atomic<unsigned>& jobCount;
    std::atomic<unsigned> references{1};
    std::atomic<bool> windowDestroyed{false};
    std::atomic<bool> completed{false};
    PTP_WORK work = nullptr;
    HWND window = nullptr;
    HANDLE token = nullptr;
    HWND source = nullptr;
    snowdesktop::dock_source_cloak::Owner owner;
    Microsoft::WRL::ComPtr<IDCompositionDesktopDevice> device;
    Microsoft::WRL::ComPtr<IDCompositionTarget> target;
    Microsoft::WRL::ComPtr<IDCompositionVisual2> visual;
    Microsoft::WRL::ComPtr<IDCompositionScaleTransform> scale;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> effect;
    Microsoft::WRL::ComPtr<IDCompositionRectangleClip> clip;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionVisual3>> strips;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionVisual2>> triangles;
    snowdesktop::dock_thumbnail::SharedVisual image, previousImage;
    std::vector<snowdesktop::dock_thumbnail::SharedVisual> images, previousImages;
    std::function<HRESULT(IDCompositionDesktopDevice*)> wait;
    std::function<BOOL(HWND, UINT, WPARAM, LPARAM)> post;

    void ReleaseResources() noexcept
    {
        // Thumbnail unregistration and COM release belong to this worker too.
        // Keep the resource budget until those releases have finished.
        image.Reset(); previousImage.Reset();
        images.clear(); previousImages.clear();
        strips.clear(); triangles.clear();
        clip.Reset(); effect.Reset(); scale.Reset(); visual.Reset();
        target.Reset(); device.Reset();
    }
    void Release() noexcept
    {
        if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
    }
    ~RetiredScene()
    {
        ReleaseResources();
        if (work) CloseThreadpoolWork(work);
        jobCount.fetch_sub(1, std::memory_order_relaxed);
    }
};

DockWindowTransition::DockWindowTransition() = default;

bool DockWindowTransition::ReserveSceneRetirement()
{
    if (sceneRetirement_) return true;
    const bool desktopSlide = effect_ == DesktopEdgeSlideEffect;
    auto& jobCount = desktopSlide ? desktopSlideRetirementJobs :
        showDesktopDockEffect_ ? showDesktopDockRetirementJobs : sceneRetirementJobs;
    const unsigned limit = desktopSlide || showDesktopDockEffect_ ? kShowDesktopSceneLimit : kDockSceneLimit;
    if (jobCount.fetch_add(1, std::memory_order_relaxed) >= limit)
    {
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    auto state = std::unique_ptr<RetiredScene>(new (std::nothrow) RetiredScene(jobCount));
    if (!state)
    {
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    try { state->wait = cleanupWait_; state->post = retirementPost_; }
    catch (...) { return false; }
    state->work = CreateThreadpoolWork(RunRetiredScene, state.get(), nullptr);
    if (!state->work) return false;
    sceneRetirement_ = std::move(state);
    return true;
}

void CALLBACK DockWindowTransition::RunRetiredScene(
    PTP_CALLBACK_INSTANCE instance, void* context, PTP_WORK)
{
    CallbackMayRunLong(instance);
    auto* state = static_cast<RetiredScene*>(context);
    // A cancelled preparation can still own the source. Release it promptly
    // even when the compositor has not finished retiring the hidden scene.
    if (state->source && SUCCEEDED(snowdesktop::dock_source_cloak::Release(state->source, state->owner)))
        state->source = nullptr;
    try
    {
        if (state->wait) state->wait(state->device.Get());
        else if (state->device && SUCCEEDED(state->device->WaitForCommitCompletion())) DwmFlush();
    }
    catch (...) { /* A failed acknowledgement still retires this hidden scene. */ }
    // The source-thread recovery timer can finish a timed-out release while
    // composition is stalled. Otherwise retain this exact old lease and retry
    // away from the UI. A newer owner is never released by this completion.
    while (state->source && IsWindow(state->source) &&
        snowdesktop::dock_source_cloak::SameOwner(state->source, state->owner))
    {
        if (SUCCEEDED(snowdesktop::dock_source_cloak::Release(state->source, state->owner))) break;
        Sleep(100);
    }
    state->ReleaseResources();
    state->completed.store(true, std::memory_order_release);
    // The HWND owns a second reference and keeps its budget until NCDESTROY.
    // Failed notification still has this worker owner and can be retried.
    while (state->window && !state->windowDestroyed.load(std::memory_order_acquire))
    {
        BOOL posted = FALSE;
        try
        {
            posted = state->post ? state->post(state->window, kRetireSceneWindow,
                reinterpret_cast<WPARAM>(state->token), reinterpret_cast<LPARAM>(state)) :
                PostMessageW(state->window, kRetireSceneWindow,
                    reinterpret_cast<WPARAM>(state->token), reinterpret_cast<LPARAM>(state));
        }
        catch (...) {}
        if (posted) break;
        Sleep(30);
    }
    state->Release();
}

void CALLBACK DockWindowTransition::RunPresentationBarrier(
    PTP_CALLBACK_INSTANCE instance, void* context)
{
    if (instance) CallbackMayRunLong(instance);
    std::unique_ptr<std::shared_ptr<PresentationBarrier>> work(
        static_cast<std::shared_ptr<PresentationBarrier>*>(context));
    auto& state = **work;
    {
        snowdesktop::performance::Scope performanceScope("dock.transition", "presentation.wait");
        try
        {
            if (state.wait) state.result = state.wait(state.device.Get());
            else
            {
                state.result = state.device->WaitForCommitCompletion();
                // Preserve each direction's acknowledgement contract. Minimize
                // uses DWM only as the original failed-commit fallback.
                if (state.minimize ? FAILED(state.result) : SUCCEEDED(state.result))
                    state.result = DwmFlush();
            }
        }
        catch (...) { state.result = E_FAIL; }
    }
    // This work owns the device and result only. Cancellation or destruction
    // never leaves a worker with a transition, HWND or host callback to touch.
    state.completed.store(true, std::memory_order_release);
    state.jobCount.fetch_sub(1, std::memory_order_relaxed);
}

bool DockWindowTransition::BeginPresentationBarrier(RestorePresentationPhase phase)
{
    if (!compositionDevice_) return false;
    // Bound outstanding waits even if DWM stalls and the user cancels/restarts.
    auto& jobCount = showDesktopDockEffect_ ? showDesktopDockPresentationWaitJobs : presentationWaitJobs;
    const unsigned limit = showDesktopDockEffect_ ? kShowDesktopSceneLimit : kDockSceneLimit;
    if (jobCount.fetch_add(1, std::memory_order_relaxed) >= limit)
    {
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    std::shared_ptr<PresentationBarrier> state;
    try
    {
        state = std::make_shared<PresentationBarrier>(jobCount);
        state->device = compositionDevice_;
        state->wait = presentationWait_;
        state->minimize = awaitingMinimizePresentation_;
    }
    catch (...)
    {
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    auto* work = new (std::nothrow) std::shared_ptr<PresentationBarrier>(state);
    if (!work)
    {
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    const BOOL queued = TrySubmitThreadpoolCallback(RunPresentationBarrier, work, nullptr);
    if (!queued)
    {
        delete work;
        jobCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    presentationBarrier_ = std::move(state);
    restorePresentationPhase_ = phase;
    presentationBarrierDeadlineMs_ = MonotonicTimeMilliseconds() + kRestoreCleanupTimeoutMs;
    return true;
}

std::optional<HRESULT> DockWindowTransition::PresentationBarrierResult(double now) const
{
    if (!presentationBarrier_) return E_UNEXPECTED;
    if (presentationBarrier_->completed.load(std::memory_order_acquire))
        return presentationBarrier_->result;
    if (now >= presentationBarrierDeadlineMs_)
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    return std::nullopt;
}

// Host and occluder bounds are physical screen pixels. The caller owns the
// resulting region, which uses host-local coordinates.
static HRGN CreateDockWindowTransitionOcclusionRegion(
    const RECT& hostBounds,
    const std::vector<RECT>& occluders)
{
    HRGN region = CreateRectRgn(0, 0,
        hostBounds.right - hostBounds.left,
        hostBounds.bottom - hostBounds.top);
    if (!region)
        return nullptr;
    for (const RECT& occluder : occluders)
    {
        RECT intersection{};
        if (!IntersectRect(&intersection, &hostBounds, &occluder))
            continue;
        OffsetRect(&intersection, -hostBounds.left, -hostBounds.top);
        HRGN excluded = CreateRectRgnIndirect(&intersection);
        const bool succeeded = excluded &&
            CombineRgn(region, region, excluded, RGN_DIFF) != ERROR;
        if (excluded)
            DeleteObject(excluded);
        if (!succeeded)
        {
            DeleteObject(region);
            return nullptr;
        }
    }
    return region;
}

bool DockWindowTransition::ApplyOcclusion(const RECT& hostBounds)
{
    std::vector<RECT> occluders;
    if (occlusionRectsProvider_ && effect_ == DesktopEdgeSlideEffect)
    {
        for (const RECT monitor : animationMonitorRects_)
        {
            RECT overlap{};
            if (!IntersectRect(&overlap, &hostBounds, &monitor)) continue;
            const auto perMonitor = occlusionRectsProvider_(overlap);
            occluders.insert(occluders.end(), perMonitor.begin(), perMonitor.end());
        }
    }
    else if (occlusionRectsProvider_)
        occluders = occlusionRectsProvider_(dockRect_);
    if (hasOcclusionRegion_ &&
        EqualRect(&hostBounds, &occlusionHostBounds_) &&
        occluders.size() == occlusionRects_.size() &&
        std::equal(occluders.begin(), occluders.end(), occlusionRects_.begin(),
            [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; }))
        return true;

    HRGN region = CreateDockWindowTransitionOcclusionRegion(hostBounds, occluders);
    if (!region)
        return false;
    if (!SetWindowRgn(hwnd_, region, FALSE))
    {
        DeleteObject(region);
        return false;
    }
    occlusionHostBounds_ = hostBounds;
    occlusionRects_ = occluders;
    hasOcclusionRegion_ = true;
    return true;
}

void DockWindowTransition::RefreshOcclusion()
{
    if (!presenting_ || !hwnd_)
        return;
    if (!ApplyOcclusion(imageHostRect_))
        CompleteImmediately();
}

void DockWindowTransition::LogPresentation(int requestedEffect,
    const wchar_t* fallbackStage)
{
    if (!diagnosticCallback_)
        return;
    wchar_t message[512]{};
    swprintf_s(message,
        L"Dock transition: hwnd=%p direction=%ls requested=%d effective=%d "
        L"image=%ls fallback=%ls result=0x%08lX imageHwnd=%p",
        static_cast<void*>(sourceWindow_),
        direction_ == DockWindowTransitionDirection::Minimize ? L"minimize" : L"restore",
        requestedEffect, effect_, imageSource_,
        fallbackStage, static_cast<unsigned long>(imageResult_), static_cast<void*>(imageWindow_));
    diagnosticCallback_(message);
}

void DockWindowTransition::LogAbort(const wchar_t* stage, HRESULT result) const
{
    if (!diagnosticCallback_) return;
    const DWORD remaining = externalMinimize_ ?
        snowdesktop::dock_minimize::RemainingRequestTime(externalMinimizeDeadline_, GetTickCount()) : 0;
    wchar_t message[256]{};
    swprintf_s(message, L"Dock animation aborted: hwnd=%p stage=%ls direction=%ls provider=%ls "
        L"hr=0x%08lX elapsedMs=%.1f external=%d remainingMs=%lu",
        static_cast<void*>(sourceWindow_), stage,
        direction_ == DockWindowTransitionDirection::Restore ? L"restore" : L"minimize",
        helperRouting_ ? L"host" : L"local", static_cast<unsigned long>(result),
        transitionStartTimeMs_ ? MonotonicTimeMilliseconds() - transitionStartTimeMs_ : 0.0,
        externalMinimize_ ? 1 : 0, remaining);
    diagnosticCallback_(message);
}

double EaseDockWindowTransition(double progress) noexcept
{
    progress = std::clamp(progress, 0.0, 1.0);
    return progress * progress * (3.0 - 2.0 * progress);
}

BYTE ResolveDockWindowTransitionOpacity(
    DockWindowTransitionDirection direction,
    double progress) noexcept
{
    const double eased =
        EaseDockWindowTransition(progress);
    const double opacity =
        direction ==
            DockWindowTransitionDirection::Minimize
        ? 255.0 * (1.0 - eased)
        : 255.0 * eased;
    return static_cast<BYTE>(std::clamp(
        static_cast<int>(std::lround(opacity)),
        0, 255));
}

static RECT InterpolateDockWindowTransitionRect(
    const RECT& from, const RECT& to, double eased) noexcept
{
    const auto interpolate = [eased](LONG start, LONG end) {
        return static_cast<LONG>(std::lround(
            start + (end - start) * eased));
    };
    RECT result{
        interpolate(from.left, to.left),
        interpolate(from.top, to.top),
        interpolate(from.right, to.right),
        interpolate(from.bottom, to.bottom)
    };
    if (result.right <= result.left)
        result.right = result.left + 1;
    if (result.bottom <= result.top)
        result.bottom = result.top + 1;
    return result;
}

RECT ResolveDockWindowImageHostRect(
    const RECT& from, const RECT& to) noexcept
{
    return {
        std::min(from.left, to.left),
        std::min(from.top, to.top),
        std::max(from.right, to.right),
        std::max(from.bottom, to.bottom)
    };
}

std::optional<RECT> ResolveDockWindowNonFullscreenHostRect(RECT host, std::span<const RECT> monitors) noexcept
{
    const auto valid = [](RECT rect) { return rect.right > rect.left && rect.bottom > rect.top; };
    if (!valid(host) || monitors.empty())
        return std::nullopt;
    const auto covers = [](RECT rect, RECT monitor) {
        return rect.left <= monitor.left && rect.top <= monitor.top && rect.right >= monitor.right &&
               rect.bottom >= monitor.bottom;
    };
    bool fullscreen = false;
    for (const RECT monitor : monitors)
    {
        if (!valid(monitor))
            return std::nullopt;
        if (!covers(host, monitor))
            continue;
        fullscreen = true;
    }
    if (!fullscreen)
        return host;
    std::optional<RECT> best;
    std::uint64_t largestArea = 0;
    // Offset displays may need different guarded edges. A single edge cannot
    // uncover both monitors; still remove at most one pixel from any edge.
    for (unsigned edges = 1; edges < 16; ++edges)
    {
        const RECT candidate{host.left + ((edges & 1u) ? 1 : 0), host.top + ((edges & 2u) ? 1 : 0),
                             host.right - ((edges & 4u) ? 1 : 0), host.bottom - ((edges & 8u) ? 1 : 0)};
        if (!valid(candidate))
            continue;
        if (std::any_of(monitors.begin(), monitors.end(), [&](RECT monitor) { return covers(candidate, monitor); }))
            continue;
        const auto area = static_cast<std::uint64_t>(static_cast<std::int64_t>(candidate.right) - candidate.left) *
                          static_cast<std::uint64_t>(static_cast<std::int64_t>(candidate.bottom) - candidate.top);
        if (area > largestArea)
        {
            best = candidate;
            largestArea = area;
        }
    }
    return best;
}

DockWindowTransition::~DockWindowTransition()
{
    if (animationScheduler_ && minimizeObservationToken_)
        animationScheduler_->Cancel(minimizeObservationToken_);
    pendingMinimizes_.Clear();
    Cancel();
    if (compositionTarget_)
        compositionTarget_->SetRoot(nullptr);
    compositionClip_.Reset();
    compositionEffect_.Reset();
    compositionScaleTransform_.Reset();
    compositionVisual_.Reset();
    compositionTarget_.Reset();
    compositionDevice_.Reset();
    if (hwnd_)
        DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    if (instance_)
        UnregisterClassW(
            kDockWindowTransitionClassName, instance_);
}

bool DockWindowTransition::Initialize(
    HINSTANCE instance,
    snowdesktop::UiAnimationScheduler* animationScheduler,
    ID2D1Device*,
    IDCompositionDesktopDevice* compositionDevice)
{
    instance_ = instance;
    animationScheduler_ = animationScheduler;
    // Keep transition transactions and completion waits independent of the
    // host's widget/desktop device. This scene uses shared visuals only and
    // needs no additional rendering surface or screenshot resource.
    compositionDevice_.Reset();
    if (compositionDevice)
        DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&compositionDevice_));
    const bool registered = RegisterWindowClass();
    if (registered) EnsureWindow();
    return registered;
}

bool DockWindowTransition::RegisterWindowClass()
{
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.cbWndExtra = sizeof(LONG_PTR);
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance_;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName =
        kDockWindowTransitionClassName;
    return RegisterClassExW(&windowClass) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool DockWindowTransition::EnsureWindow()
{
    if (hwnd_ && IsWindow(hwnd_))
        return true;
    if (!instance_)
        return false;
    // Another initialized transition can retire its last HWND and unregister
    // the shared class while this object temporarily has no presentation HWND.
    if (!RegisterWindowClass()) return false;

    DWORD style = WS_POPUP | WS_CLIPCHILDREN;
    if (effect_ == DesktopEdgeSlideEffect) style |= WS_DISABLED;
    hwnd_ = snowdesktop::CreateShellOverlayWindowEx(
        kDockWindowTransitionExStyle,
        kDockWindowTransitionClassName,
        L"Dock Window Transition",
        style,
        0, 0, 1, 1,
        nullptr, nullptr, instance_, this);
    if (!hwnd_)
        return false;
    if (!snowdesktop::dock_source_cloak::RegisterOwner(hwnd_))
    {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }

    const DWM_WINDOW_CORNER_PREFERENCE corner =
        kDockWindowTransitionCornerPreference;
    DwmSetWindowAttribute(
        hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE,
        &corner, sizeof(corner));
    const DWMNCRENDERINGPOLICY ncRendering =
        kDockWindowTransitionNcRenderingPolicy;
    DwmSetWindowAttribute(
        hwnd_, DWMWA_NCRENDERING_POLICY,
        &ncRendering, sizeof(ncRendering));
    const COLORREF borderColor =
        kDockWindowTransitionBorderColor;
    DwmSetWindowAttribute(
        hwnd_, DWMWA_BORDER_COLOR,
        &borderColor, sizeof(borderColor));
    const BOOL disableTransitions = TRUE;
    DwmSetWindowAttribute(
        hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED,
        &disableTransitions,
        sizeof(disableTransitions));
    return true;
}

struct DockWindowTransition::RemoteAnimation
{
    HWND source = nullptr;
    DockWindowTransitionDirection direction = DockWindowTransitionDirection::Minimize;
    bool pending = true;
    ULONGLONG acceptedAt = GetTickCount64();
};

struct DockWindowTransition::RestoreCloak
{
    HWND source = nullptr;
    DWORD thread = 0;
    DWORD process = 0;
    snowdesktop::dock_source_cloak::Owner owner;
    ULONGLONG deadline = 0;
    double pollDeadlineMs = 0.0;
    HRESULT result = E_ABORT;
    bool requireVisible = false;
    std::atomic<bool> completed{false};
};
DockWindowTransition::AnimationPreferences DockWindowTransition::AnimationPreferencesFor(const RECT& anchor) const
{
    if (animationPreferencesProvider_) return animationPreferencesProvider_(anchor);
    return {snowdesktop::animation::RuntimeWindowEffect(), snowdesktop::animation::RuntimeDockPosition()};
}

bool DockWindowTransition::StartHelperAnimation(HWND source, RECT anchor, HWND below, bool restore, RestoreCallback callback,
    snowdesktop::dock_window_rules::ActivationIntent* intent)
{
    namespace support = snowdesktop::window_support;
    namespace wire = support::protocol;
    auto& runtime = support::WindowSupport();
    const auto preferences = AnimationPreferencesFor(anchor);
    if (!snowdesktop::animation::RuntimeAnimationsEnabled() || preferences.effect == 0 ||
        preferences.effect == DesktopEdgeSlideEffect) return false;
    if (!helperRouting_ || runtime.Resolve(support::Capability::MinimizeAnimation, source).provider != support::Provider::Helper)
        return false;
    if (IsActive() && !remoteAnimation_) Cancel();
    auto state = std::make_shared<RemoteAnimation>();
    state->source = source;
    state->direction = restore ? DockWindowTransitionDirection::Restore : DockWindowTransitionDirection::Minimize;
    wire::Request request;
    request.command = restore ? wire::Command::StartRestore : wire::Command::StartMinimize;
    request.target = wire::Capture(source);
    // Older helpers independently activate the window after animation. Use the
    // existing native fallback until the installed helper understands cancellation.
    if (restore && intent && (!support::Contains(runtime.HelperSnapshot().capabilities,
        support::Capability::HostRestoreActivation) || !intent->AttachToRestore(request))) return false;
    request.animation = {request.target, anchor, reinterpret_cast<UINT_PTR>(below),
        static_cast<std::uint32_t>(preferences.effect),
        snowdesktop::animation::RuntimeAnimationsEnabled() ? 1u : 0u,
        static_cast<std::uint32_t>(snowdesktop::animation::RuntimeSpeedPreset(
            snowdesktop::animation::SpeedScene::WindowTransition)),
        static_cast<std::uint32_t>(snowdesktop::animation::detail::frameLimit.load()),
        static_cast<std::uint32_t>(preferences.position)};
    if (!runtime.Submit(request, [weak = std::weak_ptr<RemoteAnimation>(state), callback = std::move(callback), identity = request.target](const auto& response) {
        const auto active = weak.lock();
        if (!active) return;
        active->pending = false;
        if (callback && wire::Current(identity))
            callback(wire::Window(identity), response.succeeded ? DockWindowRestoreTransitionPhase::ActivateRestored :
                DockWindowRestoreTransitionPhase::FallbackWithoutAnimation);
    })) return false;
    remoteAnimation_ = std::move(state);
    ObserveMinimize(source, anchor, true);
    return true;
}
bool DockWindowTransition::StartMinimize(
    HWND sourceWindow, RECT dockRect,
    HWND keepBelowWindow, std::function<void(HWND)> minimizeRequest)
{
    interruptedRestore_.reset();
    if (snowdesktop::dock_minimize::UsesNativeTransition(sourceWindow)) return false;
    if (StartHelperAnimation(sourceWindow, dockRect, keepBelowWindow, false)) return true;
    if (helperRouting_ && snowdesktop::window_support::WindowSupport().Resolve(
            snowdesktop::window_support::Capability::MinimizeAnimation, sourceWindow).provider !=
            snowdesktop::window_support::Provider::InProcess) return false;
    ObserveMinimize(sourceWindow, dockRect, true);
    if (IsActiveFor(sourceWindow) && pendingRestoreReversal_ && !pendingRestoreReversal_->showDesktopDeadline)
    {
        // Let the outstanding restore settle before sending a newer minimize.
        pendingRestoreReversal_->minimizeRequest = std::move(minimizeRequest);
        return true;
    }
    const bool crossMonitorReversal = minimizeRequest && sourceWindow_ == sourceWindow && imageWindow_ &&
        direction_ == DockWindowTransitionDirection::Restore && !IsRectEmpty(&dockRect) &&
        MonitorFromRect(&dockRect, MONITOR_DEFAULTTONEAREST) != MonitorFromWindow(imageWindow_, MONITOR_DEFAULTTONEAREST);
    const auto process = sourceProcess_;
    const auto thread = sourceThread_;
    const bool alreadyPending = IsActiveFor(sourceWindow) && (awaitingMinimizePresentation_ || externalMinimize_);
    const bool started = Start(
        sourceWindow, dockRect,
        DockWindowTransitionDirection::Minimize,
        {}, keepBelowWindow);
    if (started && minimizeRequest && !alreadyPending)
    {
        if (awaitingMinimizePresentation_) minimizeRequest_ = std::move(minimizeRequest);
        else if (SourceIdentityCurrent()) minimizeRequest(sourceWindow_);
    }
    // Only an unavailable image API justifies routing future requests away
    // from this provider. A temporary presentation failure is per operation.
    if (!started && helperRouting_ && nativeFallbackRequested_ && imageResult_ == E_NOTIMPL)
    {
        snowdesktop::window_support::WindowSupport().RecordFailure(snowdesktop::window_support::Capability::MinimizeAnimation,
            sourceWindow, snowdesktop::window_support::Provider::InProcess, ERROR_NOT_SUPPORTED);
        return StartHelperAnimation(sourceWindow, dockRect, keepBelowWindow, false);
    }
    // Before the restore image is bound, reversal can only retire the
    // presentation. The caller then posts the native minimize. Its CBT
    // callback must still use the Dock clicked on the other monitor.
    if (!started && crossMonitorReversal)
        interruptedRestore_ = InterruptedRestore{sourceWindow, process, thread, dockRect, GetTickCount()};
    return started;
}

void DockWindowTransition::SetMinimizeCompletionCallbacks(MinimizeTargetProvider target,
    std::function<void(const MinimizeTarget&)> completed)
{
    if (animationScheduler_ && minimizeObservationToken_)
        animationScheduler_->Cancel(minimizeObservationToken_);
    minimizeObservationToken_ = 0;
    pendingMinimizes_.Clear();
    interruptedRestore_.reset();
    minimizeTargetProvider_ = std::move(target);
    minimizeCompletedCallback_ = std::move(completed);
}

std::optional<DockWindowTransition::MinimizeTarget> DockWindowTransition::ResolveMinimizeTarget(
    HWND source, std::optional<RECT> anchor) const
{
    return minimizeTargetProvider_ ? minimizeTargetProvider_(source, anchor) : std::nullopt;
}

std::optional<DockWindowTransition::MinimizeTarget> DockWindowTransition::ResolveExternalMinimizeTarget(HWND source)
{
    if (interruptedRestore_ && interruptedRestore_->source == source)
    {
        const auto request = *interruptedRestore_;
        interruptedRestore_.reset();
        DWORD process = 0;
        if (GetTickCount() - request.tick <= snowdesktop::dock_minimize::kRequestTimeoutMs &&
            request.thread && GetWindowThreadProcessId(source, &process) == request.thread &&
            process == request.process && MonitorFromRect(&request.anchor, MONITOR_DEFAULTTONULL))
            return ResolveMinimizeTarget(source, request.anchor);
    }
    return ResolveMinimizeTarget(source);
}

void DockWindowTransition::ObserveMinimize(HWND source, std::optional<RECT> anchor, bool explicitAction)
{
    if (!animationScheduler_ || !minimizeCompletedCallback_ || !source || !IsWindow(source)) return;
    if (const HWND root = GetAncestor(source, GA_ROOT)) source = root;
    if (explicitAction && IsIconic(source) &&
        !(IsActiveFor(source) && GetDirection() == DockWindowTransitionDirection::Restore)) return;
    DWORD process = 0;
    GetWindowThreadProcessId(source, &process);
    if (!explicitAction)
    {
        if (!pendingMinimizes_.Contains(source, process)) pendingMinimizes_.Forget(source);
        if (pendingMinimizes_.Completed(source) && !IsIconic(source)) pendingMinimizes_.Forget(source);
        if (pendingMinimizes_.Contains(source, process)) return; // Retain the Dock clicked on another screen.
    }
    if (const auto target = ResolveMinimizeTarget(source, anchor))
    {
        pendingMinimizes_.Track(source, process, *target, GetTickCount64());
        ScheduleMinimizeObservation();
    }
}

void DockWindowTransition::ObserveNativeMinimize(HWND source)
{
    ObserveMinimize(source, {}, false);
}

void DockWindowTransition::ForgetNativeMinimize(HWND source)
{
    if (interruptedRestore_ && interruptedRestore_->source == source) interruptedRestore_.reset();
    pendingMinimizes_.Forget(source);
}

void DockWindowTransition::ScheduleMinimizeObservation()
{
    if (!animationScheduler_ || minimizeObservationToken_ || pollingMinimizeObservation_ ||
        !pendingMinimizes_.Waiting()) return;
    minimizeObservationToken_ = animationScheduler_->ScheduleOnce(20, [this](snowdesktop::UiScheduleToken) {
        minimizeObservationToken_ = 0;
        PollMinimizeObservation();
    });
}

void DockWindowTransition::PollMinimizeObservation()
{
    pollingMinimizeObservation_ = true;
    pendingMinimizes_.Poll(GetTickCount64(), [this](HWND source) {
        snowdesktop::dock_minimize_completion::WindowState state;
        if (!IsWindow(source)) return state;
        GetWindowThreadProcessId(source, &state.process);
        state.minimized = IsIconic(source) != FALSE;
        const bool active = IsActiveFor(source);
        state.minimizing = active && GetDirection() == DockWindowTransitionDirection::Minimize;
        state.restoring = active && GetDirection() == DockWindowTransitionDirection::Restore;
        return state;
    }, [this](const MinimizeTarget& target) {
        if (minimizeCompletedCallback_) minimizeCompletedCallback_(target);
    });
    pollingMinimizeObservation_ = false;
    ScheduleMinimizeObservation();
}

bool DockWindowTransition::StartExternalMinimize(HWND sourceWindow, RECT dockRect,
    DWORD deadline, HWND keepBelowWindow, const DesktopSlideDestinationProvider& desktopDestination,
    bool prepareForShowDesktop)
{
    if (!deadline || IsActive() || !snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()))
        return false;
    if (helperRouting_ && snowdesktop::window_support::WindowSupport().Resolve(
            snowdesktop::window_support::Capability::MinimizeAnimation, sourceWindow).provider !=
            snowdesktop::window_support::Provider::InProcess)
        return false;
    // CBT will still perform the original native minimize. Starting a helper
    // command here could dispatch a second native request for the same action.
    ObserveMinimize(sourceWindow, dockRect, true);
    if (!Start(sourceWindow, dockRect, DockWindowTransitionDirection::Minimize, {}, keepBelowWindow,
            deadline, desktopDestination, prepareForShowDesktop))
        return false;
    externalMinimize_ = true;
    externalMinimizeObserved_ = IsIconic(sourceWindow) != FALSE;
    externalMinimizeDeadline_ = deadline;
    // Explorer minimizes the group after preparation. Some windows report
    // their iconic state later than the synchronous handoff deadline.
    externalMinimizeObservationDeadline_ = GetTickCount64() +
        (desktopDestination || prepareForShowDesktop ? snowdesktop::dock_minimize::kShowDesktopActionTimeoutMs :
            snowdesktop::dock_minimize::kRequestTimeoutMs);
    if (!snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()) ||
        (awaitingMinimizePresentation_ &&
         !SetPropW(hwnd_, snowdesktop::dock_minimize::kPresentationDeadlineProperty, ULongToHandle(deadline))))
    {
        LogAbort(L"external-minimize-setup", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        Finish();
        return false;
    }
    return true;
}

void DockWindowTransition::CancelExternalMinimize(HWND sourceWindow, DWORD deadline)
{
    if (externalMinimize_ && sourceWindow_ == sourceWindow && externalMinimizeDeadline_ == deadline)
    {
        if (awaitingMinimizePresentation_)
        {
            if (pendingExternalRestore_) CompleteImmediately();
            else Finish();
            return;
        }
        // This message reports a SendMessageTimeout failure. The hook still
        // executes the original action, so cancellation is not a native veto.
        // Do not extend the observation deadline on repeated timeout reports.
        if (IsIconic(sourceWindow_)) externalMinimizeObserved_ = true;
    }
}

bool DockWindowTransition::StartRestore(
    HWND sourceWindow, RECT dockRect,
    RestoreCallback restoreCallback,
    HWND keepBelowWindow, snowdesktop::dock_window_rules::ActivationIntent* intent)
{
    interruptedRestore_.reset();
    if (snowdesktop::dock_minimize::UsesNativeTransition(sourceWindow)) return false;
    if (StartHelperAnimation(sourceWindow, dockRect, keepBelowWindow, true, restoreCallback, intent)) return true;
    if (helperRouting_ && snowdesktop::window_support::WindowSupport().Resolve(
            snowdesktop::window_support::Capability::MinimizeAnimation, sourceWindow).provider !=
            snowdesktop::window_support::Provider::InProcess) return false;
    if (!restoreCallback)
        return false;
    const bool started = Start(
        sourceWindow, dockRect,
        DockWindowTransitionDirection::Restore,
        restoreCallback,
        keepBelowWindow);
    if (!started && helperRouting_ && nativeFallbackRequested_ && imageResult_ == E_NOTIMPL)
    {
        snowdesktop::window_support::WindowSupport().RecordFailure(snowdesktop::window_support::Capability::MinimizeAnimation,
            sourceWindow, snowdesktop::window_support::Provider::InProcess, ERROR_NOT_SUPPORTED);
        return StartHelperAnimation(sourceWindow, dockRect, keepBelowWindow, true, std::move(restoreCallback), intent);
    }
    return started;
}

bool DockWindowTransition::StartExternalRestore(HWND sourceWindow, DWORD deadline,
    const DesktopSlideDestinationProvider& desktopDestination, RECT dockRect)
{
    if (snowdesktop::dock_minimize::UsesNativeTransition(sourceWindow) ||
        !snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()))
        return false;
    if (IsActive()) Finish();
    // The caller is inside the native window's restore notification. The
    // overlay follows that operation and never submits a second restore.
    return Start(sourceWindow, dockRect, DockWindowTransitionDirection::Restore,
        [](HWND, DockWindowRestoreTransitionPhase) {}, nullptr, deadline, desktopDestination, IsUsableRect(dockRect));
}

bool DockWindowTransition::ReverseShowDesktop(
    DockWindowTransitionDirection direction, DWORD deadline, bool slideToEdge)
{
    const bool restoring = direction == DockWindowTransitionDirection::Restore;
    const bool atEdge = restoring && slideToEdge && awaitingSlideOutPresentation_;
    if (GetDirection() == direction || (effect_ == DesktopEdgeSlideEffect) != slideToEdge ||
        !presenting_ || !sourceCloaked_ || !UsesCompositionImage() || restoreCloak_ ||
        ((presentationBarrier_ || awaitingSlideOutPresentation_) && !atEdge) || !SourceIdentityCurrent() ||
        !ImageIdentityCurrent() ||
        (IsIconic(sourceWindow_) != FALSE) != restoring ||
        !snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount()) ||
        !snowdesktop::dock_source_cloak::SameOwner(sourceWindow_, snowdesktop::dock_source_cloak::CaptureOwner(hwnd_)))
        return false;

    // Explorer still owns the native operation and the existing cloak stays
    // with this presentation through the change of direction.
    RestoreCallback restore;
    if (restoring) restore = [](HWND, DockWindowRestoreTransitionPhase) {};
    if (atEdge)
    {
        // The endpoint wait only guards detaching the outgoing image. Keep
        // that image and its exact lease for the reverse instead. The old
        // worker owns its own barrier and cannot finish this transition.
        if (!BeginRestoreReversal(std::move(restore), deadline)) return false;
        awaitingSlideOutPresentation_ = false;
        presentationBarrier_.reset();
        presentationBarrierDeadlineMs_ = 0.0;
        return true;
    }
    if (restoring && compositionTimelineActive_) return BeginRestoreReversal(std::move(restore), deadline);
    pendingRestoreReversal_.reset();
    return Reverse(direction, std::move(restore), deadline);
}

bool DockWindowTransition::BeginRestoreReversal(RestoreCallback restoreCallback, DWORD showDesktopDeadline)
{
    // Leave the outgoing curves committed and replace only the completion
    // wake while the real window is restoring under the existing cloak.
    const auto token = animationScheduler_->StartAnimation(snowdesktop::UiAnimationSurface::WindowTransition,
        [this](double now) { return AwaitReverseGeometry(now); });
    if (!token) return false;
    if (animationToken_) animationScheduler_->Cancel(animationToken_);
    animationToken_ = token;
    pendingRestoreReversal_.emplace();
    pendingRestoreReversal_->showDesktopDeadline = showDesktopDeadline;
    restoreCallback_ = std::move(restoreCallback);
    restoreRequested_ = false;
    restoreCleanupDeadlineMs_ = MonotonicTimeMilliseconds() + kRestoreCleanupTimeoutMs;
    restoreGeometryStableTimeMs_ = 0.0;
    if (!showDesktopDeadline && !BeginRestoreCloak())
    {
        Finish();
        return false;
    }
    if (diagnosticCallback_)
    {
        wchar_t message[188]{};
        swprintf_s(message, L"Dock restore reversal preparing: hwnd=%p presentation=%p desktop=%d",
            static_cast<void*>(sourceWindow_), static_cast<void*>(hwnd_), showDesktopDeadline != 0);
        diagnosticCallback_(message);
    }
    return true;
}

bool DockWindowTransition::AwaitReverseGeometry(double now)
{
    if (!pendingRestoreReversal_) return false;
    if (!SourceIdentityCurrent() || !ImageIdentityCurrent() ||
        !snowdesktop::animation::RuntimeAnimationsEnabled() || now >= restoreCleanupDeadlineMs_)
    {
        CompleteImmediately();
        return false;
    }
    if (restoreCloak_)
    {
        if (!restoreCloak_->completed.load(std::memory_order_acquire)) return true;
        const HRESULT result = restoreCloak_->result;
        restoreCloak_.reset();
        if (FAILED(result))
        {
            LogAbort(L"restore-reversal-source", result);
            CompleteImmediately();
            return false;
        }
        if (!pendingRestoreReversal_->minimizeRequest)
        {
            const auto token = animationToken_;
            RequestRestoreForAnimation();
            if (animationToken_ != token) return false;
        }
    }

    RECT frame{};
    if (!RestoreGeometryReady(frame))
    {
        restoreGeometryStableTimeMs_ = 0.0;
        return true;
    }
    if (restoreGeometryStableTimeMs_ <= 0.0 || !EqualRect(&frame, &restoreGeometryRect_))
    {
        restoreGeometryRect_ = frame;
        restoreGeometryStableTimeMs_ = now;
        return true;
    }
    if (now - restoreGeometryStableTimeMs_ < kRestorePresentationDelayMs) return true;

    auto reversal = std::move(*pendingRestoreReversal_);
    pendingRestoreReversal_.reset();
    const auto identity = snowdesktop::window_support::protocol::Capture(sourceWindow_);
    if (reversal.minimizeRequest)
    {
        if (!Reverse(DockWindowTransitionDirection::Minimize, {})) Finish();
        if (*reversal.minimizeRequest && snowdesktop::window_support::protocol::Current(identity))
            (*reversal.minimizeRequest)(snowdesktop::window_support::protocol::Window(identity));
        return false;
    }
    const auto callback = std::move(restoreCallback_);
    if (!Reverse(DockWindowTransitionDirection::Restore, callback, reversal.showDesktopDeadline, true))
    {
        Finish();
        if (!reversal.showDesktopDeadline && callback && snowdesktop::window_support::protocol::Current(identity))
            callback(snowdesktop::window_support::protocol::Window(identity),
                DockWindowRestoreTransitionPhase::FallbackWithoutAnimation);
        return false;
    }
    if (preparingRestore_) PrepareRestoredWindow(now);
    if (reversal.showDesktopDeadline && diagnosticCallback_)
        diagnosticCallback_(L"Show Desktop: restore reversal joined after geometry ready");
    return false;
}

bool DockWindowTransition::Start(
    HWND sourceWindow, RECT dockRect,
    DockWindowTransitionDirection direction,
    RestoreCallback restoreCallback,
    HWND keepBelowWindow, DWORD nativeDeadline,
    const DesktopSlideDestinationProvider& desktopDestination, bool prepareForShowDesktop)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "prepare");
    nativeFallbackRequested_ = false;
    const auto preferences = AnimationPreferencesFor(dockRect);
    if (!SystemWindowAnimationsEnabled(preferences.effect) ||
        !sourceWindow || !IsWindow(sourceWindow) ||
        (preferences.effect != DesktopEdgeSlideEffect && !IsUsableRect(dockRect)))
        return false;

    HWND root = GetAncestor(sourceWindow, GA_ROOT);
    sourceWindow = root ? root : sourceWindow;
    std::erase_if(lastVisibleRects_, [](const auto& entry) { return !IsWindow(entry.first); });
    if (IsActiveFor(sourceWindow) && pendingRestoreReversal_ && !pendingRestoreReversal_->showDesktopDeadline &&
        direction == DockWindowTransitionDirection::Restore)
    {
        pendingRestoreReversal_->minimizeRequest.reset();
        restoreCallback_ = std::move(restoreCallback);
        return true;
    }
    if (IsActiveFor(sourceWindow) && pendingExternalRestore_ &&
        direction == DockWindowTransitionDirection::Minimize)
    {
        pendingExternalRestore_ = false;
        restoreCallback_ = {};
        if (!awaitingMinimizePresentation_ && !ScheduleAnimationWake()) CompleteImmediately();
        return IsActive();
    }
    if (IsActiveFor(sourceWindow) && pendingExternalRestore_ &&
        direction == DockWindowTransitionDirection::Restore)
    {
        restoreCallback_ = std::move(restoreCallback);
        return true;
    }
    const auto startAction =
        ResolveDockWindowTransitionStartAction(
            IsActive(),
            sourceWindow_ == sourceWindow,
            direction_ == direction,
            awaitingRestoreVisibility_);
    if (startAction ==
        DockWindowTransitionStartAction::ContinueActive)
    {
        if (direction ==
                DockWindowTransitionDirection::Restore &&
            restoreCallback)
        {
            restoreCallback_ =
                std::move(restoreCallback);
        }
        return true;
    }
    if (startAction ==
        DockWindowTransitionStartAction::ReverseActive)
    {
        if (restoreCloak_ || !UsesCompositionImage())
        {
            // A pending restore can still own the source cloak or have only
            // an empty presentation. Retire it before the newer minimize.
            Finish();
            return false;
        }
        if (awaitingMinimizePresentation_)
        {
            if (externalMinimize_)
            {
                // The CBT hook must still execute its original operation.
                // Keep the aligned image, then reverse under the same cloak
                // only after that native minimize has actually happened.
                pendingExternalRestore_ = true;
                restoreCallback_ = std::move(restoreCallback);
                return true;
            }
            // No native minimize or cloak has occurred yet. Retire the exact
            // aligned duplicate and activate the still-visible real window.
            const bool current = SourceIdentityCurrent();
            Finish();
            if (current && restoreCallback)
                restoreCallback(sourceWindow, DockWindowRestoreTransitionPhase::ActivateRestored);
            return current;
        }
        if (direction == DockWindowTransitionDirection::Restore && compositionTimelineActive_ &&
            sourceCloaked_ && IsIconic(sourceWindow_) && SourceIdentityCurrent() &&
            snowdesktop::dock_source_cloak::SameOwner(sourceWindow_, snowdesktop::dock_source_cloak::CaptureOwner(hwnd_)))
            return BeginRestoreReversal(std::move(restoreCallback));
        return Reverse(
            direction,
            std::move(restoreCallback));
    }
    if (startAction ==
        DockWindowTransitionStartAction::
            InterruptRestoreHandoff)
    {
        // The restore image has already reached its destination and the real
        // window is only waiting for the asynchronous SW_RESTORE to settle.
        // A new minimize request must remove that old image immediately;
        // otherwise it can mask the new native request for the entire cleanup
        // timeout. Start a fresh custom transition only when the real window
        // is already available to capture.
        Finish();
        if (direction ==
                DockWindowTransitionDirection::Minimize &&
            IsIconic(sourceWindow))
            return false;
    }

    Cancel();
    if (sourceCloaked_) return false;
    sourceWindow_ = sourceWindow;
    sourceThread_ = GetWindowThreadProcessId(sourceWindow_, &sourceProcess_);
    imageWindow_ = ResolveImageWindow(sourceWindow_);
    // Consume the previous hint even if this attempt falls back to native
    // handling. A subsequent minimize must establish its own visible form.
    if (!minimizedForms.empty()) minimizedForms.erase(sourceWindow_);
    direction_ = direction;
    transitionStartTimeMs_ = MonotonicTimeMilliseconds();
    restoreCallback_ = std::move(restoreCallback);
    effect_ = preferences.effect;
    showDesktopDockEffect_ = prepareForShowDesktop;
    const bool desktopSlide = effect_ == DesktopEdgeSlideEffect;
    const bool restoring = direction_ == DockWindowTransitionDirection::Restore;
    const bool nativeSlide = nativeDeadline && (desktopSlide || restoring || prepareForShowDesktop);
    const bool stageDockMinimize = prepareForShowDesktop && !restoring;
    followSourceStack_ = desktopSlide || (restoring && prepareForShowDesktop);
    const int requestedEffect = effect_;
    imageSource_ = L"unavailable";
    imageResult_ = S_OK;
    genieEdge_ = static_cast<snowdesktop::dock_genie::Edge>(
        std::clamp(preferences.position, 0, 3));

    RECT windowRect{};
    if (direction_ == DockWindowTransitionDirection::Minimize)
    {
        if ((desktopSlide && IsIconic(sourceWindow_)) || !ResolveVisibleWindowRect(imageWindow_, windowRect))
        {
            Cancel();
            return false;
        }
        lastVisibleRects_[imageWindow_] = windowRect;
        if (imageWindow_ != sourceWindow_)
        {
            std::erase_if(minimizedForms, [](const auto& entry) {
                return !identity::Current(entry.second) ||
                    GetWindow(identity::Window(entry.second), GW_OWNER) != entry.first;
            });
            minimizedForms.emplace(sourceWindow_, identity::Capture(imageWindow_));
        }
    }
    else
    {
        // 失败检查：恢复动画只应在窗口确实处于最小化时播放。最小化命令
        // 可能被无响应进程丢弃（窗口从未进入 IsIconic），此时播放动画只会
        // 在幻影位置等待一个永远不会发生的恢复，看起来像动画卡死。
        if (!ResolveRestoreWindowRect(imageWindow_, windowRect) || !IsIconic(sourceWindow_) ||
            (effect_ == DesktopEdgeSlideEffect && !IsWindowVisible(sourceWindow_)))
        {
            Cancel();
            return false;
        }
    }
    windowRect_ = windowRect;
    dockRect_ = dockRect;
    if (!EnumDisplayMonitors(nullptr, nullptr, CollectAnimationMonitor,
            reinterpret_cast<LPARAM>(&animationMonitorRects_)))
    {
        Cancel();
        nativeFallbackRequested_ = true;
        return false;
    }
    if (effect_ == DesktopEdgeSlideEffect)
    {
        const auto destination = desktopDestination
            ? desktopDestination(windowRect_, animationMonitorRects_)
            : snowdesktop::window_edge_slide::ResolveDestination(windowRect_, animationMonitorRects_);
        if (!destination)
        {
            Cancel();
            return false;
        }
        dockRect_ = destination->bounds;
        genieEdge_ = destination->edge;
        desktopSlideAnchor_ = destination->outsideFrame;
        desktopSlideTangent_ = destination->tangent;
    }
    const RECT transitionAnchor = ResolveTransitionAnchor();
    fromRect_ = direction_ ==
            DockWindowTransitionDirection::Minimize
        ? windowRect_ : transitionAnchor;
    toRect_ = direction_ ==
            DockWindowTransitionDirection::Minimize
        ? transitionAnchor : windowRect_;
    if (effect_ == 2)
        fromRect_ = toRect_ = windowRect_;
    collapseFrom_ = direction_ == DockWindowTransitionDirection::Minimize ? 0.0 : 1.0;
    collapseTo_ = 1.0 - collapseFrom_;
    lastCollapse_ = collapseFrom_;
    animationFromOpacity_ =
        ResolveDockWindowTransitionOpacity(
            direction_, 0.0);
    animationToOpacity_ =
        ResolveDockWindowTransitionOpacity(
            direction_, 1.0);
    if (effect_ == DesktopEdgeSlideEffect)
        animationFromOpacity_ = animationToOpacity_ = 255;
    animationDurationMs_ = TransitionDuration(effect_);

    if (!EnsureWindow())
    {
        Cancel();
        return false;
    }
    // Initialize can create the HWND before its animation effect is known.
    if (desktopSlide && IsWindowEnabled(hwnd_)) EnableWindow(hwnd_, FALSE);

    // These restores start with no visible image. Bind the shared image
    // after the cloaked source has settled at its restored size.
    const bool deferImage = restoring && (imageWindow_ != sourceWindow_ || effect_ == 3 || effect_ == 4 || nativeDeadline);
    const auto& imageApi = snowdesktop::dock_thumbnail::WindowImageApi();
    if (deferImage && (!imageApi.create || !imageApi.querySize))
        imageResult_ = E_NOTIMPL;
    const bool sceneReady = deferImage
        ? SUCCEEDED(imageResult_) && EnsureCompositionVisuals()
        : CreateSharedWindowImage();
    if (!sceneReady)
    {
        LogPresentation(requestedEffect, L"native-system-animation");
        Cancel();
        nativeFallbackRequested_ = true;
        return false;
    }
    if (deferImage) imageSource_ = L"deferred-restore";

    // Use the collapsed bounds until the native window supplies its restored
    // geometry for the full animation envelope.
    imageHostRect_ = deferImage ? dockRect_ : ResolveImageHostRect();
    const auto safeHost = ResolveDockWindowNonFullscreenHostRect(
        imageHostRect_, animationMonitorRects_);
    if (!safeHost)
    {
        if (diagnosticCallback_)
            diagnosticCallback_(L"Dock animation fallback: host would cover a complete monitor");
        Cancel();
        nativeFallbackRequested_ = true;
        return false;
    }
    imageHostRect_ = *safeHost;
    const int hostWidth = std::max(
        1L, imageHostRect_.right -
            imageHostRect_.left);
    const int hostHeight = std::max(
        1L, imageHostRect_.bottom -
            imageHostRect_.top);
    // The host callback keeps entire Dock content/backdrop pairs above us.
    // Only legacy callers without that callback use the single-window anchor.
    const HWND insertAfter = ResolveDockWindowTransitionInsertAfter(keepBelowWindow, static_cast<bool>(presentationCallback_));
    SetWindowPos(
        hwnd_, insertAfter,
        imageHostRect_.left,
        imageHostRect_.top,
        hostWidth, hostHeight,
        SWP_NOACTIVATE);

    const bool firstFrameReady = deferImage
        ? ApplyOcclusion(imageHostRect_) && SUCCEEDED(compositionDevice_->Commit())
        : ApplyFrame(0.0);
    if (!firstFrameReady)
    {
        LogAbort(L"first-frame");
        Cancel();
        return false;
    }
    if (!ImageIdentityCurrent() || (desktopSlide && !restoring && IsIconic(sourceWindow_)))
    {
        Cancel();
        return false;
    }

    presenting_ = true;
    if (presentationCallback_)
        presentationCallback_(hwnd_);
    RefreshOcclusion();
    if (!presenting_)
        return false;
    if (diagnosticCallback_)
        diagnosticCallback_(L"Dock taskbar phase: overlay-before-show");
    if (stageDockMinimize)
        RemovePropW(hwnd_, DesktopDockStackReadyProperty);
    if (followSourceStack_ || stageDockMinimize)
    {
        // The first image replaces the source at the same stack position.
        // Only the completed outgoing Dock group is promoted above Explorer.
        if (!SetWindowPos(hwnd_, imageWindow_, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW))
        {
            LogAbort(L"show-desktop-window-order", HRESULT_FROM_WIN32(GetLastError()));
            Cancel();
            return false;
        }
    }
    else ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    if (diagnosticCallback_)
        diagnosticCallback_(L"Dock taskbar phase: overlay-after-show");
    if (RequiresDockWindowTransitionCompositionBarrier(direction_) && !nativeSlide)
    {
        // Keep the source visible and the overlay at its exact first frame.
        // Neither a compositor timeline nor a native minimize runs until the
        // worker acknowledges this commit. No worker owns an HWND or callback.
        if (!GetWindowRect(imageWindow_, &minimizeSourceWindowRect_) ||
            !SetPropW(sourceWindow_, snowdesktop::dock_minimize::kPresentationPendingProperty, hwnd_))
        {
            Cancel();
            return false;
        }
        awaitingMinimizePresentation_ = true;
        if (!BeginPresentationBarrier(RestorePresentationPhase::None) || !ScheduleAnimationWake())
        {
            LogAbort(L"minimize-presentation-schedule");
            Cancel();
            return false;
        }
        LogPresentation(requestedEffect, L"shared-window");
        return true;
    }

    animationStartTimeMs_ = MonotonicTimeMilliseconds();
    minimizeObserved_ = false;
    minimizeCleanupDeadlineMs_ = animationStartTimeMs_ + animationDurationMs_ + kMinimizeCleanupTimeoutMs;
    awaitingRestoreVisibility_ = false;
    restoreCleanupDeadlineMs_ = 0.0;
    restoreVisibleTimeMs_ = 0.0;
    restoreFadeStartTimeMs_ = 0.0;
    if (nativeSlide)
    {
        // The first visual is queued. Acknowledge the handoff while the
        // original CBT request is still on the source thread.
        const bool canCloak = (restoring || !IsIconic(sourceWindow_)) &&
            snowdesktop::dock_minimize::RequestIsCurrent(nativeDeadline, GetTickCount()) &&
            SetPropW(hwnd_, snowdesktop::dock_minimize::kPresentationDeadlineProperty,
                ULongToHandle(nativeDeadline));
        const bool cloaked = canCloak && AcquireSourceCloak(restoring) && sourceCloaked_;
        RemovePropW(hwnd_, snowdesktop::dock_minimize::kPresentationDeadlineProperty);
        if (!cloaked || (!restoring && IsIconic(sourceWindow_)) ||
            !snowdesktop::dock_minimize::RequestIsCurrent(nativeDeadline, GetTickCount()))
        {
            LogAbort(L"native-slide-handoff", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            Finish();
            return false;
        }
        if (restoring) RequestRestoreForAnimation();
        else
        {
            animationStartTimeMs_ = MonotonicTimeMilliseconds();
            minimizeCleanupDeadlineMs_ = animationStartTimeMs_ + animationDurationMs_ + kMinimizeCleanupTimeoutMs;
        }
    }
    else if (restoring && !BeginRestoreCloak()) { Finish(); return false; }
    bool scheduled = true;
    if (stageDockMinimize) scheduled = ScheduleShowDesktopDockStack();
    // For the edge effect the desktop controller assigns the group's clock.
    else if (!desktopSlide || restoring)
        scheduled = ScheduleAnimationWake();
    if (!scheduled)
    {
        LogAbort(L"schedule");
        Finish();
        return false;
    }
    LogPresentation(requestedEffect, L"shared-window");
    return true;
}

bool DockWindowTransition::ScheduleShowDesktopDockStack()
{
    if (!animationScheduler_) return false;
    // The ordering pass may run after Explorer has resumed native minimize.
    const ULONGLONG deadline = GetTickCount64() + snowdesktop::dock_minimize::kShowDesktopActionTimeoutMs;
    animationToken_ = animationScheduler_->ScheduleInterval(3,
        [this, deadline](snowdesktop::UiScheduleToken token) {
            if (animationToken_ != token) return;
            const bool ready = GetPropW(hwnd_, DesktopDockStackReadyProperty) != nullptr;
            if (!ready && GetTickCount64() < deadline) return;
            animationScheduler_->Cancel(token);
            animationToken_ = 0;
            awaitingShowDesktopDockStack_ = false;
            RemovePropW(hwnd_, DesktopDockStackReadyProperty);
            if (!ready || !SourceIdentityCurrent() || !ImageIdentityCurrent() || !ScheduleAnimationWake())
            {
                LogAbort(ready ? L"show-desktop-dock-schedule" : L"show-desktop-dock-stack-timeout");
                Finish();
            }
        });
    awaitingShowDesktopDockStack_ = animationToken_ != 0;
    return awaitingShowDesktopDockStack_;
}

bool DockWindowTransition::IsWaitingForDesktopSlideOut() const
{
    return effect_ == DesktopEdgeSlideEffect && direction_ == DockWindowTransitionDirection::Minimize &&
        IsActive() && !animationToken_;
}

std::optional<LARGE_INTEGER> DockWindowTransition::BeginDesktopSlideOut(LARGE_INTEGER beginTime)
{
    if (!IsWaitingForDesktopSlideOut()) return std::nullopt;
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        LogAbort(L"desktop-slide-clock");
    else if (!HasDesktopSlideSource() || (minimizeObserved_ && !IsIconic(sourceWindow_)))
        LogAbort(L"desktop-slide-source");
    else if (!snowdesktop::animation::RuntimeAnimationsEnabled())
        LogAbort(L"desktop-slide-disabled");
    else if (ScheduleAnimationWake(beginTime))
    {
        // Propagate the actual compositor start to windows joining this slide.
        LARGE_INTEGER actualStart{};
        actualStart.QuadPart = std::llround(animationStartTimeMs_ * static_cast<double>(frequency.QuadPart) / 1000.0);
        return actualStart;
    }
    else LogAbort(L"desktop-slide-start");
    Finish();
    return std::nullopt;
}

bool DockWindowTransition::HasDesktopSlideSource() const
{
    // A native minimize can transiently clear visibility before marking the
    // window iconic. The accepted outgoing image owns that handoff by itself.
    return SourceIdentityCurrent() && ImageIdentityCurrent() &&
        (pendingRestoreReversal_ || IsWindowVisible(sourceWindow_) ||
        (direction_ == DockWindowTransitionDirection::Minimize && (externalMinimize_ || IsIconic(sourceWindow_))));
}

bool DockWindowTransition::SourceIdentityCurrent() const
{
    DWORD process = 0;
    return sourceWindow_ && sourceThread_ &&
        GetWindowThreadProcessId(sourceWindow_, &process) == sourceThread_ && process == sourceProcess_ &&
        (!awaitingMinimizePresentation_ ||
            GetPropW(sourceWindow_, snowdesktop::dock_minimize::kPresentationPendingProperty) == hwnd_);
}

bool DockWindowTransition::ImageIdentityCurrent() const noexcept
{
    // The owned HWND may be destroyed or detached during the handoff. Its
    // loss must not cancel the user's native command for a still-live task.
    return imageWindow_ == sourceWindow_ ||
        (GetWindowThreadProcessId(imageWindow_, nullptr) == sourceThread_ &&
         GetWindow(imageWindow_, GW_OWNER) == sourceWindow_);
}

bool DockWindowTransition::AcquireSourceCloak(bool nativeRestorePending)
{
    // The animation owns only its temporary app-cloak bit. DWM continues to
    // compose this window, so its shared image stays available. Avoid changing
    // the source's setter-only native transition policy, which cannot be read
    // reliably and may already have been disabled by the application.
    bool acquired = false;
    // A native restore is already pending inside CBT. Set only the cloak;
    // the Dock-specific operation would send a separate ShowWindow request.
    const bool restoreWithCloak = !nativeRestorePending &&
        direction_ == DockWindowTransitionDirection::Restore && IsIconic(sourceWindow_);
    const HRESULT cloakHr = snowdesktop::dock_source_cloak::Acquire(
        sourceWindow_, hwnd_, acquired, restoreWithCloak,
        nativeRestorePending && effect_ == DesktopEdgeSlideEffect);
    if (acquired)
    {
        sourceCloaked_ = true;
        sourceCloakWindow_ = sourceWindow_;
    }
    if (FAILED(cloakHr))
    {
        LogAbort(L"source-cloak", cloakHr);
        return false;
    }
    return true;
}

void CALLBACK DockWindowTransition::RunRestoreCloak(PTP_CALLBACK_INSTANCE instance, void* context)
{
    if (instance) CallbackMayRunLong(instance);
    const std::unique_ptr<std::shared_ptr<RestoreCloak>> work(
        static_cast<std::shared_ptr<RestoreCloak>*>(context));
    auto& state = **work;
    snowdesktop::performance::Scope trace("dock.transition", "restore.source");
    DWORD process = 0;
    if (GetTickCount64() < state.deadline &&
        GetWindowThreadProcessId(state.source, &process) == state.thread && process == state.process &&
        (!state.requireVisible || IsWindowVisible(state.source)) &&
        snowdesktop::dock_source_cloak::IsLiveOwner(state.owner))
    {
        bool confirmed = false;
        state.result = snowdesktop::dock_source_cloak::ApplyCloak(state.source, state.owner,
            snowdesktop::dock_minimize::kPrepareRestoreCloak, confirmed, state.deadline);
    }
    state.completed.store(true, std::memory_order_release);
    restoreCloakJobs.fetch_sub(1, std::memory_order_relaxed);
}

bool DockWindowTransition::BeginRestoreCloak()
{
    if (!IsIconic(sourceWindow_) || sourceProcess_ == GetCurrentProcessId())
    {
        if (!sourceCloaked_ && !AcquireSourceCloak()) return false;
        RequestRestoreForAnimation();
        return true;
    }

    namespace cloak = snowdesktop::dock_source_cloak;
    std::shared_ptr<RestoreCloak> state;
    try { state = std::make_shared<RestoreCloak>(); }
    catch (...)
    {
        LogAbort(L"restore-source-allocation", E_OUTOFMEMORY);
        return false;
    }
    state->source = sourceWindow_;
    state->thread = sourceThread_;
    state->process = sourceProcess_;
    state->requireVisible = effect_ == DesktopEdgeSlideEffect;
    state->owner = cloak::CaptureOwner(hwnd_);
    state->deadline = GetTickCount64() + kRestoreCleanupTimeoutMs;
    state->pollDeadlineMs = MonotonicTimeMilliseconds() + kRestoreCleanupTimeoutMs;
    bool reserved = false;
    const HRESULT result = cloak::Reserve(sourceWindow_, state->owner, reserved, true);
    if (FAILED(result) || !reserved)
    {
        LogAbort(L"restore-source-reserve", result);
        return false;
    }
    sourceCloaked_ = true;
    sourceCloakWindow_ = sourceWindow_;
    // From reservation onward, failure must transfer cleanup to retirement.
    restoreCloak_ = state;
    if (restoreCloakJobs.fetch_add(1, std::memory_order_relaxed) >= 4)
    {
        restoreCloakJobs.fetch_sub(1, std::memory_order_relaxed);
        LogAbort(L"restore-source-queue", HRESULT_FROM_WIN32(ERROR_BUSY));
        return false;
    }
    auto* work = new (std::nothrow) std::shared_ptr<RestoreCloak>(std::move(state));
    if (!work || !TrySubmitThreadpoolCallback(RunRestoreCloak, work, nullptr))
    {
        delete work;
        restoreCloakJobs.fetch_sub(1, std::memory_order_relaxed);
        LogAbort(L"restore-source-queue");
        return false;
    }
    return true;
}

void DockWindowTransition::ClearExternalPresentationWait()
{
    if (SourceIdentityCurrent() &&
        GetPropW(sourceWindow_, snowdesktop::dock_minimize::kPresentationPendingProperty) == hwnd_)
        RemovePropW(sourceWindow_, snowdesktop::dock_minimize::kPresentationPendingProperty);
}

bool DockWindowTransition::PrepareMinimizePresentation(double now)
{
    RECT frame{}, actual{};
    if (!IsWindowVisible(sourceWindow_) || IsIconic(sourceWindow_) ||
        (imageWindow_ != sourceWindow_ && (!IsWindowVisible(imageWindow_) || IsIconic(imageWindow_))) ||
        !GetWindowRect(imageWindow_, &actual) || !EqualRect(&actual, &minimizeSourceWindowRect_) ||
        !ResolveVisibleWindowRect(imageWindow_, frame) || !EqualRect(&frame, &windowRect_))
    {
        LogAbort(L"minimize-source-changed", E_ABORT);
        // A source that moved or changed state must not leave an old aligned
        // duplicate visible until a slow compositor wait eventually finishes.
        CompleteImmediately();
        return false;
    }
    const auto result = PresentationBarrierResult(now);
    if (!result) return false;
    presentationBarrier_.reset();
    const bool ready = SUCCEEDED(*result) && SourceIdentityCurrent() && ImageIdentityCurrent() &&
        IsWindowVisible(sourceWindow_) && !IsIconic(sourceWindow_) &&
        ResolveVisibleWindowRect(imageWindow_, frame) && EqualRect(&frame, &windowRect_) &&
        (!externalMinimize_ || snowdesktop::dock_minimize::RequestIsCurrent(externalMinimizeDeadline_, GetTickCount()));
    if (!ready || !AcquireSourceCloak() ||
        (externalMinimize_ && !snowdesktop::dock_minimize::RequestIsCurrent(externalMinimizeDeadline_, GetTickCount())))
    {
        LogAbort(L"minimize-presentation-or-cloak", FAILED(*result) ? *result : E_ABORT);
        CompleteImmediately();
        return false;
    }
    awaitingMinimizePresentation_ = false;
    ClearExternalPresentationWait();
    RemovePropW(hwnd_, snowdesktop::dock_minimize::kPresentationDeadlineProperty);
    animationStartTimeMs_ = MonotonicTimeMilliseconds();
    if (externalMinimize_)
        externalMinimizeObservationDeadline_ = GetTickCount64() + snowdesktop::dock_minimize::kRequestTimeoutMs;
    minimizeCleanupDeadlineMs_ = animationStartTimeMs_ + animationDurationMs_ + kMinimizeCleanupTimeoutMs;
    if (pendingExternalRestore_) return false; // Poll the original native action before reversal.
    auto request = std::move(minimizeRequest_);
    const HWND source = sourceWindow_;
    if (!ScheduleAnimationWake())
    {
        LogAbort(L"minimize-timeline");
        Finish();
    }
    // The native route is unchanged; it now follows the acknowledged frame and
    // source cloak. Move it first so reentrant cancellation cannot replay it.
    if (request) request(source);
    return true;
}

HRESULT CreateSmoothStepAnimation(
    IDCompositionDesktopDevice* device,
    float from, float to,
    double durationMilliseconds,
    IDCompositionAnimation** animation)
{
    if (!device || !animation || durationMilliseconds <= 0.0)
        return E_INVALIDARG;
    *animation = nullptr;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> result;
    HRESULT hr = device->CreateAnimation(&result);
    const double duration = durationMilliseconds / 1000.0;
    const float delta = to - from;
    if (SUCCEEDED(hr))
    {
        hr = result->AddCubic(
            0.0, from, 0.0f,
            static_cast<float>(3.0 * delta /
                (duration * duration)),
            static_cast<float>(-2.0 * delta /
                (duration * duration * duration)));
    }
    if (SUCCEEDED(hr))
        hr = result->End(duration, to);
    if (SUCCEEDED(hr))
        *animation = result.Detach();
    return hr;
}

static HRESULT CreateWindowScaleAnimation(IDCompositionDesktopDevice* device,
    const motion::Timeline& timeline, float from, float to,
    double durationMilliseconds, IDCompositionAnimation** animation)
{
    Microsoft::WRL::ComPtr<IDCompositionAnimation> result;
    HRESULT hr = device->CreateAnimation(&result);
    const double duration = durationMilliseconds / 1000.0;
    const double delta = static_cast<double>(to) - from;
    // Convert normalized progress to property units and normalized time to seconds.
    const double velocityScale = delta / duration;
    const double quadraticScale = velocityScale / duration;
    const double cubicScale = quadraticScale / duration;
    for (const auto& segment : timeline.segments)
    {
        if (FAILED(hr)) break;
        hr = result->AddCubic(segment.startSeconds * duration,
            static_cast<float>(from + segment.constant * delta),
            static_cast<float>(segment.linear * velocityScale),
            static_cast<float>(segment.quadratic * quadraticScale),
            static_cast<float>(segment.cubic * cubicScale));
    }
    if (SUCCEEDED(hr)) hr = result->End(duration, to);
    if (SUCCEEDED(hr)) *animation = result.Detach();
    return hr;
}

bool DockWindowTransition::Reverse(
    DockWindowTransitionDirection direction,
    RestoreCallback restoreCallback, DWORD showDesktopDeadline, bool restoredGeometryReady)
{
    if (!IsActive() ||
        !hasLastFrame_ ||
        awaitingRestoreVisibility_)
        return false;

    externalMinimize_ = false;
    externalMinimizeObserved_ = false;
    externalMinimizeDeadline_ = 0;
    externalMinimizeObservationDeadline_ = 0;

    LARGE_INTEGER reverseBegin{};
    double sampleTime = MonotonicTimeMilliseconds();
    if (effect_ == DesktopEdgeSlideEffect && compositionTimelineActive_ && restoredGeometryReady &&
        EqualRect(&restoreGeometryRect_, &windowRect_))
    {
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0)
        {
            reverseBegin = NextCompositionFrameTime(compositionDevice_.Get(), frequency);
            if (reverseBegin.QuadPart)
                sampleTime = static_cast<double>(reverseBegin.QuadPart) * 1000.0 /
                    static_cast<double>(frequency.QuadPart);
        }
    }
    const bool replaceTimeline = reverseBegin.QuadPart != 0;
    const double progress = preparingRestore_ || awaitingShowDesktopDockStack_
        ? 0.0 : std::clamp((sampleTime - animationStartTimeMs_) /
            std::max(1.0, animationDurationMs_), 0.0, 1.0);
    // Switch matching edge geometry in one compositor commit. Other paths
    // still use a held pose while rebinding or waiting for the Dock stack.
    if (compositionTimelineActive_ && !replaceTimeline) hasLastFrame_ = false;
    if (!ApplyFrame(progress, !replaceTimeline)) return false;
    compositionTimelineActive_ = false;
    awaitingShowDesktopDockStack_ = false;
    RemovePropW(hwnd_, DesktopDockStackReadyProperty);

    const RECT currentFrame = lastFrameRect_;
    const RECT transitionAnchor = ResolveTransitionAnchor();
    const RECT targetFrame =
        direction ==
            DockWindowTransitionDirection::Minimize
        ? transitionAnchor : windowRect_;
    const auto maximumEdgeDistance =
        [](const RECT& first,
            const RECT& second) {
            return std::max({
                std::abs(
                    static_cast<double>(
                        first.left) -
                    static_cast<double>(
                        second.left)),
                std::abs(
                    static_cast<double>(
                        first.top) -
                    static_cast<double>(
                        second.top)),
                std::abs(
                    static_cast<double>(
                        first.right) -
                    static_cast<double>(
                        second.right)),
                std::abs(
                    static_cast<double>(
                        first.bottom) -
                    static_cast<double>(
                        second.bottom))
            });
        };
    const double fullDistance = std::max(
        1.0,
        maximumEdgeDistance(
            windowRect_, transitionAnchor));
    double remainingRatio = std::clamp(
        maximumEdgeDistance(
            currentFrame, targetFrame) /
            fullDistance,
        0.0, 1.0);

    const double targetCollapse =
        direction == DockWindowTransitionDirection::Minimize ? 1.0 : 0.0;
    if (effect_ == 3 || effect_ == 4)
        remainingRatio = std::abs(targetCollapse - lastCollapse_);
    else if (effect_ == 2)
        remainingRatio = std::abs(static_cast<double>(lastFrameOpacity_) -
            (direction == DockWindowTransitionDirection::Minimize ? 0.0 : 255.0)) / 255.0;

    direction_ = direction;
    transitionStartTimeMs_ = MonotonicTimeMilliseconds();
    fromRect_ = currentFrame;
    toRect_ = targetFrame;
    if (effect_ == 2)
        fromRect_ = toRect_ = windowRect_;
    collapseFrom_ = lastCollapse_;
    collapseTo_ = targetCollapse;
    animationFromOpacity_ =
        lastFrameOpacity_;
    animationToOpacity_ =
        ResolveDockWindowTransitionOpacity(
            direction_, 1.0);
    if (effect_ == DesktopEdgeSlideEffect)
        animationToOpacity_ = 255;
    animationDurationMs_ = std::clamp(
        TransitionDuration(effect_) * remainingRatio,
        static_cast<double>(
            kMinimumReverseDurationMs) * snowdesktop::animation::RuntimeDurationScale(
                snowdesktop::animation::SpeedScene::WindowTransition),
        TransitionDuration(effect_));
    restoreCallback_ =
        std::move(restoreCallback);
    animationStartTimeMs_ =
        MonotonicTimeMilliseconds();
    minimizeObserved_ = false;
    minimizeCleanupDeadlineMs_ = animationStartTimeMs_ + animationDurationMs_ + kMinimizeCleanupTimeoutMs;
    restoreCleanupDeadlineMs_ = 0.0;
    restoreVisibleTimeMs_ = 0.0;
    restoreFadeStartTimeMs_ = 0.0;
    awaitingRestoreVisibility_ = false;
    preparingRestore_ = restoredGeometryReady && !EqualRect(&restoreGeometryRect_, &windowRect_);
    restoreRequested_ = restoredGeometryReady;
    if (preparingRestore_) restoreCleanupDeadlineMs_ = animationStartTimeMs_ + kRestoreCleanupTimeoutMs;
    restoreActivated_ = false;
    if (!preparingRestore_) restoreGeometryStableTimeMs_ = 0.0;
    presentationBarrier_.reset();
    restorePresentationPhase_ = RestorePresentationPhase::None;
    restorePresentationAcknowledged_ = false;
    if (showDesktopDeadline)
    {
        if (direction_ == DockWindowTransitionDirection::Restore)
        {
            followSourceStack_ = true;
            if (!restoredGeometryReady) RequestRestoreForAnimation();
        }
        else
        {
            if (animationToken_) animationScheduler_->Cancel(std::exchange(animationToken_, 0));
            const bool desktopSlide = effect_ == DesktopEdgeSlideEffect;
            followSourceStack_ = desktopSlide;
            externalMinimize_ = true;
            externalMinimizeDeadline_ = showDesktopDeadline;
            externalMinimizeObservationDeadline_ = GetTickCount64() + snowdesktop::dock_minimize::kShowDesktopActionTimeoutMs;
            if (SetWindowPos(hwnd_, imageWindow_, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) &&
                (desktopSlide || ScheduleShowDesktopDockStack()))
                return true; // Edge slides receive the shared clock from WindowEdgeReveal.
            Finish();
            return false;
        }
    }
    else if (direction_ == DockWindowTransitionDirection::Restore && !restoredGeometryReady && !BeginRestoreCloak())
    {
        Finish();
        return false;
    }
    if (!ScheduleAnimationWake(reverseBegin))
    {
        Finish();
        return false;
    }
    if (!showDesktopDeadline && diagnosticCallback_)
    {
        wchar_t message[240]{};
        swprintf_s(message, L"Dock transition reversed: hwnd=%p presentation=%p direction=%ls frame=[%ld,%ld,%ld,%ld]",
            static_cast<void*>(sourceWindow_), static_cast<void*>(hwnd_),
            direction_ == DockWindowTransitionDirection::Restore ? L"restore" : L"minimize",
            fromRect_.left, fromRect_.top, fromRect_.right, fromRect_.bottom);
        diagnosticCallback_(message);
    }
    return true;
}

bool DockWindowTransition::ResolveVisibleWindowRect(
    HWND window, RECT& rect) const
{
    if (const auto image = MaximizedWorkImage(window))
    {
        rect = image->frame;
        return true;
    }
    if (SUCCEEDED(DwmGetWindowAttribute(
            window, DWMWA_EXTENDED_FRAME_BOUNDS,
            &rect, sizeof(rect))) &&
        IsUsableRect(rect))
        return true;
    return GetWindowRect(window, &rect) &&
        IsUsableRect(rect);
}

bool DockWindowTransition::ResolveRestoreWindowRect(
    HWND window, RECT& rect) const
{
    const auto cached = lastVisibleRects_.find(window);
    if (cached != lastVisibleRects_.end() &&
        IsUsableRect(cached->second))
    {
        rect = cached->second;
        return true;
    }

    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (!GetWindowPlacement(window, &placement))
        return false;

    if (snowdesktop::dock_window_rules::
            ShouldRestoreDockWindowMaximized(
                placement.flags, placement.showCmd))
    {
        MONITORINFO monitorInfo{ sizeof(monitorInfo) };
        const HMONITOR monitor = MonitorFromWindow(
            window, MONITOR_DEFAULTTONEAREST);
        if (GetMonitorInfoW(monitor, &monitorInfo))
        {
            rect = monitorInfo.rcWork;
            return IsUsableRect(rect);
        }
    }

    rect = placement.rcNormalPosition;
    if (effect_ == DesktopEdgeSlideEffect &&
        !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
    {
        MONITORINFO info{sizeof(info)};
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
            OffsetRect(&rect, info.rcWork.left - info.rcMonitor.left, info.rcWork.top - info.rcMonitor.top);
    }
    return IsUsableRect(rect);
}

bool DockWindowTransition::EnsureCompositionVisuals()
{
    if (!compositionDevice_)
    {
        imageResult_ = E_NOTIMPL;
        return false;
    }
    if (!ReserveSceneRetirement() || !EnsureWindow())
    {
        imageResult_ = E_OUTOFMEMORY;
        return false;
    }
    if (!compositionDevice_ || !hwnd_ || !IsWindow(hwnd_))
    {
        imageResult_ = E_NOTIMPL;
        return false;
    }
    HRESULT hr = S_OK;
    if (!compositionTarget_)
    {
        hr = compositionDevice_->CreateTargetForHwnd(
            hwnd_, TRUE, &compositionTarget_);
        if (SUCCEEDED(hr))
            hr = compositionDevice_->CreateVisual(
                &compositionVisual_);
        if (SUCCEEDED(hr))
            hr = compositionDevice_->CreateEffectGroup(
                &compositionEffect_);
        if (SUCCEEDED(hr))
            hr = compositionDevice_->CreateScaleTransform(
                &compositionScaleTransform_);
        if (SUCCEEDED(hr))
            hr = compositionDevice_->CreateRectangleClip(
                &compositionClip_);
        if (SUCCEEDED(hr))
            hr = compositionVisual_->SetEffect(
                compositionEffect_.Get());
        if (SUCCEEDED(hr))
            hr = compositionVisual_->SetClip(
                compositionClip_.Get());
        if (SUCCEEDED(hr))
            hr = compositionVisual_->SetTransform(
                compositionScaleTransform_.Get());
        if (SUCCEEDED(hr))
            hr = compositionTarget_->SetRoot(
                compositionVisual_.Get());
        if (FAILED(hr))
        {
            imageResult_ = hr;
            compositionClip_.Reset();
            compositionEffect_.Reset();
            compositionScaleTransform_.Reset();
            compositionVisual_.Reset();
            compositionTarget_.Reset();
            return false;
        }
    }

    return true;
}

bool DockWindowTransition::CreateSharedWindowImage(bool staged)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "image.bind");
    const double deadline = staged ? MonotonicTimeMilliseconds() + kRestoreImageBatchBudgetMs
                                   : std::numeric_limits<double>::infinity();
    HRESULT hr = S_OK;
    if (!staged || genieWindowImages_.empty())
    {
        compositionSharedWindowActive_ = false;
        compositionImageActive_ = false;
        SIZE size{};
        imageResult_ = snowdesktop::dock_thumbnail::SourceSize(imageWindow_, size);
        if (FAILED(imageResult_) || !EnsureCompositionVisuals()) return false;
        compositionImageSize_ = size;
        compositionSourceRegion_ = TransitionSourceRegion(imageWindow_, size);
        hr = compositionVisual_->SetContent(nullptr);
        if (SUCCEEDED(hr)) hr = compositionEffect_->SetOpacity(0.0f);
        if (SUCCEEDED(hr)) hr = compositionClip_->SetLeft(0.0f);
        if (SUCCEEDED(hr)) hr = compositionClip_->SetTop(0.0f);
        if (SUCCEEDED(hr)) hr = compositionClip_->SetRight(static_cast<float>(size.cx));
        if (SUCCEEDED(hr)) hr = compositionClip_->SetBottom(static_cast<float>(size.cy));
    }
    if (SUCCEEDED(hr) && (effect_ == 3 || effect_ == 4))
    {
        if (!(effect_ == 4 ? CreateAttractionMesh(deadline) : CreateGenieStrips(deadline)))
            hr = FAILED(imageResult_) ? imageResult_ : E_FAIL;
        else if (genieWindowImages_.size() < (effect_ == 4
            ? (showDesktopDockEffect_ ? ShowDesktopAttractionMesh::Triangles : AttractionMesh::Triangles)
            : GenieStripCount()))
            return true;
    }
    else if (SUCCEEDED(hr))
    {
        hr = compositionWindowImage_.Create(hwnd_, imageWindow_, compositionDevice_.Get(), compositionImageSize_,
            &compositionSourceRegion_);
        if (SUCCEEDED(hr)) hr = compositionVisual_->AddVisual(compositionWindowImage_.visual.Get(), TRUE, nullptr);
    }
    if (FAILED(hr))
    {
        compositionVisual_->RemoveAllVisuals();
        ClearGenieStrips();
        compositionWindowImage_.Reset();
        compositionSharedWindowActive_ = false;
        compositionImageSize_ = {};
        imageResult_ = hr;
        return false;
    }
    imageSource_ = L"dwm-shared-window";
    imageResult_ = S_OK;
    compositionSharedWindowActive_ = true;
    compositionImageActive_ = true;
    return true;
}

void DockWindowTransition::ClearGenieStrips()
{
    if (genieStrips_.empty() && attractionTriangles_.empty())
        return;
    if (compositionVisual_)
        compositionVisual_->RemoveAllVisuals();
    for (auto& strip : genieStrips_)
        strip->SetContent(nullptr);
    genieStrips_.clear();
    for (auto &triangle : attractionTriangles_)
        triangle->RemoveAllVisuals();
    attractionTriangles_.clear();
    genieWindowImages_.clear();
    if (compositionVisual_)
    {
        compositionVisual_->SetContent(nullptr);
        compositionVisual_->SetTransform(compositionScaleTransform_.Get());
        compositionVisual_->SetClip(compositionClip_.Get());
    }
    hasLastFrame_ = false;
}

std::size_t DockWindowTransition::GenieStripCount() const noexcept
{
    return showDesktopDockEffect_ ? kShowDesktopGenieStrips : snowdesktop::dock_genie::StripCount;
}

bool DockWindowTransition::CreateGenieStrips(double deadline)
{
    if (!compositionVisual_ || !compositionDevice_)
    {
        imageResult_ = E_UNEXPECTED;
        return false;
    }
    const std::size_t count = GenieStripCount();
    genieStrips_.reserve(count);
    genieWindowImages_.reserve(count);
    for (std::size_t i = genieStrips_.size(); i < count; ++i)
    {
        const auto band = ResolveGenieSourceBand(compositionImageSize_, genieEdge_, i, count);
        const D2D1_RECT_F clip = band.clip;
        // Each DWM relationship supplies only this source band, rather than
        // another full-size window image. Keep integer pixel crops unscaled
        // and preserve the original fractional overlap inside the crop.
        const RECT crop = band.crop;
        const SIZE size{crop.right - crop.left, crop.bottom - crop.top};
        const RECT source{compositionSourceRegion_.left + crop.left, compositionSourceRegion_.top + crop.top,
            compositionSourceRegion_.left + crop.right, compositionSourceRegion_.top + crop.bottom};
        snowdesktop::dock_thumbnail::SharedVisual image;
        HRESULT hr = image.Create(hwnd_, imageWindow_, compositionDevice_.Get(), size, &source);
        if (SUCCEEDED(hr) && !image.visual)
            hr = E_UNEXPECTED;
        Microsoft::WRL::ComPtr<IDCompositionVisual3> strip = image.visual;
        if (FAILED(hr) || !strip)
        {
            imageResult_ = FAILED(hr) ? hr : E_FAIL;
            return false;
        }
        genieWindowImages_.push_back(std::move(image));
        genieStrips_.push_back(strip);
        // Keep clips in cropped-image coordinates. The mesh and timeline
        // explicitly translate that origin inside their projective matrices.
        const float cropLeft = static_cast<float>(crop.left), cropTop = static_cast<float>(crop.top);
        if (SUCCEEDED(hr)) hr = strip->SetClip(D2D1::RectF(
            clip.left - cropLeft, clip.top - cropTop, clip.right - cropLeft, clip.bottom - cropTop));
        if (SUCCEEDED(hr)) hr = strip->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
        if (SUCCEEDED(hr)) hr = strip->SetBitmapInterpolationMode(
            DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
        if (SUCCEEDED(hr))
            hr = compositionVisual_->AddVisual(strip.Get(), TRUE, nullptr);
        if (FAILED(hr))
        {
            imageResult_ = hr;
            return false;
        }
        if (i + 1 < count && MonotonicTimeMilliseconds() >= deadline)
            return true;
    }
    HRESULT hr = compositionVisual_->SetContent(nullptr);
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetTransform(D2D1::Matrix3x2F::Identity());
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetClip(static_cast<IDCompositionClip *>(nullptr));
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetOffsetX(0.0f);
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetOffsetY(0.0f);
    imageResult_ = hr;
    return SUCCEEDED(hr);
}

template<std::size_t Grid>
bool DockWindowTransition::CreateAttractionMesh(double deadline)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "attraction.mesh.create");
    namespace attraction = snowdesktop::dock_attraction;
    constexpr auto triangleCount = attraction::Mesh<Grid>::Triangles;
    if (!compositionVisual_ || !compositionDevice_)
    {
        imageResult_ = E_UNEXPECTED;
        return false;
    }
    attractionTriangles_.reserve(triangleCount);
    genieWindowImages_.reserve(triangleCount);
    const float imageWidth = static_cast<float>(compositionImageSize_.cx);
    const float imageHeight = static_cast<float>(compositionImageSize_.cy);
    for (std::size_t triangle = attractionTriangles_.size(); triangle < triangleCount; ++triangle)
    {
        const auto cell = attraction::SourceCell<Grid>(triangle / 2);
        const auto band = ResolveSourceBand(compositionImageSize_, D2D1::RectF(
            std::max(0.0f, static_cast<float>(cell.left) * imageWidth - 0.5f),
            std::max(0.0f, static_cast<float>(cell.top) * imageHeight - 0.5f),
            std::min(imageWidth, static_cast<float>(cell.right) * imageWidth + 0.5f),
            std::min(imageHeight, static_cast<float>(cell.bottom) * imageHeight + 0.5f)));
        const RECT crop = band.crop;
        const SIZE size{crop.right - crop.left, crop.bottom - crop.top};
        const RECT source{compositionSourceRegion_.left + crop.left, compositionSourceRegion_.top + crop.top,
                          compositionSourceRegion_.left + crop.right, compositionSourceRegion_.top + crop.bottom};
        snowdesktop::dock_thumbnail::SharedVisual image;
        HRESULT hr = image.Create(hwnd_, imageWindow_, compositionDevice_.Get(), size, &source);
        Microsoft::WRL::ComPtr<IDCompositionVisual2> clipper;
        if (SUCCEEDED(hr) && !image.visual)
            hr = E_UNEXPECTED;
        if (SUCCEEDED(hr))
            hr = compositionDevice_->CreateVisual(&clipper);
        const float width = static_cast<float>((cell.right - cell.left) * compositionImageSize_.cx);
        const float height = static_cast<float>((cell.bottom - cell.top) * compositionImageSize_.cy);
        const float left = static_cast<float>(cell.left * compositionImageSize_.cx - crop.left);
        const float top = static_cast<float>(cell.top * compositionImageSize_.cy - crop.top);
        const D2D1_MATRIX_3X2_F toCell{1.0f / width, 0, 1.0f / height, 1.0f / height,
                                      -1.0f - (left / width + top / height), -top / height};
        if (SUCCEEDED(hr))
            hr = static_cast<IDCompositionVisual *>(image.visual.Get())->SetTransform(toCell);
        const float cropLeft = static_cast<float>(crop.left), cropTop = static_cast<float>(crop.top);
        if (SUCCEEDED(hr))
            hr = image.visual->SetClip(D2D1::RectF(band.clip.left - cropLeft, band.clip.top - cropTop,
                                                   band.clip.right - cropLeft, band.clip.bottom - cropTop));
        if (SUCCEEDED(hr))
            hr = image.visual->SetBorderMode(DCOMPOSITION_BORDER_MODE_HARD);
        if (SUCCEEDED(hr))
            hr = image.visual->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
        // Both halves use (s,t) = (u+v-1,v), with the diagonal at s=0.
        // Tiny overlap covers float roundoff; internal clips must not add AA
        // transparency independently on either side of a shared edge.
        const float diagonalGuard = std::min(0.02f, 0.25f / std::max(width, height));
        if (SUCCEEDED(hr))
            hr = clipper->SetClip(triangle % 2 == 0
                ? D2D1::RectF(-17, -16, diagonalGuard, 16)
                : D2D1::RectF(-diagonalGuard, -15, 17, 17));
        if (SUCCEEDED(hr))
            hr = clipper->SetBorderMode(DCOMPOSITION_BORDER_MODE_HARD);
        if (SUCCEEDED(hr))
            hr = clipper->SetBackFaceVisibility(DCOMPOSITION_BACKFACE_VISIBILITY_VISIBLE);
        if (SUCCEEDED(hr))
            hr = clipper->AddVisual(image.visual.Get(), TRUE, nullptr);
        if (SUCCEEDED(hr))
            hr = compositionVisual_->AddVisual(clipper.Get(), TRUE, nullptr);
        if (FAILED(hr))
        {
            imageResult_ = hr;
            return false;
        }
        genieWindowImages_.push_back(std::move(image));
        attractionTriangles_.push_back(std::move(clipper));
        if (triangle + 1 < triangleCount && MonotonicTimeMilliseconds() >= deadline)
            return true;
    }
    HRESULT hr = compositionVisual_->SetContent(nullptr);
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetTransform(D2D1::Matrix3x2F::Identity());
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetClip(static_cast<IDCompositionClip*>(nullptr));
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetOffsetX(0.0f);
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetOffsetY(0.0f);
    imageResult_ = hr;
    return SUCCEEDED(hr);
}

bool DockWindowTransition::CreateAttractionMesh(double deadline)
{
    return showDesktopDockEffect_ ? CreateAttractionMesh<kShowDesktopAttractionGrid>(deadline) :
        CreateAttractionMesh<kAttractionGrid>(deadline);
}

bool DockWindowTransition::ApplyGenieFrame(double collapsed, BYTE opacity)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "genie.submit");
    const std::size_t count = GenieStripCount();
    if (genieStrips_.size() != count ||
        !compositionDevice_ || !compositionEffect_)
        return false;
    const auto window = DeformationRect(windowRect_);
    const auto target = GenieDockTarget(dockRect_, window, genieEdge_);
    HRESULT hr = S_OK;
    const bool geometryChanged = !hasLastFrame_ || lastGenieCollapse_ != collapsed;
    const bool opacityChanged = !hasLastFrame_ || lastFrameOpacity_ != opacity;
    if (!geometryChanged && !opacityChanged) return true;
    for (std::size_t i = 0; geometryChanged && i < genieStrips_.size() && SUCCEEDED(hr); ++i)
    {
        const RECT crop = ResolveGenieSourceBand(compositionImageSize_, genieEdge_, i, count).crop;
        const auto transform = snowdesktop::dock_genie::SourceLocalMatrix(
            snowdesktop::dock_genie::StripProjectiveMatrix(
            window, target, genieEdge_, collapsed,
            compositionImageSize_.cx, compositionImageSize_.cy,
            static_cast<double>(i) / static_cast<double>(genieStrips_.size()),
            static_cast<double>(i + 1) / static_cast<double>(genieStrips_.size()),
            imageHostRect_.left, imageHostRect_.top), crop.left, crop.top);
        const D2D1_MATRIX_4X4_F matrix{
            static_cast<float>(transform.m11), static_cast<float>(transform.m12), 0, static_cast<float>(transform.m14),
            static_cast<float>(transform.m21), static_cast<float>(transform.m22), 0, static_cast<float>(transform.m24),
            0, 0, 1, 0,
            static_cast<float>(transform.dx), static_cast<float>(transform.dy), 0, static_cast<float>(transform.w)};
        hr = genieStrips_[i]->SetTransform(matrix);
    }
    if (SUCCEEDED(hr) && opacityChanged)
        hr = compositionEffect_->SetOpacity(static_cast<float>(opacity) / 255.0f);
    if (SUCCEEDED(hr)) hr = compositionDevice_->Commit();
    if (SUCCEEDED(hr)) lastGenieCollapse_ = collapsed;
    return SUCCEEDED(hr);
}

bool DockWindowTransition::StartGenieTimeline()
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "genie.timeline.prepare");
    namespace genie = snowdesktop::dock_genie;
    const std::size_t count = GenieStripCount();
    if (genieStrips_.size() != count) return false;
    const auto window = DeformationRect(windowRect_);
    const auto target = GenieDockTarget(dockRect_, window, genieEdge_);
    const bool vertical = genie::Vertical(genieEdge_);
    const std::array<std::array<int, 2>, 7> elements{{{0, 0},
        vertical ? std::array<int, 2>{1, 0} : std::array<int, 2>{0, 1}, {1, 1},
        vertical ? std::array<int, 2>{1, 3} : std::array<int, 2>{0, 3}, {3, 0}, {3, 1}, {3, 3}}};
    std::vector<Microsoft::WRL::ComPtr<IDCompositionAnimation>> ownedAnimations;
    std::vector<IDCompositionAnimation*> animations;
    ownedAnimations.reserve(genieStrips_.size() * elements.size() + 1);
    animations.reserve(ownedAnimations.capacity());
    const double duration = animationDurationMs_ / 1000.0;
    const double stepSeconds = duration / genie::TimelineSteps;
    HRESULT hr = S_OK;
    for (std::size_t strip = 0; strip < genieStrips_.size() && SUCCEEDED(hr); ++strip)
    {
        Microsoft::WRL::ComPtr<IDCompositionMatrixTransform3D> transform;
        hr = compositionDevice_->CreateMatrixTransform3D(&transform);
        const double begin = static_cast<double>(strip) / static_cast<double>(genieStrips_.size());
        const double end = static_cast<double>(strip + 1) / static_cast<double>(genieStrips_.size());
        const RECT crop = ResolveGenieSourceBand(compositionImageSize_, genieEdge_, strip, count).crop;
        std::array<genie::TimelineSample, genie::TimelineSteps + 1> samples{};
        for (std::size_t step = 0; step < samples.size(); ++step)
            samples[step] = genie::SampleTimeline(window, target, genieEdge_, collapseFrom_, collapseTo_,
                static_cast<double>(step) / genie::TimelineSteps, compositionImageSize_.cx,
                compositionImageSize_.cy, begin, end, imageHostRect_.left, imageHostRect_.top,
                crop.left, crop.top);
        for (std::size_t element = 0; element < elements.size() + (strip == 0 ? 1 : 0) && SUCCEEDED(hr); ++element)
        {
            Microsoft::WRL::ComPtr<IDCompositionAnimation> animation;
            hr = compositionDevice_->CreateAnimation(&animation);
            for (std::size_t step = 0; step < genie::TimelineSteps && SUCCEEDED(hr); ++step)
            {
                const auto curve = genie::TimelineSegment(samples[step], samples[step + 1], element, duration);
                hr = animation->AddCubic(step * stepSeconds,
                    curve.constant, curve.linear, curve.quadratic, curve.cubic);
            }
            if (SUCCEEDED(hr)) hr = animation->End(duration, static_cast<float>(samples.back().value[element]));
            if (SUCCEEDED(hr))
            {
                if (element == elements.size()) hr = compositionEffect_->SetOpacity(animation.Get());
                else hr = transform->SetMatrixElement(
                    elements[element][0], elements[element][1], animation.Get());
            }
            if (SUCCEEDED(hr))
            {
                animations.push_back(animation.Get());
                ownedAnimations.push_back(std::move(animation));
            }
        }
        if (SUCCEEDED(hr)) hr = genieStrips_[strip]->SetTransform(transform.Get());
    }
    return SUCCEEDED(hr) && CommitCompositionTimeline(animations);
}

RECT DockWindowTransition::ResolveTransitionAnchor() const noexcept
{
    return effect_ == DesktopEdgeSlideEffect ? desktopSlideAnchor_ : dockRect_;
}

RECT DockWindowTransition::ResolveImageHostRect() const
{
    RECT host{};
    if (effect_ == DesktopEdgeSlideEffect)
    {
        RECT travel{};
        UnionRect(&travel, &fromRect_, &toRect_);
        for (const RECT monitor : animationMonitorRects_)
        {
            RECT visible{};
            if (IntersectRect(&visible, &travel, &monitor))
                UnionRect(&host, &host, &visible);
        }
        return host;
    }
    if (effect_ == 4)
    {
        const auto bounds =
            snowdesktop::dock_attraction::Bounds(DeformationRect(windowRect_), DeformationRect(dockRect_));
        host = {static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top), static_cast<LONG>(bounds.right),
                static_cast<LONG>(bounds.bottom)};
    }
    else if (effect_ == 3)
        host = ResolveDockWindowImageHostRect(windowRect_, dockRect_);
    else
    {
        // Restore positions the host before it binds the live image.
        return ResolveDockWindowImageHostRect(fromRect_, toRect_);
    }

    const bool coversMonitor =
        std::any_of(animationMonitorRects_.begin(), animationMonitorRects_.end(), [&](RECT monitor) {
            return host.left <= monitor.left && host.top <= monitor.top && host.right >= monitor.right &&
                   host.bottom >= monitor.bottom;
        });
    if (coversMonitor)
    {
        RECT desktop = animationMonitorRects_.front();
        for (const RECT monitor : animationMonitorRects_)
            UnionRect(&desktop, &desktop, &monitor);
        RECT visible{};
        // A restored maximized HWND can include resize borders outside the
        // desktop. Keep the full cross-monitor deformation, but discard only
        // pixels no display can show before applying the one-pixel Shell guard.
        if (IntersectRect(&visible, &host, &desktop))
            host = visible;
    }
    return host;
}

template<std::size_t Grid>
bool DockWindowTransition::ApplyAttractionFrame(double collapsed, BYTE opacity)
{
    namespace attraction = snowdesktop::dock_attraction;
    if (attractionTriangles_.size() != attraction::Mesh<Grid>::Triangles)
        return false;
    const bool geometryChanged = !hasLastFrame_ || lastGenieCollapse_ != collapsed;
    if (!geometryChanged && lastFrameOpacity_ == opacity)
        return true;
    snowdesktop::performance::Scope performanceScope("dock.transition", "attraction.submit");
    HRESULT hr = S_OK;
    if (geometryChanged)
    {
        const auto frame = attraction::MeshFrame<Grid>(
            DeformationRect(windowRect_), DeformationRect(dockRect_), collapsed);
        for (std::size_t cell = 0; cell < attractionTriangles_.size() / 2 && SUCCEEDED(hr); ++cell)
        {
            const auto value = attraction::TimelineCellValues(frame, cell, imageHostRect_.left, imageHostRect_.top);
            for (std::size_t half = 0; half < 2 && SUCCEEDED(hr); ++half)
            {
                const auto [xx, xy, yx, yy, dx, dy] = attraction::CellMatrixValueIndices[half];
                const D2D1_MATRIX_3X2_F matrix{static_cast<float>(value[xx]), static_cast<float>(value[xy]),
                                               static_cast<float>(value[yx]), static_cast<float>(value[yy]),
                                               static_cast<float>(value[dx]), static_cast<float>(value[dy])};
                hr = attractionTriangles_[cell * 2 + half]->SetTransform(matrix);
            }
        }
    }
    if (SUCCEEDED(hr))
        hr = compositionEffect_->SetOpacity(static_cast<float>(opacity) / 255.0f);
    if (SUCCEEDED(hr))
        hr = compositionDevice_->Commit();
    if (SUCCEEDED(hr))
        lastGenieCollapse_ = collapsed;
    return SUCCEEDED(hr);
}

bool DockWindowTransition::ApplyAttractionFrame(double collapsed, BYTE opacity)
{
    return showDesktopDockEffect_ ? ApplyAttractionFrame<kShowDesktopAttractionGrid>(collapsed, opacity) :
        ApplyAttractionFrame<kAttractionGrid>(collapsed, opacity);
}

template<std::size_t Grid>
bool DockWindowTransition::StartAttractionTimeline()
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "attraction.timeline.prepare");
    namespace attraction = snowdesktop::dock_attraction;
    if (attractionTriangles_.size() != attraction::Mesh<Grid>::Triangles)
        return false;
    const auto window = DeformationRect(windowRect_), dock = DeformationRect(dockRect_);
    std::array<attraction::Mesh<Grid>, attraction::TimelineSteps + 1> frames{};
    for (std::size_t step = 0; step < frames.size(); ++step)
        frames[step] = attraction::TimelineFrame<Grid>(window, dock, collapseFrom_, collapseTo_,
                                                 static_cast<double>(step) / attraction::TimelineSteps);
    const auto tangents = attraction::MeshTangents(frames);
    constexpr std::array<std::array<int, 2>, 6> elements{{{0, 0}, {0, 1}, {1, 0}, {1, 1}, {2, 0}, {2, 1}}};
    constexpr auto cellCurveCount = attraction::CellValues{}.size();
    const auto cellCount = attractionTriangles_.size() / 2;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionAnimation>> owned;
    std::vector<IDCompositionAnimation *> animations;
    owned.reserve(cellCount * cellCurveCount + 1);
    animations.reserve(owned.capacity());
    const double duration = animationDurationMs_ / 1000.0, stepSeconds = duration / attraction::TimelineSteps;
    const auto createCurve = [&](const auto &valueAt, const auto &tangentAt, IDCompositionAnimation *&result) {
        Microsoft::WRL::ComPtr<IDCompositionAnimation> animation;
        HRESULT hr = compositionDevice_->CreateAnimation(&animation);
        for (std::size_t step = 0; step < attraction::TimelineSteps && SUCCEEDED(hr); ++step)
        {
            const auto curve = attraction::TimelineSegment(
                valueAt(step), valueAt(step + 1), tangentAt(step), tangentAt(step + 1), duration);
            hr = animation->AddCubic(step * stepSeconds, curve.constant, curve.linear, curve.quadratic, curve.cubic);
        }
        if (SUCCEEDED(hr)) hr = animation->End(duration, static_cast<float>(valueAt(attraction::TimelineSteps)));
        if (SUCCEEDED(hr))
        {
            result = animation.Get();
            animations.push_back(result);
            owned.push_back(std::move(animation));
        }
        return hr;
    };

    IDCompositionAnimation *opacity = nullptr;
    HRESULT hr = createCurve([&](std::size_t step) { return frames[step].opacity; },
                             [&](std::size_t step) { return tangents[step].opacity; }, opacity);
    if (SUCCEEDED(hr)) hr = compositionEffect_->SetOpacity(opacity);
    for (std::size_t cell = 0; cell < cellCount && SUCCEEDED(hr); ++cell)
    {
        std::array<attraction::CellValues, attraction::TimelineSteps + 1> values{}, slopes{};
        for (std::size_t step = 0; step < frames.size(); ++step)
        {
            values[step] = attraction::TimelineCellValues(frames[step], cell, imageHostRect_.left, imageHostRect_.top);
            slopes[step] = attraction::TimelineCellValues(tangents[step], cell, 0, 0);
        }
        std::array<IDCompositionAnimation *, cellCurveCount> cellCurves{};
        for (std::size_t element = 0; element < cellCurves.size() && SUCCEEDED(hr); ++element)
        {
            hr = createCurve([&](std::size_t step) { return values[step][element]; },
                             [&](std::size_t step) { return slopes[step][element]; }, cellCurves[element]);
        }
        for (std::size_t half = 0; half < 2 && SUCCEEDED(hr); ++half)
        {
            Microsoft::WRL::ComPtr<IDCompositionMatrixTransform> transform;
            hr = compositionDevice_->CreateMatrixTransform(&transform);
            for (std::size_t element = 0; element < elements.size() && SUCCEEDED(hr); ++element)
                hr = transform->SetMatrixElement(elements[element][0], elements[element][1],
                    cellCurves[attraction::CellMatrixValueIndices[half][element]]);
            if (SUCCEEDED(hr))
                hr = attractionTriangles_[cell * 2 + half]->SetTransform(transform.Get());
        }
    }
    // A timeline replaces the submitted static transforms, even if it is
    // interrupted at the same collapse value as the previous static frame.
    lastGenieCollapse_ = -1.0;
    return SUCCEEDED(hr) && CommitCompositionTimeline(animations);
}

bool DockWindowTransition::StartAttractionTimeline()
{
    return showDesktopDockEffect_ ? StartAttractionTimeline<kShowDesktopAttractionGrid>() :
        StartAttractionTimeline<kAttractionGrid>();
}

bool DockWindowTransition::CommitCompositionTimeline(
    std::span<IDCompositionAnimation* const> animations, LARGE_INTEGER begin)
{
    LARGE_INTEGER frequency{}, now{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || !QueryPerformanceCounter(&now)) return false;
    if (begin.QuadPart <= now.QuadPart) begin = NextCompositionFrameTime(compositionDevice_.Get(), frequency);
    if (!begin.QuadPart) return false;
    // All properties and the completion wake use the same clock. Building or
    // rebinding the scene must not consume the beginning of the animation.
    for (auto* animation : animations)
        if (FAILED(animation->SetAbsoluteBeginTime(begin))) return false;
    if (FAILED(compositionDevice_->Commit())) return false;
    animationStartTimeMs_ = static_cast<double>(begin.QuadPart) * 1000.0 /
        static_cast<double>(frequency.QuadPart);
    if (awaitingRestoreVisibility_ && restoreFadeStartTimeMs_ > 0.0)
        restoreFadeStartTimeMs_ = animationStartTimeMs_;
    if (direction_ == DockWindowTransitionDirection::Minimize)
        minimizeCleanupDeadlineMs_ = animationStartTimeMs_ + animationDurationMs_ + kMinimizeCleanupTimeoutMs;
    compositionTimelineActive_ = true;
    return true;
}

bool DockWindowTransition::StartCompositionTimeline(bool opacityOnly, LARGE_INTEGER beginTime)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "timeline.prepare");
    if (!compositionImageActive_ || !compositionDevice_ ||
        !compositionVisual_ || !compositionScaleTransform_ ||
        !compositionEffect_ || !compositionClip_ ||
        compositionImageSize_.cx <= 0 ||
        compositionImageSize_.cy <= 0 ||
        animationDurationMs_ <= 0.0)
        return false;

    if (opacityOnly)
    {
        Microsoft::WRL::ComPtr<IDCompositionAnimation> opacity;
        HRESULT hr = CreateSmoothStepAnimation(compositionDevice_.Get(),
            static_cast<float>(animationFromOpacity_) / 255.0f,
            static_cast<float>(animationToOpacity_) / 255.0f,
            animationDurationMs_, &opacity);
        if (SUCCEEDED(hr)) hr = compositionEffect_->SetOpacity(opacity.Get());
        const std::array<IDCompositionAnimation*, 1> animations{opacity.Get()};
        return SUCCEEDED(hr) && CommitCompositionTimeline(animations);
    }

    if (effect_ == 3)
        return StartGenieTimeline();
    if (effect_ == 4)
        return StartAttractionTimeline();

    const auto width = [](const RECT& rect) {
        return std::max(1L, rect.right - rect.left);
    };
    const auto height = [](const RECT& rect) {
        return std::max(1L, rect.bottom - rect.top);
    };
    const float fromScaleX = static_cast<float>(width(fromRect_)) /
        static_cast<float>(compositionImageSize_.cx);
    const float fromScaleY = static_cast<float>(height(fromRect_)) /
        static_cast<float>(compositionImageSize_.cy);
    const float toScaleX = static_cast<float>(width(toRect_)) /
        static_cast<float>(compositionImageSize_.cx);
    const float toScaleY = static_cast<float>(height(toRect_)) /
        static_cast<float>(compositionImageSize_.cy);
    Microsoft::WRL::ComPtr<IDCompositionAnimation> offsetX;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> offsetY;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> scaleX;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> scaleY;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> opacity;
    const auto* geometryTimeline = WindowGeometryTimeline(effect_, direction_);
    auto create = [&](float from, float to,
                      IDCompositionAnimation** animation) {
        if (geometryTimeline)
            return CreateWindowScaleAnimation(compositionDevice_.Get(),
                *geometryTimeline, from, to, animationDurationMs_, animation);
        return CreateSmoothStepAnimation(
            compositionDevice_.Get(), from, to,
            animationDurationMs_, animation);
    };
    HRESULT hr = create(
        static_cast<float>(fromRect_.left - imageHostRect_.left),
        static_cast<float>(toRect_.left - imageHostRect_.left),
        &offsetX);
    if (SUCCEEDED(hr))
        hr = create(
            static_cast<float>(fromRect_.top - imageHostRect_.top),
            static_cast<float>(toRect_.top - imageHostRect_.top),
            &offsetY);
    if (SUCCEEDED(hr))
        hr = create(fromScaleX, toScaleX, &scaleX);
    if (SUCCEEDED(hr))
        hr = create(fromScaleY, toScaleY, &scaleY);
    if (SUCCEEDED(hr))
        hr = CreateSmoothStepAnimation(compositionDevice_.Get(),
            static_cast<float>(animationFromOpacity_) / 255.0f,
            static_cast<float>(animationToOpacity_) / 255.0f,
            animationDurationMs_, &opacity);
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetOffsetX(offsetX.Get());
    if (SUCCEEDED(hr))
        hr = compositionVisual_->SetOffsetY(offsetY.Get());
    if (SUCCEEDED(hr))
        hr = compositionScaleTransform_->SetScaleX(scaleX.Get());
    if (SUCCEEDED(hr))
        hr = compositionScaleTransform_->SetScaleY(scaleY.Get());
    if (SUCCEEDED(hr))
        hr = compositionEffect_->SetOpacity(opacity.Get());
    const std::array<IDCompositionAnimation*, 5> animations{
        offsetX.Get(), offsetY.Get(), scaleX.Get(), scaleY.Get(),
        opacity.Get()};
    return SUCCEEDED(hr) && CommitCompositionTimeline(animations, beginTime);
}

bool DockWindowTransition::ScheduleAnimationWake(LARGE_INTEGER beginTime)
{
    if (!animationScheduler_)
        return false;
    if (animationToken_)
        animationScheduler_->Cancel(animationToken_);
    animationToken_ = 0;

    const bool retiring = awaitingRestoreVisibility_ && restoreFadeStartTimeMs_ > 0.0;
    if (restorePresentationPhase_ == RestorePresentationPhase::BuildingImage)
    {
        // Building an invisible image can yield between batches independently
        // of the display refresh rate or the configured animation frame limit.
        animationToken_ = animationScheduler_->ScheduleOnce(1, [this](snowdesktop::UiScheduleToken token) {
            if (animationToken_ != token) return;
            animationToken_ = 0;
            if (OnAnimationFrame(MonotonicTimeMilliseconds()) && !animationToken_ && !ScheduleAnimationWake())
            {
                LogAbort(L"restore-image-batch-schedule");
                CompleteRestoreAfterRenderFailure();
            }
        });
    }
    else if (UsesCompositionImage() && !restoreCloak_ && !preparingRestore_ && !awaitingMinimizePresentation_)
    {
        if (!StartCompositionTimeline(retiring, beginTime))
            return false;
        if (effect_ == DesktopEdgeSlideEffect && !retiring && diagnosticCallback_)
        {
            wchar_t message[240]{};
            swprintf_s(message, L"Show Desktop: edge timeline hwnd=%p presentation=%p direction=%ls durationMs=%.1f scale=%.2f",
                static_cast<void*>(sourceWindow_), static_cast<void*>(hwnd_),
                direction_ == DockWindowTransitionDirection::Restore ? L"restore" : L"minimize",
                animationDurationMs_, snowdesktop::animation::RuntimeDurationScale(
                    snowdesktop::animation::SpeedScene::WindowTransition));
            diagnosticCallback_(message);
        }
        animationToken_ = animationScheduler_->ScheduleOnce(
            static_cast<UINT>(std::ceil(std::max(1.0,
                animationStartTimeMs_ + animationDurationMs_ - MonotonicTimeMilliseconds()))) + 2,
            [this](snowdesktop::UiScheduleToken token) {
                if (animationToken_ != token)
                    return;
                animationToken_ = 0;
                compositionTimelineActive_ = false;
                const bool keep = OnAnimationFrame(
                    MonotonicTimeMilliseconds());
                if (keep && !animationToken_ && animationScheduler_)
                {
                    animationToken_ =
                        animationScheduler_->StartAnimation(
                            snowdesktop::UiAnimationSurface::
                                WindowTransition,
                            [this](double nowMilliseconds) {
                                return OnAnimationFrame(
                                    nowMilliseconds);
                            });
                }
            });
    }
    else
    {
        animationToken_ = animationScheduler_->StartAnimation(
            snowdesktop::UiAnimationSurface::WindowTransition,
            [this](double nowMilliseconds) {
                return OnAnimationFrame(nowMilliseconds);
            });
    }
    if constexpr (sizeof(UINT_PTR) == sizeof(std::uint64_t))
    {
        if (!helperRouting_ && presenting_ && !awaitingRestoreVisibility_)
        {
            if (restoreCloak_ || preparingRestore_ || awaitingMinimizePresentation_)
                RemovePropW(hwnd_, kThumbnailTimelineProperty);
            else
            {
                const auto start = static_cast<DWORD>(static_cast<std::uint64_t>(animationStartTimeMs_));
                const auto duration = static_cast<DWORD>(std::ceil(std::max(1.0, animationDurationMs_)));
                const auto direction = direction_ == DockWindowTransitionDirection::Restore ? 1u : 0u;
                const auto clock = (static_cast<std::uint64_t>(start) << 32u) |
                    (static_cast<std::uint64_t>(duration) << 1u) | direction;
                SetPropW(hwnd_, kThumbnailTimelineProperty, reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(clock)));
            }
        }
    }
    return animationToken_ != 0;
}

bool DockWindowTransition::ApplyFrame(double progress, bool render)
{
    if (!hwnd_ || !compositionSharedWindowActive_)
        return false;

    const double eased = EaseDockWindowTransition(progress);
    const auto* geometryTimeline = WindowGeometryTimeline(effect_, direction_);
    const double geometryProgress = geometryTimeline
        ? motion::Evaluate(*geometryTimeline, std::clamp(progress, 0.0, 1.0)).position
        : eased;
    RECT frame = InterpolateDockWindowTransitionRect(
        fromRect_, toRect_, geometryProgress);
    const int width = std::max(1L, frame.right - frame.left);
    const int height =
        std::max(1L, frame.bottom - frame.top);
    if (render && UsesCompositionImage() &&
        !ApplyOcclusion(imageHostRect_))
        return false;
    BYTE frameOpacity =
        static_cast<BYTE>(std::clamp(
            static_cast<int>(std::lround(
                static_cast<double>(
                    animationFromOpacity_) +
                (static_cast<double>(
                    animationToOpacity_) -
                    static_cast<double>(
                        animationFromOpacity_)) *
                    eased)),
            0, 255));
    if (!awaitingRestoreVisibility_)
        lastCollapse_ = snowdesktop::dock_genie::Mix(collapseFrom_, collapseTo_, eased);
    if (effect_ == 3 || effect_ == 4)
    {
        if (!awaitingRestoreVisibility_)
            frameOpacity = static_cast<BYTE>(std::clamp(
                static_cast<int>(std::lround((effect_ == 4 ? snowdesktop::dock_attraction::Opacity(lastCollapse_)
                                                           : snowdesktop::dock_genie::Opacity(lastCollapse_)) *
                                             255.0)),
                0, 255));
        if (!(effect_ == 4 ? ApplyAttractionFrame(lastCollapse_, frameOpacity)
                           : ApplyGenieFrame(lastCollapse_, frameOpacity)))
            return false;
        lastFrameRect_ = frame;
        lastFrameOpacity_ = frameOpacity;
        hasLastFrame_ = true;
        return true;
    }
    const bool geometryChanged =
        !hasLastFrame_ ||
        EqualRect(&frame, &lastFrameRect_) == FALSE;
    const bool opacityChanged =
        !hasLastFrame_ ||
        frameOpacity != lastFrameOpacity_;
    if (!geometryChanged && !opacityChanged)
        return true;

    if (render && UsesCompositionImage())
    {
        if (!compositionImageActive_ ||
            !compositionDevice_ ||
            !compositionVisual_ ||
            !compositionScaleTransform_ ||
            !compositionEffect_ ||
            !compositionClip_ ||
            compositionImageSize_.cx <= 0 ||
            compositionImageSize_.cy <= 0)
            return false;

        const float scaleX =
            static_cast<float>(width) /
            static_cast<float>(compositionImageSize_.cx);
        const float scaleY =
            static_cast<float>(height) /
            static_cast<float>(compositionImageSize_.cy);
        HRESULT hr = S_OK;
        if (geometryChanged)
        {
            hr = compositionVisual_->SetOffsetX(
                static_cast<float>(
                    frame.left - imageHostRect_.left));
            if (SUCCEEDED(hr))
                hr = compositionVisual_->SetOffsetY(
                    static_cast<float>(
                        frame.top - imageHostRect_.top));
            if (SUCCEEDED(hr))
                hr = compositionScaleTransform_->SetScaleX(scaleX);
            if (SUCCEEDED(hr))
                hr = compositionScaleTransform_->SetScaleY(scaleY);
        }
        if (SUCCEEDED(hr) && opacityChanged)
            hr = compositionEffect_->SetOpacity(
                static_cast<float>(frameOpacity) / 255.0f);
        if (SUCCEEDED(hr))
            hr = compositionDevice_->Commit();
        if (FAILED(hr))
            return false;
    }
    lastFrameRect_ = frame;
    lastFrameOpacity_ = frameOpacity;
    hasLastFrame_ = true;
    return true;
}

bool DockWindowTransition::OnAnimationFrame(
    double nowMilliseconds)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "frame");
    if (!ImageIdentityCurrent())
    {
        LogAbort(L"owned-frame-changed", E_ABORT);
        CompleteImmediately();
        return false;
    }
    const bool currentSource = effect_ == DesktopEdgeSlideEffect ? HasDesktopSlideSource() : SourceIdentityCurrent();
    if (!currentSource)
    {
        if (effect_ == DesktopEdgeSlideEffect) LogAbort(L"edge-source-unavailable", E_ABORT);
        Finish();
        return false;
    }
    if (externalMinimize_)
    {
        if (awaitingMinimizePresentation_ &&
            !snowdesktop::dock_minimize::RequestIsCurrent(externalMinimizeDeadline_, GetTickCount()))
        {
            LogAbort(L"external-minimize-deadline", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            if (pendingExternalRestore_) CompleteImmediately();
            else Finish();
            return false;
        }
        if (IsIconic(sourceWindow_)) externalMinimizeObserved_ = true;
        else if (externalMinimizeObserved_ || GetTickCount64() >= externalMinimizeObservationDeadline_)
        {
            // Another hook can veto the original action; a restore can also
            // arrive before our image reaches the Dock. Do not cover it.
            LogAbort(externalMinimizeObserved_ ? L"external-minimize-source-restored" :
                L"external-minimize-not-observed", E_ABORT);
            if (pendingExternalRestore_) CompleteImmediately();
            else Finish();
            return false;
        }
    }
    if (direction_ == DockWindowTransitionDirection::Minimize)
    {
        if (IsIconic(sourceWindow_)) minimizeObserved_ = true;
        else if (minimizeObserved_)
        {
            // The app was restored while the minimize image was in flight.
            LogAbort(L"minimize-source-restored", E_ABORT);
            Finish();
            return false;
        }
    }
    if (!snowdesktop::animation::RuntimeAnimationsEnabled())
    {
        CompleteImmediately();
        return false;
    }

    const double now = nowMilliseconds;
    if (awaitingSlideOutPresentation_)
    {
        if (!presentationBarrier_ && now < presentationBarrierDeadlineMs_)
        {
            BeginPresentationBarrier(RestorePresentationPhase::None);
            return true;
        }
        const auto presented = presentationBarrier_ ? PresentationBarrierResult(now) :
            std::optional<HRESULT>{HRESULT_FROM_WIN32(ERROR_TIMEOUT)};
        if (!presented) return true;
        if (FAILED(*presented)) LogAbort(L"edge-endpoint-presentation", *presented);
        else if (diagnosticCallback_)
        {
            wchar_t message[168]{};
            swprintf_s(message, L"Show Desktop: edge endpoint presented hwnd=%p presentation=%p elapsedMs=%.1f topmost=%d",
                static_cast<void*>(sourceWindow_), static_cast<void*>(hwnd_), now - animationStartTimeMs_,
                (GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
            diagnosticCallback_(message);
        }
        Finish();
        return false;
    }
    if (awaitingMinimizePresentation_)
    {
        if (!PrepareMinimizePresentation(now)) return IsActive();
        return false; // Preparation replaced this polling token with a timeline.
    }
    if (pendingExternalRestore_)
    {
        if (!IsIconic(sourceWindow_)) return true;
        pendingExternalRestore_ = false;
        animationStartTimeMs_ = now;
        auto callback = std::move(restoreCallback_);
        const auto identity = snowdesktop::window_support::protocol::Capture(sourceWindow_);
        if (!Reverse(DockWindowTransitionDirection::Restore, callback))
        {
            Finish();
            if (callback && snowdesktop::window_support::protocol::Current(identity))
                callback(snowdesktop::window_support::protocol::Window(identity),
                    DockWindowRestoreTransitionPhase::FallbackWithoutAnimation);
        }
        return false;
    }
    if (restoreCloak_)
    {
        const bool completed = restoreCloak_->completed.load(std::memory_order_acquire);
        if (!completed && now < restoreCloak_->pollDeadlineMs) return true;
        const HRESULT result = completed ? restoreCloak_->result : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (FAILED(result))
        {
            LogAbort(L"restore-source", result);
            CompleteRestoreAfterRenderFailure();
            return false;
        }
        if (result == S_FALSE)
        {
            // The system command ran without cloaking the selected window.
            // Keep the app's chosen restore and release the preparation lease.
            if (diagnosticCallback_) diagnosticCallback_(L"Dock restore left to window procedure");
            Finish();
            return false;
        }
        restoreCloak_.reset();
        RequestRestoreForAnimation();
        return IsActive();
    }
    if (preparingRestore_)
    {
        if (!PrepareRestoredWindow(now)) return IsActive();
        // The preparation poll owns a CPU frame token, but the restored
        // image now has its final geometry and can run independently.
        if (!ScheduleAnimationWake())
        {
            LogAbort(L"restore-timeline");
            CompleteRestoreAfterRenderFailure();
        }
        return false;
    }
    if (awaitingRestoreVisibility_)
    {
        // This deadline covers every handoff branch, including ready geometry
        // with a failed uncloak and each asynchronous presentation phase.
        if (now >= restoreCleanupDeadlineMs_)
        {
            Finish();
            return false;
        }
        if (restorePresentationPhase_ == RestorePresentationPhase::AlignedImage)
        {
            const auto result = PresentationBarrierResult(now);
            if (!result) return true;
            presentationBarrier_.reset();
            restorePresentationPhase_ = RestorePresentationPhase::None;
            if (FAILED(*result))
            {
                Finish();
                return false;
            }
            // DwmUnregisterThumbnail is independent of our composition commit.
            // Keep the previous live relationships until their replacements
            // have been presented, while the native source remains cloaked.
            retiredWindowImage_.Reset();
            retiredGenieWindowImages_.clear();
            if (diagnosticCallback_) diagnosticCallback_(L"Dock restore realigned: image presented before source exposure");
        }
        if (restorePresentationPhase_ == RestorePresentationPhase::ExposedSource ||
            restorePresentationPhase_ == RestorePresentationPhase::TransparentOverlay)
        {
            const auto result = PresentationBarrierResult(now);
            if (!result) return true;
            const bool retiring = restorePresentationPhase_ == RestorePresentationPhase::TransparentOverlay;
            presentationBarrier_.reset();
            restorePresentationPhase_ = RestorePresentationPhase::None;
            if (retiring || FAILED(*result))
            {
                restorePresentationAcknowledged_ = retiring && SUCCEEDED(*result);
                Finish();
                return false;
            }
            restoreVisibleTimeMs_ = MonotonicTimeMilliseconds();
            return true;
        }
        if (restoreFadeStartTimeMs_ > 0.0)
        {
            const double fadeProgress = std::min(
                1.0,
                (now - restoreFadeStartTimeMs_) /
                    static_cast<double>(
                        kRestoreImageFadeDurationMs));
            if (!ApplyFrame(fadeProgress))
            {
                // The real window is already restored and activated. If the
                // retiring overlay fails to render, remove it immediately
                // instead of invoking another restore command.
                ActivateRestoredWindowForHandoff();
                Finish();
                return false;
            }
            if (fadeProgress < 1.0)
                return true;

            // Retain the transparent scene until its presentation is confirmed,
            // while widgets and the host message loop continue on this thread.
            if (BeginPresentationBarrier(RestorePresentationPhase::TransparentOverlay))
                return true;
            Finish();
            return false;
        }

        if (restoreVisibleTimeMs_ > 0.0)
        {
            if (now - restoreVisibleTimeMs_ <
                static_cast<double>(
                    kRestorePresentationDelayMs))
            {
                return true;
            }

            // IsIconic clearing precedes the first composed frame of some
            // applications. Hold the opaque shared image for one presentation,
            // then retire it without changing its final full-window geometry.
            ActivateRestoredWindowForHandoff();
            fromRect_ = windowRect_;
            toRect_ = windowRect_;
            animationFromOpacity_ = lastFrameOpacity_;
            animationToOpacity_ = 0;
            animationStartTimeMs_ = now;
            animationDurationMs_ = static_cast<double>(
                kRestoreImageFadeDurationMs);
            restoreFadeStartTimeMs_ = now;
            compositionTimelineActive_ = false;
            if (!ScheduleAnimationWake()) Finish();
            return false;
        }

        // 失败检查：恢复回调已执行，但窗口必须在清理超时内真正退出最小化。
        // 目标进程挂起（例如求解器无法处理 SW_RESTORE）时 IsIconic 会一直
        // 保持为真，此时必须中止动画而不是无限等待，否则过渡层会永久停留
        // 在窗口位置，表现为 Dock 卡死。
        RECT restoredFrame{};
        if (RestoreGeometryReady(restoredFrame))
        {
            if (!EqualRect(&restoredFrame, &windowRect_))
            {
                // An app can finish its native border/layout update during the
                // animation. Align the final live image instead of waiting for
                // the real window to return to the earlier, now stale bounds.
                windowRect_ = restoredFrame;
                fromRect_ = toRect_ = windowRect_;
                const RECT requestedHost = ResolveImageHostRect();
                RECT retainedHost{};
                UnionRect(&retainedHost, &imageHostRect_, &requestedHost);
                const auto safeHost = ResolveDockWindowNonFullscreenHostRect(
                    retainedHost, animationMonitorRects_);
                bool aligned = safeHost.has_value();
                if (aligned && !EqualRect(&imageHostRect_, &*safeHost))
                {
                    imageHostRect_ = *safeHost;
                    aligned = SetWindowPos(hwnd_, nullptr, imageHostRect_.left, imageHostRect_.top,
                        imageHostRect_.right - imageHostRect_.left,
                        imageHostRect_.bottom - imageHostRect_.top, SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
                }
                if (aligned)
                {
                    retiredWindowImage_ = std::move(compositionWindowImage_);
                    retiredGenieWindowImages_ = std::move(genieWindowImages_);
                    ClearGenieStrips();
                    aligned = SUCCEEDED(compositionVisual_->RemoveAllVisuals()) && CreateSharedWindowImage();
                }
                hasLastFrame_ = false;
                compositionTimelineActive_ = false;
                if (aligned) aligned = ApplyFrame(1.0);
                if (!aligned || !BeginPresentationBarrier(RestorePresentationPhase::AlignedImage))
                {
                    LogAbort(L"restore-handoff-realign");
                    CompleteRestoreAfterRenderFailure();
                    return false;
                }
                if (diagnosticCallback_) diagnosticCallback_(L"Dock restore realigning: retaining live image until presentation");
                return true;
            }
            ActivateRestoredWindowForHandoff();
            // A failed cross-process release retains ownership; do not retire
            // the only visible image while its source is still cloaked.
            if (!sourceCloaked_)
            {
                if (!BeginPresentationBarrier(RestorePresentationPhase::ExposedSource))
                {
                    Finish();
                    return false;
                }
            }
            return true;
        }
        if (now >= restoreCleanupDeadlineMs_)
        {
            Finish();
            return false;
        }
        return true;
    }

    const double progress = std::min(
        1.0,
        (now - animationStartTimeMs_) /
            std::max(1.0, animationDurationMs_));
    if (!ApplyFrame(progress))
    {
        LogAbort(L"frame");
        CompleteRestoreAfterRenderFailure();
        return false;
    }
    if (progress < 1.0)
        return true;

    if (direction_ == DockWindowTransitionDirection::Minimize && !IsIconic(sourceWindow_) &&
        now < minimizeCleanupDeadlineMs_)
    {
        // Posting SC_MINIMIZE acknowledges dispatch, not the application's
        // state change. Keep the source cloaked until that handoff
        // completes; some browser/toolkit UI threads process it late.
        return true;
    }

    if (direction_ == DockWindowTransitionDirection::Restore &&
        restoreCallback_)
    {
        // The source has been restoring underneath the visual timeline. Keep
        // its full-size image until the final source frame can be exposed.
        awaitingRestoreVisibility_ = true;
        restoreCleanupDeadlineMs_ =
            now + static_cast<double>(
                kRestoreCleanupTimeoutMs);
        return true;
    }
    if (effect_ == DesktopEdgeSlideEffect && direction_ == DockWindowTransitionDirection::Minimize)
    {
        // Commit the off-screen endpoint, then let DWM present it before
        // detaching the live image or hiding its host window.
        awaitingSlideOutPresentation_ = true;
        presentationBarrierDeadlineMs_ = now + kRestoreCleanupTimeoutMs;
        BeginPresentationBarrier(RestorePresentationPhase::None);
        return true;
    }
    Finish();
    return false;
}

void DockWindowTransition::RequestRestoreForAnimation()
{
    if ((direction_ != DockWindowTransitionDirection::Restore && !pendingRestoreReversal_) ||
        !restoreCallback_ || restoreRequested_)
        return;
    restoreRequested_ = true;
    preparingRestore_ = !pendingRestoreReversal_;
    restoreGeometryStableTimeMs_ = 0.0;
    restoreCleanupDeadlineMs_ = MonotonicTimeMilliseconds() + kRestoreCleanupTimeoutMs;
    // The source cloak is ready. Any callback updates activation/observation
    // while the native operation supplies the restored geometry.
    restoreCallback_(sourceWindow_, DockWindowRestoreTransitionPhase::RequestRestore);
}

bool DockWindowTransition::RestoreGeometryReady(RECT& frame) const
{
    if (!sourceWindow_ || IsIconic(sourceWindow_) || !IsWindowVisible(sourceWindow_) ||
        (imageWindow_ != sourceWindow_ && (!IsWindowVisible(imageWindow_) || IsIconic(imageWindow_))) ||
        !ResolveVisibleWindowRect(imageWindow_, frame))
        return false;
    if (!compositionTarget_) return false;
    RECT actualWindow{};
    if (!GetWindowRect(imageWindow_, &actualWindow) || !IsUsableRect(actualWindow))
        return false;
    // Win10 can retain the legacy resize borders in an iconic shared image,
    // then report only the visible frame on restore. Image-size differences
    // are valid: preparation rebinds the live image at the current geometry.
    // Reject the recognizable temporary iconic bar after IsIconic clears.
    const UINT dpi = GetDpiForWindow(imageWindow_);
    const int barHeight = GetSystemMetricsForDpi(SM_CYMINIMIZED, dpi ? dpi : 96);
    if (actualWindow.bottom - actualWindow.top <= barHeight &&
        windowRect_.bottom - windowRect_.top > barHeight)
        return false;
    // DWM's frame bounds may lag the native HWND during restore. A usable
    // current HWND rectangle is sufficient while the shared image catches up.
    if (frame.left < actualWindow.left || frame.top < actualWindow.top ||
        frame.right > actualWindow.right || frame.bottom > actualWindow.bottom)
        frame = actualWindow;
    // A scaled iconic bar can exceed SM_CYMINIMIZED and remain off screen
    // after IsIconic clears. An edge slide needs a visible destination on
    // the same monitors used to clip its image host. Let the existing
    // geometry wait handle that transient frame before rebinding the image.
    if (effect_ == DesktopEdgeSlideEffect)
        return std::any_of(animationMonitorRects_.begin(), animationMonitorRects_.end(),
            [&frame](const RECT& monitor) {
                RECT visible{};
                return IntersectRect(&visible, &frame, &monitor) != FALSE;
            });
    return true;
}

bool DockWindowTransition::PrepareRestoredWindow(double now)
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "restore.prepare");
    if (restorePresentationPhase_ == RestorePresentationPhase::BuildingImage)
    {
        AdvanceRestoreImageBuild(now);
        return false;
    }
    if (restorePresentationPhase_ == RestorePresentationPhase::PreparedImage)
    {
        const auto result = PresentationBarrierResult(now);
        if (!result) return false;
        presentationBarrier_.reset();
        restorePresentationPhase_ = RestorePresentationPhase::None;
        if (FAILED(*result))
        {
            LogAbort(L"restore-presentation", *result);
            CompleteRestoreAfterRenderFailure();
            return false;
        }
        retiredWindowImage_.Reset();
        retiredGenieWindowImages_.clear();
        animationStartTimeMs_ = MonotonicTimeMilliseconds();
        preparingRestore_ = false;
        if (diagnosticCallback_) diagnosticCallback_(L"Dock restore prepared: full-geometry before animation");
        return true;
    }
    RECT frame{};
    if (!RestoreGeometryReady(frame))
    {
        restoreGeometryStableTimeMs_ = 0.0;
    }
    else if (restoreGeometryStableTimeMs_ <= 0.0 || !EqualRect(&frame, &restoreGeometryRect_))
    {
        restoreGeometryRect_ = frame;
        restoreGeometryStableTimeMs_ = now;
    }
    else if (now - restoreGeometryStableTimeMs_ >= kRestorePresentationDelayMs)
    {
        // Resolve both target geometry and source crop from the actual restored
        // window. WINDOWPLACEMENT and a minimized HWND cannot supply this crop.
        const RECT previousAnchor = ResolveTransitionAnchor();
        const bool refreshEdge = effect_ == DesktopEdgeSlideEffect &&
            !EqualRect(&frame, &windowRect_) && EqualRect(&fromRect_, &previousAnchor);
        windowRect_ = frame;
        toRect_ = windowRect_;
        if (effect_ == 2) fromRect_ = toRect_;
        if (refreshEdge)
        {
            snowdesktop::window_edge_slide::Preferences preferences;
            preferences.preferredEdge = genieEdge_;
            preferences.preferredTangent = desktopSlideTangent_;
            if (const auto destination = snowdesktop::window_edge_slide::ResolveDestination(frame, animationMonitorRects_, preferences))
            {
                dockRect_ = destination->bounds;
                genieEdge_ = destination->edge;
                desktopSlideAnchor_ = destination->outsideFrame;
                desktopSlideTangent_ = destination->tangent;
            }
            fromRect_ = ResolveTransitionAnchor();
        }
        // A reversed Genie's interpolated frame is only a timing proxy: its
        // pulled edge can already reach the Dock outside that rectangle. Keep
        // the full deformation envelope when rebinding the restored image.
        RECT requestedHost = ResolveImageHostRect();
        // Preserve the screen-to-visual origin of a visible reversal. Its
        // old frame is still on screen until the new composition commits.
        if (UsesCompositionImage())
            UnionRect(&requestedHost, &requestedHost, &imageHostRect_);
        const auto safeHost = ResolveDockWindowNonFullscreenHostRect(requestedHost, animationMonitorRects_);
        bool prepared = safeHost.has_value();
        const wchar_t* rebindStage = L"host-bounds";
        HRESULT rebindResult = prepared ? S_OK : E_INVALIDARG;
        if (prepared)
        {
            rebindStage = L"host-position";
            const bool sameBounds = EqualRect(&imageHostRect_, &*safeHost) != FALSE;
            imageHostRect_ = *safeHost;
            const bool restack = followSourceStack_ && GetWindow(imageWindow_, GW_HWNDNEXT) != hwnd_;
            if (!sameBounds || restack)
                prepared = SetWindowPos(hwnd_, restack ? imageWindow_ : nullptr,
                    imageHostRect_.left, imageHostRect_.top,
                    imageHostRect_.right - imageHostRect_.left,
                    imageHostRect_.bottom - imageHostRect_.top,
                    SWP_NOACTIVATE | (restack ? SWP_NOOWNERZORDER : SWP_NOZORDER) |
                        (sameBounds ? SWP_NOMOVE | SWP_NOSIZE : 0)) != FALSE;
            if (!prepared)
            {
                const DWORD error = GetLastError();
                rebindResult = error ? HRESULT_FROM_WIN32(error) : E_FAIL;
            }
        }
        if (prepared && !UsesCompositionImage() && (effect_ == 3 || effect_ == 4))
        {
            // The collapsed presentation has no visible image. Build the live
            // mesh in batches before the first frame can enter the compositor.
            restorePresentationPhase_ = RestorePresentationPhase::BuildingImage;
            if (!ScheduleAnimationWake())
            {
                LogAbort(L"restore-image-batch-schedule");
                CompleteRestoreAfterRenderFailure();
            }
            return false;
        }
        if (prepared && UsesCompositionImage())
        {
            rebindStage = L"image-detach";
            // A reversal can already be visible. Retain its DWM registrations
            // until the replacement geometry has reached the compositor.
            retiredWindowImage_ = std::move(compositionWindowImage_);
            retiredGenieWindowImages_ = std::move(genieWindowImages_);
            ClearGenieStrips();
            rebindResult = compositionVisual_->RemoveAllVisuals();
            prepared = SUCCEEDED(rebindResult);
        }
        if (prepared)
        {
            rebindStage = L"shared-image";
            prepared = CreateSharedWindowImage();
            rebindResult = imageResult_;
        }
        hasLastFrame_ = false;
        compositionTimelineActive_ = false;
        if (prepared)
        {
            rebindStage = L"first-frame";
            prepared = ApplyFrame(0.0);
            if (!prepared) rebindResult = E_FAIL;
        }
        if (!prepared)
        {
            if (diagnosticCallback_)
            {
                wchar_t diagnostic[512]{};
                swprintf_s(diagnostic,
                    L"Dock animation aborted: stage=restore-rebind substage=%ls hr=0x%08X "
                    L"window=[%ld,%ld,%ld,%ld] host=[%ld,%ld,%ld,%ld] image=%ldx%ld collapse=%.4f hwnd=%p",
                    rebindStage, static_cast<unsigned>(rebindResult),
                    windowRect_.left, windowRect_.top, windowRect_.right, windowRect_.bottom,
                    requestedHost.left, requestedHost.top, requestedHost.right, requestedHost.bottom,
                    compositionImageSize_.cx, compositionImageSize_.cy, collapseFrom_, static_cast<void*>(sourceWindow_));
                diagnosticCallback_(diagnostic);
            }
            CompleteRestoreAfterRenderFailure();
            return false;
        }
        if (!BeginPresentationBarrier(RestorePresentationPhase::PreparedImage))
        {
            LogAbort(L"restore-presentation-schedule");
            CompleteRestoreAfterRenderFailure();
        }
        return false;
    }
    if (now >= restoreCleanupDeadlineMs_)
    {
        LogAbort(L"restore-geometry-timeout", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        CompleteRestoreAfterRenderFailure();
    }
    return false;
}

void DockWindowTransition::AdvanceRestoreImageBuild(double now)
{
    if (now >= restoreCleanupDeadlineMs_)
    {
        LogAbort(L"restore-image-batch-timeout", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        CompleteRestoreAfterRenderFailure();
        return;
    }

    RECT frame{};
    if (RestoreGeometryReady(frame) && EqualRect(&frame, &windowRect_))
    {
        if (!CreateSharedWindowImage(true))
        {
            LogAbort(L"restore-image-batch-bind", imageResult_);
            CompleteRestoreAfterRenderFailure();
            return;
        }
        if (!UsesCompositionImage()) return;

        SIZE currentSize{};
        const HRESULT sizeResult = snowdesktop::dock_thumbnail::SourceSize(imageWindow_, currentSize);
        if (SUCCEEDED(sizeResult) && currentSize.cx == compositionImageSize_.cx && currentSize.cy == compositionImageSize_.cy)
        {
            const RECT crop = TransitionSourceRegion(imageWindow_, currentSize);
            if (EqualRect(&crop, &compositionSourceRegion_))
            {
                if (!ApplyFrame(0.0) || !BeginPresentationBarrier(RestorePresentationPhase::PreparedImage))
                {
                    LogAbort(L"restore-image-batch-presentation");
                    CompleteRestoreAfterRenderFailure();
                }
                return;
            }
        }
    }

    // The program can resize while its restored pixels are being prepared.
    // Discard the hidden mesh and wait for the new geometry before publishing.
    ClearGenieStrips();
    compositionSharedWindowActive_ = compositionImageActive_ = false;
    restoreGeometryStableTimeMs_ = 0.0;
    restorePresentationPhase_ = RestorePresentationPhase::None;
}

void DockWindowTransition::
CompleteRestoreAfterRenderFailure()
{
    const auto identity = snowdesktop::window_support::protocol::Capture(sourceWindow_);
    auto callback = direction_ == DockWindowTransitionDirection::Restore ?
        std::move(restoreCallback_) : RestoreCallback{};
    Finish();
    if (callback && snowdesktop::window_support::protocol::Current(identity))
        callback(snowdesktop::window_support::protocol::Window(identity),
            DockWindowRestoreTransitionPhase::FallbackWithoutAnimation);
}

void DockWindowTransition::
ActivateRestoredWindowForHandoff()
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "source.activate");
    if (!restoreCallback_ || !sourceWindow_ ||
        !IsWindow(sourceWindow_) || IsIconic(sourceWindow_))
        return;
    if (followSourceStack_ && sourceCloaked_ && ImageIdentityCurrent())
    {
        const bool restack = GetWindow(imageWindow_, GW_HWNDNEXT) != hwnd_;
        if (restack)
            SetWindowPos(hwnd_, imageWindow_, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        if (diagnosticCallback_)
        {
            wchar_t message[208]{};
            swprintf_s(message, L"Show Desktop: restore handoff hwnd=%p presentation=%p aboveSource=%p restack=%d paired=%d",
                static_cast<void*>(sourceWindow_), static_cast<void*>(hwnd_),
                static_cast<void*>(GetWindow(imageWindow_, GW_HWNDPREV)),
                restack ? 1 : 0, GetWindow(imageWindow_, GW_HWNDNEXT) == hwnd_ ? 1 : 0);
            diagnosticCallback_(message);
        }
    }
    ReleaseSourceCloak();
    if (sourceCloaked_ || restoreActivated_) return;
    restoreActivated_ = true;
    restoreCallback_(
        sourceWindow_,
        DockWindowRestoreTransitionPhase::ActivateRestored);
}

void DockWindowTransition::ReleaseSourceCloak()
{
    snowdesktop::performance::Scope performanceScope("dock.transition", "source.expose");
    if (!sourceCloaked_) return;
    if (sourceCloakWindow_ && IsWindow(sourceCloakWindow_))
    {
        const HRESULT hr = sourceRelease_ ? sourceRelease_(sourceCloakWindow_, hwnd_) :
            snowdesktop::dock_source_cloak::Release(sourceCloakWindow_, hwnd_, effect_ == DesktopEdgeSlideEffect);
        if (FAILED(hr))
        {
            if (diagnosticCallback_) diagnosticCallback_(L"Dock source uncloak failed");
            return;
        }
    }
    sourceCloaked_ = false;
    sourceCloakWindow_ = nullptr;
}

void DockWindowTransition::Finish()
{
    if (finishing_) return;
    struct FinishScope
    {
        bool& finishing;
        explicit FinishScope(bool& value) : finishing(value) { finishing = true; }
        ~FinishScope() { finishing = false; }
    } finishScope(finishing_);
    snowdesktop::performance::Scope performanceScope("dock.transition", "scene.retire");
    const bool deferRelease = restoreCloak_ || (externalMinimize_ && awaitingMinimizePresentation_ &&
        !snowdesktop::dock_minimize::RequestIsCurrent(externalMinimizeDeadline_, GetTickCount()));
    if (deferRelease && sourceCloaked_ && sceneRetirement_)
    {
        namespace cloak = snowdesktop::dock_source_cloak;
        const auto owner = cloak::CaptureOwner(hwnd_);
        if (cloak::SameOwner(sourceCloakWindow_, owner))
            SetPropW(sourceCloakWindow_, cloak::RecoveryProperty, owner.token);
    }
    restoreCloak_.reset();
    ClearExternalPresentationWait();
    awaitingMinimizePresentation_ = false;
    pendingExternalRestore_ = false;
    pendingRestoreReversal_.reset();
    minimizeSourceWindowRect_ = {};
    minimizeRequest_ = {};
    presentationBarrier_.reset();
    restorePresentationPhase_ = RestorePresentationPhase::None;
    presentationBarrierDeadlineMs_ = 0.0;
    restorePresentationAcknowledged_ = false;
    externalMinimize_ = false;
    awaitingSlideOutPresentation_ = false;
    externalMinimizeObserved_ = false;
    externalMinimizeDeadline_ = 0;
    externalMinimizeObservationDeadline_ = 0;
    minimizeObserved_ = false;
    minimizeCleanupDeadlineMs_ = 0.0;
    if (animationScheduler_ && animationToken_)
        animationScheduler_->Cancel(animationToken_);
    animationToken_ = 0;
    HWND transitionWindow = hwnd_;
    // Hide and detach without waiting for the compositor on the UI thread.
    // The preallocated owner retains all old visuals and shared thumbnails.
    if (compositionEffect_) compositionEffect_->SetOpacity(0.0f);
    if (compositionTarget_) compositionTarget_->SetRoot(nullptr);
    if (compositionTarget_ && compositionDevice_) compositionDevice_->Commit();
    if (presenting_ && diagnosticCallback_)
        diagnosticCallback_(L"Dock taskbar phase: overlay-before-hide");
    if (transitionWindow)
    {
        RemovePropW(transitionWindow, kThumbnailTimelineProperty);
        RemovePropW(transitionWindow, DesktopDockStackReadyProperty);
        ShowWindow(
            transitionWindow, SW_HIDE);
        SetWindowRgn(
            transitionWindow, nullptr, FALSE);
    }
    if (presenting_ && diagnosticCallback_)
        diagnosticCallback_(L"Dock taskbar phase: overlay-after-hide");
    const bool wasPresenting = std::exchange(presenting_, false);
    hasOcclusionRegion_ = false;
    occlusionRects_.clear();
    occlusionHostBounds_ = {};
    if (wasPresenting && presentationCallback_)
        presentationCallback_(nullptr);
    if (wasPresenting && diagnosticCallback_)
        diagnosticCallback_(L"Dock taskbar phase: after-dock-layer-restore");
    if (!deferRelease || !sceneRetirement_) ReleaseSourceCloak();
    if (sceneRetirement_)
    {
        auto state = std::move(sceneRetirement_);
        state->device = compositionDevice_;
        state->target = std::move(compositionTarget_);
        state->visual = std::move(compositionVisual_);
        state->scale = std::move(compositionScaleTransform_);
        state->effect = std::move(compositionEffect_);
        state->clip = std::move(compositionClip_);
        state->strips = std::move(genieStrips_);
        state->triangles = std::move(attractionTriangles_);
        state->image = std::move(compositionWindowImage_);
        state->images = std::move(genieWindowImages_);
        state->previousImage = std::move(retiredWindowImage_);
        state->previousImages = std::move(retiredGenieWindowImages_);
        state->window = transitionWindow;
        state->token = transitionWindow ? GetPropW(transitionWindow,
            snowdesktop::dock_source_cloak::HostTokenProperty) : nullptr;
        if (sourceCloaked_)
        {
            state->source = sourceCloakWindow_;
            state->owner = snowdesktop::dock_source_cloak::ReadOwner(state->source);
            if (state->owner.window == transitionWindow)
                SetPropW(state->source, snowdesktop::dock_source_cloak::RecoveryProperty, state->owner.token);
        }
        if (transitionWindow)
        {
            // Transfer the UI reference to this HWND before the worker starts.
            // An early NCDESTROY releases only that reference.
            state->references.fetch_add(1, std::memory_order_relaxed);
            SetWindowLongPtrW(transitionWindow, 0, reinterpret_cast<LONG_PTR>(state.get()));
            SetWindowLongPtrW(transitionWindow, GWLP_USERDATA, 0);
        }
        hwnd_ = nullptr;
        sourceCloaked_ = false;
        sourceCloakWindow_ = nullptr;
        const PTP_WORK work = state->work;
        state.release();
        SubmitThreadpoolWork(work);
    }
    compositionSharedWindowActive_ = false;
    compositionImageSize_ = {};
    compositionSourceRegion_ = {};
    compositionImageActive_ = false;
    compositionTimelineActive_ = false;
    awaitingShowDesktopDockStack_ = false;
    sourceWindow_ = nullptr;
    imageWindow_ = nullptr;
    sourceProcess_ = sourceThread_ = 0;
    fromRect_ = {};
    toRect_ = {};
    windowRect_ = {};
    dockRect_ = {};
    imageHostRect_ = {};
    animationMonitorRects_.clear();
    lastFrameRect_ = {};
    lastFrameOpacity_ = 0;
    hasLastFrame_ = false;
    animationStartTimeMs_ = 0.0;
    transitionStartTimeMs_ = 0.0;
    animationDurationMs_ =
        static_cast<double>(
            kAnimationDurationMs);
    restoreCleanupDeadlineMs_ = 0.0;
    restoreVisibleTimeMs_ = 0.0;
    restoreFadeStartTimeMs_ = 0.0;
    animationFromOpacity_ = 255;
    animationToOpacity_ = 0;
    awaitingRestoreVisibility_ = false;
    preparingRestore_ = false;
    restoreRequested_ = false;
    restoreActivated_ = false;
    restoreGeometryStableTimeMs_ = 0.0;
    restoreGeometryRect_ = {};
    effect_ = 1;
    collapseFrom_ = 0.0;
    collapseTo_ = 1.0;
    lastCollapse_ = 0.0;
    lastGenieCollapse_ = -1.0;
    restoreCallback_ = {};
}

void DockWindowTransition::Cancel()
{
    if (helperRouting_ && (remoteAnimation_ || snowdesktop::window_support::WindowSupport().HelperSnapshot().animationActive))
    {
        snowdesktop::window_support::protocol::Request request;
        request.command = snowdesktop::window_support::protocol::Command::CancelAnimation;
        snowdesktop::window_support::WindowSupport().Submit(request);
        remoteAnimation_.reset();
    }
    // Cancellation used to run after the caller had already dispatched its
    // native minimize. Preserve that accepted operation when only its first
    // frame is pending; explicit reversal uses Finish to withdraw that intent.
    if ((awaitingMinimizePresentation_ && minimizeRequest_) || pendingExternalRestore_ || restoreCloak_ ||
        pendingRestoreReversal_) CompleteImmediately();
    else Finish();
}

bool DockWindowTransition::WithdrawPendingMinimize()
{
    if (effect_ != DesktopEdgeSlideEffect || !awaitingMinimizePresentation_)
        return false;
    Finish();
    return true;
}

void DockWindowTransition::CompleteImmediately()
{
    if (helperRouting_ && (remoteAnimation_ || snowdesktop::window_support::WindowSupport().HelperSnapshot().animationActive))
    {
        snowdesktop::window_support::protocol::Request request;
        request.command = snowdesktop::window_support::protocol::Command::CompleteAnimation;
        snowdesktop::window_support::WindowSupport().Submit(request);
        remoteAnimation_.reset();
    }
    auto minimize = std::move(minimizeRequest_);
    const HWND source = SourceIdentityCurrent() ? sourceWindow_ : nullptr;
    RestoreCallback reverseFallback;
    if (pendingRestoreReversal_ && !pendingRestoreReversal_->showDesktopDeadline)
    {
        if (pendingRestoreReversal_->minimizeRequest)
            minimize = std::move(*pendingRestoreReversal_->minimizeRequest);
        else
            reverseFallback = std::move(restoreCallback_);
    }
    auto externalRestore = pendingExternalRestore_ ? std::move(restoreCallback_) : RestoreCallback{};
    // A pending first-frame minimize falls back after removing its overlay.
    // A restore already starts underneath it, so complete that native handoff
    // explicitly before removing the presentation window.
    if (direction_ == DockWindowTransitionDirection::Restore &&
        restoreCallback_ && sourceWindow_ && IsWindow(sourceWindow_))
    {
        if (restoreCloak_ || IsIconic(sourceWindow_))
        {
            CompleteRestoreAfterRenderFailure();
            return;
        }
        ActivateRestoredWindowForHandoff();
    }
    Finish();
    if (minimize && source) minimize(source);
    if (reverseFallback && source)
        reverseFallback(source, DockWindowRestoreTransitionPhase::FallbackWithoutAnimation);
    if (externalRestore && source)
    {
        // The host's existing asynchronous restore route queues behind the
        // original CBT operation, retaining maximized placement and fallbacks.
        externalRestore(source, DockWindowRestoreTransitionPhase::RequestRestore);
        externalRestore(source, DockWindowRestoreTransitionPhase::ActivateRestored);
    }
}

bool DockWindowTransition::IsActive() const
{
    if (helperRouting_)
    {
        if (remoteAnimation_ && remoteAnimation_->pending && GetTickCount64() - remoteAnimation_->acceptedAt < 2500) return true;
        const auto snapshot = snowdesktop::window_support::WindowSupport().HelperSnapshot();
        if (snapshot.animationActive && snowdesktop::window_support::protocol::Current(snapshot.animationTarget)) return true;
    }
    return sourceWindow_ != nullptr && compositionTarget_;
}

bool DockWindowTransition::IsActiveFor(
    HWND window) const
{
    if (!IsActive() ||
        !window ||
        !IsWindow(window))
        return false;
    HWND root = GetAncestor(window, GA_ROOT);
    if (!root)
        root = window;
    if (helperRouting_)
    {
        if (remoteAnimation_ && remoteAnimation_->pending && GetTickCount64() - remoteAnimation_->acceptedAt < 2500 && remoteAnimation_->source == root) return true;
        const auto snapshot = snowdesktop::window_support::WindowSupport().HelperSnapshot();
        if (snapshot.animationActive && snowdesktop::window_support::protocol::Current(snapshot.animationTarget) &&
            snowdesktop::window_support::protocol::Window(snapshot.animationTarget) == root) return true;
    }
    return sourceWindow_ == root;
}

DockWindowTransitionDirection
DockWindowTransition::GetDirection() const
{
    if (helperRouting_)
    {
        if (remoteAnimation_ && remoteAnimation_->pending) return remoteAnimation_->direction;
        const auto snapshot = snowdesktop::window_support::WindowSupport().HelperSnapshot();
        if (snapshot.animationActive) return snapshot.direction == 1 ? DockWindowTransitionDirection::Restore : DockWindowTransitionDirection::Minimize;
    }
    return pendingExternalRestore_ || (pendingRestoreReversal_ && !pendingRestoreReversal_->minimizeRequest)
        ? DockWindowTransitionDirection::Restore : direction_;
}

std::optional<DockWindowTransition::ThumbnailMotion> DockWindowTransition::GetThumbnailMotion(double now) const
{
    if (presenting_ && SourceIdentityCurrent())
    {
        const double progress = awaitingRestoreVisibility_ ? 1.0 :
            (awaitingMinimizePresentation_ || (restoreCloak_ && !pendingRestoreReversal_) ||
                preparingRestore_ || pendingExternalRestore_)
            ? 0.0 : std::clamp((now - animationStartTimeMs_) / std::max(1.0, animationDurationMs_), 0.0, 1.0);
        return ThumbnailMotion{sourceWindow_, direction_, progress};
    }
    if (!helperRouting_) return std::nullopt;

    namespace wire = snowdesktop::window_support::protocol;
    const auto snapshot = snowdesktop::window_support::WindowSupport().HelperSnapshot();
    if (snapshot.animationActive && wire::Current(snapshot.animationTarget))
    {
        const auto direction = snapshot.direction == 1 ? DockWindowTransitionDirection::Restore
                                                        : DockWindowTransitionDirection::Minimize;
        double progress = 0.0;
        if constexpr (sizeof(UINT_PTR) == sizeof(std::uint64_t))
        {
            const auto presentation = reinterpret_cast<HWND>(static_cast<UINT_PTR>(snapshot.presentation));
            const auto clock = static_cast<std::uint64_t>(
                reinterpret_cast<UINT_PTR>(GetPropW(presentation, kThumbnailTimelineProperty)));
            const auto duration = static_cast<DWORD>(clock) >> 1u;
            if (duration && (clock & 1u) == snapshot.direction)
            {
                const auto elapsed = static_cast<std::int32_t>(
                    static_cast<DWORD>(static_cast<std::uint64_t>(now)) - static_cast<DWORD>(clock >> 32u));
                progress = std::clamp(static_cast<double>(elapsed) / duration, 0.0, 1.0);
            }
        }
        return ThumbnailMotion{wire::Window(snapshot.animationTarget), direction, progress};
    }
    if (remoteAnimation_ && remoteAnimation_->pending && GetTickCount64() - remoteAnimation_->acceptedAt < 2500)
        return ThumbnailMotion{remoteAnimation_->source, remoteAnimation_->direction, 0.0};
    return std::nullopt;
}

HWND DockWindowTransition::GetPresentationWindow() const noexcept
{
    if (helperRouting_)
    {
        const auto snapshot = snowdesktop::window_support::WindowSupport().HelperSnapshot();
        if (snapshot.animationActive) return reinterpret_cast<HWND>(static_cast<UINT_PTR>(snapshot.presentation));
    }
    return presenting_ ? hwnd_ : nullptr;
}
bool DockWindowTransition::IsPresentationWindow(HWND window) const noexcept
{ return window && (window == hwnd_ || window == GetPresentationWindow()); }

LRESULT CALLBACK DockWindowTransition::WindowProc(
    HWND window, UINT message,
    WPARAM wParam, LPARAM lParam)
{
    auto* self = reinterpret_cast<DockWindowTransition*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(
            lParam);
        self = static_cast<DockWindowTransition*>(
            create->lpCreateParams);
        SetWindowLongPtrW(
            window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(self));
    }

    auto* retired = reinterpret_cast<RetiredScene*>(GetWindowLongPtrW(window, 0));
    if (message == kRetireSceneWindow && !self && retired &&
        reinterpret_cast<LPARAM>(retired) == lParam &&
        retired->completed.load(std::memory_order_acquire) &&
        GetPropW(window, snowdesktop::dock_source_cloak::HostTokenProperty) == reinterpret_cast<HANDLE>(wParam))
    {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_NCDESTROY && retired)
    {
        SetWindowLongPtrW(window, 0, 0);
        retired->windowDestroyed.store(true, std::memory_order_release);
        retired->Release();
    }

    switch (message)
    {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_DESTROY:
        if (self)
        {
            self->ReleaseSourceCloak();
            self->hwnd_ = nullptr;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(
        window, message, wParam, lParam);
}
