#pragma once

#include "dock_minimize_completion.h"

#include <d2d1.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ui/render/ui_animation_scheduler.h"
#include "desktop/window_edge_slide_geometry.h"
#include "dock_genie_rules.h"
#include "dock_window_shared_thumbnail.h"

namespace snowdesktop::dock_window_rules { class ActivationIntent; }

enum class DockWindowTransitionDirection
{
    Minimize,
    Restore,
};

enum class DockWindowRestoreTransitionPhase
{
    RequestRestore,
    ActivateRestored,
    FallbackWithoutAnimation,
};

enum class DockWindowTransitionStartAction
{
    StartNew,
    ContinueActive,
    ReverseActive,
    InterruptRestoreHandoff,
};

constexpr DockWindowTransitionStartAction
ResolveDockWindowTransitionStartAction(
    bool active,
    bool sameWindow,
    bool sameDirection,
    bool awaitingRestoreVisibility = false) noexcept
{
    if (!active || !sameWindow)
        return DockWindowTransitionStartAction::StartNew;
    if (sameDirection)
        return DockWindowTransitionStartAction::ContinueActive;
    return awaitingRestoreVisibility
        ? DockWindowTransitionStartAction::
            InterruptRestoreHandoff
        : DockWindowTransitionStartAction::ReverseActive;
}

constexpr bool RequiresDockWindowTransitionCompositionBarrier(
    DockWindowTransitionDirection direction) noexcept
{
    return direction ==
        DockWindowTransitionDirection::Minimize;
}

double EaseDockWindowTransition(double progress) noexcept;
BYTE ResolveDockWindowTransitionOpacity(
    DockWindowTransitionDirection direction,
    double progress) noexcept;
RECT ResolveDockWindowImageHostRect(
    const RECT& from, const RECT& to) noexcept;
// Keep temporary animation HWNDs from covering any complete monitor. At most
// one physical pixel may be clipped; unsafe spanning layouts use native fallback.
std::optional<RECT> ResolveDockWindowNonFullscreenHostRect(
    RECT host, std::span<const RECT> monitors) noexcept;

inline constexpr DWORD kDockWindowTransitionExStyle =
    WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
    WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
    WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP;
inline constexpr DWM_WINDOW_CORNER_PREFERENCE
    kDockWindowTransitionCornerPreference =
        DWMWCP_DONOTROUND;
inline constexpr DWMNCRENDERINGPOLICY
    kDockWindowTransitionNcRenderingPolicy =
        DWMNCRP_DISABLED;
inline constexpr COLORREF
    kDockWindowTransitionBorderColor =
        DWMWA_COLOR_NONE;

inline HWND ResolveDockWindowTransitionInsertAfter(HWND keepBelow, bool hostOwnsOrdering) noexcept
{
    // Inserting behind an ordinary desktop Dock demotes a topmost overlay.
    // Only an anchor already in the topmost band may constrain this overlay.
    return !hostOwnsOrdering && keepBelow && IsWindow(keepBelow) &&
        (GetWindowLongPtrW(keepBelow, GWL_EXSTYLE) & WS_EX_TOPMOST)
        ? keepBelow : HWND_TOPMOST;
}

/**
 * @brief 使用 DWM 共享窗口图像在应用窗口与 Dock 图标之间播放过渡。
 *
 * 不采集或缓存窗口截图。共享图像不可用时由调用方执行系统窗口操作。
 * 呈现窗口不抢焦点且鼠标穿透，由宿主维护 Dock 层级。
 */
class DockWindowTransition
{
public:
    using RestoreCallback = std::function<void(
        HWND, DockWindowRestoreTransitionPhase)>;

    DockWindowTransition();
    ~DockWindowTransition();

    DockWindowTransition(const DockWindowTransition&) = delete;
    DockWindowTransition& operator=(const DockWindowTransition&) = delete;

