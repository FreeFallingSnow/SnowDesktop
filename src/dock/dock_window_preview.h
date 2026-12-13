#pragma once

#include "ui/input/touch_input.h"

#include "dock_layout_settings.h"
#include "dock_window_preview_types.h"
#include "dock_window_pin.h"
#include "dock_window_peek.h"
#include "dock_thumbnail_toolbar.h"

#include <dwmapi.h>
#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>


DockWindowPreviewZOrderPolicy
ResolveDockWindowPreviewZOrderPolicy(
    bool useDockLayer, bool wasVisible);

DockWindowPreviewGrid CalculateDockWindowPreviewGrid(
    size_t itemCount, int maximumWidth, int maximumHeight, UINT dpi);
std::vector<RECT> CalculateDockWindowPreviewCardRects(
    size_t itemCount, const DockWindowPreviewGrid& grid, UINT dpi);
RECT CalculateDockWindowPreviewCloseButtonRect(
    const RECT& cardRect, UINT dpi);
RECT CalculateDockWindowPreviewPinButtonRect(
    const RECT& cardRect, UINT dpi);
RECT CalculateDockWindowPreviewRecoveryButtonRect(const RECT& cardRect, UINT dpi);
bool IsPointInDockWindowPreviewCloseButton(
    POINT point, const RECT& cardRect, UINT dpi);
bool IsPointInDockPreviewTransitionRegion(
    POINT screenPoint, POINT transitionOriginScreen,
    const RECT& anchorScreen,
    const RECT& previewScreen, DockPosition dockPosition,
    int tolerance);
bool IsPointInDockPreviewEntryRegion(POINT point, POINT origin, const RECT& preview, int tolerance);


namespace snowdesktop { class UiAnimationScheduler; }

/**
 * @brief 以不抢焦点的独立弹窗显示一组实时 DWM 窗口缩略图。
 */
class DockWindowPreview
{
public:
    using ActivateCallback = std::function<void(HWND)>;
    using CloseCallback = std::function<void(HWND)>;

    explicit DockWindowPreview(snowdesktop::dock_peek::Api peekApi =
        snowdesktop::dock_peek::Api::Load()) : windowPeek_(peekApi) {}
    ~DockWindowPreview();

    DockWindowPreview(const DockWindowPreview&) = delete;
    DockWindowPreview& operator=(const DockWindowPreview&) = delete;

