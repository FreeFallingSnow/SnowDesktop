#pragma once
#include "status_bar_appearance.h"
#include "status_bar_widgets.h"
#include "dock/merged_dock_presentation.h"
#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <optional>
#include <span>

struct IDCompositionDesktopDevice;
struct IDCompositionAnimation;
struct IDWriteFactory;
struct ID2D1DeviceContext;
struct ID2D1Device;
class DesktopBackdropCompositor;
namespace snowdesktop
{
struct PanelBackdropIcon;
namespace window_observation { struct ReservedLayerPass; }
namespace widget_runtime { class WidgetSystemDataProvider; }
namespace tray { class Service; struct Icon; }
namespace status_bar_input_method { struct Choice; enum class ModeAction; }
// One application-owned drag surface shared with Dock. Only the captured
// source starts/ends it; both destinations independently preview a drop.
struct TrayDragFeedback
{
    std::function<bool(HWND, const tray::Icon&, POINT, UINT)> begin;
    std::function<void(std::string_view, POINT)> move;
    std::function<void()> end;
};
enum class StatusBarAction { Calendar, Tray, Network, Audio, Power, ControlCenter, Settings, Menu, QuickSearch, SystemMenu, None, Notifications, Cpu, Memory, Gpu, Traffic, Dismiss, SystemControlCenter, TaskView, SystemCalendar, InputMethod, InputMethodMenu, InputMethodPanel,
    MenuTime, MenuTray, MenuNetwork, MenuAudio, MenuPower, MenuControlCenter, MenuQuickSearch, MenuSystem, MenuTaskView, MenuCpu, MenuMemory, MenuGpu, MenuTraffic, SystemInputMethodPanel, ShowDesktop,
    MenuInputMethod, MenuNotifications, MenuForegroundAppName, TrayDragHover,
    ProcessorPower, DiskIo, MenuProcessorPower, MenuDiskIo, Widget, MenuShowDesktop, ExitGameMode };
inline bool IsStatusBarContextMenuAction(StatusBarAction action)
{
    return action == StatusBarAction::Menu || action == StatusBarAction::MenuInputMethod ||
        action == StatusBarAction::MenuNotifications || action == StatusBarAction::MenuForegroundAppName ||
        action == StatusBarAction::MenuProcessorPower || action == StatusBarAction::MenuDiskIo ||
        action == StatusBarAction::MenuShowDesktop ||
        (action >= StatusBarAction::MenuTime && action <= StatusBarAction::MenuTraffic);
}
struct StatusBarMonitor
{
    std::wstring id;
    HMONITOR monitor = nullptr;
    int mergedDockHeight = 0; // Physical pixels; zero means separate.
    bool reserveSpace = true; // Merged bars use the effective Dock reservation.
    BarMonitorRole role = BarMonitorRole::First;
    int mergedCenterWidthScalePercent = kMergedCenterDefaultWidthScalePercent;
    HWND desktopHost = nullptr; // Ordinary-layer anchor for a non-reserving standalone bar.
    bool mergedDockSummonOnly = false;
    bool mergedDockAllowsDesktopOverlap = false;
};
struct StatusBarDockState
{
    bool promoted = false;
    bool quickSearch = false; // Dock's own search entry, independent of the bar setting.
    HWND window = nullptr; // Visible merged content window, never owned by bar.
    RECT inputBounds{}; // Screen pixels, only for a visible merged Dock.
    bool interacting = false; // This monitor's bar-owned activation/menu/panel.
    RECT adjacentDockBounds{}; // Compatible registered Dock, in screen pixels.
    DesktopBackdropCompositor* adjacentBackdrop = nullptr;
    std::uintptr_t adjacentBackdropOwner = 0;
    ID2D1Device* adjacentBackdropDevice = nullptr;
    RECT mergedDockBounds{}; // Resting content bounds of the merged Dock, in screen pixels.
};
struct StatusBarKeyboardTarget
{
    HWND window = nullptr;
    std::string key;
    StatusBarAction action = StatusBarAction::None;
    bool tray = false;
    RECT bounds{}; // Screen pixels.
    bool focused = false;
};
class StatusBar final
{
public:
    using Activate = std::function<void(StatusBarAction, HWND, RECT)>;
    using Hidden = std::function<void(HMONITOR)>;
    using Error = std::function<void(const std::wstring&)>;
    using DrawBackground = std::function<void(ID2D1DeviceContext*, RECT,
        const PersonalizationSettings&, float)>;
    using WidgetItemsProvider = std::function<std::vector<StatusBarWidgetItem>(HMONITOR, bool, UINT, int)>;
    using WidgetPointerHandler = std::function<bool(HWND, UINT, WPARAM, POINT, std::wstring_view, RECT, RECT)>;
    using WidgetDropMeasure = std::function<LONG(WidgetBarPosition, HMONITOR, UINT, int)>;
    StatusBar(std::shared_ptr<widget_runtime::WidgetSystemDataProvider> data,
        Activate activate, Hidden hidden, Error error, DrawBackground drawBackground,
        std::shared_ptr<tray::Service> sharedTray = {});
    ~StatusBar();
    StatusBar(const StatusBar&) = delete;
    StatusBar& operator=(const StatusBar&) = delete;
    // UI-thread only. Monitor order is resolved by the application's page roles.
    void Configure(StatusBarSettings settings, const PersonalizationSettings& global,
        const std::vector<StatusBarMonitor>& monitors,
        IDCompositionDesktopDevice* composition, IDWriteFactory* text,
        const PersonalizationSettings* tooltipAppearance = nullptr,
        DrawBackground drawTooltipBackground = {}, std::size_t physicalMonitorCount = 0,
        const std::vector<std::wstring>& dockMaximizedApps = {});
    void Close();
    // Host startup gate: reserve and prepare geometry while the desktop's
    // first frame is hidden. Merged strips still follow Dock presentation.
    void SetPresentationEnabled(bool enabled);
    void SetGameModeMasks(bool dockWidgets, bool information);
    // Shell Show Desktop (Win+D) transition, owned by the host's shared
    // foreground evidence. While active the bar refuses external hides and
    // keeps its presentation band instead of following the other windows.
    void SetSystemShowDesktopActive(bool active);
    // Policy-owned presentation for an independently shown bar: true while it
    // should be presented, independent of a physical hide Explorer requested.
    bool HasIndependentPresentation() const;
    struct Presentation
    {
        std::wstring monitorId;
        bool merged, registered, visible, topmost, desktopLayer;
        bool showOnlyWhenSummoned, maximizedAppOverlap, revealed;
        HMONITOR monitor;
    };
    std::vector<Presentation> InspectPresentation() const;
    // Release a lost device without unregistering the AppBar or sampling demands.
    void ReleaseGraphicsResources();
    bool IsFullscreen(HMONITOR monitor) const;
    // Coalesce a UI continuation on its live bar HWND. The callback is run
    // from window dispatch, never inside the shared animation scheduler.
    bool PostActivation(HWND owner, std::function<void()> callback);
    // Called after the Dock's frame is ready and before it takes input focus.
    void PrepareDockReveal(HMONITOR monitor, HWND fullscreenSource);
    // Independent edge/fullscreen reveals dismiss from their own interaction.
    bool HasTemporaryReveal(HMONITOR monitor) const;
    bool CanRevealFromTouch(HMONITOR monitor) const;
    void RevealFromTouch(HMONITOR monitor);
    void DismissTemporaryReveal(HMONITOR monitor);
    void SetDockStateProvider(std::function<StatusBarDockState(HMONITOR)> provider);
    // Session queries must not evaluate Dock geometry (which queries visibility).
    void SetInteractionSessionProvider(std::function<bool(HMONITOR)> provider);
    void SetMergedAppearanceProvider(std::function<PersonalizationSettings(HMONITOR)> provider);
    void RefreshDockState(HMONITOR monitor, bool dockDismissed = false);
    // Prepare the first complete strip frame without revealing either HWND.
    bool PrepareMergedDockPresentation(HMONITOR monitor, const StatusBarDockPresentation& frame);
    void ApplyMergedDockPresentation(HMONITOR monitor, const StatusBarDockPresentation& frame);
    bool StartMergedDockSlide(HMONITOR monitor, IDCompositionAnimation* offset,
        const popup_motion_curve::Timeline& progress);
    bool IsInteractionAvailable(HMONITOR monitor) const;
    HWND InteractionWindow(HMONITOR monitor) const;
    HWND MergedPresentationBottomWindow(HMONITOR monitor) const;
    // The Dock routes its own blank background through the same dismiss path.
    bool DismissMergedBackground(HMONITOR monitor, POINT screen);
    bool HasInteractionSession(HMONITOR monitor) const;
    // UI-thread tray menu retention; queries never notify Dock policy callbacks.
    bool HasTrayMenuSession(HMONITOR monitor) const;
    bool ContainsTrayMenuPoint(HMONITOR monitor, POINT screen) const;
    void CancelTrayMenuSession(HMONITOR monitor = nullptr);
    bool ContainsPoint(POINT screen) const;
    struct PrivatePointerTarget
    {
        HWND window;
        std::wstring widgetId;
        RECT screen;
        bool dock;
        std::wstring tip;
        std::wstring value;
        std::string metricKey{};
        StatusBarAction action = StatusBarAction::None;
        bool trayIcon = false;
    };
    std::vector<PrivatePointerTarget> PrivatePointerTargets() const;
    bool OwnsPrivatePointerHost(HWND window) const;
    HWND PrivatePointerWindowAt(POINT screen) const;
    std::vector<StatusBarKeyboardTarget> KeyboardTargets(bool horizontal) const;
    bool FocusFromDesktop(const StatusBarKeyboardTarget& target);
    bool InvokeDesktopKeyboardFocus(bool repeated, bool contextMenu = false);
    bool ClearDesktopKeyboardFocus();
    // UI-thread snapshot for the short Task View input handoff. The hook uses
    // immutable screen rectangles and never queries application windows.
    std::vector<RECT> InputBounds() const;
    RECT AvailableWorkArea(HMONITOR monitor, RECT screenWorkArea) const;
    // Icon/bar sizing excludes this merged strip's own reservation. Actual
    // desktop placement still uses the Shell-constrained work area above.
    RECT MergedSizingWorkArea(HMONITOR monitor, RECT screenWorkArea) const;
    HRESULT ShowInputMethod(RECT anchor, bool context, bool layoutPanel = false);
    std::function<status_bar_input_method::ModeAction()> PrepareInputModeToggle(HWND owner);
    void RequestInputMethodSample();
    bool IsInputMethodWorkerThread(DWORD thread) const noexcept;
    bool InputMethodSampleReady() const;
    void RefreshInputMethodSelection(std::vector<status_bar_input_method::Choice>& choices,
        bool& menuAvailable) const;
    std::shared_ptr<tray::Service> Tray() const;
    void SetSharedTray(std::shared_ptr<tray::Service> service);
    void SetTrayDragHandlers(std::function<void(const StatusBarSettings&)> changed,
        std::function<bool(std::string_view, POINT)> dropOutside);
    using OrderChanged = std::function<void(std::vector<std::string>, std::optional<StatusBarAppNameAnchors>)>;
    void SetMetricOrderChanged(OrderChanged changed);
    void SetLeftOrderChanged(OrderChanged changed);
    void SetAppNameOrderChanged(std::function<void(std::string before, std::string after)> changed);
    void SetOrderDragHint(std::function<void(std::optional<POINT>, bool revealHidden)> hint);
    bool DropTrayIcon(std::string_view key, POINT screen);
    bool PreviewTrayDrop(std::string_view key, POINT screen);
    bool IsTrayDragCapture(HWND capture) const;
    void SetTrayDragFeedback(TrayDragFeedback feedback);
    void SetWidgetCallbacks(WidgetItemsProvider items, std::function<bool()> revealActive, WidgetPointerHandler pointer);
    void RefreshWidgets(bool dockOnly = false, HMONITOR monitor = nullptr);
    void RefreshWidgetFrame(HMONITOR monitor, std::wstring_view widgetId, RECT localDamage, bool dock);
    bool IsMetricOrderRevealActive() const;
    std::optional<BarWidgetDropTarget> FindWidgetDropTarget(POINT screen,
        std::wstring_view sourceId, BarWidgetDropCapabilities allowed, const WidgetDropMeasure& measure = {}) const;
    void SetWidgetDropPreview(const BarWidgetDropTarget* target, std::wstring_view sourceId = {},
        BarWidgetDropCapabilities guides = {});
    // One synchronous, monitor-local preview. The slot and Dock are relative
    // to the cropped strip, while screenBounds locates its wallpaper.
    struct WidgetPreview
    {
        RECT slot{}, dock{}, screenBounds{};
        std::function<void(ID2D1DeviceContext*, RECT)> draw;
    };
    std::optional<WidgetPreview> PrepareWidgetPreview(HMONITOR monitor, WidgetBarPosition position,
        int extent, int cropWidth) const;
    // Actual panel visibility, not the last click; monitor-local and UI-thread only.
    void SetTrayExpanded(HMONITOR monitor, bool expanded);
    std::optional<RECT> MergedDockArea(HMONITOR monitor) const;
    bool MergesDock(HMONITOR monitor) const;
    bool MergedDockReservesSpace(HMONITOR monitor) const;
    std::optional<RECT> MergedStripBounds(HMONITOR monitor) const;
    bool HasMergedGlassBackdrop(HMONITOR monitor) const;
    void ApplyMergedDockIconGlass(HMONITOR monitor, ID2D1Device* drawDevice,
        std::vector<PanelBackdropIcon>& screenIcons);
    void SetDockChanged(std::function<void(bool geometry)> changed);
    bool RepairReservedLayers(HMONITOR monitor, window_observation::ReservedLayerPass pass);
    void SetMergedDockContentBounds(HMONITOR monitor, RECT screenBounds);
    void RefreshAdjacentDockEdge(HMONITOR monitor);
    HWND RegisteredAppBarWindow(HMONITOR monitor) const;
    // Host-private selection boundary for pointer presses, including tray icons
    // and merged blank background. Does not activate the no-activate bar.
    void SetPointerPressed(std::function<void(bool widgetHit)> pressed);
    // Application-owned window observations; must not enable taskbar effects.
    void SetSceneProvider(std::function<StatusBarSceneState(HMONITOR)> provider);
    void SetFullscreenSourceProvider(std::function<std::optional<HWND>(HMONITOR)> provider);
    void NotifyWindowObservations();
    void ObserveForeground(HWND window, DWORD eventTime);
    void SetGraphicsFailureHandler(std::function<void(HRESULT)> handler);
    PersonalizationSettings AppearanceForMonitor(HMONITOR monitor) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