    bool Initialize(
        HINSTANCE instance,
        snowdesktop::UiAnimationScheduler* animationScheduler,
        ID2D1Device* d2dDevice,
        IDCompositionDesktopDevice* compositionDevice);
    bool StartMinimize(
        HWND sourceWindow, RECT dockRect,
        HWND keepBelowWindow = nullptr,
        std::function<void(HWND)> minimizeRequest = {});
    bool StartRestore(
        HWND sourceWindow, RECT dockRect,
        RestoreCallback restoreCallback,
        HWND keepBelowWindow = nullptr,
        snowdesktop::dock_window_rules::ActivationIntent* intent = nullptr);
    static constexpr int DesktopEdgeSlideEffect = 5;
    // Only the image and its screen geometry can belong to an owned form.
    // Native commands, hook acknowledgements and cloak leases stay on the task.
    static HWND ResolveImageWindow(HWND task) noexcept;
    HWND OwnedImageWindow() const noexcept { return imageWindow_ != sourceWindow_ ? imageWindow_ : nullptr; }
    inline static constexpr wchar_t DesktopDockStackReadyProperty[] = L"SnowDesktop.Dock.DesktopStackReady";
    using DesktopSlideDestinationProvider = std::function<
        std::optional<snowdesktop::window_edge_slide::Destination>(RECT, std::span<const RECT>)>;
    bool StartExternalMinimize(HWND sourceWindow, RECT dockRect, DWORD deadline,
        HWND keepBelowWindow = nullptr, const DesktopSlideDestinationProvider& desktopDestination = {},
        bool prepareForShowDesktop = false);
    bool StartExternalRestore(HWND sourceWindow, DWORD deadline,
        const DesktopSlideDestinationProvider& desktopDestination, RECT dockRect = {});
    bool ReverseShowDesktop(DockWindowTransitionDirection direction, DWORD deadline, bool slideToEdge);
    bool IsWaitingForShowDesktopDockStack() const noexcept { return awaitingShowDesktopDockStack_; }
    bool IsWaitingForDesktopSlideOut() const;
    std::optional<LARGE_INTEGER> BeginDesktopSlideOut(LARGE_INTEGER beginTime);
    bool HasDesktopSlideSource() const;
    bool WithdrawPendingMinimize();
    struct AnimationPreferences { int effect, position; };
    void SetAnimationPreferencesProvider(std::function<AnimationPreferences(const RECT&)> provider)
    {
        animationPreferencesProvider_ = std::move(provider);
    }
    void CancelExternalMinimize(HWND sourceWindow, DWORD deadline);
    using MinimizeTarget = snowdesktop::dock_minimize_completion::Target;
    using MinimizeTargetProvider = std::function<std::optional<MinimizeTarget>(HWND, std::optional<RECT>)>;
    void SetMinimizeCompletionCallbacks(MinimizeTargetProvider target,
        std::function<void(const MinimizeTarget&)> completed);
    std::optional<MinimizeTarget> ResolveMinimizeTarget(HWND source, std::optional<RECT> anchor = {}) const;
    std::optional<MinimizeTarget> ResolveExternalMinimizeTarget(HWND source);
    void ObserveNativeMinimize(HWND source);
    void ForgetNativeMinimize(HWND source);
    void SetPresentationCallback(std::function<void(HWND)> callback)
    {
        presentationCallback_ = std::move(callback);
    }
    void SetOcclusionRectsProvider(std::function<std::vector<RECT>(const RECT&)> provider)
    {
        occlusionRectsProvider_ = std::move(provider);
    }
    void SetDiagnosticCallback(std::function<void(const wchar_t*)> callback)
    {
        diagnosticCallback_ = std::move(callback);
    }
    void EnableHelperRouting() noexcept { helperRouting_ = true; }
    bool ReadyForAnimation() const noexcept { return compositionDevice_ && hwnd_ && animationScheduler_; }
    HWND GetPresentationWindow() const noexcept;
    void RefreshOcclusion();
    void Cancel();
    // Settings changes must preserve pending native minimize/restore intent.
    void CompleteImmediately();
    bool IsActive() const;
    bool IsFinishing() const noexcept { return finishing_; }
    bool RequiresNativeAnimationFallback() const noexcept { return nativeFallbackRequested_; }
    bool IsActiveFor(HWND window) const;
    bool IsPresentationWindow(HWND window) const noexcept;
    DockWindowTransitionDirection GetDirection() const;
    struct ThumbnailMotion
    {
        HWND window;
        DockWindowTransitionDirection direction;
        double progress;
    };
    std::optional<ThumbnailMotion> GetThumbnailMotion(double nowMilliseconds) const;

private:
    struct RemoteAnimation;
    AnimationPreferences AnimationPreferencesFor(const RECT& anchor) const;
    std::function<AnimationPreferences(const RECT&)> animationPreferencesProvider_;
    bool StartHelperAnimation(HWND source, RECT anchor, HWND below, bool restore, RestoreCallback callback = {},
        snowdesktop::dock_window_rules::ActivationIntent* intent = nullptr);
    bool helperRouting_ = false;
    std::shared_ptr<RemoteAnimation> remoteAnimation_;
    friend struct DockWindowTransitionTestAccess;
    struct PresentationBarrier;
    struct RestoreCloak;
    struct RetiredScene;
    enum class RestorePresentationPhase { None, BuildingImage, PreparedImage, AlignedImage, ExposedSource, TransparentOverlay };
    static constexpr ULONGLONG kAnimationDurationMs = 240;
    static constexpr ULONGLONG
        kMinimumReverseDurationMs = 80;
    static constexpr ULONGLONG kRestoreCleanupTimeoutMs = 1000;
    static constexpr ULONGLONG kMinimizeCleanupTimeoutMs = 1000;
    static constexpr ULONGLONG
        kRestorePresentationDelayMs = 16;
    static constexpr ULONGLONG
        kRestoreImageFadeDurationMs = 56;
    static LRESULT CALLBACK WindowProc(
        HWND window, UINT message, WPARAM wParam, LPARAM lParam);