    bool Initialize(
        HINSTANCE instance, snowdesktop::UiAnimationScheduler& scheduler,
        ActivateCallback activateCallback,
        CloseCallback closeCallback, std::function<void()> visibilityChanged,
        std::function<bool(POINT)> pointerOnDock);
    void PrepareToolbars(const std::vector<DockWindowPreviewItem>& items);
    void Show(const std::vector<DockWindowPreviewItem>& items,
        RECT anchorScreen, DockPosition dockPosition, bool lightTheme,
        HWND dockLayerOwner = nullptr, bool touchOpened = false, HWND hoveredTitleWindow = nullptr);
    void UpdateAnchor(RECT anchorScreen, DockPosition dockPosition, bool keepPlacement = false);
    void SetDockTitleHover(HWND window);
    void SetPinBorderAppearance(const PersonalizationSettings& settings) { windowPins_.SetAppearance(settings); }
    void SetCloakRecoveryCallback(ActivateCallback callback) { cloakRecoveryCallback_ = std::move(callback); }
    void SetPeekAnchorResolver(std::function<HWND(HWND)> resolver) { peekAnchorResolver_ = std::move(resolver); }
    void SetPeekActivateCallback(ActivateCallback callback)
    {
        if (!callback) { peekActivateCallback_ = {}; return; }
        peekActivateCallback_ = [this, callback = std::move(callback)](HWND window) {
            windowPeek_.PrepareActivation();
            callback(window);
        };
    }
    void Hide();
    void Dismiss();
    void RemoveWindow(HWND window);
    void UpdateItems(const std::vector<DockWindowPreviewItem>& items);
    // One-shot input provenance survives card reflow and final-card Hide.
    HMONITOR TakePointerInteractionMonitor() { return std::exchange(pointerInteractionMonitor_, nullptr); }
    void ObserveForwardedPointer(UINT message, DWORD time);
    bool RetainsCloseForeground(HWND foreground);
    void ReleaseCloseRetention() { closeRetentionUntil_ = 0; }
    bool IsAwaitingPointerEntry() const
    { return !touchOpened_ && !slideClosing_ && IsVisible() && pointerSession_ == PointerSession::AwaitingEntry; }
    bool TouchOpened() const { return touchOpened_ && IsVisible() && !slideClosing_; }
    void ScheduleHide();
    void ScheduleDockHide();
    void KeepVisible();
    bool IsVisible() const;
    bool IsClosing() const { return slideClosing_; }
    bool IsCleared() const;
    bool IsShowingWindow(HWND window) const;
    bool ContainsInteractionPoint(POINT screenPoint) const;
    HWND GetWindow() const { return hwnd_; }
    const std::vector<HWND>& GetWindows() const { return windows_; }
    RECT GetBounds() const;

private:
    static constexpr UINT_PTR kHideTimerId = 1;
    static constexpr UINT_PTR kPeekTimerId = 2;
    static constexpr UINT kPeekTimerIntervalMs = 50;
    static constexpr UINT kTransitionHideDelayMs = 120;
    static constexpr ULONGLONG kDockHideDelayMs = 650;
    static constexpr UINT kPointerReconcileMessage = WM_APP + 1;
    static constexpr UINT kToolbarUpdateMessage = WM_APP + 2;

    static LRESULT CALLBACK WindowProc(
        HWND window, UINT message, WPARAM wParam, LPARAM lParam);