    bool EnsureWindow();
    bool RegisterWindowClass();
    bool Start(
        HWND sourceWindow, RECT dockRect,
        DockWindowTransitionDirection direction,
        RestoreCallback restoreCallback,
        HWND keepBelowWindow, DWORD nativeDeadline = 0,
        const DesktopSlideDestinationProvider& desktopDestination = {},
        bool prepareForShowDesktop = false);
    bool Reverse(
        DockWindowTransitionDirection direction,
        RestoreCallback restoreCallback, DWORD showDesktopDeadline = 0, bool restoredGeometryReady = false);
    bool BeginRestoreReversal(RestoreCallback restoreCallback, DWORD showDesktopDeadline = 0);
    bool AwaitReverseGeometry(double now);
    bool ScheduleShowDesktopDockStack();
    bool ResolveVisibleWindowRect(HWND window, RECT& rect) const;
    RECT ResolveTransitionAnchor() const noexcept;
    bool ResolveRestoreWindowRect(HWND window, RECT& rect) const;
    bool EnsureCompositionVisuals();
    bool CreateSharedWindowImage(bool staged = false);
    bool UsesCompositionImage() const noexcept
    {
        return compositionSharedWindowActive_;
    }
    bool CreateGenieStrips(double deadline);
    std::size_t GenieStripCount() const noexcept;
    bool CreateAttractionMesh(double deadline);
    template<std::size_t Grid> bool CreateAttractionMesh(double deadline);
    bool ApplyGenieFrame(double progress, BYTE opacity);
    bool ApplyAttractionFrame(double collapsed, BYTE opacity);
    template<std::size_t Grid> bool ApplyAttractionFrame(double collapsed, BYTE opacity);
    void ClearGenieStrips();
    bool StartGenieTimeline();
    bool StartAttractionTimeline();
    template<std::size_t Grid> bool StartAttractionTimeline();
    RECT ResolveImageHostRect() const;
    bool StartCompositionTimeline(bool opacityOnly, LARGE_INTEGER beginTime);
    bool CommitCompositionTimeline(std::span<IDCompositionAnimation* const> animations, LARGE_INTEGER beginTime = {});
    bool ScheduleAnimationWake(LARGE_INTEGER beginTime = {});
    bool ApplyFrame(double progress, bool render = true);
    bool ApplyOcclusion(const RECT& hostBounds);
    void LogPresentation(int requestedEffect,
        const wchar_t* fallbackStage);
    void LogAbort(const wchar_t* stage, HRESULT result = E_FAIL) const;
    bool OnAnimationFrame(double nowMilliseconds);
    void RequestRestoreForAnimation();
    bool PrepareRestoredWindow(double nowMilliseconds);
    void AdvanceRestoreImageBuild(double nowMilliseconds);
    bool BeginPresentationBarrier(RestorePresentationPhase phase);
    bool AcquireSourceCloak(bool nativeRestorePending = false);
    bool BeginRestoreCloak();
    static void CALLBACK RunRestoreCloak(PTP_CALLBACK_INSTANCE instance, void* context);
    bool PrepareMinimizePresentation(double nowMilliseconds);
    void ClearExternalPresentationWait();
    bool SourceIdentityCurrent() const;
    bool ImageIdentityCurrent() const noexcept;
    std::optional<HRESULT> PresentationBarrierResult(double nowMilliseconds) const;
    static void CALLBACK RunPresentationBarrier(PTP_CALLBACK_INSTANCE instance, void* context);
    static void CALLBACK RunRetiredScene(PTP_CALLBACK_INSTANCE, void*, PTP_WORK);
    bool ReserveSceneRetirement();
    bool RestoreGeometryReady(RECT& frame) const;
    void Finish();
    void CompleteRestoreAfterRenderFailure();
    void ActivateRestoredWindowForHandoff();
    void ReleaseSourceCloak();
    void ObserveMinimize(HWND source, std::optional<RECT> anchor, bool explicitAction);
    void ScheduleMinimizeObservation();
    void PollMinimizeObservation();

    HINSTANCE instance_ = nullptr;
    snowdesktop::UiAnimationScheduler* animationScheduler_ = nullptr;
    snowdesktop::UiScheduleToken animationToken_ = 0;
    HWND hwnd_ = nullptr;
    bool presenting_ = false;
    bool finishing_ = false;
    bool followSourceStack_ = false;
    std::function<void(HWND)> presentationCallback_;
    MinimizeTargetProvider minimizeTargetProvider_;
    std::function<void(const MinimizeTarget&)> minimizeCompletedCallback_;
    snowdesktop::dock_minimize_completion::Pending pendingMinimizes_;
    struct InterruptedRestore
    {
        HWND source;
        DWORD process;
        DWORD thread;
        RECT anchor;
        DWORD tick;
    };
    std::optional<InterruptedRestore> interruptedRestore_;
    snowdesktop::UiScheduleToken minimizeObservationToken_ = 0;
    bool pollingMinimizeObservation_ = false;
    std::function<std::vector<RECT>(const RECT&)> occlusionRectsProvider_;
    std::function<void(const wchar_t*)> diagnosticCallback_;
    RECT occlusionHostBounds_{};
    std::vector<RECT> occlusionRects_;
    bool hasOcclusionRegion_ = false;
    const wchar_t* imageSource_ = L"none";
    HRESULT imageResult_ = S_OK;
    HWND sourceWindow_ = nullptr;
    HWND imageWindow_ = nullptr;
    DWORD sourceProcess_ = 0;
    DWORD sourceThread_ = 0;
    Microsoft::WRL::ComPtr<IDCompositionDesktopDevice>
        compositionDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget>
        compositionTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual2>
        compositionVisual_;
    Microsoft::WRL::ComPtr<IDCompositionScaleTransform>
        compositionScaleTransform_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup>
        compositionEffect_;
    Microsoft::WRL::ComPtr<IDCompositionRectangleClip>
        compositionClip_;
    SIZE compositionImageSize_{};
    RECT compositionSourceRegion_{};
    bool compositionImageActive_ = false;
    bool compositionTimelineActive_ = false;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionVisual3>> genieStrips_;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionVisual2>> attractionTriangles_;
    snowdesktop::dock_thumbnail::SharedVisual compositionWindowImage_;
    std::vector<snowdesktop::dock_thumbnail::SharedVisual> genieWindowImages_;
    snowdesktop::dock_thumbnail::SharedVisual retiredWindowImage_;
    std::vector<snowdesktop::dock_thumbnail::SharedVisual> retiredGenieWindowImages_;
    bool compositionSharedWindowActive_ = false;
    snowdesktop::dock_genie::Edge genieEdge_ =
        snowdesktop::dock_genie::Edge::Bottom;
    int effect_ = 1;
    double collapseFrom_ = 0.0;
    double collapseTo_ = 1.0;
    double lastCollapse_ = 0.0;
    double lastGenieCollapse_ = -1.0;
    DockWindowTransitionDirection direction_ =
        DockWindowTransitionDirection::Minimize;
    RECT fromRect_{};
    RECT toRect_{};
    RECT windowRect_{};
    RECT dockRect_{};
    RECT desktopSlideAnchor_{};
    double desktopSlideTangent_ = 0.0;
    std::vector<RECT> animationMonitorRects_;
    bool nativeFallbackRequested_ = false;
    bool externalMinimize_ = false;
    bool awaitingSlideOutPresentation_ = false;
    bool awaitingShowDesktopDockStack_ = false;
    bool showDesktopDockEffect_ = false;
    struct PendingRestoreReversal
    {
        DWORD showDesktopDeadline = 0;
        std::optional<std::function<void(HWND)>> minimizeRequest;
    };
    std::optional<PendingRestoreReversal> pendingRestoreReversal_;
    bool awaitingMinimizePresentation_ = false;
    bool pendingExternalRestore_ = false;
    RECT minimizeSourceWindowRect_{};
    std::function<void(HWND)> minimizeRequest_;
    bool externalMinimizeObserved_ = false;
    DWORD externalMinimizeDeadline_ = 0;
    ULONGLONG externalMinimizeObservationDeadline_ = 0;
    bool minimizeObserved_ = false;
    double minimizeCleanupDeadlineMs_ = 0.0;
    RECT imageHostRect_{};
    RECT lastFrameRect_{};
    BYTE lastFrameOpacity_ = 0;
    bool hasLastFrame_ = false;
    double animationStartTimeMs_ = 0.0;
    double transitionStartTimeMs_ = 0.0;
    double animationDurationMs_ =
        static_cast<double>(kAnimationDurationMs);
    double restoreCleanupDeadlineMs_ = 0.0;
    double restoreVisibleTimeMs_ = 0.0;
    double restoreFadeStartTimeMs_ = 0.0;
    BYTE animationFromOpacity_ = 255;
    BYTE animationToOpacity_ = 0;
    bool awaitingRestoreVisibility_ = false;
    bool preparingRestore_ = false;
    bool restoreRequested_ = false;
    bool restoreActivated_ = false;
    std::shared_ptr<PresentationBarrier> presentationBarrier_;
    std::shared_ptr<RestoreCloak> restoreCloak_;
    RestorePresentationPhase restorePresentationPhase_ = RestorePresentationPhase::None;
    double presentationBarrierDeadlineMs_ = 0.0;
    bool restorePresentationAcknowledged_ = false;
    std::function<HRESULT(IDCompositionDesktopDevice*)> presentationWait_;
    std::function<HRESULT(IDCompositionDesktopDevice*)> cleanupWait_;
    std::function<BOOL(HWND, UINT, WPARAM, LPARAM)> retirementPost_;
    std::function<HRESULT(HWND, HWND)> sourceRelease_;
    std::unique_ptr<RetiredScene> sceneRetirement_;
    double restoreGeometryStableTimeMs_ = 0.0;
    RECT restoreGeometryRect_{};
    bool sourceCloaked_ = false;
    HWND sourceCloakWindow_ = nullptr;
    RestoreCallback restoreCallback_;
    std::unordered_map<HWND, RECT> lastVisibleRects_;
};