    bool EnsureWindows(size_t count);
    void StepTouchPage(int direction);
    void Layout(RECT monitorWorkArea, UINT dpi, bool reuseThumbnails = false);
    void PositionCards(RECT monitorWorkArea, bool layoutChanged);
    void RegisterThumbnails();
    void UnregisterThumbnails();
    void Paint(HWND window);
    void StartToolbarTracking();
    void RefreshToolbar();
    void PaintToolbar(HDC dc, size_t index, const RECT& client);
    int ToolbarRegionAtPoint(POINT point) const;
    std::pair<int, int> ToolbarButtonAtPoint(POINT point) const;
    void ClearToolbarTooltips();
    void UpdateToolbarTooltips();
    void InvalidatePopups();
    void StartSlide(POINT destination = {});
    void StopSlide();
    void SetSlideClosing(bool closing);
    void MoveSlideCards();
    POINT ToLayoutPoint(HWND window, POINT point) const;
    void OnMouseMove(HWND window, POINT point);
    void OnMouseLeave(HWND window);
    void OnLeftButtonUp(POINT point);
    void OnMiddleButtonUp(POINT point);
    void CloseWindowAtIndex(int index);
    void RecordPointerInteraction(UINT message);
    void RefreshPointerTracking(bool layoutChanged = false);
    HWND PointerWindowAt(POINT screenPoint) const;
    void ArmPointerTracking(HWND window, POINT screenPoint);
    void UpdatePeekTarget(HWND target);
    void OnPeekTimer();
    void CancelPeek(bool suppressUntilLeave = false);
    void ArmHideTimer(UINT delay = kTransitionHideDelayMs);
    void HideIfPointerOutside(bool fromTimer);
    bool IsPointerInTransitionRegion(POINT screenPoint) const;
    bool IsPointerInEntryRegion(POINT screenPoint) const;
    int CardIndexAtPoint(POINT point) const;
    int CloseButtonIndexAtPoint(POINT point) const;
    int PinButtonIndexAtPoint(POINT point) const;
    int RecoveryButtonIndexAtPoint(POINT point) const;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<HWND> windows_;
    ActivateCallback activateCallback_;
    ActivateCallback peekActivateCallback_;
    CloseCallback closeCallback_;
    DockWindowPin windowPins_;
    ActivateCallback cloakRecoveryCallback_;
    snowdesktop::dock_peek::Session windowPeek_;
    snowdesktop::dock_peek::WindowIdentity peekCandidate_;
    HWND peekOwner_ = nullptr;
    std::function<HWND(HWND)> peekAnchorResolver_;
    HWND peekTimerWindow_ = nullptr;
    HWND peekSuppressedWindow_ = nullptr;
    HWND peekPendingForeground_ = nullptr;
    ULONGLONG peekDue_ = 0;
    ULONGLONG peekLeaveDue_ = 0;
    bool peekSurfacesReady_ = false;
    bool peekCommitting_ = false;
    bool peekUpdating_ = false;
    ULONGLONG peekCommitDeadline_ = 0;
    std::function<void()> visibilityChanged_;
    std::function<bool(POINT)> pointerOnDock_;
    snowdesktop::UiAnimationScheduler* scheduler_ = nullptr;
    std::uint64_t slideToken_ = 0;
    POINT slideOffset_{};
    bool slideClosing_ = false;
    bool slideArrived_ = false;
    RECT panelRect_{};
    std::vector<DockWindowPreviewItem> items_;
    std::unique_ptr<snowdesktop::thumbnail_toolbar::Client> toolbarClient_;
    std::vector<snowdesktop::thumbnail_toolbar::Snapshot> toolbars_;
    std::vector<HWND> toolbarTooltips_;
    std::optional<snowdesktop::thumbnail_toolbar::Click> pressedToolbar_;
    std::pair<int, int> hoveredToolbar_{-1, -1};
    std::vector<RECT> cardRects_;
    std::vector<RECT> thumbnailRects_;
    std::vector<HTHUMBNAIL> thumbnails_;
    std::vector<HTHUMBNAIL> measuredThumbnails_;
    SIZE panelSize_{};
    RECT anchorScreen_{};
    RECT placementAnchorScreen_{};
    HMONITOR pointerInteractionMonitor_ = nullptr;
    struct PointerReceipt
    {
        UINT message = 0;
        DWORD time = 0;
        HMONITOR monitor = nullptr;
        ULONGLONG recordedAt = 0;
    };
    std::array<PointerReceipt, 8> pointerReceipts_{};
    size_t nextPointerReceipt_ = 0;
    snowdesktop::dock_peek::WindowIdentity closingWindow_;
    HWND closeForeground_ = nullptr;
    HWND closeSuccessor_ = nullptr;
    ULONGLONG closeRetentionUntil_ = 0;
    enum class PointerSession { AwaitingEntry, Entered };
    PointerSession pointerSession_ = PointerSession::AwaitingEntry;
    bool touchOpened_ = false;
    snowdesktop::touch_input::Contact touchContact_;
    bool touchMoved_ = false;
    std::vector<DockWindowPreviewItem> touchItems_;
    size_t touchPage_ = 0;
    size_t touchPageSize_ = 1;
    POINT entryOriginScreen_{};
    bool entryOriginKnown_ = false;
    DockPosition dockPosition_ = DockPosition::Bottom;
    bool lightTheme_ = false;
    bool trackingMouse_ = false;
    HWND trackingWindow_ = nullptr;
    HWND retainedLeaveWindow_ = nullptr;
    POINT retainedLeavePoint_{};
    bool retainedLeaveRearmed_ = false;
    bool pointerReconcilePending_ = false;
    HWND hoveredTitleWindow_ = nullptr;
    int hoveredIndex_ = -1;
    int hoveredCloseIndex_ = -1;
    int hoveredPinIndex_ = -1;
    int hoveredRecoveryIndex_ = -1;
    UINT dpi_ = 96;
    POINT transitionOriginScreen_{};
    bool hasTransitionOrigin_ = false;
    bool hideTimerArmed_ = false;
    ULONGLONG dockHideDue_ = 0;
};
