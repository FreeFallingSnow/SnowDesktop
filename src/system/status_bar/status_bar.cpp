#include "status_bar.h"
#include "platform/foreground_fullscreen.h"
#include "platform/window_observation.h"
#include "platform/window_peek_policy.h"
#include "dock/dock_process_discovery.h"
#include "dock/dock_stack_indicator.h"
#include "dock/maximized_app_rules.h"
#include "dock/dock_task_window_actions.h"
#include "dock/floating_dock_layer_rules.h"
#include "status_bar_activation.h"
#include "status_bar_appearance.h"
#include "status_bar_view.h"
#include "status_bar_geometry.h"
#include "status_bar_interaction.h"
#include "status_bar_input_method.h"
#include "status_bar_appbar.h"
#include "status_bar_fullscreen.h"
#include "status_bar_reveal.h"
#include "status_bar_shell_shortcut.h"
#include "widget/data/widget_system_data_provider.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "app/popup/reserved_layer_repair.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "ui/menu/modern_menu.h"
#include "ui/menu/keyboard_context_menu.h"
#include "theme/panel_gradient_renderer.h"
#include "common/l10n.h"
#include "system/tray/tray_service.h"
#include "system/tray/tray_focus.h"
#include "system/tray/tray_hover_popup.h"
#include "system/tray/tray_order.h"
#include "system/tray/tray_presentation.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "diagnostics/performance_trace.h"
#include "status_bar_layout.h"
#include "status_bar_glyphs.h"
#include "status_bar_presentation.h"
#include "status_bar_notification.h"
#include "ui/render/bar_widget_placement_frame.h"
#include "ui/render/native_tooltip.h"
#include "ui/input/touch_input.h"
#include "ui/input/private_pointer.h"
#include "status_bar_tooltip.h"
#include "settings/animation_settings.h"
#include "ui/render/composition_motion_curve.h"
#include "system/controls/system_controls.h"
#include "common/utils.h"
#include "common/background_work.h"

#include <appmodel.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <sstream>
#include <string_view>
#include <utility>

namespace snowdesktop
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr UINT kAppBar = WM_APP + 41, kPlace = WM_APP + 42, kFullscreen = WM_APP + 43, kForeground = WM_APP + 44,
    kActivate = WM_APP + 45, kEnsurePresentation = WM_APP + 46, kAppNameReady = WM_APP + 47;
constexpr UINT_PTR kClockTimer = 1, kTrayMenuTimer = 2, kPlacementTimer = 3, kInputMethodTimer = 4, kTrayScrollTimer = 5,
    kRevealTimer = 6, kIndependentSlideTimer = 7, kOrderDragTimer = 8, kTrayDragHoverTimer = 9;
constexpr UINT kTrayDragHoverDelay = 350;
constexpr std::array kWidgetDropPositions{
    WidgetBarPosition::StatusLeading, WidgetBarPosition::StatusMixed, WidgetBarPosition::DockLeading,
    WidgetBarPosition::DockTrailing, WidgetBarPosition::StatusTrailing};

std::array<BarWidgetDropGuide, kWidgetDropPositions.size()> StatusBarWidgetDropGuides(
    std::span<const StatusBarItem> items, const StatusBarContentLayout& layout, RECT client, float scale,
    BarWidgetDropCapabilities allowed, bool merged)
{
    using Position = WidgetBarPosition;
    std::array<BarWidgetDropGuide, kWidgetDropPositions.size()> zones{};
    const auto add = [&](auto index, RECT rect) {
        auto& bounds = zones[static_cast<std::size_t>(index)].bounds;
        UnionRect(&bounds, &bounds, &rect);
        bounds.top = client.top;
        bounds.bottom = client.bottom;
    };
    for (const auto& item : items)
    {
        if (IsRectEmpty(&item.bounds)) continue;
        if (IsStatusBarLeadingAppName(item))
        {
            const auto index = static_cast<std::size_t>(&item - items.data());
            if (allowed.icons && StatusBarAppNameBordersOrderLane(items, index, true)) add(0, item.bounds);
            if (allowed.content && StatusBarAppNameBordersOrderLane(items, index, false)) add(1, item.bounds);
            continue;
        }
        const auto position = item.widget ? item.widget->position :
            IsStatusBarLeadingButton(item) ? Position::StatusLeading :
            IsStatusBarMetric(item.action) ? Position::StatusMixed : Position::Desktop;
        const auto where = std::ranges::find(kWidgetDropPositions, position);
        if (where != kWidgetDropPositions.end()) add(where - kWidgetDropPositions.begin(), item.bounds);
    }
    const LONG entry = std::max<LONG>(1, static_cast<LONG>(std::ceil(28.f * scale)));
    const LONG strip = std::max<LONG>(3, static_cast<LONG>(std::ceil(12.f * scale)));
    const LONG middle = client.left + (client.right - client.left) / 2;
    const bool centralDock = merged && !IsRectEmpty(&layout.dockCenter);
    const RECT left{client.left, client.top, centralDock ? layout.dockCenter.left : middle, client.bottom};
    const RECT right{centralDock ? layout.dockCenter.right : middle, client.top, client.right, client.bottom};
    auto& leading = zones[0];
    auto& mixed = zones[1];
    auto& dockLeading = zones[2];
    auto& dockTrailing = zones[3];
    auto& trailing = zones[4];
    const auto startOr = [](const BarWidgetDropGuide& zone, LONG fallback) {
        return IsRectEmpty(&zone.bounds) ? fallback : zone.bounds.left;
    };
    const LONG firstDock = startOr(dockLeading, layout.left.viewport.right);
    const LONG firstContent = std::min(firstDock, startOr(mixed, layout.left.viewport.right));
    if (IsRectEmpty(&leading.bounds))
        leading = {BarWidgetPlacementFrame(left, false, firstContent - strip, strip, false), true};
    if (IsRectEmpty(&mixed.bounds))
    {
        const LONG start = std::max(leading.bounds.right,
            IsRectEmpty(&dockLeading.bounds) ? firstDock : firstDock - entry);
        mixed.bounds = BarWidgetPlacementFrame(left, false, start, entry, false);
    }
    if (IsRectEmpty(&dockLeading.bounds))
        dockLeading.bounds = BarWidgetPlacementFrame(left, false,
            std::max(layout.left.viewport.right, mixed.bounds.right), entry, false);
    if (IsRectEmpty(&dockTrailing.bounds))
        dockTrailing.bounds = BarWidgetPlacementFrame(right, false, layout.dockRight.viewport.left - entry, entry, false);
    if (IsRectEmpty(&trailing.bounds))
        trailing = {BarWidgetPlacementFrame(right, false, layout.statusRight.viewport.left - strip / 2, strip, false), true};

    if (!allowed.icons) leading = trailing = {};
    if (!allowed.content) mixed = {};
    if (!allowed.dock || !merged) dockLeading = dockTrailing = {};
    dockLeading.wholeStack = dockTrailing.wholeStack = allowed.dockWholeStack;
    return zones;
}

const char* StatusBarTimerPhase(WPARAM timer) noexcept
{
    switch (timer)
    {
    case kClockTimer: return "status_bar.clock";
    case kTrayMenuTimer: return "status_bar.tray_menu";
    case kPlacementTimer: return "status_bar.placement";
    case kInputMethodTimer: return "status_bar.input_method";
    case kTrayScrollTimer: return "status_bar.tray_scroll";
    case kRevealTimer: return "status_bar.reveal";
    case kIndependentSlideTimer: return "status_bar.independent_slide";
    case kOrderDragTimer: return "status_bar.order_drag";
    case kTrayDragHoverTimer: return "status_bar.tray_drag_hover";
    default: return "status_bar.other";
    }
}
std::map<HWND, StatusBarFullscreenRequest*> liveBars; // All access, including hooks, on the UI thread.
bool PostFullscreen(HWND receiver) { return PostMessageW(receiver, kFullscreen, 0, 0) != FALSE; }
void QueueFullscreen(HWND window)
{
    if (const auto found = liveBars.find(window); found != liveBars.end())
        found->second->Queue(window, PostFullscreen);
}
bool HighContrast()
{
    HIGHCONTRASTW info{ sizeof(info) };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(info), &info, 0) &&
        (info.dwFlags & HCF_HIGHCONTRASTON);
}
D2D1_COLOR_F SystemColor(int color)
{
    const auto value = GetSysColor(color);
    return D2D1::ColorF(GetRValue(value) / 255.f, GetGValue(value) / 255.f,
        GetBValue(value) / 255.f);
}
bool DockFullscreenSourceEligible(HWND source, DWORD expectedProcess, HMONITOR monitor)
{
    DWORD process = 0;
    if (!source || !IsWindow(source) || !GetWindowThreadProcessId(source, &process) ||
        !expectedProcess || process != expectedProcess ||
        MonitorFromWindow(source, MONITOR_DEFAULTTONULL) != monitor) return false;
    // Exclusive fullscreen often minimizes when our input proxy becomes active.
    if (IsIconic(source)) return true;
    return fullscreen::ObserveWindow(source).has_value();
}
UINT Edge(DockPosition position)
{
    switch (position)
    {
    case DockPosition::Bottom: return ABE_BOTTOM;
    case DockPosition::Left: return ABE_LEFT;
    case DockPosition::Right: return ABE_RIGHT;
    default: return ABE_TOP;
    }
}

std::wstring RegisteredAppName(const wchar_t* appId)
{
    if (!appId || !*appId) return {};
    ComPtr<IShellItem> app;
    if (FAILED(SHCreateItemInKnownFolder(FOLDERID_AppsFolder, KF_FLAG_DONT_VERIFY,
            appId, IID_PPV_ARGS(&app)))) return {};
    PWSTR displayName = nullptr;
    std::wstring name;
    if (SUCCEEDED(app->GetDisplayName(SIGDN_NORMALDISPLAY, &displayName)) && displayName)
        name = displayName;
    CoTaskMemFree(displayName);
    return name;
}

std::wstring ForegroundAppName(HWND window, DWORD processId)
{
    wchar_t windowClass[128]{};
    GetClassNameW(window, windowClass, static_cast<int>(std::size(windowClass)));
    const std::wstring_view kind(windowClass);

    ComPtr<IPropertyStore> properties;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(window, IID_PPV_ARGS(&properties))))
    {
        PROPVARIANT id{};
        std::wstring name;
        if (SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &id)) && id.vt == VT_LPWSTR)
            name = RegisteredAppName(id.pwszVal);
        PropVariantClear(&id);
        if (!name.empty()) return name;
    }

    // A hosted Windows app can own a child of the shell's foreground frame.
    if (kind == L"ApplicationFrameWindow")
    {
        const auto child = FindWindowExW(window, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
        if (!child || !GetWindowThreadProcessId(child, &processId)) return {};
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};
    UINT32 appIdLength = 0;
    std::wstring appId;
    if (GetApplicationUserModelId(process, &appIdLength, nullptr) == ERROR_INSUFFICIENT_BUFFER)
    {
        appId.resize(appIdLength);
        if (GetApplicationUserModelId(process, &appIdLength, appId.data()) != ERROR_SUCCESS) appId.clear();
    }
    wchar_t path[32768]{};
    DWORD pathLength = static_cast<DWORD>(std::size(path));
    const bool hasPath = QueryFullProcessImageNameW(process, 0, path, &pathLength) != FALSE;
    CloseHandle(process);
    if (!appId.empty())
        if (auto name = RegisteredAppName(appId.c_str()); !name.empty()) return name;
    if (!hasPath) return {};

    const auto appPath = dock_process_discovery::ApplicationExecutablePath(processId, std::wstring(path, pathLength));
    ComPtr<IShellItem2> executable;
    if (SUCCEEDED(SHCreateItemFromParsingName(appPath.c_str(), nullptr, IID_PPV_ARGS(&executable))))
    {
        PWSTR description = nullptr;
        std::wstring name;
        if (SUCCEEDED(executable->GetString(PKEY_FileDescription, &description)) && description)
            name = description;
        CoTaskMemFree(description);
        if (!name.empty()) return name;
    }
    const std::wstring_view filename(appPath);
    const auto separator = filename.find_last_of(L"\\/");
    auto name = separator == std::wstring_view::npos ? filename : filename.substr(separator + 1);
    if (name.size() > 4 && _wcsicmp(name.data() + name.size() - 4, L".exe") == 0)
        name.remove_suffix(4);
    return std::wstring(name);
}

bool IsOpenAppWindow(HWND window, DWORD process)
{
    if (!window || !process || process == GetCurrentProcessId() ||
        !IsWindowVisible(window) || IsIconic(window) || window == GetShellWindow() ||
        fullscreen::IsShellWindow(window)) return false;
    DWORD cloaked = 0;
    return FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

struct ApplicationWindow
{
    HWND window = nullptr;
    DWORD process = 0;
    std::wstring name;

    bool Matches(HWND candidate, DWORD owner) const { return window == candidate && process == owner; }
};

bool IsOpenAppWindow(const ApplicationWindow& app)
{
    DWORD process = 0;
    return app.window && GetWindowThreadProcessId(app.window, &process) &&
        process == app.process && IsOpenAppWindow(app.window, process);
}

ApplicationWindow ObserveForegroundApp()
{
    const HWND window = GetForegroundWindow();
    DWORD process = 0;
    if (window) GetWindowThreadProcessId(window, &process);
    if (IsOpenAppWindow(window, process)) return {window, process, {}};
    return {};
}

ApplicationWindow FindBackgroundApp(DWORD preferredProcess)
{
    struct Search { DWORD preferredProcess; ApplicationWindow found; };
    Search search{preferredProcess, {}};
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(parameter);
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (state.found.window && process != state.preferredProcess) return TRUE;
        const auto placement = window_observation::ObservePlacement(window);
        if (!placement || !placement->monitor ||
            (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOACTIVATE) ||
            !IsOpenAppWindow(window, process)) return TRUE;
        auto name = ForegroundAppName(window, process);
        if (name.empty()) return TRUE;
        ApplicationWindow candidate{window, process, std::move(name)};
        if (!IsOpenAppWindow(candidate)) return TRUE;
        state.found = std::move(candidate);
        return state.preferredProcess && process != state.preferredProcess;
    }, reinterpret_cast<LPARAM>(&search));
    return std::move(search.found);
}

}

struct StatusBar::Impl
{
    struct Window
    {
        Impl& owner;
        const std::uint64_t identity;
        HWND hwnd = nullptr;
        HMONITOR monitor = nullptr;
        int monitorRoles = 0;
        bool firstAvailableMonitor = false;
        StatusBarAppBar appbar;
        StatusBarMonitorLayout monitorLayout;
        HWND desktopHost = nullptr;
        bool maximizedAppOverlap = false;
        bool reserveRequested = true;
        DesktopBackdropCompositor backdrop;
        ComPtr<IDCompositionTarget> target;
        ComPtr<IDCompositionVisual2> visual;
        ComPtr<IDCompositionVisual2> contentVisual;
        ComPtr<IDCompositionEffectGroup> mergedOpacity;
        StatusBarDockPresentation mergedPresentation;
        ComPtr<IDCompositionSurface> backgroundSurface;
        ComPtr<IDCompositionSurface> surface;
        StatusBarDrawResources drawResources;
        UINT width = 0, height = 0, dpi = 96;
        int mergedDockHeight = 0;
        bool mergedDockAllowsDesktopOverlap = false;
        bool positioned = false;
        bool reservedLayerRestackPending = false;
        reserved_layer::Repair reservedLayerRepair;
        RECT placedBounds{};
        RECT glassPadding{};
        DWORD explorerPid = 0;
        bool placing = false, queued = false, fullscreen = false, failed = false, closing = false;
        // Only the bar's own hide may take the surface away. WM_WINDOWPOSCHANGING
        // uses this to tell an external Shell request apart.
        bool hidingWindow = false;
        bool deferredExternalHide = false;
        bool presentationCheckQueued = false;
        ULONGLONG showDesktopTraceTick = 0;
        bool fullscreenObserved = false; // fullscreen is the effective hide/input gate.
        bool checkingFullscreen = false;
        bool lastDockInteraction = false, lastDockPromoted = false;
        StatusBarFullscreenState fullscreenState;
        StatusBarRevealState revealState;
        std::optional<POINT> touchRevealCursor;
        quick_navigation_animation_rules::State independentSlide;
        bool independentSlideAttached = false;
        bool overlapRevealed = false;
        bool overlapSlide = false;
        HWND slideFullscreenSource = nullptr;
        DWORD dockFullscreenProcess = 0;
        bool appearanceDirty = true, paintDirty = true, painting = false;
        bool backgroundDirty = true;
        bool softenGlassEdge = false;
        bool partialHoverUpdates = true;
        bool retainedFrameValid = false;
        std::optional<StatusBarPalette> retainedPalette;
        std::uint64_t retainedTextGeneration = 0;
        RECT adjacentDockBounds{};
        bool dockQuickSearch = false;
        PersonalizationSettings appearance;
        HRESULT lastPaintError = S_OK;
        status_bar_input_method::Snapshot lastInputMethod;
        std::string hoveredTray;
        tray::HoverPopup trayHoverPopup;
        bool trayHoverCovered = false;
        NativeTooltip tooltip;
        bool barWidgetHovered = false;
        std::optional<std::size_t> tooltipControlPart;
        std::vector<StatusBarItem> items;
        StatusBarSnapshot dataSnapshot;
        bool snapshotReady = false;
        StatusBarInteraction interaction;
        bool keyboardFocusVisible = false;
        bool desktopKeyboardFocus = false;
        StatusBarInteractionVisualState paintedInteraction;
        StatusBarPresentationPreparation presentationPreparation;
        enum class OrderKind { Metric, Button, AppName };
        struct OrderPress
        {
            std::string key;
            POINT start;
            OrderKind kind;
            UINT button;
            std::optional<StatusBarAppNameAnchors> previewAppName;
            std::vector<StatusBarMetricSlot> slots;
            std::optional<StatusBarOrderPreview> previewOrder;
            LONG lastPreviewX = 0;
            bool dragging = false;
            std::optional<POINT> hintPoint{};
        };
        std::optional<OrderPress> orderPress;
        UINT widgetPress = 0;
        POINT widgetPressPoint{};
        bool releasingClickCapture = false;
        std::string pressedTray;
        std::optional<tray::Identity> middleTrayPress, lastMiddleTray;
        touch_input::Contact trayTouch;
        touch_input::TapSequence trayTaps;
        touch_input::GestureAction trayTouchAction = touch_input::GestureAction::Pending;
        std::string trayTouchKey;
        std::string trayMenuKey;
        tray::MenuRetentionSession trayMenu;
        POINT trayPress{};
        bool trayDragging = false;
        bool trayExpanded = false;
        bool trayPreview = false;
        HWND trayHoverCapture = nullptr;
        ULONGLONG trayHoverDeadline = 0;
        std::optional<RECT> dropIndicator;
        std::optional<RECT> widgetDropIndicator;
        std::optional<BarWidgetDropTarget> widgetDropPreview;
        std::wstring widgetDropSource;
        StatusBarContentLayout contentLayout;
        RECT dockContentScreenBounds{};
        std::string scrollDragKey;
        bool preparingTrayScroll = false;
        bool deferredTrayPaint = false;
        struct TrayScrollPaintScope
        {
            bool& flag;
            bool active;
            TrayScrollPaintScope(bool& value, bool enabled) : flag(value), active(enabled) { if (active) flag = true; }
            void Release() { if (active) { flag = false; active = false; } }
            ~TrayScrollPaintScope() { Release(); }
        };
        struct TrayScrollFrame
        {
            LONG previousOffset = 0;
            std::optional<std::size_t> previousHover;
            std::optional<RECT> previousIndicator;
            std::string previewKey;
            POINT previewPoint{};
            bool previewUpdated = false;
            bool presented = false;
            bool resolvePreviewKey = false;
        };
        float TrayScale() const { return dpi / 96.f * (mergedDockHeight ? 1.f : monitorLayout.scale); }
        void StopTrayScroll()
        {
            scrollDragKey.clear();
            if (hwnd) KillTimer(hwnd, kTrayScrollTimer);
        }
        void UpdateTrayScrollDrag(std::string_view key, POINT screen)
        {
            POINT point = screen; ScreenToClient(hwnd, &point);
            if (key.empty() || !InputAvailable() || !contentLayout.tray.EdgeDirection(point, static_cast<LONG>(std::ceil(18 * TrayScale()))))
            { StopTrayScroll(); return; }
            if (scrollDragKey.empty()) SetTimer(hwnd, kTrayScrollTimer, 30, nullptr);
            scrollDragKey = key;
        }
        bool ScrollTray(LONG distance, std::optional<POINT> previewPoint = {}, std::string_view key = {})
        {
            TrayScrollFrame frame{contentLayout.tray.offset, interaction.hovered, dropIndicator, {}, previewPoint.value_or(POINT{})};
            if (!contentLayout.tray.Move(distance)) return false;
            // ReleaseCapture can synchronously request Paint. Keep its actual
            // cancellation/Leave notifications here and present once below.
            {
                TrayScrollPaintScope preparation(preparingTrayScroll, true);
                ClearHover(); interaction.hovered.reset();
                if (!trayDragging)
                {
                    interaction.CancelPointer();
                    if (!pressedTray.empty())
                    { pressedTray.clear(); ReleasePointerIfCaptured(); }
                }
            }
            frame.resolvePreviewKey = previewPoint.has_value() && key.empty();
            if (previewPoint && !key.empty()) frame.previewKey = key;
            Paint(false, false, &frame);
            // Hidden/failed/empty surfaces can skip Paint. The original input
            // route still updated cross-window preview state in that case.
            if (!frame.previewUpdated || !frame.presented)
            {
                if (frame.resolvePreviewKey) frame.previewKey = trayDragging ? pressedTray : owner.previewDragKey;
                if (!frame.previewKey.empty()) owner.PreviewDrop(frame.previewKey, frame.previewPoint);
            }
            return true;
        }
        int ScrollTrayWheel(int delta, LONG step, POINT screen)
        {
            auto& trayScroll = contentLayout.tray;
            const int total = trayScroll.wheelRemainder + delta;
            const LONG before = trayScroll.offset;
            const LONG maximum = trayScroll.Maximum();
            const LONG requested = -static_cast<LONG>(total / WHEEL_DELTA) * step;
            const LONG position = std::clamp(before + requested, 0L, maximum);
            const LONG applied = position - before;
            const bool reachedEdge = (total > 0 && position == 0) || (total < 0 && position == maximum);
            trayScroll.wheelRemainder = reachedEdge ? 0 : total % WHEEL_DELTA;
            if (!ScrollTray(applied, screen))
            {
                const auto key = trayDragging ? pressedTray : owner.previewDragKey;
                if (!key.empty()) owner.PreviewDrop(key, screen);
            }
            return reachedEdge ? total + MulDiv(applied, WHEEL_DELTA, step) : 0;
        }
        void TickTrayScroll()
        {
            if (scrollDragKey.empty()) return;
            POINT screen{};
            if (!InputAvailable() || !owner.tray || !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) || !GetCursorPos(&screen))
            { StopTrayScroll(); return; }
            const auto snapshot = owner.tray->Current();
            if (std::none_of(snapshot.icons.begin(), snapshot.icons.end(), [&](const auto& icon) {
                return icon.key == scrollDragKey && !(icon.state & NIS_HIDDEN);
            })) { StopTrayScroll(); return; }
            POINT point = screen; ScreenToClient(hwnd, &point);
            const auto direction = contentLayout.tray.EdgeDirection(point, static_cast<LONG>(std::ceil(18 * TrayScale())));
            if (!direction) { StopTrayScroll(); return; }
            const auto key = scrollDragKey;
            if (!ScrollTray(direction * static_cast<LONG>(std::ceil(4 * TrayScale())), screen, key)) StopTrayScroll();
        }
        StatusBarActivationQueue activation;
        std::optional<RECT> TrayOverflowAnchor(POINT screen) const
        {
            if (trayExpanded || !InputAvailable() || !ScreenToClient(hwnd, &screen)) return {};
            const auto item = std::find_if(items.begin(), items.end(), [screen](const auto& candidate) {
                return !candidate.icon && candidate.action == StatusBarAction::Tray &&
                    PtInRect(&candidate.bounds, screen);
            });
            if (item == items.end()) return {};
            RECT anchor = item->bounds;
            if (mergedDockHeight) { anchor.top = 0; anchor.bottom = static_cast<LONG>(height); }
            MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
            return anchor;
        }
        void StopTrayDragHover()
        {
            if (trayHoverDeadline) KillTimer(hwnd, kTrayDragHoverTimer);
            trayHoverCapture = nullptr;
            trayHoverDeadline = 0;
        }
        void TrackTrayDragHover(HWND capture, POINT screen)
        {
            if (!capture || !TrayOverflowAnchor(screen)) { StopTrayDragHover(); return; }
            if (trayHoverCapture == capture) return;
            StopTrayDragHover();
            const auto deadline = GetTickCount64() + kTrayDragHoverDelay;
            if (SetTimer(hwnd, kTrayDragHoverTimer, kTrayDragHoverDelay, nullptr))
            {
                trayHoverCapture = capture;
                trayHoverDeadline = deadline;
            }
        }
        void TickTrayDragHover()
        {
            if (!trayHoverDeadline || GetTickCount64() < trayHoverDeadline) return;
            KillTimer(hwnd, kTrayDragHoverTimer);
            trayHoverDeadline = 0;
            POINT screen{};
            if (!owner.IsTrayDragCapture(trayHoverCapture) || !GetCursorPos(&screen)) return;
            const auto anchor = TrayOverflowAnchor(screen);
            const auto onActivated = owner.activate;
            if (anchor && onActivated) onActivated(StatusBarAction::TrayDragHover, hwnd, *anchor);
        }
        void EndDragFeedback()
        {
            StopTrayScroll();
            StopTrayDragHover();
            if (std::exchange(trayPreview, false) && owner.dragFeedback.end) owner.dragFeedback.end();
        }
        explicit Window(Impl& value) : owner(value), identity(++value.nextWindowIdentity) {}
        void TraceValue(std::string_view name, double amount = 1) const noexcept
        {
            if (!performance::Enabled()) return;
            wchar_t traceOwner[32]{};
            swprintf_s(traceOwner, L"%llu", static_cast<unsigned long long>(identity));
            performance::Value("shared.status_bar", name, traceOwner, amount);
        }
        HRESULT CommitWithTrace()
        {
            performance::Scope trace("shared.status_bar", "commit");
            auto result = owner.composition->Commit();
            if (SUCCEEDED(result)) backdrop.OnDirectContentCommitted(owner.composition.Get());
            if (SUCCEEDED(result) && !backdrop.CommitSrgbContent())
            {
                backgroundDirty = true;
                result = E_FAIL;
            }
            TraceValue(SUCCEEDED(result) ? "commit.success" : "commit.failure");
            return result;
        }
        ~Window()
        {
            closing = true;
            RouteWidgetPointer(WM_MOUSELEAVE, 0, {}, {});
            CancelWidgetPress(WM_CANCELMODE);
            CancelOrderPress();
            StopTrayScroll();
            CancelTrayMenu();
            // Owner ends cross-window feedback before erasing this map entry.
            trayPreview = false;
            if (owner.tray) { owner.tray->UnsubscribeChanges(hwnd); owner.tray->CancelFocusReturn(hwnd); }
            ClearHover(); interaction.CancelPointer();
            liveBars.erase(hwnd);
            if (owner.fullscreenRequest.Consume(hwnd))
                for (const auto& [receiver, request] : liveBars)
                    if (request == &owner.fullscreenRequest) QueueFullscreen(receiver);
            if (owner.hidden) owner.hidden(monitor);
            if (hwnd) { KillTimer(hwnd, kClockTimer); KillTimer(hwnd, kPlacementTimer); }
            if (hwnd) KillTimer(hwnd, kIndependentSlideTimer);
            tooltip.Close();
            if (hwnd && diagnostics::IsLogEnabled(DiagnosticLogModule::System))
            {
                wchar_t message[160]{};
                swprintf_s(message, L"[WindowOrder] event=bar-close monitor=%p bar=%p registered=%d",
                    monitor, hwnd, appbar.Registered());
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
            }
            appbar.Remove();
            backdrop.Reset();
            if (hwnd) DestroyWindow(hwnd);
        }
        void QueuePlace(bool settingsChanged = false)
        {
            if (closing || placing || (queued && !settingsChanged)) return;
            queued = true;
            // First presentation is immediate. Continuous settings changes
            // settle before asking Shell to resize the system work area.
            if (!positioned) PostMessageW(hwnd, kPlace, 0, 0);
            else SetTimer(hwnd, kPlacementTimer, 120, nullptr);
        }
        bool UpdateAppearance()
        {
            const auto scene = owner.sceneProvider ? owner.sceneProvider(monitor) : StatusBarSceneState{};
            const auto next = mergedDockHeight && owner.mergedAppearanceProvider
                ? owner.mergedAppearanceProvider(monitor)
                : ResolveStatusBarAppearance(owner.settings, owner.globalAppearance, scene);
            const bool soften = ReservesSpace() && !mergedDockHeight && next.glassEnabled && scene.maximizedOrFullscreen;
            const bool edgeChanged = std::exchange(softenGlassEdge, soften) != soften;
            if (next == appearance)
            {
                if (edgeChanged)
                {
                    backgroundDirty = paintDirty = true;
                    // Submit the tint through the retained scene without repositioning the glass host.
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return false;
            }
            appearance = next;
            appearanceDirty = backgroundDirty = paintDirty = true;
            ClearHover();
            // A changed material can add or remove the other half of the rim.
            if (owner.dockChanged)
            {
                const RECT compatibleDock = !mergedDockHeight && owner.dockStateProvider
                    ? owner.dockStateProvider(monitor).adjacentDockBounds : RECT{};
                if (mergedDockHeight || !IsRectEmpty(&adjacentDockBounds) || !IsRectEmpty(&compatibleDock))
                    owner.dockChanged(false);
            }
            return true;
        }
        void ClearHover()
        {
            tooltip.Hide();
            barWidgetHovered = false;
            trayHoverPopup.Reset();
            trayHoverCovered = false;
            tooltipControlPart.reset();
            if (!hoveredTray.empty() && owner.tray)
            {
                POINT screen{}; GetCursorPos(&screen);
                owner.tray->Activate(hoveredTray, tray::Activation::Leave, screen);
            }
            hoveredTray.clear(); interaction.hovered.reset();
        }
        std::optional<std::size_t> ControlPartAt(const StatusBarItem& item, POINT point) const
        {
            if (item.key != "controlCenter" || !item.glyph.empty()) return {};
            const float scale = dpi / 96.f * (mergedDockHeight ? 1.f : monitorLayout.scale);
            return StatusBarControlPart((point.x - item.bounds.left) / scale, !item.controlGlyphs[2].empty());
        }
        void ClearHoverOutsideTarget(POINT point)
        {
            if (barWidgetHovered)
            {
                const auto hit = HitTestStatusBarItems(items, point);
                if (hit && items[*hit].widget) return;
            }
            else if (interaction.hovered && *interaction.hovered < items.size())
            {
                const auto& item = items[*interaction.hovered];
                if (PtInRect(&item.bounds, point) && ControlPartAt(item, point) == tooltipControlPart) return;
            }
            else return;
            ClearHover();
        }
        void SyncTooltip(bool immediate = false)
        {
            if (!InputAvailable() || trayMenu.tracker.Armed())
            { tooltip.Hide(); return; }
            const auto placement = monitorLayout.position == DockPosition::Bottom
                ? NativeTooltipPlacement::Above : NativeTooltipPlacement::Below;
            if (barWidgetHovered)
            {
                POINT point{};
                if (private_pointer::CursorPosition(&point) && ScreenToClient(hwnd, &point))
                    if (const auto selected = HitTestStatusBarItems(items, point))
                    {
                        const auto& item = items[*selected];
                        if (item.widget && item.widget->tooltip)
                            if (auto tip = item.widget->tooltip(point.x - item.contentBounds.left,
                                point.y - item.contentBounds.top))
                            {
                                RECT anchor{item.bounds.left, 0, item.bounds.right, static_cast<LONG>(height)};
                                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
                                anchor = DockStackTooltipAnchor(anchor, tip->stackIndicator, monitorLayout.position);
                                tooltip.SetTarget("widget/" + item.key + '/' + tip->key, std::move(tip->text), anchor,
                                    placement, immediate, std::move(tip->title), 4, std::move(tip->onPanelPlaced));
                                return;
                            }
                    }
                tooltip.Hide();
                return;
            }
            if (!interaction.hovered || *interaction.hovered >= items.size()) { tooltip.Hide(); return; }
            const auto& item = items[*interaction.hovered];
            if ((item.widget && item.readings.empty()) || (item.icon && item.icon->key == hoveredTray && (trayHoverCovered || trayHoverPopup.Visible())))
            { tooltip.Hide(); return; }
            auto body = item.icon ? tray::TooltipText(*item.icon) : item.tip;
            auto key = item.icon ? "tray/" + item.icon->key : "bar/" + item.key;
            RECT anchor = item.bounds;
            // Use the desktop-facing strip edge while keeping the hovered item's horizontal anchor.
            anchor.top = 0;
            anchor.bottom = static_cast<LONG>(height);
            if (item.key == "controlCenter" && item.glyph.empty() && tooltipControlPart)
            {
                const auto part = *tooltipControlPart;
                key += "/" + std::to_string(part); body = item.controlTips[part];
                const float scale = dpi / 96.f * (mergedDockHeight ? 1.f : monitorLayout.scale);
                if (part == 0) anchor.right = std::min(anchor.right, anchor.left + static_cast<LONG>(std::lround(28 * scale)));
                else if (part == 1)
                {
                    anchor.right = std::min(anchor.right, anchor.left + static_cast<LONG>(std::lround(56 * scale)));
                    anchor.left += static_cast<LONG>(std::lround(28 * scale));
                }
                else anchor.left += static_cast<LONG>(std::lround(56 * scale));
                if (part == 1 && owner.volumeWheel.pending)
                    body = StatusBarVolumeTooltip(dataSnapshot.audioDevice, dataSnapshot.audio, *owner.volumeWheel.pending);
            }
            MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
            tooltip.SetTarget(std::move(key), std::move(body), anchor, placement, immediate, {}, 4);
        }
        bool PointerOverTrayPopup() const
        {
            POINT point{};
            return !hoveredTray.empty() && GetCursorPos(&point) && trayHoverPopup.Covers(WindowFromPoint(point));
        }
        void CheckTrayPopupLeave()
        {
            if (!trayHoverCovered || PointerOverTrayPopup()) return;
            trayHoverCovered = false;
            POINT point{};
            if (interaction.hovered && *interaction.hovered < items.size() && GetCursorPos(&point) &&
                WindowFromPoint(point) == hwnd && ScreenToClient(hwnd, &point) &&
                PtInRect(&items[*interaction.hovered].bounds, point)) return;
            ClearHover();
        }
        void Hide(bool notify = true)
        {
            deferredExternalHide = false;
            reservedLayerRepair.Reset();
            activation.Cancel();
            RouteWidgetPointer(WM_MOUSELEAVE, 0, {}, {});
            CancelTrayMenu();
            CancelOrderPress();
            CancelWidgetPress(WM_CANCELMODE);
            EndDragFeedback(); dropIndicator.reset();
            widgetDropIndicator.reset();
            widgetDropPreview.reset();
            widgetDropSource.clear();
            pressedTray.clear(); trayDragging = false;
            middleTrayPress.reset(); lastMiddleTray.reset();
            ReleasePointerIfCaptured();
            if (owner.tray) owner.tray->CancelFocusReturn(hwnd);
            ClearHover(); interaction.CancelPointer(); keyboardFocusVisible = false;
            paintDirty = true;
            if (owner.tray)
            {
                const auto removed = StatusBarTrayGeometries(items, [](RECT&) {}, true);
                if (!removed.empty()) owner.tray->SetGeometries(removed);
            }
            {
                struct HideScope
                {
                    bool& flag;
                    explicit HideScope(bool& value) : flag(value) { flag = true; }
                    ~HideScope() { flag = false; }
                } scope{hidingWindow};
                const diagnostics::window_order::LayerChange trace(
                    L"bar-hide", hwnd, nullptr, backdrop.PopupBackdropWindow());
                backdrop.HidePopupWindowPair(hwnd);
                backdrop.SetPopupTopmost(false);
                SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_HIDEWINDOW);
            }
            slideFullscreenSource = nullptr;
            overlapRevealed = overlapSlide = false;
            independentSlide.ResetHidden();
            RestoreIndependentSlidePose();
            if (notify && owner.hidden) owner.hidden(monitor);
        }
        // Policy-owned presentation: true while this bar should be shown, even
        // when Explorer has already physically hidden it for Show Desktop.
        bool WantsPresentation() const
        {
            return hwnd && IsWindow(hwnd) && !closing && !failed && positioned &&
                owner.presentationEnabled && !fullscreen;
        }
        bool IsPresentationTopmost() const
        {
            return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        }
        static StatusBarMonitorLayout EffectiveLayout(const StatusBarMonitor& monitor, const StatusBarSettings& settings)
        {
            auto layout = settings.MonitorLayout(monitor.role);
            if (monitor.mergedDockHeight)
            {
                layout.reserveScreenSpace = monitor.reserveSpace;
                layout.showOnlyWhenSummoned = monitor.mergedDockSummonOnly;
            }
            return layout;
        }
        static bool RequestsSpace(const StatusBarMonitor& monitor, const StatusBarMonitorLayout& layout)
        {
            const bool merged = monitor.mergedDockHeight != 0;
            return ReserveIndependentStatusBarSpace(merged,
                monitor.reserveSpace && (merged || layout.reserveScreenSpace), layout.showOnlyWhenSummoned);
        }
        // Follow the effective policy even while Shell registration is pending.
        bool ReservesSpace() const
        {
            return reserveRequested && !maximizedAppOverlap;
        }
        bool AllowsOverlap() const
        {
            return !monitorLayout.showOnlyWhenSummoned && !ReservesSpace();
        }
        bool UsesEdgeReveal() const
        {
            return !mergedDockHeight && (monitorLayout.showOnlyWhenSummoned || AllowsOverlap());
        }
        bool WantsDesktopLayer() const
        {
            return !mergedDockHeight && AllowsOverlap() && !owner.systemShowDesktopActive &&
                !fullscreenObserved && !revealState.Revealed() && !independentSlide.IsClosing();
        }
        static bool ApplicationWindowForLayer(HWND window)
        {
            return !IsIconic(window) && IsDockTaskWindow(window);
        }
        bool OwnsLayerWindow(HWND window) const
        {
            return window == hwnd || backdrop.IsBackdropWindow(window);
        }
        bool OnDesktopLayer() const
        {
            return (!backdrop.IsAvailable() ||
                    (backdrop.IsBackdropWindow(GetWindow(hwnd, GW_HWNDNEXT)) &&
                     !popup_window_pair_z_order::IsTopmost(backdrop.PopupBackdropWindow()))) &&
                floating_dock_rules::IsDesktopLayerRestored(hwnd, desktopHost, ApplicationWindowForLayer,
                    [this](HWND window) { return OwnsLayerWindow(window); });
        }
        bool PlaceOnDesktop()
        {
            return floating_dock_rules::RestoreDesktopLayer(hwnd, desktopHost, ApplicationWindowForLayer,
                [this](HWND window) { return OwnsLayerWindow(window); },
                [this](HWND anchor) { return backdrop.SetPopupWindowPairZOrder(hwnd, anchor, false); },
                GetForegroundWindow());
        }
        bool NeedsIndependentPresentationRecovery() const
        {
            return !mergedDockHeight && !monitorLayout.showOnlyWhenSummoned &&
                !hidingWindow && WantsPresentation() &&
                (!IsWindowVisible(hwnd) || IsIconic(hwnd) || IsPresentationTopmost() == WantsDesktopLayer());
        }
        void QueuePresentationCheck()
        {
            if (!presentationCheckQueued)
                presentationCheckQueued = PostMessageW(hwnd, kEnsurePresentation, 0, 0) != FALSE;
        }
        void TraceSystemShowDesktop(const wchar_t* event, bool visible,
            bool topmost, bool iconic,
            DiagnosticLogLevel level = DiagnosticLogLevel::Info) const
        {
            wchar_t message[320]{};
            swprintf_s(message,
                L"StatusBar Show Desktop %ls monitor=%p bar=%p visible=%d topmost=%d iconic=%d",
                event, monitor, hwnd, visible, topmost, iconic);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, level);
        }
        // Explorer's Show Desktop takes top-level windows with the desktop
        // transition. The bar reserves a taskbar-like strip, so an external
        // hide must not remove a surface its own policy still presents. The
        // guard state is deliberately not required: the Shell's hide can
        // precede the foreground evidence that starts it; the guard only adds
        // band repair and minimize recovery.
        void RejectExternalHide(WINDOWPOS& position)
        {
            if (!(position.flags & SWP_HIDEWINDOW) || hidingWindow ||
                !WantsPresentation()) return;
            // USER32 ignores changes to SWP_NOACTIVATE in WM_WINDOWPOSCHANGING.
            // Let an activating hide finish and restore presentation in a
            // separate, explicitly non-activating request after it settles.
            if (!(position.flags & SWP_NOACTIVATE))
            {
                deferredExternalHide = true;
                QueuePresentationCheck();
                return;
            }
            position.flags &= ~SWP_HIDEWINDOW;
            // A hide request can carry the same transition's band change (for
            // example HWND_BOTTOM). Refusing only the hide would leave the bar
            // visible but demoted, so independent bars keep their TOPMOST band
            // in the same request; the glass helper keeps its own band and is
            // re-paired by EnsureSystemShowDesktopPresentation. Merged strips
            // stay under Dock policy.
            if (!mergedDockHeight && !WantsDesktopLayer() && !(position.flags & SWP_NOZORDER))
            {
                if (IsPresentationTopmost()) position.flags |= SWP_NOZORDER;
                else position.hwndInsertAfter = HWND_TOPMOST;
            }
            const ULONGLONG now = GetTickCount64();
            if (now - showDesktopTraceTick < 1000) return;
            showDesktopTraceTick = now;
            TraceSystemShowDesktop(L"hide-refused",
                IsWindowVisible(hwnd) != FALSE,
                IsPresentationTopmost(), IsIconic(hwnd) != FALSE);
        }
        // Rejoin the presented band after Explorer's transition: restore a
        // minimized window, repaint a discarded surface and re-promote the pair.
        void EnsureSystemShowDesktopPresentation()
        {
            if (!WantsPresentation()) return;
            if (mergedDockHeight) return; // Dock owns the merged pair's band.
            if (WantsDesktopLayer())
            {
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                Show();
                return;
            }
            const bool wasPresented = IsWindowVisible(hwnd) && IsPresentationTopmost() && !IsIconic(hwnd);
            const bool glass = appearance.glassEnabled && !HighContrast();
            // Explorer can move or hide the glass helper independently.
            reserved_layer::PlaceTopmost(hwnd, &backdrop);
            if (wasPresented)
            {
                if (glass) backdrop.ShowPopupWindowPair(hwnd);
                return;
            }
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            Paint(true);
            const bool frameReady = !paintDirty && surface && backgroundSurface;
            if (frameReady)
            {
                reserved_layer::PlaceTopmost(hwnd, &backdrop);
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                if (glass) backdrop.ShowPopupWindowPair(hwnd);
            }
            const bool visible = IsWindowVisible(hwnd) != FALSE;
            const bool topmost = IsPresentationTopmost();
            const bool iconic = IsIconic(hwnd) != FALSE;
            const bool restored = frameReady && visible && topmost && !iconic;
            const ULONGLONG now = GetTickCount64();
            if (!restored && now - showDesktopTraceTick < 5000) return;
            showDesktopTraceTick = now;
            TraceSystemShowDesktop(restored ? L"restored" : L"restore-pending",
                visible, topmost, iconic,
                restored ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
        }
        void CheckFullscreen(std::optional<HWND> observed = {}, bool collect = true)
        {
            if (closing || checkingFullscreen) return;
            checkingFullscreen = true;
            struct CheckScope { bool& active; ~CheckScope() { active = false; } } checkScope{checkingFullscreen};
            if (collect && owner.fullscreenSourceProvider)
                observed = owner.fullscreenSourceProvider(monitor);
            const auto dock = owner.dockStateProvider ? owner.dockStateProvider(monitor) : StatusBarDockState{};
            const bool previousObservation = fullscreenObserved;
            DWORD foregroundProcess = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
            fullscreenObserved = fullscreenState.Observe(observed, dock.promoted || dock.interacting,
                foregroundProcess == GetCurrentProcessId(),
                DockFullscreenSourceEligible(fullscreenState.DockSource(), dockFullscreenProcess, monitor));
            if (mergedDockHeight)
            {
                // The Dock alone owns presentation. Observations may ask it
                // to recompute policy, but may never restore this HWND.
                const bool changed = previousObservation != fullscreenObserved ||
                    lastDockInteraction != dock.interacting || lastDockPromoted != dock.promoted;
                lastDockInteraction = dock.interacting; lastDockPromoted = dock.promoted;
                if (changed && owner.dockChanged) owner.dockChanged(false);
                return;
            }
            // Fullscreen visibility follows the Dock reveal and interaction lifetime.
            if (fullscreenObserved) revealState.Dismiss();
            const HWND source = fullscreenState.Source();
            const bool replacedDockFullscreen = slideFullscreenSource && source && slideFullscreenSource != source;
            const bool interacting = dock.interacting && !replacedDockFullscreen;
            const bool summonOnly = !fullscreenObserved && monitorLayout.showOnlyWhenSummoned;
            const bool next = HideIndependentStatusBar(fullscreenState.ShouldHide(interacting),
                summonOnly, revealState.Revealed(), interacting);
            const bool changed = next != fullscreen;
            fullscreen = next;
            if (changed)
            {
                wchar_t name[128]{}, message[256]{};if (source) GetClassNameW(source,name,static_cast<int>(std::size(name)));
                swprintf_s(message,L"StatusBar visibility monitor=%p bar=%p hidden=%d source=%p class=%s",monitor,hwnd,fullscreen,source,name);
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message);
            }
            const bool shown = IsWindowVisible(hwnd) != FALSE;
            const bool topmost = (GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST) != 0;
            if (fullscreenObserved && fullscreenState.Revealed())
                slideFullscreenSource = source;
            else if (slideFullscreenSource != source)
                slideFullscreenSource = nullptr;
            // As with a non-reserving Dock, decide only at the edges of a
            // reveal. An uncovered strip is already visible on the desktop.
            if (!AllowsOverlap() || fullscreenObserved || owner.systemShowDesktopActive)
                overlapRevealed = overlapSlide = false;
            else if (overlapRevealed != revealState.Revealed())
            {
                overlapRevealed = revealState.Revealed();
                // A side AppBar narrows maximized windows without shortening
                // this horizontal strip. Only test the span they can cover.
                RECT span = placedBounds;
                MONITORINFO info{sizeof(info)};
                if (GetMonitorInfoW(monitor, &info))
                {
                    span.left = std::max(span.left, info.rcWork.left);
                    span.right = std::min(span.right, info.rcWork.right);
                }
                overlapSlide = !IsRectEmpty(&span) && MaximizedApplicationCovers(monitor, span);
            }
            if (owner.presentationEnabled && positioned && !failed &&
                (slideFullscreenSource || summonOnly || overlapSlide))
            {
                UpdateIndependentSlide(overlapSlide ? overlapRevealed : !fullscreen);
                return;
            }
            if (independentSlide.IsInteractive() || independentSlide.IsAnimating() || independentSlideAttached)
            {
                independentSlide.ResetHidden();
                if (!fullscreen && owner.presentationEnabled) RestoreIndependentSlidePose();
            }
            // Shell/Dock restacks can reveal a popup without a new fullscreen
            // transition. Reconcile physical visibility as well as state.
            if (fullscreen || !owner.presentationEnabled)
            {
                if (changed || shown || topmost || independentSlideAttached) Hide();
            }
            else if (positioned && !failed && (changed || !shown ||
                (WantsDesktopLayer() ? !OnDesktopLayer() : !topmost) ||
                IsIconic(hwnd) || ShouldRestackReservedLayer()))
            {
                // Show Desktop keeps the strip presented instead of letting the
                // Shell leave it minimized or outside the TOPMOST band. The bar
                // is never minimized by its own policy, so restoring an iconic
                // surface is unconditional.
                if (owner.systemShowDesktopActive) EnsureSystemShowDesktopPresentation();
                else { if (IsIconic(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE); Show(); }
            }
        }
        void SyncRevealTimer()
        {
            if (UsesEdgeReveal())
                SetTimer(hwnd, kRevealTimer, 30, nullptr);
            else KillTimer(hwnd, kRevealTimer);
        }
        void RefreshMaximizedApp()
        {
            const bool overlap = owner.MatchesMaximizedApp(monitor, mergedDockHeight != 0, reserveRequested);
            if (overlap == maximizedAppOverlap) return;
            const bool wasReserved = ReservesSpace();
            maximizedAppOverlap = overlap;
            revealState.Reset();
            touchRevealCursor.reset();
            SyncRevealTimer();
            if (wasReserved != ReservesSpace())
            {
                QueuePlace();
                if (owner.dockChanged) owner.dockChanged(true);
            }
        }
        void PollReveal()
        {
            if (fullscreenObserved || !UsesEdgeReveal()) return;
            if (!owner.presentationEnabled || closing || failed || !positioned)
            { revealState.Reset(); return; }
            MONITORINFO info{sizeof(info)};
            POINT pointer{};
            if (!GetMonitorInfoW(monitor, &info) || !private_pointer::CursorPosition(&pointer)) return;
            if (touchRevealCursor && revealState.Revealed())
            {
                if (pointer.x == touchRevealCursor->x && pointer.y == touchRevealCursor->y) return;
                touchRevealCursor.reset();
            }
            const bool session = owner.interactionSessionProvider && owner.interactionSessionProvider(monitor);
            const bool interacting = session || private_pointer::Capture() == hwnd || GetFocus() == hwnd;
            const bool changed = revealState.Update(pointer, info.rcMonitor, placedBounds, monitorLayout.position,
                GetTickCount(), dpi, monitorLayout.edgeRevealGesture, interacting);
            // An outside press can clear the reveal while an owned surface is
            // still closing. Its eventual release has no second reveal change.
            if (changed || (!fullscreen && HideIndependentStatusBar(false,
                monitorLayout.showOnlyWhenSummoned, revealState.Revealed(), session)))
                CheckFullscreen();
        }
        bool OwnsPointer(POINT clientPoint) const
        {
            RECT client{}, dockBounds{};
            GetClientRect(hwnd, &client);
            if (mergedDockHeight && owner.dockStateProvider)
            {
                dockBounds = owner.dockStateProvider(monitor).inputBounds;
                if (!IsRectEmpty(&dockBounds))
                    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&dockBounds), 2);
            }
            return StatusBarOwnsPointer(InputAvailable(),
                client, dockBounds, clientPoint);
        }
        bool InputAvailable() const
        {
            return owner.presentationEnabled && !closing && !fullscreen && !failed && IsWindowVisible(hwnd) &&
                (mergedDockHeight ? mergedPresentation.inputEnabled : !independentSlide.IsAnimating());
        }
        void ApplyDockPose(const StatusBarDockPresentation& frame)
        {
            if (!mergedDockHeight || !visual || !owner.composition || frame.compositorSlide) return;
            if (!mergedOpacity) owner.composition->CreateEffectGroup(&mergedOpacity);
            if (mergedOpacity)
            {
                mergedOpacity->SetOpacity(frame.opacity);
                visual->SetEffect(mergedOpacity.Get());
            }
            visual->SetOffsetX(frame.offsetX);
            visual->SetOffsetY(frame.offsetY);
            backdrop.SetVisualOpacity(frame.opacity);
            backdrop.SetVisualTranslation(frame.offsetX, frame.offsetY);
            backdrop.SetSrgbRootPose(frame.opacity, frame.offsetX, frame.offsetY);
        }
        bool PrepareDockPresentation(const StatusBarDockPresentation& frame)
        {
            if (!mergedDockHeight || closing || failed || !positioned) return false;
            if (!frame.visible) return true;
            const bool windowHidden = !IsWindowVisible(hwnd);
            if (windowHidden) paintDirty = true;
            if (paintDirty || !surface || !backgroundSurface) Paint(true);
            if (paintDirty || backgroundDirty || !surface || !backgroundSurface || !visual || !owner.composition)
                return false;
            if (windowHidden)
            {
                ApplyDockPose(frame);
                const auto result = CommitWithTrace();
                if (FAILED(result)) { PaintError(result); return false; }
            }
            return true;
        }
        bool CanAdjustLayer() const
        {
            return !fullscreenObserved &&
                !trayMenu.tracker.Armed() && !modern_menu::ActiveRootWindow();
        }
        bool ShouldRestackReservedLayer() const
        {
            return reservedLayerRestackPending && ReservesSpace() && CanAdjustLayer();
        }
        bool RepairReservedLayer(window_observation::ReservedLayerPass pass)
        {
            if (!CanAdjustLayer() || !WantsPresentation() || !IsWindowVisible(hwnd))
                return true;

            const HWND dock = mergedDockHeight ? mergedPresentation.insertAfter : nullptr;
            if (mergedDockHeight && (!mergedPresentation.visible || !mergedPresentation.topmost ||
                !IsWindowVisible(dock)))
                return true;

            // Without an AppBar reservation only yield within the existing
            // topmost band. The merged Dock and bar must move as one strip.
            if (!ReservesSpace() || !appbar.Registered())
            {
                if (!IsPresentationTopmost() || (dock && !popup_window_pair_z_order::IsTopmost(dock)))
                    return true;
                return reserved_layer::PreserveExternalOverlays(hwnd, &backdrop, dock);
            }
            return reservedLayerRepair.Run(reserved_layer::Surface::Bar, pass, monitor, hwnd, backdrop, dock,
                reservedLayerRestackPending, [&] {
                    return owner.fullscreenSourceProvider && owner.fullscreenSourceProvider(monitor).value_or(nullptr);
                });
        }
        void ApplyDockPresentation(const StatusBarDockPresentation& frame)
        {
            if (!mergedDockHeight || closing) return;
            if (mergedPresentation.compositorSlide && !frame.compositorSlide)
            {
                backdrop.StopRootTranslationAnimation(frame.offsetX, frame.offsetY);
                if (visual)
                {
                    visual->SetOffsetX(frame.offsetX);
                    visual->SetOffsetY(frame.offsetY);
                }
            }
            if (mergedPresentation.inputEnabled && !frame.inputEnabled)
            {
                CancelTrayMenu();
                EndDragFeedback(); ClearHover(); interaction.CancelPointer(); keyboardFocusVisible = false;
                pressedTray.clear(); trayDragging = false; ReleasePointerIfCaptured();
                if (owner.tray) owner.tray->CancelFocusReturn(hwnd);
                paintDirty = true;
            }
            mergedPresentation = frame;
            fullscreen = !frame.visible;
            if (!owner.presentationEnabled || !frame.visible || failed || !positioned)
            {
                if (IsWindowVisible(hwnd)) Hide(false);
                return;
            }
            // Raise the Dock anchor first, then place the registered bar
            // and its backdrop immediately below it.
            const bool raiseDock = frame.topmost && ShouldRestackReservedLayer() &&
                IsWindow(frame.insertAfter);
            const bool raised = raiseDock && reserved_layer::PlaceTopmost(frame.insertAfter, nullptr, true);
            if (!IsWindowVisible(hwnd)) Show();
            else if (paintDirty) Paint();
            ApplyDockPose(mergedPresentation);
            const bool placed = backdrop.SetPopupWindowPairZOrder(hwnd, frame.insertAfter, frame.topmost);
            if (raised && placed && IsWindowVisible(hwnd)) reservedLayerRestackPending = false;
            backdrop.SetVisible(appearance.glassEnabled && !HighContrast());
            backdrop.CommitVisualChanges();
        }
        bool AttachBarSlide(IDCompositionAnimation* offset, const popup_motion_curve::Timeline& progress,
            float x, float y)
        {
            if (!offset || !visual || closing || failed || !positioned)
                return false;
            const auto result = x != 0.f ? visual->SetOffsetX(offset) : visual->SetOffsetY(offset);
            return SUCCEEDED(result) && backdrop.StartRootTranslationAnimation(progress, x, y, -x, -y,
                appearance.glassEnabled && !HighContrast() && backdrop.IsAvailable()) &&
                backdrop.CommitSrgbContent();
        }
        bool StartDockSlide(IDCompositionAnimation* offset, const popup_motion_curve::Timeline& progress)
        {
            if (!offset || !visual || closing || failed || !positioned || !mergedPresentation.visible)
                return false;
            if (AttachBarSlide(offset, progress, mergedPresentation.hiddenOffsetX, mergedPresentation.hiddenOffsetY))
            {
                backdrop.CommitVisualChanges();
                mergedPresentation.compositorSlide = true;
                return true;
            }
            backdrop.StopRootTranslationAnimation(mergedPresentation.offsetX, mergedPresentation.offsetY);
            ApplyDockPose(mergedPresentation);
            backdrop.CommitVisualChanges();
            (void)backdrop.CommitSrgbContent();
            return false;
        }
        void RestoreIndependentSlidePose()
        {
            if (!std::exchange(independentSlideAttached, false)) return;
            KillTimer(hwnd, kIndependentSlideTimer);
            backdrop.StopRootTranslationAnimation(0.f, 0.f);
            backdrop.SetVisualTranslation(0.f, 0.f);
            backdrop.SetSrgbRootPose(1.f, 0.f, 0.f);
            if (visual) { visual->SetOffsetX(0.f); visual->SetOffsetY(0.f); }
            backdrop.CommitVisualChanges();
            if (owner.composition) (void)CommitWithTrace();
        }
        void FinishIndependentSlide()
        {
            if (!independentSlide.IsInteractive())
            {
                if (overlapSlide && AllowsOverlap() && WantsPresentation())
                {
                    // Return the translated pair to the desktop before
                    // restoring its resting pose so it cannot flash on top.
                    overlapSlide = false;
                    independentSlide.ResetHidden();
                    PlaceOnDesktop();
                    RestoreIndependentSlidePose();
                    return;
                }
                Hide();
                return;
            }
            independentSlide.ShowImmediately();
            RestoreIndependentSlidePose();
            if (!IsWindowVisible(hwnd) || !IsPresentationTopmost()) Show();
        }
        bool ArmIndependentSlideTimer(double remainingMilliseconds)
        {
            return SetTimer(hwnd, kIndependentSlideTimer,
                static_cast<UINT>(std::ceil(remainingMilliseconds)), nullptr) != 0;
        }
        void TickIndependentSlide()
        {
            if (!independentSlide.IsAnimating()) return;
            independentSlide.Advance(GetTickCount64());
            if (!independentSlide.IsAnimating() ||
                !ArmIndependentSlideTimer(independentSlide.RemainingTimeline().durationMilliseconds))
                FinishIndependentSlide();
        }
        void UpdateIndependentSlide(bool show)
        {
            if (!independentSlide.IsAnimating() && !independentSlide.IsInteractive() &&
                (!show || !overlapSlide) && IsWindowVisible(hwnd) && !IsIconic(hwnd))
                independentSlide.ShowImmediately();
            if (independentSlide.IsInteractive() == show)
            {
                if (!independentSlide.IsAnimating() && show &&
                    (!IsWindowVisible(hwnd) || !IsPresentationTopmost())) Show();
                return;
            }
            const auto now = GetTickCount64();
            independentSlide.Configure(animation::RuntimeAnimationsEnabled()
                ? quick_navigation_animation_rules::Effect::Fade : quick_navigation_animation_rules::Effect::None,
                std::min(1.0, animation::RuntimeDurationScale()), false, true);
            if (show) independentSlide.Open(now);
            else independentSlide.Close(now);
            if (!independentSlide.IsAnimating() || (!show && !IsWindowVisible(hwnd)))
            {
                FinishIndependentSlide();
                return;
            }

            auto frame = MergedDockPresentationFrame(independentSlide);
            // Keep the HWND and AppBar reservation fixed. The complete
            // precomposed strip slides through its own window's bounds.
            PositionDockRevealFrame(frame, monitorLayout.position, placedBounds, placedBounds);
            if (show && (!IsWindowVisible(hwnd) || (overlapSlide && !IsPresentationTopmost())))
            {
                Paint(true);
                if (paintDirty || !surface || !backgroundSurface || !visual || !owner.composition)
                {
                    independentSlide.ResetHidden();
                    return;
                }
                independentSlideAttached = true;
                visual->SetOffsetX(frame.offsetX);
                visual->SetOffsetY(frame.offsetY);
                backdrop.SetVisualTranslation(frame.offsetX, frame.offsetY);
                backdrop.SetSrgbRootPose(1.f, frame.offsetX, frame.offsetY);
                backdrop.CommitVisualChanges();
                if (FAILED(CommitWithTrace())) { FinishIndependentSlide(); return; }
                Show();
            }
            if (!show) ReleasePointerIfCaptured();
            independentSlideAttached = true;
            const auto progress = independentSlide.RemainingTimeline();
            ComPtr<IDCompositionAnimation> offset;
            const float distance = frame.hiddenOffsetX != 0.f ? frame.hiddenOffsetX : frame.hiddenOffsetY;
            if (owner.composition && distance != 0.f &&
                SUCCEEDED(CreateCompositionMotionAnimation(owner.composition.Get(), progress, &offset, distance, -distance)) &&
                AttachBarSlide(offset.Get(), progress, frame.hiddenOffsetX, frame.hiddenOffsetY))
            {
                backdrop.CommitVisualChanges();
                if (SUCCEEDED(CommitWithTrace()) && ArmIndependentSlideTimer(progress.durationMilliseconds))
                {
                    TraceValue(show ? "slide.open.compositor_ms" : "slide.close.compositor_ms", progress.durationMilliseconds);
                    independentSlide.ResumeAt(GetTickCount64());
                    return;
                }
            }
            FinishIndependentSlide();
        }
        void Show()
        {
            if (!owner.presentationEnabled || fullscreen || failed || !positioned) return;
            // Fill retained content and the full strip before any native show.
            // This also covers startup or a device reset with animations off.
            Paint(true);
            if (paintDirty || !surface || !backgroundSurface) return;
            const bool desktop = WantsDesktopLayer();
            const bool showWindow = !IsWindowVisible(hwnd) ||
                (!mergedDockHeight && (desktop ? !OnDesktopLayer() : !IsPresentationTopmost()));
            const bool raiseBar = !mergedDockHeight && ShouldRestackReservedLayer();
            if (showWindow || raiseBar)
            {
                // Restoration must stay beneath the actual merged Dock and
                // its owned menu, even when that pair is already topmost.
                const bool placed = mergedDockHeight
                    ? backdrop.SetPopupWindowPairZOrder(hwnd, mergedPresentation.insertAfter, mergedPresentation.topmost)
                    : desktop ? PlaceOnDesktop() : reserved_layer::PlaceTopmost(hwnd, &backdrop, raiseBar);
                if (showWindow)
                {
                    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    if (appearance.glassEnabled && !HighContrast()) backdrop.ShowPopupWindowPair(hwnd);
                }
                if (raiseBar && placed && IsWindowVisible(hwnd)) reservedLayerRestackPending = false;
            }
            SyncTooltip();
        }
        void Place()
        {
            KillTimer(hwnd, kPlacementTimer);
            queued = false;
            if (closing || placing) return;
            placing = true;
            UpdateAppearance();
            MONITORINFO info{sizeof(info)};
            if (!GetMonitorInfoW(monitor, &info)) { placing = false; Hide(); return; }
            const UINT previousDpi=dpi;
            UINT dpiY = 96;
            if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &dpiY))) dpi = 96;
            if(dpi!=previousDpi){surface.Reset();backgroundSurface.Reset();appearanceDirty=backgroundDirty=paintDirty=true;}
            const UINT edge = Edge(monitorLayout.position);
            const bool vertical = edge == ABE_LEFT || edge == ABE_RIGHT;
            const int thickness = mergedDockHeight > 0 ? mergedDockHeight : static_cast<int>(std::lround(
                (vertical ? 48.f : 32.f) * monitorLayout.scale * dpi / 96.f));
            bool placed = false;
            const bool reserveSpace = ReservesSpace();
            const bool restoringRegistration = reserveSpace && !appbar.Registered();
            if (reserveSpace)
            {
                placed = appbar.Place(hwnd, kAppBar, edge, thickness, info.rcMonitor);
                if (placed) placedBounds = appbar.Bounds();
            }
            else
            {
                appbar.Remove(); placedBounds = info.rcMonitor;
                reservedLayerRestackPending = false;
                StatusBarAppBar::SetThickness(placedBounds, edge, thickness); placed = true;
            }
            positioned = placed;
            if (placed && restoringRegistration) reservedLayerRestackPending = true;
            if (!placed)
            {
                if (!failed && owner.error) owner.error(_LW("statusBar.registrationFailed"));
                failed = true;
                placing = false;
                Hide();
                return;
            }
            failed = false;
            const RECT rect = placedBounds;
            RECT previous{};
            GetWindowRect(hwnd, &previous);
            const bool moved = !EqualRect(&rect, &previous);
            if ((moved || appearanceDirty) && independentSlide.IsAnimating())
                FinishIndependentSlide();
            if (moved)
            {
                EndDragFeedback(); pressedTray.clear(); trayDragging = false; ReleasePointerIfCaptured();
                ClearHover(); interaction.CancelPointer();
                const BOOL placedWindow=SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOACTIVATE | SWP_NOZORDER);
                wchar_t message[320]{};
                swprintf_s(message,L"StatusBar placement monitor=%p bar=%p dpi=%u bounds=%ld,%ld,%ld,%ld positioned=%d error=%lu",monitor,hwnd,dpi,
                    rect.left,rect.top,rect.right,rect.bottom,placedWindow,placedWindow?0:GetLastError());
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, placedWindow ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
            }
            if ((moved || appearanceDirty) && appearance.glassEnabled && !HighContrast())
            {
                if (!backdrop.IsAvailable()) backdrop.InitializePopup(hwnd, !fullscreen, false);
                backdrop.Reattach(hwnd);
                // Allocate room towards the monitor interior once per layout.
                // The content HWND and AppBar reservation keep their original size.
                RECT padding{};
                if (mergedDockHeight)
                {
                    switch (edge)
                    {
                    case ABE_LEFT: padding.right = thickness; break;
                    case ABE_RIGHT: padding.left = thickness; break;
                    case ABE_TOP: padding.bottom = thickness; break;
                    case ABE_BOTTOM: padding.top = thickness; break;
                    }
                }
                if (backdrop.SetPopupWindowPadding(padding, info.rcMonitor,
                    DesktopBackdropCompositor::PopupSampling::PanelBounds))
                    glassPadding = padding;
                const RECT panel{glassPadding.left, glassPadding.top,
                    rect.right - rect.left + glassPadding.left, rect.bottom - rect.top + glassPadding.top};
                const bool staged = mergedDockHeight && backdrop.BeginStagedFrame();
                if (!staged) backdrop.BeginFrame(true);
                backdrop.AddPanel(panel,
                    0, appearance.glassBlurRadius * dpi / 96.f,
                    reinterpret_cast<std::uintptr_t>(this));
                if (staged) (void)backdrop.ApplyStagedFrame();
                else backdrop.EndFrame();
            }
            else if (appearanceDirty && (!appearance.glassEnabled || HighContrast()))
            {
                backdrop.ResetBackdrop();
                glassPadding = {};
            }
            paintDirty = paintDirty || moved || appearanceDirty;
            backgroundDirty = backgroundDirty || moved || appearanceDirty;
            appearanceDirty = false;
            placing = false;
            CheckFullscreen();
            // InitializePopup starts hidden. Updating glass while the bar
            // itself is visible must reveal its new helper after checking the
            // current fullscreen state, not the state before this placement.
            if (mergedDockHeight) ApplyDockPresentation(mergedPresentation);
            else if (!independentSlide.IsAnimating())
            {
                {
                    const HWND helper = backdrop.PopupBackdropWindow();
                    const diagnostics::window_order::LayerChange layerTrace(
                        fullscreen || WantsDesktopLayer() ? L"bar-bg-ordinary" : L"bar-bg-topmost", helper ? hwnd : nullptr, nullptr, helper);
                    backdrop.SetPopupTopmost(!fullscreen && !WantsDesktopLayer());
                }
                backdrop.SetVisible(owner.presentationEnabled && !fullscreen && appearance.glassEnabled && !HighContrast());
                if (!fullscreen) Show();
            }
            // Explorer can approve the same bounds after losing all AppBars.
            // Refresh Dock policy even without a physical move so a retained
            // host does not keep a frame gated by the old registration.
            if ((moved || restoringRegistration) && owner.dockChanged) owner.dockChanged(true);
        }
        std::vector<StatusBarItem> BuildItems(bool trayOnly, const OrderPress* preview = nullptr)
        {
            performance::Scope sampleScope("status_bar", "snapshot");
            auto& snapshot = dataSnapshot;
            if (!trayOnly || !snapshotReady)
            {
                SYSTEMTIME localTime{};
                GetLocalTime(&localTime);
                snapshot.clock = StatusBarClockText(localTime, owner.settings.clockShowSeconds);
                snapshot.readoutPhase = GetTickCount64() / 3000;
                snapshot.cpu = owner.data->Cpu(); snapshot.memory = owner.data->Memory();
                snapshot.gpu = owner.data->Gpu(true); snapshot.traffic = owner.data->NetworkTraffic();
                snapshot.cpuTelemetry = owner.settings.ShowsCpuDetails() ? owner.data->CpuTelemetry() : std::nullopt;
                snapshot.gpuTelemetry = owner.settings.processorPower
                    ? owner.data->GpuTelemetry() : std::nullopt;
                snapshot.diskIo = owner.settings.diskIo ? owner.data->StorageIo() : std::nullopt;
                snapshot.network = owner.data->NetworkStatus(); snapshot.audio = owner.data->AudioOutputVolume();
                snapshot.audioDevice = owner.data->AudioOutputDefault();
                snapshot.wifi = owner.data->Controls()->Current("network.wifi");
                snapshot.notifications = status_bar_notification::Current();
                if (owner.volumeWheel.task && (!snapshot.audio || !snapshot.audio->available ||
                    owner.volumeWheel.endpoint != snapshot.audio->endpointId))
                {
                    owner.data->Controls()->Cancel(owner.volumeWheel.task);
                    owner.volumeWheel.Reset();
                }
                snapshot.power = owner.data->Power();
                snapshotReady = true;
            }
            if (owner.tray) snapshot.tray = owner.tray->Current().icons;
            snapshot.trayExpanded = trayExpanded;
            if (owner.inputMethod) snapshot.inputMethod = owner.inputMethod->Current();
            snapshot.foregroundAppName = owner.displayedApp.name;
            std::span<const std::string> metricOrder;
            std::span<const std::string> buttonOrder;
            if (preview && preview->previewOrder)
                (preview->kind == OrderKind::Metric ? metricOrder : buttonOrder) = preview->previewOrder->order;
            auto next = BuildStatusBarItems(owner.settings, snapshot, metricOrder, &monitorLayout, buttonOrder);
            if (mergedDockHeight > 0)
                for (auto& item : next)
                    if (item.action == StatusBarAction::MenuForegroundAppName) item.left = true;
            const bool revealWidgets = owner.widgetRevealActive && owner.widgetRevealActive();
            if (!revealWidgets && !owner.metricOrderRevealActive)
                std::erase_if(next, [&](const auto& item) {
                    return !StatusBarItemMonitorVisible(owner.settings.itemMonitorVisibility, item.key,
                        monitorRoles, owner.availableMonitorRoles, firstAvailableMonitor);
                });
            if (owner.widgetItems)
            {
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto order = metricOrder.empty() ? std::span<const std::string>(owner.settings.metricOrder) : metricOrder;
                const auto leading = buttonOrder.empty() ? std::span<const std::string>(owner.settings.leftOrder) : buttonOrder;
                AppendStatusBarWidgetItems(next, owner.widgetItems(monitor, mergedDockHeight > 0, dpi,
                    client.bottom - client.top), mergedDockHeight > 0, order, leading);
            }
            const auto* appNameOrder = preview && preview->previewAppName ? &*preview->previewAppName :
                preview && preview->previewOrder && preview->previewOrder->appName ? &*preview->previewOrder->appName : nullptr;
            ApplyStatusBarAppNameOrder(next,
                appNameOrder ? appNameOrder->before : owner.settings.foregroundAppNameBefore,
                appNameOrder ? appNameOrder->after : owner.settings.foregroundAppNameAfter,
                mergedDockHeight > 0 && dockQuickSearch);
            for (auto& item : next)
            {
                const bool dockWidget = item.widget && IsDockWidgetPosition(item.widget->position);
                item.gameModeMasked = (owner.gameModeDockMasked && dockWidget) ||
                    (owner.gameModeInformationMasked && IsStatusBarMetricOrderItem(item));
                if (!item.gameModeMasked) continue;
                const auto old = std::find_if(items.begin(), items.end(), [&](const auto& previous) {
                    return previous.key == item.key && previous.action == item.action &&
                        previous.left == item.left && previous.widget.has_value() == item.widget.has_value();
                });
                if (old != items.end())
                {
                    // Keep the existing metric footprint as its sampling stops.
                    item.text = old->text;
                    item.readings = old->readings;
                    item.alternateReadingIndex = old->alternateReadingIndex;
                    if (item.widget && old->widget->position == item.widget->position)
                        item.widget->length = old->widget->length;
                }
            }
            return next;
        }

        bool ReplayTrayScrollPaint(bool prepareHidden, bool trayOnly, TrayScrollFrame* frame, TrayScrollPaintScope& scope)
        {
            if (!frame || !deferredTrayPaint) return false;
            scope.Release();
            Paint(prepareHidden, trayOnly, frame);
            return true;
        }
        void PublishTrayGeometry()
        {
            if (!owner.tray) return;
            const auto updates = StatusBarTrayGeometries(items, [this](RECT& screen) {
                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&screen), 2);
            });
            if (!updates.empty()) owner.tray->SetGeometries(updates);
        }
        std::string_view OrderPlacementKey() const
        {
            if (widgetDropPreview || widgetDropIndicator || !orderPress || !orderPress->dragging ||
                orderPress->kind != OrderKind::Metric) return {};
            return orderPress->key;
        }
        StatusBarInteractionVisualState InteractionVisual() const
        {
            using Style = StatusBarDropIndicatorStyle;
            auto indicator = widgetDropIndicator ? widgetDropIndicator : dropIndicator;
            auto style = widgetDropIndicator ? Style::WidgetStack : Style::Tray;
            if (!widgetDropIndicator && orderPress && orderPress->dragging)
            {
                const auto source = std::find_if(items.begin(), items.end(), [&](const auto& item) {
                    return item.key == orderPress->key;
                });
                if (source != items.end() && !IsRectEmpty(&source->bounds))
                {
                    // The preview clips the moving item to its scrolling row.
                    indicator = source->bounds;
                    style = Style::Metric;
                    if (!OrderPlacementKey().empty())
                    {
                        indicator->top = contentLayout.left.viewport.top;
                        indicator->bottom = contentLayout.left.viewport.bottom;
                        style = Style::Widget;
                    }
                }
            }
            return StatusBarInteractionVisual(interaction, keyboardFocusVisible,
                desktopKeyboardFocus || GetFocus() == hwnd, indicator, style);
        }
        bool ReusableInteractionFrame(const RECT& client, const StatusBarPalette& palette) const
        {
            return !widgetDropPreview && !paintDirty && !backgroundDirty && !appearanceDirty && surface && backgroundSurface &&
                client.right == static_cast<LONG>(width) && client.bottom == static_cast<LONG>(height) &&
                retainedFrameValid && retainedPalette && SameStatusBarPalette(*retainedPalette, palette) &&
                drawResources.FrameTextMatches(owner.text.Get(), TrayScale(), retainedTextGeneration);
        }
        void PaintInteraction()
        {
            if (presentationPreparation.Defer()) return;
            if (closing || painting || failed || fullscreen || !IsWindowVisible(hwnd) ||
                !owner.composition || !owner.text)
            { paintDirty = true; return; }
            RECT client{};
            GetClientRect(hwnd, &client);
            const StatusBarPalette palette{HighContrast(), SystemColor(COLOR_WINDOW), SystemColor(COLOR_WINDOWTEXT),
                SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT)};
            // These entries formerly forced a complete frame. Even when no
            // feedback pixels change, they must retain its recovery opportunity.
            // Ordinary Paint keeps its existing same-content no-op timing.
            if (!ReusableInteractionFrame(client, palette)) paintDirty = true;
            Paint();
        }
        template<class Update> void UpdateInteraction(Update&& update)
        {
            presentationPreparation.Run(std::forward<Update>(update));
            PaintInteraction();
        }
        struct PreparedFocusFrame
        {
            std::vector<StatusBarItem> before;
            StatusBarTrayScroll scroll;
            ComPtr<IDWriteFactory> factory;
            std::shared_ptr<const void> fontSelection;
            std::uint64_t fontRevision = 0, fontBuilds = 0;
            float scale = 0;
            bool surfaceReusable = false, ready = false, layoutReusable = false;
            unsigned preparations = 0;
        };
        void DrawBackgroundScene(ID2D1DeviceContext* context, RECT client)
        {
            if (HighContrast())
            {
                context->Clear(SystemColor(COLOR_WINDOW));
                return;
            }
            const float scale = dpi / 96.f * (mergedDockHeight ? 1.f : monitorLayout.scale);
            if (owner.drawBackground) owner.drawBackground(context, client, appearance, scale);
            RECT adjacentClient = adjacentDockBounds;
            RECT screenFrame{};
            GetWindowRect(hwnd, &screenFrame);
            OffsetRect(&adjacentClient, -screenFrame.left, -screenFrame.top);
            DrawStatusBarEdge(context, client, appearance, scale, monitorLayout.position,
                adjacentClient, softenGlassEdge, adjacentClient);
        }

        bool SyncAdjacentDockBackdrop(const StatusBarDockState& state)
        {
            RECT joined{};
            RECT frame{};
            if (state.adjacentBackdrop && appbar.Registered() && !appearanceDirty &&
                IsWindowVisible(hwnd) && GetWindowRect(hwnd, &frame) &&
                backdrop.JoinPopupBackdrop(reinterpret_cast<std::uintptr_t>(this), frame,
                    *state.adjacentBackdrop, state.adjacentBackdropOwner, state.adjacentDockBounds,
                    state.adjacentBackdropDevice))
                joined = state.adjacentDockBounds;
            else backdrop.ClearJoinedPopupBackdrop();
            if (EqualRect(&adjacentDockBounds, &joined)) return false;
            adjacentDockBounds = joined;
            backgroundDirty = paintDirty = true;
            return true;
        }

        void RefreshAdjacentDockEdge()
        {
            if (!closing && owner.dockStateProvider &&
                SyncAdjacentDockBackdrop(owner.dockStateProvider(monitor)))
                InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Sampling/reconciliation is shared by ordinary Paint and every former
        // focus-return Paint boundary. Its previous model can differ from the
        // last successfully presented frame used to calculate final damage.
        std::vector<StatusBarItem> PrepareItems(bool trayOnly, TrayScrollFrame* scrollFrame = nullptr)
        {
            const auto dockState = owner.dockStateProvider ? owner.dockStateProvider(monitor) : StatusBarDockState{};
            SyncAdjacentDockBackdrop(dockState);
            contentLayout.dockContent = mergedDockHeight ?
                (IsRectEmpty(&dockState.mergedDockBounds) ? dockContentScreenBounds : dockState.mergedDockBounds) : RECT{};
            if (!IsRectEmpty(&contentLayout.dockContent))
                OffsetRect(&contentLayout.dockContent, -placedBounds.left, -placedBounds.top);
            const bool nextDockSearch = mergedDockHeight > 0 && dockState.quickSearch;
            if (dockQuickSearch != nextDockSearch) { dockQuickSearch = nextDockSearch; paintDirty = true; }
            auto previousItems = std::move(items);
            contentLayout.previewingOrder = orderPress && orderPress->dragging;
            items = BuildItems(trayOnly, orderPress ? &*orderPress : nullptr);
            if (interaction.Reconcile(previousItems, items))
            {
                ClearHover();
                std::vector<tray::GeometryUpdate> removed;
                for (const auto& old : previousItems) if (old.icon && owner.tray &&
                    std::none_of(items.begin(), items.end(), [&](const auto& item) {
                        return item.icon && item.icon->key == old.icon->key;
                    })) removed.push_back({old.icon->key, {}});
                // Keep removal at the old pre-layout boundary, including when
                // resource preparation or drawing subsequently fails.
                if (owner.tray && !removed.empty()) owner.tray->SetGeometries(removed);
            }
            if (!pressedTray.empty() && std::none_of(items.begin(), items.end(), [&](const auto& item) {
                return item.icon && item.icon->key == pressedTray;
            }))
            {
                EndDragFeedback(); pressedTray.clear(); trayDragging = false;
                ReleasePointerIfCaptured();
                interaction.CancelPointer();
            }
            drawResources.RetainIcons(items);
            // Wheel preview originally selected its key after reconciliation;
            // a removed pressed icon must not resurrect stale drag feedback.
            if (scrollFrame && scrollFrame->resolvePreviewKey)
                scrollFrame->previewKey = trayDragging ? pressedTray : owner.previewDragKey;
            return previousItems;
        }
        void PrepareFocusFrame(PreparedFocusFrame& frame)
        {
            frame.ready = false;
            if (closing || painting || failed || fullscreen || !IsWindowVisible(hwnd) ||
                !owner.composition || !owner.text) return;
            auto previous = PrepareItems(false);
            const bool same = SameStatusBarContent(items, previous, height, TrayScale());
            if (same)
                for (std::size_t i = 0; i < items.size(); ++i)
                { items[i].bounds = previous[i].bounds; items[i].contentBounds = previous[i].contentBounds; }
            RECT client{};
            GetClientRect(hwnd, &client);
            if (IsRectEmpty(&client)) return;
            // The first old Paint could be a no-op; reveal/final Paint always
            // arranged again. Keep those recovery opportunities synchronously.
            const bool initialNoop = frame.preparations++ == 0 && same && !paintDirty &&
                drawResources.TextMatches(owner.text.Get(), TrayScale());
            frame.layoutReusable = retainedFrameValid;
            if (!initialNoop)
            {
                auto result = drawResources.PrepareText(owner.text.Get(), TrayScale());
                if (SUCCEEDED(result)) result = ArrangeStatusBarContent(owner.text.Get(), drawResources.format.Get(), drawResources.readoutDigitAdvance,
                    items, static_cast<UINT>(client.right), static_cast<UINT>(client.bottom), TrayScale(),
                    mergedDockHeight > 0, owner.settings.timeNotificationRightAligned, contentLayout, dockQuickSearch,
                    &frame.layoutReusable);
                if (FAILED(result)) { PaintError(result); return; }
            }
            frame.ready = true;
            // Shell consumers observe the revealed anchor before RestoreFocus.
            PublishTrayGeometry();
            SyncTooltip();
        }
        HRESULT PrepareWidgetDropFrame(std::vector<StatusBarItem>& previewItems,
            StatusBarContentLayout& previewLayout, UINT w, UINT h, bool canonicalArranged,
            StatusBarInteractionVisualState& visualState)
        {
            const float scale = TrayScale();
            const auto arrange = [&](auto& content, auto& layout) {
                return ArrangeStatusBarContent(owner.text.Get(), drawResources.format.Get(), drawResources.readoutDigitAdvance,
                    content, w, h, scale, mergedDockHeight > 0, owner.settings.timeNotificationRightAligned,
                    layout, dockQuickSearch, nullptr);
            };
            auto result = drawResources.PrepareText(owner.text.Get(), scale);
            if (FAILED(result)) return result;
            if (!canonicalArranged && FAILED(result = arrange(items, contentLayout))) return result;
            previewLayout = contentLayout;
            previewLayout.previewingOrder = true;
            previewItems = items;
            const auto& pending = widgetDropPreview->renderMapping;
            const auto drawPending = [render = pending, resolution = dpi](ID2D1DeviceContext* context, RECT bounds) {
                render(context, bounds, resolution, false);
            };
            visualState.hovered.reset();
            visualState.focused.reset();
            visualState.indicator.reset();
            if (pending && !widgetDropPreview->stackTarget.empty())
            {
                for (auto& item : previewItems)
                    if (item.widget && item.widget->id == widgetDropPreview->stackTarget)
                        item.widget->render = drawPending;
                return S_OK;
            }
            // On a fused bar a mapping must leave the other lane visible.
            const bool keepSource = pending && std::ranges::any_of(items, [&](const auto& item) {
                return item.widget && item.widget->id == widgetDropSource &&
                    IsDockWidgetPosition(item.widget->position) != IsDockWidgetPosition(widgetDropPreview->position);
            });
            const auto gapIndex = InsertStatusBarWidgetDropPreview(previewItems, *widgetDropPreview,
                keepSource ? std::wstring_view{} : std::wstring_view(widgetDropSource));
            if (pending)
            {
                // Empty IDs are layout-only gaps. Give only the temporary
                // paint list a drawable identity and keep its action disabled.
                auto& slot = *previewItems[gapIndex].widget;
                slot.id = widgetDropSource;
                slot.render = drawPending;
            }
            const auto gapKey = previewItems[gapIndex].key;
            const auto appName = widgetDropPreview->afterAppName ?
                StatusBarAppNameBeside(gapKey, *widgetDropPreview->afterAppName) :
                StatusBarAppNameAnchors{owner.settings.foregroundAppNameBefore, owner.settings.foregroundAppNameAfter};
            ApplyStatusBarAppNameOrder(previewItems, appName.before, appName.after,
                mergedDockHeight > 0 && dockQuickSearch);
            const auto gap = std::find_if(previewItems.begin(), previewItems.end(), [&](const auto& item) {
                return item.action == StatusBarAction::None && item.key == gapKey;
            });
            if (FAILED(result = arrange(previewItems, previewLayout))) return result;

            const auto position = widgetDropPreview->position;
            auto& band = position == WidgetBarPosition::StatusTrailing ? previewLayout.statusRight :
                position == WidgetBarPosition::DockTrailing ? previewLayout.dockRight : previewLayout.left;
            if (gap != previewItems.end() && band.Reveal(gap->contentBounds) &&
                FAILED(result = arrange(previewItems, previewLayout))) return result;
            if (!pending && gap != previewItems.end() && !IsRectEmpty(&gap->bounds))
                visualState.indicator = gap->bounds;
            visualState.indicatorStyle = widgetDropPreview->wholeStack
                ? StatusBarDropIndicatorStyle::WholeStack : StatusBarDropIndicatorStyle::Widget;
            return S_OK;
        }
        void Paint(bool prepareHidden = false, bool trayOnly = false, TrayScrollFrame* scrollFrame = nullptr,
            PreparedFocusFrame* focusFrame = nullptr)
        {
            wchar_t traceOwner[32]{};
            if (performance::Enabled()) swprintf_s(traceOwner, L"%llu", static_cast<unsigned long long>(identity));
            performance::Scope requestTrace("shared.status_bar", "paint.request", traceOwner);
            if (presentationPreparation.Defer()) { TraceValue("paint.deferred"); return; }
            if (preparingTrayScroll) { TraceValue("paint.preparing_scroll"); paintDirty = true; deferredTrayPaint = true; return; }
            if (closing || painting || failed || (!prepareHidden && (fullscreen || !IsWindowVisible(hwnd))) ||
                !owner.composition || !owner.text || (focusFrame && !focusFrame->ready))
            { TraceValue("paint.unavailable"); return; }
            presentationPreparation.Consume();
            TrayScrollPaintScope presentation(preparingTrayScroll, scrollFrame != nullptr);
            if (scrollFrame) deferredTrayPaint = false;
            const auto paintError = [&](HRESULT result) { presentation.Release(); this->PaintError(result); };
            auto previousItems = focusFrame ? focusFrame->before : PrepareItems(trayOnly, scrollFrame);
            if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
            const bool same = SameStatusBarContent(items, previousItems, height, TrayScale());
            if (same && !focusFrame)
                for (std::size_t i = 0; i < items.size(); ++i)
                { items[i].bounds = previousItems[i].bounds; items[i].contentBounds = previousItems[i].contentBounds; }
            const bool widgetPreview = widgetDropPreview.has_value();
            const auto interactionDamage = widgetPreview ? RECT{} :
                StatusBarInteractionDamage(items, paintedInteraction, InteractionVisual(), width, height);
            if (same && !paintDirty && !scrollFrame && !focusFrame && IsRectEmpty(&interactionDamage) &&
                drawResources.TextMatches(owner.text.Get(), TrayScale()))
            { TraceValue("paint.unchanged"); SyncTooltip(); return; }
            performance::Scope paintScope("status_bar", "content.paint");
            RECT client{};
            GetClientRect(hwnd, &client);
            if (IsRectEmpty(&client)) { TraceValue("paint.empty_client"); return; }
            const UINT w = static_cast<UINT>(client.right), h = static_cast<UINT>(client.bottom);
            const bool samePreparedFont = !focusFrame || (focusFrame->surfaceReusable &&
                focusFrame->factory == drawResources.factory && focusFrame->fontSelection == drawResources.fontSelection &&
                focusFrame->fontRevision == drawResources.fontRevision && focusFrame->fontBuilds == drawResources.fontBuilds &&
                focusFrame->scale == drawResources.scale && focusFrame->layoutReusable);
            const auto backgroundKey = reinterpret_cast<std::uintptr_t>(this);
            const bool partialCandidate = !widgetPreview && samePreparedFont &&
                partialHoverUpdates && !paintDirty && !backgroundDirty && !appearanceDirty &&
                surface && backgroundSurface && width == w && height == h &&
                drawResources.FrameTextMatches(owner.text.Get(), TrayScale(), retainedTextGeneration) &&
                retainedFrameValid && retainedPalette;
            std::optional<StatusBarPalette> updatePalette;
            if (partialCandidate)
                updatePalette = StatusBarPalette{HighContrast(), SystemColor(COLOR_WINDOW), SystemColor(COLOR_WINDOWTEXT),
                    SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT)};
            const bool retainedResources = partialCandidate && SameStatusBarPalette(*retainedPalette, *updatePalette);
            bool reusableContent = retainedResources &&
                (focusFrame ? RetainStatusBarPreparedLayout(items, previousItems, focusFrame->scroll, contentLayout.tray,
                    mergedDockHeight > 0, focusFrame->layoutReusable) :
                    same || RestoreStatusBarContentLayout(items, previousItems, mergedDockHeight > 0, retainedFrameValid));
            std::optional<RECT> previousTrayViewport;
            std::vector<RECT> bandReflowDamage;
            if (!reusableContent && retainedResources && !scrollFrame && !focusFrame)
            {
                // Remeasure changed labels against the retained font snapshot.
                // The affected regions can still be redrawn on the same surface.
                auto arrangedLayout = contentLayout;
                bool arranged = false;
                const auto result = ArrangeStatusBarContent(owner.text.Get(), drawResources.format.Get(), drawResources.readoutDigitAdvance, items,
                    w, h, TrayScale(), mergedDockHeight > 0, owner.settings.timeNotificationRightAligned,
                    arrangedLayout, dockQuickSearch, &arranged);
                if (SUCCEEDED(result) && arranged)
                {
                    previousTrayViewport = contentLayout.tray.viewport;
                    for (const auto band : {&StatusBarContentLayout::left, &StatusBarContentLayout::tray,
                        &StatusBarContentLayout::statusRight, &StatusBarContentLayout::dockRight})
                    {
                        const auto& before = contentLayout.*band;
                        const auto& after = arrangedLayout.*band;
                        if (EqualRect(&before.viewport, &after.viewport) && before.offset == after.offset &&
                            before.Maximum() == after.Maximum()) continue;
                        RECT region{};
                        UnionRect(&region, &before.viewport, &after.viewport);
                        AddStatusBarInteractionDamage(bandReflowDamage, region);
                    }
                    contentLayout = std::move(arrangedLayout);
                    reusableContent = true;
                }
            }
            if (reusableContent && (scrollFrame || focusFrame || !same || !IsRectEmpty(&interactionDamage)) &&
                (!scrollFrame || UpdateStatusBarTrayScrollLayout(items, scrollFrame->previousOffset, contentLayout.tray, retainedFrameValid)))
            {
                // Hidden pixel/tooltip changes still replace metadata, but do
                // not begin or commit a surface update.
                std::vector<RECT> damage;
                if (!scrollFrame)
                {
                    damage = StatusBarContentDamage(items, previousItems, w, h, TrayScale(), contentLayout.tray,
                        {}, previousTrayViewport);
                    for (const auto& feedback : StatusBarInteractionDamageRegions(items, paintedInteraction, InteractionVisual(), w, h))
                        AddStatusBarInteractionDamage(damage, feedback);
                    for (const auto& region : bandReflowDamage)
                        AddStatusBarInteractionDamage(damage, region);
                    if (focusFrame && focusFrame->scroll.offset != contentLayout.tray.offset)
                        AddStatusBarInteractionDamage(damage, contentLayout.tray.viewport);
                    if (damage.empty())
                    {
                        if (previousTrayViewport) PublishTrayGeometry();
                        TraceValue("paint.empty_damage");
                        SyncTooltip();
                        return;
                    }
                }
                paintDirty = true;
                PublishTrayGeometry();
                if (scrollFrame && !scrollFrame->previewKey.empty())
                { scrollFrame->previewUpdated = true; owner.PreviewDrop(scrollFrame->previewKey, scrollFrame->previewPoint, this); }
                if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
                if (scrollFrame)
                {
                    auto scrollDamage = StatusBarTrayScrollDamage(items, scrollFrame->previousHover, contentLayout.tray.viewport,
                        scrollFrame->previousIndicator, dropIndicator, w, h);
                    const auto feedback = StatusBarInteractionDamage(items, paintedInteraction, InteractionVisual(), w, h);
                    UnionRect(&scrollDamage, &scrollDamage, &feedback);
                    damage = StatusBarContentDamage(items, previousItems, w, h, TrayScale(), contentLayout.tray, scrollDamage);
                }
                painting = true;
                const auto drawnInteraction = InteractionVisual();
                const auto result = PaintSceneUpdates(damage, *updatePalette, drawnInteraction);
                TraceValue(SUCCEEDED(result) ? "draw.partial.success" : "draw.partial.failure");
                if (SUCCEEDED(result) && previousTrayViewport)
                    TraceValue(trayOnly ? "draw.tray_layout.partial" : "draw.content_layout.partial");
                painting = false;
                if (SUCCEEDED(result) && ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
                if (result == E_INVALIDARG)
                { partialHoverUpdates = false; presentation.Release(); Paint(prepareHidden, trayOnly, scrollFrame, focusFrame); return; }
                if (FAILED(result)) { paintError(result); return; }
                const auto commit = CommitWithTrace();
                if (FAILED(commit)) paintError(commit);
                else
                {
                    if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
                    paintDirty = false; lastPaintError = S_OK;
                    paintedInteraction = drawnInteraction;
                    if (scrollFrame) scrollFrame->presented = true;
                    presentation.Release(); SyncTooltip();
                }
                return;
            }
            if (!target) { const auto hr=owner.composition->CreateTargetForHwnd(hwnd,FALSE,&target);if(FAILED(hr)){paintError(hr);return;} }
            if (!visual)
            {
                auto hr=owner.composition->CreateVisual(&visual);
                if (SUCCEEDED(hr)) hr=owner.composition->CreateVisual(&contentVisual);
                if (SUCCEEDED(hr)) hr=visual->AddVisual(contentVisual.Get(),TRUE,nullptr);
                if (SUCCEEDED(hr)) hr=target->SetRoot(visual.Get());
                if (FAILED(hr)) { visual.Reset();contentVisual.Reset();paintError(hr);return; }
            }
            if (!surface || width != w || height != h)
            {
                surface.Reset();
                const auto hr=owner.composition->CreateSurface(w,h,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_ALPHA_MODE_PREMULTIPLIED,&surface);
                if(FAILED(hr)){paintError(hr);return;}
                width = w; height = h;
                backgroundDirty = true;
            }
            const auto& a = appearance;
            const bool hc = HighContrast();
            if (backgroundDirty)
            {
                backgroundSurface.Reset();
                const auto hr=owner.composition->CreateSurface(w,h,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_ALPHA_MODE_PREMULTIPLIED,&backgroundSurface);
                if(FAILED(hr)){paintError(hr);return;}
                POINT origin{};
                ComPtr<ID2D1DeviceContext> background;
                const auto beginBackground = backgroundSurface->BeginDraw(nullptr, IID_PPV_ARGS(&background), &origin);
                TraceValue(SUCCEEDED(beginBackground) ? "surface.begin.success" : "surface.begin.failure");
                if (FAILED(beginBackground)) { paintError(beginBackground); return; }
                background->SetDpi(96, 96);
                background->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x), static_cast<float>(origin.y)));
                background->Clear(D2D1::ColorF(0, 0.f));
                DesktopBackdropCompositor::SrgbSceneRecording scene(background.Get());
                DrawBackgroundScene(background.Get(), client);
                const auto recorded = scene.Finish();
                const bool prepared = SUCCEEDED(recorded) && backdrop.PublishSrgbScene(
                    hwnd, backgroundKey, client, background.Get(), origin, scene.Scene());
                background.Reset();
                const auto drawn = backgroundSurface->EndDraw();
                TraceValue(SUCCEEDED(drawn) ? "surface.end.success" : "surface.end.failure");
                if (!prepared || FAILED(drawn)) { paintError(FAILED(drawn) ? drawn : E_FAIL); return; }
                backgroundDirty = false;
            }
            if (scrollFrame && !focusFrame)
            {
                auto arranged = drawResources.PrepareText(owner.text.Get(), TrayScale());
                if (SUCCEEDED(arranged)) arranged = ArrangeStatusBarContent(owner.text.Get(), drawResources.format.Get(), drawResources.readoutDigitAdvance,
                    items, w, h, TrayScale(), mergedDockHeight > 0, owner.settings.timeNotificationRightAligned,
                    contentLayout, dockQuickSearch, &retainedFrameValid);
                if (FAILED(arranged)) { paintError(arranged); return; }
                PublishTrayGeometry();
                // Preview may paint another monitor; no surface draw is active.
                if (!scrollFrame->previewKey.empty())
                { scrollFrame->previewUpdated = true; owner.PreviewDrop(scrollFrame->previewKey, scrollFrame->previewPoint, this); }
                if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
            }
            auto drawnInteraction = InteractionVisual();
            std::vector<StatusBarItem> previewItems;
            StatusBarContentLayout previewLayout;
            if (widgetPreview)
            {
                const auto arranged = PrepareWidgetDropFrame(previewItems, previewLayout, w, h,
                    scrollFrame || focusFrame, drawnInteraction);
                if (FAILED(arranged)) { paintError(arranged); return; }
            }
            POINT offset{};
            ComPtr<ID2D1DeviceContext> context;
            const auto begin = surface->BeginDraw(nullptr, IID_PPV_ARGS(&context), &offset);
            TraceValue(SUCCEEDED(begin) ? "surface.begin.success" : "surface.begin.failure");
            if (FAILED(begin)) { paintError(begin); return; }
            painting = true;
            context->SetDpi(96, 96);
            context->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y)));
            context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            context->Clear(D2D1::ColorF(0, 0.f));
            DesktopBackdropCompositor::SrgbSceneRecording scene(context.Get());
            const StatusBarPalette palette{hc, SystemColor(COLOR_WINDOW), SystemColor(COLOR_WINDOWTEXT),
                SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT)};
            if (widgetPreview) retainedFrameValid = false;
            else if (focusFrame) retainedFrameValid = focusFrame->layoutReusable;
            const auto placementKey = OrderPlacementKey();
            const auto contentResult = DrawStatusBarContent(context.Get(), owner.text.Get(),
                widgetPreview ? previewItems : items, w, h,
                dpi / 96.f * (mergedDockHeight ? 1.f : monitorLayout.scale), a, palette, drawnInteraction.hovered,
                drawnInteraction.focused.has_value(), drawnInteraction.focused.value_or(0),
                mergedDockHeight > 0, owner.settings.timeNotificationRightAligned,
                widgetPreview ? &previewLayout : &contentLayout,
                dockQuickSearch, widgetPreview || scrollFrame || focusFrame ? &client : nullptr, &drawResources,
                widgetPreview || scrollFrame != nullptr || focusFrame != nullptr,
                widgetPreview ? nullptr : &retainedFrameValid, placementKey);
            if (!placementKey.empty()) drawnInteraction = InteractionVisual();
            DrawStatusBarDropIndicator(context.Get(), drawnInteraction.indicator, a, palette, dpi,
                drawnInteraction.indicatorStyle);
            DrawWidgetDropGuides(context.Get(), palette);
            if (!scrollFrame && !focusFrame) PublishTrayGeometry();
            const auto recorded = scene.Finish();
            const bool prepared = SUCCEEDED(contentResult) && SUCCEEDED(recorded) && backdrop.PublishSrgbScene(
                hwnd, SceneContentKey(), client, context.Get(), offset, scene.Scene());
            context.Reset();
            const auto surfaceResult = surface->EndDraw();
            TraceValue(SUCCEEDED(surfaceResult) ? "surface.end.success" : "surface.end.failure");
            const auto result = FAILED(contentResult) ? contentResult : !prepared ? E_FAIL : surfaceResult;
            TraceValue(SUCCEEDED(result) ? "draw.full.success" : "draw.full.failure");
            if (SUCCEEDED(result))
                performance::Value("status_bar", "full_update_pixels", {}, static_cast<double>(w) * h);
            painting = false;
            if (SUCCEEDED(result))
            {
                if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
                const std::array sceneOrder{backgroundKey, SceneContentKey()};
                backdrop.SetSrgbContentOrder(sceneOrder);
                auto attached = visual->SetContent(backgroundSurface.Get());
                if (SUCCEEDED(attached))
                    attached = contentVisual->SetContent(surface.Get());
                if (FAILED(attached)) { paintError(attached); return; }
                ApplyDockPose(mergedPresentation);
                const auto commit = CommitWithTrace();
                if (FAILED(commit)) paintError(commit);
                else
                {
                    if (ReplayTrayScrollPaint(prepareHidden, trayOnly, scrollFrame, presentation)) return;
                    paintDirty = false; lastPaintError = S_OK;
                    retainedPalette = palette;
                    retainedTextGeneration = drawResources.fontBuilds;
                    paintedInteraction = drawnInteraction;
                    if (scrollFrame) scrollFrame->presented = true;
                    presentation.Release(); SyncTooltip();
                }
            }
            else paintError(result);
        }
        std::uintptr_t SceneContentKey() const noexcept
        {
            return reinterpret_cast<std::uintptr_t>(std::addressof(contentVisual));
        }

        void DrawWidgetDropGuides(ID2D1DeviceContext* context, const StatusBarPalette& palette,
            const RECT* dirty = nullptr) const
        {
            if (!owner.widgetDropGuides) return;
            RECT client{};
            if (!GetClientRect(hwnd, &client)) return;
            const auto guides = StatusBarWidgetDropGuides(items, contentLayout, client, TrayScale(),
                owner.widgetDropGuides, mergedDockHeight > 0);
            if (dirty) context->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(dirty->left),
                static_cast<float>(dirty->top), static_cast<float>(dirty->right),
                static_cast<float>(dirty->bottom)), D2D1_ANTIALIAS_MODE_ALIASED);
            DrawBarWidgetDropGuides(context, guides, dpi,
                palette.highContrast ? palette.highlight : kBarWidgetPlacementStroke,
                palette.highContrast ? palette.highlight : kBarWholeStackStroke);
            if (dirty) context->PopAxisAlignedClip();
        }

        HRESULT PaintSceneUpdates(std::span<const RECT> damage, const StatusBarPalette& palette,
            const StatusBarInteractionVisualState& drawnInteraction)
        {
            RECT dragDamage{};
            if (orderPress && orderPress->dragging && damage.size() > 1)
            {
                for (const auto& region : damage) UnionRect(&dragDamage, &dragDamage, &region);
                damage = {&dragDamage, 1};
            }
            double pixels = 0;
            for (const auto& region : damage)
            {
                const auto result = backdrop.UpdateSrgbScene(SceneContentKey(), region,
                    [&](ID2D1DeviceContext* context, POINT offset) {
                        const HRESULT drawResult = DrawStatusBarContentRegion(context, offset, owner.text.Get(), items, region,
                            width, height, TrayScale(), appearance, palette, drawnInteraction.hovered,
                            drawnInteraction.focused.has_value(), drawnInteraction.focused.value_or(0),
                            mergedDockHeight > 0, contentLayout, drawnInteraction.indicator, dpi,
                            &drawResources, &retainedFrameValid, true, drawnInteraction.indicatorStyle, OrderPlacementKey());
                        if (SUCCEEDED(drawResult)) DrawWidgetDropGuides(context, palette, &region);
                        return drawResult;
                    });
                if (FAILED(result)) return result;
                pixels += static_cast<double>(region.right - region.left) * (region.bottom - region.top);
            }
            performance::Value("status_bar", "partial_update_pixels", {}, pixels);
            return S_OK;
        }
        void PaintWidgetFrame(std::wstring_view widgetId, RECT localDamage, bool dock)
        {
            if (closing || failed || fullscreen || widgetDropPreview || !IsWindowVisible(hwnd) ||
                !owner.composition || !owner.text) return;
            if (presentationPreparation.Defer() || painting || preparingTrayScroll)
            {
                paintDirty = true;
                if (preparingTrayScroll) deferredTrayPaint = true;
                return;
            }
            presentationPreparation.Consume();
            RECT client{};
            GetClientRect(hwnd, &client);
            const StatusBarPalette palette{HighContrast(), SystemColor(COLOR_WINDOW), SystemColor(COLOR_WINDOWTEXT),
                SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT)};
            if (partialHoverUpdates && ReusableInteractionFrame(client, palette))
            {
                const auto item = std::find_if(items.begin(), items.end(), [&](const auto& candidate) {
                    return candidate.widget && candidate.widget->id == widgetId &&
                        IsDockWidgetPosition(candidate.widget->position) == dock;
                });
                if (item == items.end() || IsRectEmpty(&item->bounds)) return;
                // The renderer receives the unclipped cell origin. Bounds retain
                // only the part visible in the scrolled Dock band.
                const RECT& cell = IsRectEmpty(&item->contentBounds) ? item->bounds : item->contentBounds;
                OffsetRect(&localDamage, cell.left, cell.top);
                RECT damage{};
                if (!IntersectRect(&damage, &localDamage, &item->bounds)) return;
                performance::Scope frameScope("status_bar", dock ? "dock_widget_frame.paint" : "widget_frame.paint");
                painting = true;
                const auto result = PaintSceneUpdates({&damage, 1}, palette, paintedInteraction);
                painting = false;
                if (result != E_INVALIDARG)
                {
                    const auto published = FAILED(result) ? result : CommitWithTrace();
                    if (FAILED(published)) PaintError(published);
                    return;
                }
                partialHoverUpdates = false;
            }
            // A full recovery paint must also draw frames whose content revision stayed the same.
            paintDirty = true;
            Paint(false, true);
        }
        void PaintHover()
        {
            if (widgetDropPreview) return;
            if (presentationPreparation.Defer()) return;
            if (preparingTrayScroll) { paintDirty = true; deferredTrayPaint = true; return; }
            if (closing || painting || failed || fullscreen || !IsWindowVisible(hwnd) ||
                !owner.composition || !owner.text) return;
            presentationPreparation.Consume();
            RECT client{};
            GetClientRect(hwnd, &client);
            const StatusBarPalette palette{HighContrast(), SystemColor(COLOR_WINDOW), SystemColor(COLOR_WINDOWTEXT),
                SystemColor(COLOR_HIGHLIGHT), SystemColor(COLOR_HIGHLIGHTTEXT)};
            if (!partialHoverUpdates || !ReusableInteractionFrame(client, palette))
            { paintDirty = true; Paint(); return; }
            const auto drawnInteraction = InteractionVisual();
            const auto damage = StatusBarInteractionDamageRegions(items, paintedInteraction, drawnInteraction, width, height);
            if (damage.empty())
            { SyncTooltip(); return; }
            performance::Scope hoverScope("status_bar", "hover.paint");
            if (performance::Enabled())
            {
                std::uint64_t pixels = 0;
                for (const auto& region : damage)
                    pixels += static_cast<std::uint64_t>(region.right - region.left) * (region.bottom - region.top);
                performance::Value("status_bar", "hover.update_pixels", {}, static_cast<double>(pixels));
            }
            painting = true;
            const auto result = PaintSceneUpdates(damage, palette, drawnInteraction);
            TraceValue(SUCCEEDED(result) ? "draw.partial.success" : "draw.partial.failure");
            painting = false;
            // A backend rejecting incremental draws retains the existing full
            // frame path. Do not retry an unsupported update on every move.
            if (result == E_INVALIDARG)
            { partialHoverUpdates = false; paintDirty = true; Paint(); return; }
            if (FAILED(result)) { PaintError(result); return; }
            const auto commit = CommitWithTrace();
            if (FAILED(commit)) PaintError(commit);
            else { paintedInteraction = drawnInteraction; SyncTooltip(); }
        }
        void PaintError(HRESULT result)
        {
            if (lastPaintError != result)
            {
                wchar_t message[160]{};
                swprintf_s(message, L"StatusBar drawing failed hwnd=%p HRESULT=0x%08X", hwnd, static_cast<unsigned>(result));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message, DiagnosticLogLevel::Warning);
                lastPaintError = result;
            }
            paintDirty = true;
            retainedFrameValid = false;
            retainedPalette.reset();
            retainedTextGeneration = 0;
            surface.Reset();
            drawResources.Reset();
            if (owner.graphicsFailure) owner.graphicsFailure(result);
        }
        bool CancelTrayMenu()
        {
            const bool armed = trayMenu.tracker.Armed();
            trayMenu.Reset(); trayMenuKey.clear();
            if (hwnd) KillTimer(hwnd, kTrayMenuTimer);
            return armed;
        }
        bool ArmTrayMenu(const std::string& key)
        {
            if (!owner.tray) return CancelTrayMenu();
            const auto snapshot = owner.tray->Current();
            for (const auto& icon : snapshot.icons)
            {
                if (icon.key != key || (icon.state & NIS_HIDDEN)) continue;
                const HWND callback = reinterpret_cast<HWND>(icon.identity.window);
                // Down/up are one gesture: keep any already-observed menu owner.
                if (trayMenu.tracker.Armed() && trayMenuKey == key && trayMenu.target == callback &&
                    trayMenu.process == icon.identity.process && trayMenu.BelongsToTarget(callback) &&
                    GetWindowThreadProcessId(callback, nullptr) == trayMenu.targetThread) return false;
                const bool changed = CancelTrayMenu();
                // NOACTIVATE leaves the previous foreground in place while the
                // asynchronous callback starts. It is only the bounded discovery
                // origin; the real focus-return ticket still targets this bar.
                const HWND foreground = GetForegroundWindow();
                trayMenu.Arm(callback, icon.identity.process, foreground ? foreground : hwnd, hwnd);
                if (trayMenu.tracker.Armed())
                {
                    trayMenuKey = key;
                    SetTimer(hwnd, kTrayMenuTimer, 50, nullptr);
                    return true;
                }
                return changed;
            }
            return CancelTrayMenu();
        }
        bool ActiveTrayMenu()
        {
            // Called by dockStateProvider: never notify/reenter its owner here.
            if (!trayMenu.tracker.Armed()) return false;
            if (!InputAvailable() || !owner.tray || !FindStatusBarTrayFocus(items, trayMenuKey))
            { CancelTrayMenu(); return false; }
            return trayMenu.Active(GetForegroundWindow(), owner.tray->MenuPopups(trayMenu.target));
        }
        void PollTrayMenu()
        {
            const bool armed = trayMenu.tracker.Armed();
            ActiveTrayMenu();
            if (!trayMenu.tracker.Armed() || trayMenu.tracker.ObservedMenu())
                KillTimer(hwnd, kTrayMenuTimer);
            // Discovery polling stops after observation. Existing foreground and
            // clock dispatch, plus the Dock's policy queries, track menu closure.
            if (armed && !trayMenu.tracker.Armed() && owner.dockChanged) owner.dockChanged(false);
        }
        void ActivateTray(const std::string& key, tray::Activation action, POINT point, bool leftClick = false,
            std::optional<tray::Identity> expectedIdentity = {})
        {
            if (!owner.tray || private_pointer::IsDispatchingVirtualInput()) return;
            // The app callback may synchronously open a foreign menu loop.
            // Cancel the current tooltip before dispatch, then keep it hidden
            // throughout this gesture's discovery/retention session.
            tooltip.Hide();
            if (action == tray::Activation::RightDown || action == tray::Activation::RightUp ||
                action == tray::Activation::ContextKeyboard)
            {
                // A context menu can have the same window styles as a hover
                // card. Let the menu session own its positioning.
                trayHoverPopup.Reset();
                trayHoverCovered = false;
            }
            bool changed = ArmTrayMenu(key);
            bool accepted = false;
            const tray::FocusOrigin origin{hwnd, hwnd, monitorLayout.position == DockPosition::Bottom};
            if (leftClick) accepted = owner.tray->Activate(key, tray::Activation::LeftDown, point, origin);
            accepted = owner.tray->Activate(key, action, point, origin, {}, expectedIdentity) || accepted;
            if (!accepted) changed = CancelTrayMenu() || changed;
            if (changed && owner.dockChanged) owner.dockChanged(false);
        }
        void DismissSurfaces()
        {
            UpdateInteraction([&] {
                CancelOrderPress();
                EndDragFeedback(); pressedTray.clear(); trayDragging = false;
                ReleasePointerIfCaptured();
                CancelTrayMenu();
                if (owner.tray) owner.tray->CancelFocusReturn();
                keyboardFocusVisible = false;
                ClearHover(); interaction.CancelPointer();
            });
            const auto onActivated = owner.activate;
            if (InputAvailable() && onActivated)
                onActivated(StatusBarAction::Dismiss, hwnd, placedBounds);
        }
        bool RouteWidgetPointer(UINT message, WPARAM keys, POINT point, std::optional<std::size_t> index)
        {
            const auto callback = owner.widgetPointer;
            if (!callback) return false;
            std::wstring id;
            RECT anchor{}, visibleBounds{};
            if (index && *index < items.size())
            {
                const auto& item = items[*index];
                if (item.widget)
                {
                    id = item.widget->id;
                    anchor = IsRectEmpty(&item.contentBounds) ? item.bounds : item.contentBounds;
                    visibleBounds = item.bounds;
                    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
                    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&visibleBounds), 2);
                }
            }
            if (id.empty() && (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK ||
                message == WM_MBUTTONDOWN || message == WM_RBUTTONUP || message == WM_KEYDOWN))
                return false;
            ClientToScreen(hwnd, &point);
            return callback(hwnd, message, keys, point, id, anchor, visibleBounds);
        }
        bool FinishWidgetPress(UINT message, WPARAM keys, POINT point, std::optional<std::size_t> hit)
        {
            if (!std::exchange(widgetPress, 0u)) return false;
            KillTimer(hwnd, kOrderDragTimer);
            interaction.CancelPointer();
            releasingClickCapture = message == WM_LBUTTONUP || message == WM_MBUTTONUP;
            if (!releasingClickCapture) ClearHover();
            const bool handled = RouteWidgetPointer(message, keys, point, hit);
            releasingClickCapture = false;
            if (barWidgetHovered) SyncTooltip();
            return handled;
        }
        bool CancelWidgetPress(UINT message)
        {
            return FinishWidgetPress(message, 0, widgetPressPoint, {});
        }
        static int PressVirtualKey(UINT button)
        {
            return button == MK_MBUTTON ? VK_MBUTTON : (GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON);
        }
        void MoveWidgetPress(WPARAM keys, POINT point, bool fromMouseMessage = false)
        {
            // A delayed move can follow a newer cursor sample from the capture
            // timer. Use the latest pointer while this press is still held.
            if (fromMouseMessage && private_pointer::AsyncKeyState(PressVirtualKey(widgetPress)) < 0)
            {
                POINT current{};
                if (private_pointer::CursorPosition(&current) && ScreenToClient(hwnd, &current))
                    point = current;
            }
            if (point.x == widgetPressPoint.x && point.y == widgetPressPoint.y) return;
            widgetPressPoint = point;
            performance::Scope trace("status_bar", "widget_drag.update");
            RouteWidgetPointer(WM_MOUSEMOVE, keys, point, {});
            if (barWidgetHovered) SyncTooltip();
        }
        void TickWidgetPress()
        {
            if (!InputAvailable() || private_pointer::Capture() != hwnd)
            {
                CancelWidgetPress(WM_CANCELMODE);
                return;
            }
            POINT point{};
            if (!private_pointer::CursorPosition(&point) || !ScreenToClient(hwnd, &point)) return;
            const bool middle = widgetPress == MK_MBUTTON;
            if (private_pointer::AsyncKeyState(PressVirtualKey(widgetPress)) < 0) MoveWidgetPress(widgetPress, point);
            else if (!(HIWORD(GetQueueStatus(QS_MOUSEBUTTON)) & QS_MOUSEBUTTON))
                FinishWidgetPress(middle ? WM_MBUTTONUP : WM_LBUTTONUP, 0, point, HitTestStatusBarItems(items, point));
        }
        void ActivateItem(std::optional<std::size_t> index, bool context = false, bool keyboardContext = false)
        {
            if (index && *index < items.size() && items[*index].gameModeMasked) return;
            if (!InputAvailable()) return;
            modern_menu::KeyboardContextMenu keyTips(keyboardContext);
            if (!index && keyboardContext)
            {
                const auto onActivated = owner.activate;
                if (onActivated) onActivated(StatusBarAction::Menu, hwnd, placedBounds);
                return;
            }
            if (index && *index < items.size() && items[*index].widget)
            {
                const auto bounds = items[*index].bounds;
                if (!IsRectEmpty(&bounds))
                    RouteWidgetPointer(context ? WM_RBUTTONUP : WM_KEYDOWN, context ? 0 : VK_RETURN,
                        {(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2}, index);
                return;
            }
            const auto invocation = ResolveStatusBarInvocation(items, index, context);
            if (!invocation || !owner.activate) return;
            RECT anchor = invocation->bounds;
            if (mergedDockHeight && !invocation->isTray)
            { anchor.top = 0; anchor.bottom = static_cast<LONG>(height); }
            MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
            if (invocation->isTray)
            {
                if (owner.tray)
                {
                    owner.tray->SetGeometry(invocation->trayKey, anchor);
                    ActivateTray(invocation->trayKey, invocation->trayAction, {anchor.left, anchor.top});
                }
                return;
            }
            UpdateInteraction([&] {
                CancelTrayMenu();
                if (owner.tray) owner.tray->CancelFocusReturn();
                POINT point{};
                // The picker owns the selection once invoked. A stationary
                // pointer must not leave the previous profile over its slide.
                if (context || invocation->action == StatusBarAction::InputMethodPanel ||
                    IsStatusBarContextMenuAction(invocation->action) ||
                    !private_pointer::CursorPosition(&point) || !ScreenToClient(hwnd, &point))
                    ClearHover();
                else ClearHoverOutsideTarget(point);
            });
            auto onActivated = owner.activate;
            onActivated(invocation->action, hwnd, anchor);
        }
        void ShowKeyboardFocus()
        {
            TrayScrollFrame frame{contentLayout.tray.offset, interaction.hovered, dropIndicator};
            bool canceledMenu = false, leftMoved = false;
            presentationPreparation.Run([&] {
                if (owner.tray) owner.tray->CancelFocusReturn();
                const auto focused = interaction.focused;
                if (focused && *focused < items.size())
                {
                    const auto& item = items[*focused];
                    if (item.icon) contentLayout.tray.Reveal(item.contentBounds);
                    else if (item.widget && IsTrailingWidgetPosition(item.widget->position))
                    {
                        auto& scroll = IsDockWidgetPosition(item.widget->position)
                            ? contentLayout.dockRight : contentLayout.statusRight;
                        leftMoved = scroll.Reveal(item.contentBounds);
                    }
                    else leftMoved = contentLayout.left.Reveal(item.contentBounds);
                }
                const bool sameTray = focused && *focused < items.size() && items[*focused].icon &&
                    items[*focused].icon->key == trayMenuKey;
                canceledMenu = !sameTray && CancelTrayMenu();
                keyboardFocusVisible = true;
                ClearHover();
            });
            if (leftMoved) { paintDirty = true; Paint(); }
            else if (frame.previousOffset != contentLayout.tray.offset) Paint(false, false, &frame);
            else PaintInteraction();
            if (canceledMenu && owner.dockChanged) owner.dockChanged(false);
        }
        void BeginOrderPress(const StatusBarItem& item, POINT point, UINT button, bool doubleClick = false)
        {
            if (doubleClick && item.action == StatusBarAction::TaskView) return;
            auto kind = OrderKind::Metric;
            if (IsStatusBarLeadingButton(item) && owner.leftOrderChanged) kind = OrderKind::Button;
            else if (item.left && item.action == StatusBarAction::MenuForegroundAppName && owner.appNameOrderChanged)
                kind = OrderKind::AppName;
            else if (!IsStatusBarMetric(item.action) || !owner.metricOrderChanged) return;
            OrderPress press{item.key, point, kind, button, {}, {}, {}};
            private_pointer::SetPointerCapture(hwnd);
            if (private_pointer::Capture() != hwnd) return;
            orderPress = std::move(press);
            // A no-activate window may stop receiving mouse messages outside
            // the bar even while it owns capture.
            SetTimer(hwnd, kOrderDragTimer, 16, nullptr);
        }
        void ReleasePointerIfCaptured()
        {
            if (private_pointer::Capture() == hwnd) private_pointer::ReleasePointerCapture();
        }
        void CancelOrderPress()
        {
            if (!orderPress) return;
            KillTimer(hwnd, kOrderDragTimer);
            const bool dragging = orderPress->dragging;
            const bool hideHint = orderPress->hintPoint.has_value();
            orderPress.reset();
            if (hideHint && owner.orderDragHint) owner.orderDragHint(std::nullopt, false);
            if (dragging)
            {
                owner.SetMetricOrderReveal(false, this);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        bool StartOrderDrag(POINT point)
        {
            auto& press = *orderPress;
            if (press.dragging) return true;
            const LONG threshold = MulDiv(8, static_cast<int>(dpi), 96);
            if (std::abs(point.x - press.start.x) < threshold && std::abs(point.y - press.start.y) < threshold) return false;
            press.dragging = true;
            ClearHover();
            interaction.CancelPointer();
            keyboardFocusVisible = false;
            return true;
        }
        bool UpdateOrderDragAnchors(bool starting, LONG& offset)
        {
            const bool scopeChanged = owner.SetMetricOrderReveal(private_pointer::AsyncKeyState(VK_SPACE) < 0, this);
            if (!starting && !scopeChanged) return false;

            auto& press = *orderPress;
            press.slots.clear();
            const auto capture = [&](const std::vector<StatusBarItem>& arranged) {
                for (const auto& item : arranged)
                {
                    if (IsRectEmpty(&item.contentBounds)) continue;
                    const bool appName = IsStatusBarLeadingAppName(item);
                    const bool eligible = press.kind == OrderKind::AppName
                        ? item.key == press.key || IsStatusBarAppNameOrderAnchor(item)
                        : appName ? StatusBarAppNameBordersOrderLane(arranged,
                            static_cast<std::size_t>(&item - arranged.data()), press.kind == OrderKind::Button)
                        : press.kind == OrderKind::Button ? IsStatusBarLeadingOrderItem(item) : IsStatusBarMetricOrderItem(item);
                    if (eligible)
                        press.slots.push_back({item.key,
                            item.contentBounds.left + (item.contentBounds.right - item.contentBounds.left) / 2 + offset});
                }
            };
            if (!scopeChanged)
            {
                capture(items);
                return true;
            }

            // Measure the current scope in saved order without displaying an intermediate frame.
            // Reordered previews must not move the anchor thresholds under a stationary pointer.
            RECT client{};
            if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) || !owner.text) return true;
            const float scale = TrayScale();
            if (FAILED(drawResources.PrepareText(owner.text.Get(), scale))) return true;
            auto baseline = BuildItems(true);
            auto layout = contentLayout;
            layout.previewingOrder = false;
            if (FAILED(ArrangeStatusBarContent(owner.text.Get(), drawResources.format.Get(),
                drawResources.readoutDigitAdvance, baseline, static_cast<UINT>(client.right),
                static_cast<UINT>(client.bottom), scale, mergedDockHeight > 0,
                owner.settings.timeNotificationRightAligned, layout, dockQuickSearch))) return true;
            offset = layout.left.offset;
            capture(baseline);
            return true;
        }
        void MoveOrderPress(POINT point, bool showCursor)
        {
            const bool starting = !orderPress->dragging;
            if (!StartOrderDrag(point))
            {
                ClearHoverOutsideTarget(point);
                return;
            }
            auto& press = *orderPress;
            if (showCursor) private_pointer::Cursor(LoadCursorW(nullptr, IDC_SIZEALL));
            LONG offset = contentLayout.left.offset;
            const bool anchorsChanged = UpdateOrderDragAnchors(starting, offset);
            if (press.kind == OrderKind::Metric && owner.orderDragHint)
            {
                POINT screen = point;
                if (ClientToScreen(hwnd, &screen) && (anchorsChanged || !press.hintPoint ||
                    press.hintPoint->x != screen.x || press.hintPoint->y != screen.y))
                {
                    press.hintPoint = screen;
                    owner.orderDragHint(screen, owner.metricOrderRevealActive);
                }
            }
            const LONG contentX = point.x + offset;
            if (!anchorsChanged && press.lastPreviewX == contentX) return;
            press.lastPreviewX = contentX;
            if (press.kind == OrderKind::AppName)
            {
                auto preview = PreviewStatusBarAppNameOrder(press.slots, press.key, contentX);
                if (anchorsChanged || preview != press.previewAppName)
                {
                    press.previewAppName = std::move(preview);
                    PaintInteraction();
                }
            }
            else
            {
                const auto& saved = press.kind == OrderKind::Button ? owner.settings.leftOrder : owner.settings.metricOrder;
                auto preview = PreviewStatusBarMetricOrder(saved, press.slots, press.key, contentX);
                if (anchorsChanged || preview != press.previewOrder)
                {
                    press.previewOrder = std::move(preview);
                    PaintInteraction();
                }
            }
        }
        void FinishOrderPress(POINT point)
        {
            const bool starting = !orderPress->dragging;
            const bool dragging = StartOrderDrag(point);
            if (!orderPress) return;
            LONG offset = contentLayout.left.offset;
            if (dragging) UpdateOrderDragAnchors(starting, offset);
            const LONG contentX = point.x + offset;
            const auto press = std::move(*orderPress);
            CancelOrderPress();
            if (!dragging) ClearHoverOutsideTarget(point);
            const bool clicked = press.button == MK_LBUTTON && !dragging && interaction.Release(items, point, false).accepted;
            UpdateInteraction([&] {
                keyboardFocusVisible = false;
                if (dragging && press.kind == OrderKind::AppName)
                {
                    if (auto placement = PreviewStatusBarAppNameOrder(press.slots, press.key, contentX))
                        owner.CommitAppNameOrder(std::move(*placement));
                }
                else if (dragging)
                {
                    const bool buttons = press.kind == OrderKind::Button;
                    const auto& saved = buttons ? owner.settings.leftOrder : owner.settings.metricOrder;
                    if (auto order = PreviewStatusBarMetricOrder(saved, press.slots, press.key, contentX))
                        owner.CommitOrder(std::move(*order), buttons);
                }
                if (private_pointer::Capture() == hwnd)
                {
                    releasingClickCapture = clicked;
                    private_pointer::ReleasePointerCapture();
                    releasingClickCapture = false;
                }
            });
            if (clicked)
            {
                const auto hit = HitTestStatusBarItems(items, point);
                if (hit && items[*hit].key == press.key) ActivateItem(hit);
            }
        }
        void TickOrderDrag()
        {
            if (!orderPress) return;
            if (!InputAvailable() || private_pointer::Capture() != hwnd)
            {
                UpdateInteraction([&] {
                    CancelOrderPress();
                    interaction.CancelPointer();
                    ReleasePointerIfCaptured();
                });
                return;
            }
            POINT point{};
            if (!private_pointer::CursorPosition(&point) || !ScreenToClient(hwnd, &point)) return;
            if (private_pointer::AsyncKeyState(PressVirtualKey(orderPress->button)) < 0) MoveOrderPress(point, false);
            else FinishOrderPress(point);
        }
        void RouteTrayTap(const touch_input::Contact& contact, POINT screen)
        {
            const auto key = std::exchange(trayTouchKey, {});
            const bool held = contact.Held();
            if (held || key.empty())
            {
                trayTaps.Reset();
                touch_input::RouteClick(hwnd, contact.start, held);
                return;
            }
            POINT origin = contact.start;
            ScreenToClient(hwnd, &origin);
            ScreenToClient(hwnd, &screen);
            const auto hit = HitTestStatusBarItems(items, origin);
            if (!hit || hit != HitTestStatusBarItems(items, screen) ||
                !items[*hit].icon || items[*hit].icon->key != key)
            {
                trayTaps.Reset();
                return;
            }
            if (!interaction.IsDoubleClickTarget(items, origin)) trayTaps.Reset();
            if (trayTaps.Complete(hwnd)) touch_input::RouteDoubleClick(hwnd, contact.start);
            else touch_input::RouteClick(hwnd, contact.start, false);
        }
        bool HandleTrayTouch(UINT message, WPARAM pointer, LPARAM position, bool touched)
        {
            if (!touch_input::IsPointerMessage(message)) return false;
            using Action = touch_input::GestureAction;
            const POINT screen = touch_input::ScreenPoint(position);
            if (message == WM_POINTERDOWN && touched && IS_POINTER_PRIMARY_WPARAM(pointer))
            {
                POINT point = screen;
                if (!InputAvailable() || !ScreenToClient(hwnd, &point) || !PtInRect(&contentLayout.tray.viewport, point))
                {
                    trayTaps.Reset();
                    return false;
                }
                const auto hit = HitTestStatusBarItems(items, point);
                trayTouchKey = hit && items[*hit].icon ? items[*hit].icon->key : std::string{};
                if (trayTouchKey.empty())
                {
                    trayTaps.Reset();
                    if (!contentLayout.tray.Maximum()) return false;
                }
                trayTouch.Begin(pointer, screen);
                trayTouchAction = Action::Pending;
                return true;
            }
            if (!trayTouch.Owns(pointer)) return false;
            if (message == WM_POINTERCAPTURECHANGED || touch_input::IsCanceled(pointer))
            {
                trayTouch.Reset();
                trayTaps.Reset();
                if (trayTouchAction == Action::Drag) SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
                return true;
            }
            if (message != WM_POINTERUPDATE && message != WM_POINTERUP) return true;
            const int slop = touch_input::Dips(8, dpi);
            if (trayTouchAction == Action::Pending && trayTouch.Moved(screen, slop))
            {
                trayTaps.Reset();
                const bool scroll = contentLayout.tray.Maximum() > 0 &&
                    std::abs(screen.x - trayTouch.start.x) >= std::abs(screen.y - trayTouch.start.y);
                if (!trayTouchKey.empty() && (trayTouch.Held() || !scroll))
                {
                    trayTouchAction = Action::Drag;
                    touch_input::RouteMouse(hwnd, WM_LBUTTONDOWN, trayTouch.start, MK_LBUTTON);
                }
                else if (scroll)
                    trayTouchAction = Action::Pan;
                else trayTouchAction = Action::Consumed;
            }
            if (trayTouchAction == Action::Pan)
                ScrollTray(trayTouch.last.x - screen.x);
            trayTouch.last = screen;
            if (trayTouchAction == Action::Drag)
                touch_input::RouteMouse(hwnd, WM_MOUSEMOVE, screen, MK_LBUTTON);
            if (message == WM_POINTERUP)
            {
                const auto released = trayTouch;
                trayTouch.Reset();
                if (trayTouchAction == Action::Drag) touch_input::RouteMouse(hwnd, WM_LBUTTONUP, screen);
                else if (trayTouchAction == Action::Pending)
                    RouteTrayTap(released, screen);
            }
            return true;
        }
        bool TrayMouse(UINT message, POINT point)
        {
            if (!owner.tray) return false;
            for (const auto& item : items)
            {
                if (!item.icon || !PtInRect(&item.bounds, point)) continue;
                const bool previewOnly = private_pointer::IsDispatchingVirtualInput();
                if (previewOnly && message != WM_LBUTTONDOWN) return true;
                RECT geometry = item.bounds;
                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&geometry), 2);
                if (!previewOnly) owner.tray->SetGeometry(item.icon->key, geometry);
                ClientToScreen(hwnd, &point);
                if (message == WM_LBUTTONDOWN)
                {
                    pressedTray = item.icon->key; trayPress = point; trayDragging = false;
                    private_pointer::SetPointerCapture(hwnd);
                    if (CancelTrayMenu() && owner.dockChanged) owner.dockChanged(false);
                    return true;
                }
                const auto action = message == WM_LBUTTONDOWN ? tray::Activation::LeftDown :
                    message == WM_LBUTTONUP ? tray::Activation::LeftUp :
                    message == WM_LBUTTONDBLCLK ? tray::Activation::DoubleClick :
                    message == WM_RBUTTONDOWN ? tray::Activation::RightDown : tray::Activation::RightUp;
                ActivateTray(item.icon->key, action, point);
                return true;
            }
            return false;
        }
        void TrayMiddleMouse(UINT message, POINT point)
        {
            const bool release = message == WM_MBUTTONUP;
            if (!owner.tray || (!release && !pressedTray.empty())) return;
            std::optional<tray::Identity> pressed;
            if (release)
            {
                pressed = std::exchange(middleTrayPress, {});
                if (!pressed) return;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            const auto hit = HitTestStatusBarItems(items, point);
            if (!hit || !items[*hit].icon)
            { lastMiddleTray.reset(); return; }
            const auto iconIdentity = items[*hit].icon->identity;
            const auto key = items[*hit].icon->key;
            RECT geometry = items[*hit].bounds;
            if (release && !tray::SameFocusIdentity(*pressed, iconIdentity))
            { lastMiddleTray.reset(); return; }
            const auto action = release ? tray::Activation::MiddleUp :
                message == WM_MBUTTONDBLCLK && lastMiddleTray && tray::SameFocusIdentity(*lastMiddleTray, iconIdentity) ?
                    tray::Activation::MiddleDoubleClick : tray::Activation::MiddleDown;
            if (release) lastMiddleTray = iconIdentity;
            else
            {
                middleTrayPress = iconIdentity;
                owner.tray->CancelFocusReturn();
                UpdateInteraction([&] { ClearHover(); keyboardFocusVisible = false; });
                if (!InputAvailable() || !middleTrayPress) return;
                SetCapture(hwnd);
            }
            MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&geometry), 2);
            owner.tray->SetGeometry(key, geometry);
            ClientToScreen(hwnd, &point);
            ActivateTray(key, action, point, false, iconIdentity);
        }
        void ReturnTrayFocus(std::uint64_t serial)
        {
            if (!owner.tray) return;
            if (!InputAvailable())
            { owner.tray->CancelFocusReturn(hwnd); return; }
            const auto delivery = owner.tray->TakeFocusReturn(hwnd, serial);
            if (!delivery) return;
            PreparedFocusFrame frame;
            frame.before = items; frame.scroll = contentLayout.tray;
            frame.factory = drawResources.factory; frame.fontSelection = drawResources.fontSelection;
            frame.fontRevision = drawResources.fontRevision; frame.fontBuilds = drawResources.fontBuilds;
            frame.scale = drawResources.scale;
            frame.surfaceReusable = !paintDirty && !backgroundDirty && !appearanceDirty && retainedFrameValid &&
                surface && backgroundSurface &&
                drawResources.FrameTextMatches(owner.text.Get(), TrayScale(), retainedTextGeneration);
            DispatchStatusBarTrayFocusReturn(delivery->key, delivery->ticket.keyboard != 0, items, contentLayout.tray,
                interaction, keyboardFocusVisible, presentationPreparation,
                [&] { PrepareFocusFrame(frame); }, [&] { return tray::RestoreFocus(*delivery); },
                [&] { ClearHover(); }, [&] { Paint(false, false, nullptr, &frame); });
        }
        static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wp, LPARAM lp)
        {
            if (!private_pointer::MessageAllowed(window, message, wp, lp)) return 0;
            auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            if (message == WM_NCCREATE)
            {
                self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
                self->hwnd = window;
                SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            if (!self) return DefWindowProcW(window, message, wp, lp);
            if (self->closing) return DefWindowProcW(window, message, wp, lp);
            const bool touched = touch_input::Observe(message, wp);
            if (touched && (message == WM_POINTERDOWN || message == WM_POINTERCAPTURECHANGED ||
                message == WM_LBUTTONDOWN || message == WM_LBUTTONUP))
                self->UpdateInteraction([&] { self->ClearHover(); });
            if (self->HandleTrayTouch(message, wp, lp, touched)) return 0;
            if (!self->InputAvailable() &&
                ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) || message == WM_CONTEXTMENU ||
                    message == WM_KEYDOWN || message == WM_KEYUP || message == WM_CHAR ||
                    message == WM_SYSKEYDOWN || message == WM_SYSKEYUP || message == WM_SYSCHAR)) return 0;
            if (message == tray::FocusReturnMessage())
            { self->ReturnTrayFocus(static_cast<std::uint64_t>(wp)); return 0; }
            if (message == tray::HoverPopupChangedMessage())
            {
                const auto previousHover = self->interaction.hovered;
                self->CheckTrayPopupLeave();
                if (previousHover != self->interaction.hovered) self->PaintHover();
                else self->SyncTooltip();
                return 0;
            }
            if (message == tray::ChangeMessage())
            {
                performance::Scope trace("status_bar", "tray.change");
                if (self->owner.tray && self->owner.tray->AcknowledgeChange(window, static_cast<std::uint64_t>(wp)))
                    self->Paint(false, true);
                return 0;
            }
            if (message == self->owner.taskbarCreated)
            {
                DWORD pid = 0;
                GetWindowThreadProcessId(FindWindowW(L"Shell_TrayWnd", nullptr), &pid);
                if (pid && pid != self->explorerPid)
                {
                    const bool canceledMenu = self->CancelTrayMenu();
                    self->explorerPid = pid;
                    self->appbar.ExplorerRestarted();
                    self->QueuePlace();
                    if (canceledMenu && self->owner.dockChanged) self->owner.dockChanged(false);
                }
                return 0;
            }
            if (wp == VK_SPACE && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN ||
                message == WM_CHAR || message == WM_SYSCHAR) &&
                (self->widgetPress || self->widgetDropPreview || self->widgetDropIndicator ||
                    (self->orderPress && self->orderPress->dragging)))
                return 0;
            if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_CONTEXTMENU)
            {
                if (DispatchStatusBarKeyboard(message, wp, lp, (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                    self->interaction, self->items,
                    [&] { self->ShowKeyboardFocus(); },
                    [&](bool context) { self->ActivateItem(self->interaction.focused, context, context); },
                    [&] {
                        self->revealState.Dismiss();
                        self->fullscreenState.DismissReveal();
                        QueueFullscreen(window);
                        self->DismissSurfaces();
                    })) return 0;
            }
            switch (message)
            {
            case kActivate:
            {
                auto callback = self->activation.Take();
                if (callback && self->InputAvailable()) callback();
                // Activation may destroy the bar or enter a modal window loop.
                return 0;
            }
            case kEnsurePresentation:
            {
                const bool recover = std::exchange(self->deferredExternalHide, false) &&
                    self->WantsPresentation() && !IsWindowVisible(window);
                if (recover && self->mergedDockHeight && self->mergedPresentation.visible &&
                    IsWindowVisible(self->mergedPresentation.insertAfter))
                    self->ApplyDockPresentation(self->mergedPresentation);
                else if (recover || self->owner.systemShowDesktopActive || self->NeedsIndependentPresentationRecovery())
                    self->EnsureSystemShowDesktopPresentation();
                self->presentationCheckQueued = false;
                return 0;
            }
            case kPlace: self->Place(); return 0;
            case kForeground:
                if (self->owner.tray) self->owner.tray->ObserveForeground(reinterpret_cast<HWND>(wp), static_cast<DWORD>(lp));
                self->owner.RefreshForegroundApp();
                if (self->UpdateAppearance()) self->QueuePlace();
                else if (self->dataSnapshot.foregroundAppName != self->owner.displayedApp.name) self->Paint();
                self->PollTrayMenu();
                return 0;
            case kAppNameReady:
                self->owner.appNameWork.Drain();
                return 0;
            case kFullscreen:
                if (self->owner.fullscreenRequest.Consume(window)) self->owner.CheckFullscreenWindows(true);
                return 0;
            case kAppBar:
                if (wp == ABN_POSCHANGED) self->QueuePlace();
                else if (wp == ABN_FULLSCREENAPP) QueueFullscreen(window);
                return 0;
            case WM_TIMER:
            {
                wchar_t traceOwner[32]{};
                if (performance::Enabled()) swprintf_s(traceOwner, L"%llu", static_cast<unsigned long long>(self->identity));
                performance::Scope timerTrace("timer.callback", StatusBarTimerPhase(wp), traceOwner);
                if (wp == kClockTimer)
                {
                    self->CheckTrayPopupLeave();
                    self->owner.appNameWork.Drain();
                    // One service consumer and one pending audio target across
                    // all bars: the first monitor must not drain another's result.
                    for (const auto& completion : self->owner.data->Controls()->DrainCompletions("statusBarVolume"))
                    {
                        self->TraceValue("volume.completions");
                        self->owner.volumeWheel.Complete(completion.id);
                    }
                    self->owner.RefreshForegroundApp();
                    if (self->UpdateAppearance()) self->QueuePlace();
                    else if (self->NeedsIndependentPresentationRecovery())
                        self->QueuePresentationCheck();
                    else self->Paint();
                    self->PollTrayMenu();
                }
                else if (wp == kInputMethodTimer && self->owner.inputMethod)
                {
                    const auto input = self->owner.inputMethod->Current();
                    if (input != self->lastInputMethod)
                    {
                        self->TraceValue("input_method.changed");
                        self->lastInputMethod = input;
                        self->Paint();
                    }
                    else self->TraceValue("input_method.unchanged");
                }
                else if (wp == kTrayScrollTimer) self->TickTrayScroll();
                else if (wp == kTrayMenuTimer) self->PollTrayMenu();
                else if (wp == kPlacementTimer) self->Place();
                else if (wp == kRevealTimer) self->PollReveal();
                else if (wp == kIndependentSlideTimer) self->TickIndependentSlide();
                else if (wp == kOrderDragTimer)
                {
                    if (self->widgetPress) self->TickWidgetPress();
                    else self->TickOrderDrag();
                }
                else if (wp == kTrayDragHoverTimer) self->TickTrayDragHover();
                return 0;
            }
            case WM_DPICHANGED:
            case WM_DISPLAYCHANGE:
                // A display handoff can discard compositor contents even when
                // Shell approves the same rectangle. Do not skip that repaint
                // just because the sampled labels and bounds are unchanged.
                self->surface.Reset();self->backgroundSurface.Reset();
                self->appearanceDirty=self->backgroundDirty=self->paintDirty=true;
                self->QueuePlace();return 0;
            case WM_SETTINGCHANGE:
            case WM_THEMECHANGED: self->appearanceDirty = true; self->QueuePlace(); break;
            case WM_WINDOWPOSCHANGED:
                // The minimize event can precede the actual native window change.
                // Repair after the change, outside the window-position callback.
                if (self->NeedsIndependentPresentationRecovery())
                    self->QueuePresentationCheck();
                if (!self->placing && lp &&
                    (reinterpret_cast<WINDOWPOS*>(lp)->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE))
                    self->appbar.Notify(ABM_WINDOWPOSCHANGED);
                break;
            case WM_SHOWWINDOW:
                // ShowWindow(SW_HIDE) delivers this notification before the
                // WM_WINDOWPOSCHANGING veto decides the hide. Repair after the
                // request settles instead of inside its notification.
                if (!wp && !self->hidingWindow && !self->mergedDockHeight &&
                    self->WantsPresentation() &&
                    (self->owner.systemShowDesktopActive || !self->monitorLayout.showOnlyWhenSummoned))
                    self->QueuePresentationCheck();
                break;
            case WM_WINDOWPOSCHANGING:
                if (lp)
                {
                    auto& position = *reinterpret_cast<WINDOWPOS*>(lp);
                    ConstrainHiddenStatusBarPosition(!self->owner.presentationEnabled ||
                        (self->fullscreen && !self->independentSlide.IsClosing()), position);
                    self->RejectExternalHide(position);
                    // Shell can raise a registered AppBar when another window
                    // gains focus without activating the bar itself. Its opaque
                    // surface must remain behind the merged Dock icon HWND.
                    // Correct this request in place: do not send another Shell
                    // notification or recursively reposition the native pair.
                    if (self->mergedDockHeight && self->mergedPresentation.visible &&
                        IsWindow(self->mergedPresentation.insertAfter) &&
                        !(position.flags & (SWP_NOZORDER | SWP_HIDEWINDOW)))
                        position.hwndInsertAfter = self->mergedPresentation.insertAfter;
                }
                break;
            case WM_NCHITTEST:
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(window, &point);
                return self->OwnsPointer(point) ? HTCLIENT : HTTRANSPARENT;
            }
            case WM_ACTIVATE:
                self->appbar.Notify(ABM_ACTIVATE);
                // Activation can raise the AppBar above the independent icon
                // HWND. Restore the pair immediately, not on the next hover.
                if (self->mergedDockHeight && self->mergedPresentation.visible &&
                    self->mergedPresentation.insertAfter && IsWindowVisible(window))
                    self->backdrop.SetPopupWindowPairZOrder(window,
                        self->mergedPresentation.insertAfter, true);
                self->PaintInteraction(); break;
            case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
            case WM_POINTERACTIVATE: return PA_NOACTIVATE;
            case WM_ERASEBKGND: return 1;
            case WM_PAINT:
            {
                PAINTSTRUCT paint{};
                BeginPaint(window, &paint); self->Paint(); EndPaint(window, &paint); return 0;
            }
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            {
                if (!touch_input::routingTouch) self->trayTaps.Reset();
                if (self->orderPress)
                {
                    if (self->owner.pointerPressed) self->owner.pointerPressed(false);
                    return 0;
                }
                if (std::exchange(self->middleTrayPress, {}) && GetCapture() == window) ReleaseCapture();
                self->lastMiddleTray.reset();
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (message == WM_LBUTTONDOWN && self->InputAvailable() &&
                    (self->owner.gameModeInformationMasked || self->owner.gameModeDockMasked))
                {
                    const auto masks = StatusBarGameModeMaskBounds(self->items, self->mergedDockHeight > 0);
                    const auto mask = std::ranges::find_if(masks, [point](const RECT& bounds) {
                        return PtInRect(&bounds, point) != FALSE;
                    });
                    if (mask != masks.end())
                    {
                        if (self->owner.pointerPressed) self->owner.pointerPressed(false);
                        const auto onActivated = self->owner.activate;
                        if (onActivated) onActivated(StatusBarAction::ExitGameMode, window, *mask);
                        return 0;
                    }
                }
                const bool doubleClick = message == WM_LBUTTONDBLCLK && self->interaction.IsDoubleClickTarget(self->items, point);
                if (self->owner.tray) self->owner.tray->CancelFocusReturn();
                const auto pressedHit = HitTestStatusBarItems(self->items, point);
                const std::function<void()> pointerPressed = [&] {
                    if (self->owner.pointerPressed)
                        self->owner.pointerPressed(
                            pressedHit && self->items[*pressedHit].widget);
                };
                if (self->interaction.Press(self->items, point, message == WM_RBUTTONDOWN, doubleClick,
                    pointerPressed) == StatusBarAction::Dismiss)
                {
                    self->DismissSurfaces();
                    return 0;
                }
                self->ClearHoverOutsideTarget(point);
                const UINT trayMessage = message == WM_LBUTTONDBLCLK && !doubleClick ? WM_LBUTTONDOWN : message;
                const auto widgetHit = HitTestStatusBarItems(self->items, point);
                if (message == WM_RBUTTONDOWN)
                {
                    if (widgetHit && self->items[*widgetHit].widget)
                        (void)self->RouteWidgetPointer(message, wp, point, widgetHit);
                }
                else if (widgetHit && self->items[*widgetHit].widget)
                    {
                        if (self->widgetPress)
                        {
                            (void)self->RouteWidgetPointer(WM_RBUTTONDOWN, 0, point, widgetHit);
                            return 0;
                        }
                        self->widgetPress = MK_LBUTTON;
                        self->widgetPressPoint = point;
                        if (self->RouteWidgetPointer(message, wp, point, widgetHit))
                        {
                            if (private_pointer::Capture() != window) self->CancelWidgetPress(WM_CANCELMODE);
                            else if (self->widgetPress) SetTimer(window, kOrderDragTimer, 16, nullptr);
                            return 0;
                        }
                    self->widgetPress = 0;
                }
                if (self->TrayMouse(trayMessage, point)) return 0;
                if (message != WM_RBUTTONDOWN)
                    if (const auto hit = HitTestStatusBarItems(self->items, point))
                        self->BeginOrderPress(self->items[*hit], point, MK_LBUTTON, doubleClick);
                if (self->CancelTrayMenu() && self->owner.dockChanged) self->owner.dockChanged(false);
                break;
            }
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_MBUTTONDBLCLK:
            {
                if (message != WM_MBUTTONUP) self->trayTaps.Reset();
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (self->widgetPress)
                {
                    if (message != WM_MBUTTONUP && self->owner.pointerPressed)
                        self->owner.pointerPressed(false);
                    if (message == WM_MBUTTONUP && self->widgetPress == MK_MBUTTON)
                        self->FinishWidgetPress(message, wp, point, HitTestStatusBarItems(self->items, point));
                    return 0;
                }
                if (self->orderPress)
                {
                    if (message != WM_MBUTTONUP && self->owner.pointerPressed)
                        self->owner.pointerPressed(false);
                    if (message == WM_MBUTTONUP && self->orderPress->button == MK_MBUTTON)
                        self->FinishOrderPress(point);
                    return 0;
                }
                if (!self->InputAvailable() || !self->pressedTray.empty())
                {
                    if (message != WM_MBUTTONUP && self->owner.pointerPressed)
                        self->owner.pointerPressed(false);
                    return 0;
                }
                if (message != WM_MBUTTONUP)
                {
                    const auto hit = HitTestStatusBarItems(self->items, point);
                    if (hit && self->items[*hit].widget)
                    {
                        self->widgetPress = MK_MBUTTON;
                        self->widgetPressPoint = point;
                        self->ClearHoverOutsideTarget(point);
                        if (self->RouteWidgetPointer(WM_MBUTTONDOWN, wp, point, hit))
                        {
                            if (private_pointer::Capture() != window) self->CancelWidgetPress(WM_CANCELMODE);
                            else if (self->widgetPress) SetTimer(window, kOrderDragTimer, 16, nullptr);
                            return 0;
                        }
                        self->widgetPress = 0;
                    }
                    else
                    {
                        if (self->owner.pointerPressed) self->owner.pointerPressed(false);
                        if (hit && IsStatusBarMetric(self->items[*hit].action))
                        {
                            self->lastMiddleTray.reset();
                            self->BeginOrderPress(self->items[*hit], point, MK_MBUTTON);
                            return 0;
                        }
                    }
                }
                if (!private_pointer::IsDispatchingVirtualInput()) self->TrayMiddleMouse(message, point);
                return 0;
            }
            case WM_RBUTTONUP:
            {
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (!self->interaction.Release(self->items, point, true).accepted) return 0;
                if (self->RouteWidgetPointer(message, wp, point, HitTestStatusBarItems(self->items, point))) return 0;
                if (self->TrayMouse(message, point)) return 0;
                if (private_pointer::IsDispatchingVirtualInput())
                {
                    // Permit only this metric's nested context request. Use the
                    // private release point even when the system cursor is elsewhere.
                    const auto hit = HitTestStatusBarItems(self->items, point);
                    if (hit && IsStatusBarMetric(self->items[*hit].action))
                    {
                        POINT screen = point;
                        if (!ClientToScreen(window, &screen)) return 0;
                        const private_pointer::ForwardScope forward(window, WM_CONTEXTMENU);
                        return SendMessageW(window, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(window),
                            MAKELPARAM(screen.x, screen.y));
                    }
                }
                break;
            }
            case WM_LBUTTONUP:
            {
                if (self->widgetPress)
                {
                    if (self->widgetPress == MK_LBUTTON)
                    {
                        const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                        self->FinishWidgetPress(message, wp, point, HitTestStatusBarItems(self->items, point));
                    }
                    return 0;
                }
                if (self->orderPress)
                {
                    if (self->orderPress->button == MK_LBUTTON)
                        self->FinishOrderPress({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
                    return 0;
                }
                if (!self->pressedTray.empty())
                {
                    const auto key = std::exchange(self->pressedTray, {});
                    const bool dragging = std::exchange(self->trayDragging, false);
                    // Private input can preview a drag but cannot reorder icons
                    // or dispatch a click to the application that owns one.
                    const bool previewOnly = private_pointer::IsDispatchingVirtualInput();
                    const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                    POINT screen = point;
                    ClientToScreen(window, &screen);
                    bool clicked = false;
                    self->UpdateInteraction([&] {
                        // A cross-surface drop must see the tray's add card
                        // before ending the drag removes it.
                        if (!previewOnly && dragging && !self->owner.Drop(key, screen) && self->owner.dropOutside)
                            self->owner.dropOutside(key, screen);
                        self->EndDragFeedback();
                        if (!previewOnly && !dragging && self->owner.tray)
                        {
                            const auto released = self->interaction.Release(self->items, point, false);
                            clicked = released.item && self->items[*released.item].icon &&
                                self->items[*released.item].icon->key == key;
                        }
                        if (private_pointer::Capture() == window)
                        {
                            self->releasingClickCapture = clicked;
                            private_pointer::ReleasePointerCapture();
                            self->releasingClickCapture = false;
                        }
                        if (clicked) self->ClearHover();
                        else self->interaction.CancelPointer();
                    });
                    if (clicked) self->ActivateTray(key, tray::Activation::LeftUp, screen, true);
                    return 0;
                }
                if (self->keyboardFocusVisible)
                { self->keyboardFocusVisible = false; self->PaintInteraction(); }
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const auto released = self->interaction.Release(self->items, point, false);
                if (!released.accepted) return 0;
                if (self->TrayMouse(message, point)) return 0;
                if (released.item) self->ActivateItem(*released.item);
                return 0;
            }
            case WM_CONTEXTMENU:
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                self->keyboardFocusVisible = false;
                ScreenToClient(window, &point);
                if (DispatchStatusBarPointerContextMenu(self->items, point,
                    [&](std::size_t index) { self->ActivateItem(index, true); })) return 0;
                ClientToScreen(window, &point);
                self->CancelTrayMenu();
                if (self->owner.tray) self->owner.tray->CancelFocusReturn();
                self->ClearHover();
                auto onActivated = self->owner.activate;
                if (onActivated) onActivated(StatusBarAction::Menu, window, {point.x, point.y, point.x, point.y});
                return 0;
            }
            case WM_MOUSEMOVE:
            {
                const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (self->widgetPress)
                {
                    if (wp & self->widgetPress) self->MoveWidgetPress(wp, point, true);
                    else self->TickWidgetPress();
                    return 0;
                }
                if (self->orderPress)
                {
                    if (wp & self->orderPress->button) self->MoveOrderPress(point, true);
                    else self->FinishOrderPress(point);
                    return 0;
                }
                if (!self->pressedTray.empty())
                {
                    self->ClearHoverOutsideTarget(point);
                    POINT screen = point; ClientToScreen(window, &screen);
                    const LONG threshold = MulDiv(8, static_cast<int>(self->dpi), 96);
                    if (std::abs(screen.x - self->trayPress.x) >= threshold ||
                        std::abs(screen.y - self->trayPress.y) >= threshold)
                    {
                        if (!self->trayDragging)
                        {
                            self->trayDragging = true; self->ClearHover();
                            if (self->owner.dragFeedback.begin)
                                for (const auto& item : self->items) if (item.icon && item.icon->key == self->pressedTray)
                                {
                                    self->trayPreview = true;
                                    self->owner.dragFeedback.begin(window,*item.icon,screen,
                                        static_cast<UINT>(std::lround(24*self->dpi/96.f*(self->mergedDockHeight ? 1.f : self->monitorLayout.scale))));
                                    break;
                                }
                        }
                    }
                    if (self->trayDragging)
                    {
                        if (self->owner.dragFeedback.move) self->owner.dragFeedback.move(self->pressedTray,screen);
                        else self->owner.PreviewDrop(self->pressedTray, screen);
                        private_pointer::Cursor(LoadCursorW(nullptr,IDC_SIZEALL));
                    }
                    return 0;
                }
                if (touched) return 0;
                std::string hoveredKey;
                std::optional<std::size_t> hover;
                std::optional<std::size_t> widgetHover;
                self->tooltipControlPart.reset();
                for (const auto& item : self->items) if (PtInRect(&item.bounds, point))
                {
                    const auto index = static_cast<std::size_t>(&item - self->items.data());
                    if (item.widget && item.readings.empty())
                    {
                        if (!item.widget->id.empty()) widgetHover = index;
                        break;
                    }
                    hover = index;
                    self->tooltipControlPart = self->ControlPartAt(item, point);
                    if (item.icon && !private_pointer::Active()) hoveredKey = item.icon->key;
                    break;
                }
                const auto previousHover = self->interaction.hovered;
                self->interaction.hovered = hover;
                self->barWidgetHovered = widgetHover.has_value();
                self->trayHoverCovered = false;
                if (hoveredKey != self->hoveredTray && self->owner.tray)
                {
                    POINT screen = point; ClientToScreen(window, &screen);
                    self->trayHoverPopup.Reset();
                    if (!self->hoveredTray.empty()) self->owner.tray->Activate(self->hoveredTray, tray::Activation::Leave, screen);
                    if (!hoveredKey.empty() && hover)
                    {
                        RECT bounds = self->items[*hover].bounds;
                        MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
                        RECT row{};
                        GetWindowRect(window, &row);
                        self->owner.tray->BeginHover(hoveredKey, window, window, bounds, row,
                            self->monitorLayout.position == DockPosition::Bottom, self->trayHoverPopup);
                    }
                    self->hoveredTray = std::move(hoveredKey);
                }
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0}; private_pointer::TrackLeave(&tracking);
                self->RouteWidgetPointer(message, wp, point, widgetHover);
                // A snapshot can change inside Paint. Reconcile then clears the
                // old tooltip after this event, never reinstating stale text.
                if (self->paintDirty) self->Paint();
                else if (hover != previousHover) self->PaintHover();
                else self->SyncTooltip();
                break;
            }
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(window, &point);
                if (message == WM_MOUSEWHEEL)
                for (const auto& item : self->items)
                    if (item.key == "controlCenter" && item.glyph.empty() && PtInRect(&item.bounds, point))
                    {
                        if (private_pointer::IsDispatchingVirtualInput()) return 0;
                        const float x = (point.x - item.bounds.left) / (self->dpi / 96.f * (self->mergedDockHeight ? 1.f : self->monitorLayout.scale));
                        if (StatusBarControlPart(x, !item.controlGlyphs[2].empty()) != 1) continue;
                        const bool canceledMenu = self->CancelTrayMenu();
                        const auto sample = self->owner.data->AudioOutputVolume();
                        if (!sample || !sample->available)
                        {
                            if (canceledMenu && self->owner.dockChanged) self->owner.dockChanged(false);
                            return 0;
                        }
                        auto& wheel = self->owner.volumeWheel;
                        if (wheel.task && wheel.endpoint != sample->endpointId)
                        { self->owner.data->Controls()->Cancel(wheel.task); wheel.Reset(); }
                        if (const auto target = wheel.Move(GET_WHEEL_DELTA_WPARAM(wp), sample->volume))
                        {
                            system_control::Request request;
                            request.name = "audio.output.setVolume";
                            request.arguments["volume"] = std::to_string(*target);
                            wheel.Started(self->owner.data->Controls()->Start("statusBarVolume", std::move(request)), sample->endpointId);
                            self->interaction.hovered = static_cast<std::size_t>(&item - self->items.data());
                            self->tooltipControlPart = 1;
                            self->SyncTooltip(true);
                            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0}; TrackMouseEvent(&tracking);
                        }
                        if (canceledMenu && self->owner.dockChanged) self->owner.dockChanged(false);
                        return 0;
                    }
                const auto hit = HitTestStatusBarItems(self->items, point);
                const auto switchStack = [&] {
                    // Ctrl chooses the stack here. The shared stack handler receives a regular wheel delta.
                    return message == WM_MOUSEWHEEL && GET_WHEEL_DELTA_WPARAM(wp) != 0 && hit &&
                        self->items[*hit].widget &&
                        self->RouteWidgetPointer(message, wp & ~static_cast<WPARAM>(MK_CONTROL), point, hit);
                };
                const bool preferStack = (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0;
                if (preferStack && switchStack()) return 0;

                auto& layout = self->contentLayout;
                const int delta = message == WM_MOUSEHWHEEL ? -GET_WHEEL_DELTA_WPARAM(wp) : GET_WHEEL_DELTA_WPARAM(wp);
                const LONG step = static_cast<LONG>(std::ceil(56 * self->TrayScale()));
                const auto scrollBand = [&](StatusBarHorizontalScroll& band, int amount) {
                    if (!band.Wheel(amount, step)) return;
                    self->ClearHover();
                    self->interaction.hovered.reset();
                    self->paintDirty = true;
                    self->Paint();
                    self->RouteWidgetPointer(WM_MOUSEMOVE, GET_KEYSTATE_WPARAM(wp), point,
                        HitTestStatusBarItems(self->items, point));
                };
                if (PtInRect(&layout.tray.viewport, point))
                {
                    POINT screen = point;
                    ClientToScreen(window, &screen);
                    const int remaining = layout.tray.Maximum() > 0
                        ? self->ScrollTrayWheel(delta, step, screen) : delta;
                    for (auto* band : {&layout.statusRight, &layout.dockRight})
                        if ((remaining > 0 && band->offset > 0) ||
                            (remaining < 0 && band->offset < band->Maximum()))
                        {
                            scrollBand(*band, remaining);
                            return 0;
                        }
                    if (layout.tray.Maximum() > 0) return 0;
                }
                bool overScrollableBand = false;
                for (auto* band : {&layout.left, &layout.statusRight, &layout.dockRight})
                {
                    if (!PtInRect(&band->viewport, point) || band->Maximum() <= 0) continue;
                    if ((delta > 0 && band->offset > 0) ||
                        (delta < 0 && band->offset < band->Maximum()))
                    {
                        scrollBand(*band, delta);
                        return 0;
                    }
                    overScrollableBand = true;
                    break;
                }
                if ((!preferStack && switchStack()) || overScrollableBand) return 0;
                break;
            }
            case WM_MOUSELEAVE:
            {
                if (self->widgetPress || self->orderPress || !self->pressedTray.empty()) return 0;
                self->RouteWidgetPointer(message, 0, {}, {});
                if (self->PointerOverTrayPopup())
                {
                    self->trayHoverCovered = true;
                    self->tooltip.Hide();
                    return 0;
                }
                self->presentationPreparation.Run([&] {
                    self->EndDragFeedback();
                    self->trayDragging = false;
                    self->ClearHover(); self->interaction.CancelPointer();
                });
                if (self->presentationPreparation.Pending()) self->PaintInteraction();
                else self->PaintHover();
                break;
            }
            case WM_CANCELMODE:
            case WM_CAPTURECHANGED:
                // A normal release returns capture synchronously before invoking the click.
                if (message == WM_CAPTURECHANGED && self->releasingClickCapture) return 0;
                if (self->CancelWidgetPress(message)) return 0;
                self->trayTouch.Reset();
                self->trayTaps.Reset();
                self->UpdateInteraction([&] {
                    self->EndDragFeedback();
                    self->CancelOrderPress();
                    self->middleTrayPress.reset(); self->lastMiddleTray.reset();
                    self->pressedTray.clear(); self->trayDragging = false;
                    if (message == WM_CANCELMODE) self->ReleasePointerIfCaptured();
                    self->ClearHover(); self->interaction.CancelPointer();
                });
                break;
            }
            return DefWindowProcW(window, message, wp, lp);
        }
    };
    std::shared_ptr<widget_runtime::WidgetSystemDataProvider> data;
    std::shared_ptr<tray::Service> tray;
    std::weak_ptr<tray::Service> sharedTray;
    std::unique_ptr<status_bar_input_method::Service> inputMethod;
    Activate activate;
    Hidden hidden;
    Error error;
    DrawBackground drawBackground;
    DrawBackground drawTooltipBackground;
    OrderChanged metricOrderChanged, leftOrderChanged;
    std::function<void(std::string, std::string)> appNameOrderChanged;
    std::function<void(std::optional<POINT>, bool)> orderDragHint;
    std::function<void(const StatusBarSettings&)> trayChanged;
    std::function<bool(std::string_view, POINT)> dropOutside;
    TrayDragFeedback dragFeedback;
    WidgetItemsProvider widgetItems;
    std::function<bool()> widgetRevealActive;
    WidgetPointerHandler widgetPointer;
    int availableMonitorRoles = 0;
    bool metricOrderRevealActive = false;
    std::string previewDragKey;
    std::function<void(bool)> dockChanged;
    BarWidgetDropCapabilities widgetDropGuides;
    std::function<void(HMONITOR)> dockStackIndicatorsChanged;
    std::function<void(bool)> pointerPressed;
    std::function<StatusBarDockState(HMONITOR)> dockStateProvider;
    std::function<bool(HMONITOR)> interactionSessionProvider;
    std::function<PersonalizationSettings(HMONITOR)> mergedAppearanceProvider;
    std::function<StatusBarSceneState(HMONITOR)> sceneProvider;
    std::function<std::optional<HWND>(HMONITOR)> fullscreenSourceProvider;
    std::function<void(HRESULT)> graphicsFailure;
    StatusBarSettings settings;
    std::vector<std::wstring> dockMaximizedApps;
    bool gameModeDockMasked = false, gameModeInformationMasked = false;
    ApplicationWindow lastForegroundApp;
    ApplicationWindow displayedApp;
    BackgroundWork appNameWork{1, 1};
    ApplicationWindow lastAppNameRequest;
    ULONGLONG nextAppNameRequest = 0;
    bool appNamePending = false;
    void ClearForegroundApp()
    {
        if (appNamePending) appNameWork.Cancel();
        appNamePending = false;
        lastForegroundApp = {};
        displayedApp = {};
        lastAppNameRequest = {};
        nextAppNameRequest = 0;
    }
    void RefreshForegroundApp()
    {
        if (!settings.foregroundAppName)
        {
            ClearForegroundApp();
            return;
        }
        const auto foreground = ObserveForegroundApp();
        const bool lastOpen = IsOpenAppWindow(lastForegroundApp);
        if (lastOpen && (!foreground.window ||
                lastForegroundApp.Matches(foreground.window, foreground.process)))
        {
            displayedApp = lastForegroundApp;
            return;
        }
        const bool displayedOpen = IsOpenAppWindow(displayedApp);
        if (!foreground.window && displayedOpen) return;
        if (!displayedOpen)
            displayedApp = lastOpen ? lastForegroundApp : ApplicationWindow{nullptr, 0, kStatusBarDesktopAppName};
        if (appNamePending || (lastAppNameRequest.Matches(foreground.window, foreground.process) &&
                GetTickCount64() < nextAppNameRequest))
            return;
        const auto receiver = std::find_if(windows.begin(), windows.end(), [](const auto& entry) {
            return entry.second && entry.second->hwnd && !entry.second->closing;
        });
        if (receiver == windows.end()) return;

        // Shell properties and executable metadata can call into providers.
        // Keep that work off the window thread and apply only current results.
        const DWORD preferred = lastForegroundApp.process;
        const bool hasFallback = lastOpen || displayedOpen;
        appNamePending = appNameWork.Submit(L"app-name", [foreground, preferred, hasFallback] {
            if (IsOpenAppWindow(foreground))
                if (auto name = ForegroundAppName(foreground.window, foreground.process); !name.empty())
                    return ApplicationWindow{foreground.window, foreground.process, std::move(name)};
            return hasFallback ? ApplicationWindow{} : FindBackgroundApp(preferred);
        }, [this, foreground](ApplicationWindow result) {
            appNamePending = false;
            const auto current = ObserveForegroundApp();
            if (!settings.foregroundAppName || !current.Matches(foreground.window, foreground.process))
                return;
            if (!IsOpenAppWindow(result))
                return;
            if (current.Matches(result.window, result.process)) lastForegroundApp = result;
            displayedApp = std::move(result);
            for (const auto& [id, window] : windows)
                if (window && !window->closing && window->hwnd)
                    InvalidateRect(window->hwnd, nullptr, FALSE);
        }, receiver->second->hwnd, kAppNameReady);
        if (appNamePending)
        {
            lastAppNameRequest = foreground;
            nextAppNameRequest = GetTickCount64() + 1000;
        }
    }
    PersonalizationSettings globalAppearance;
    PersonalizationSettings tooltipAppearance;
    StatusBarVolumeWheel volumeWheel;
    ComPtr<IDCompositionDesktopDevice> composition;
    ComPtr<IDWriteFactory> text;
    std::map<std::wstring, std::unique_ptr<Window>> windows;
    std::uint64_t nextWindowIdentity = 0;
    StatusBarFullscreenRequest fullscreenRequest;
    bool removingWindows = false;
    bool presentationEnabled = true;
    // Host-owned Shell Show Desktop transition; see StatusBar::
    // SetSystemShowDesktopActive.
    bool systemShowDesktopActive = false;
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    bool SetMetricOrderReveal(bool reveal, const Window* source)
    {
        if (metricOrderRevealActive == reveal) return false;
        metricOrderRevealActive = reveal;
        if (removingWindows) return true;
        for (const auto& [id, window] : windows)
        {
            (void)id;
            if (!window || window.get() == source || window->closing) continue;
            window->paintDirty = true;
            InvalidateRect(window->hwnd, nullptr, FALSE);
        }
        return true;
    }
    bool MatchesMaximizedApp(HMONITOR monitor, bool merged, bool requested) const
    {
        const auto& apps = merged ? dockMaximizedApps : settings.summonOnlyWhenMaximizedApps;
        if (!requested || apps.empty() || !sceneProvider) return false;
        return MatchesMaximizedApplication(sceneProvider(monitor).maximizedProcess, apps);
    }
    void CheckFullscreenWindows(bool updateAppearance = false)
    {
        if (removingWindows) return;
        struct Target { std::wstring id; std::uint64_t identity; HMONITOR monitor; };
        std::vector<Target> targets;
        std::vector<std::optional<HWND>> sources;
        for (const auto& [id, window] : windows)
            if (window && !window->closing)
            {
                targets.push_back({id, window->identity, window->monitor});
                sources.push_back(fullscreenSourceProvider
                    ? fullscreenSourceProvider(window->monitor) : std::nullopt);
            }
        for (std::size_t i = 0; i < targets.size(); ++i)
        {
            const auto& target = targets[i];
            const auto current = [&]() -> Window* {
                const auto found = windows.find(target.id);
                return found != windows.end() && found->second && !found->second->closing &&
                    found->second->identity == target.identity && found->second->monitor == target.monitor
                    ? found->second.get() : nullptr;
            };
            if (auto window = current()) window->RefreshMaximizedApp();
            if (auto window = current()) window->CheckFullscreen(sources[i], false);
            // Applying a result may notify Dock/hidden callbacks that remove or
            // replace another monitor. Never retain map iterators or Window*
            // across those callbacks, nor deliver an old sample to a new bar.
            if (updateAppearance)
                if (auto window = current(); window && window->UpdateAppearance()) window->QueuePlace();
        }
    }
    struct DropTarget { Window* window; bool pinned; std::string before; RECT indicator; };
    std::optional<DropTarget> FindDrop(std::string_view key, POINT point)
    {
        if (removingWindows || !tray || key.empty()) return {};
        for (const auto& [id, window] : windows)
        {
            if (!window || !window->InputAvailable()) continue;
            RECT bounds{}; GetWindowRect(window->hwnd, &bounds);
            if (!PtInRect(&bounds, point)) continue;
            POINT local = point; ScreenToClient(window->hwnd, &local);
            const LONG inset = MulDiv(5,static_cast<int>(window->dpi),96);
            const LONG stroke = (std::max)(2,MulDiv(2,static_cast<int>(window->dpi),96));
            const auto snapshot=tray->Current();auto visible=window->items;
            std::erase_if(visible,[&](const auto& item){return item.icon&&std::none_of(snapshot.icons.begin(),snapshot.icons.end(),[&](const auto& icon){
                return icon.key==item.icon->key&&!(icon.state&NIS_HIDDEN)&&!tray::DuplicatesControlCenter(icon)&&!icon.persistentKey.empty()&&
                    std::find(settings.pinnedTrayItems.begin(),settings.pinnedTrayItems.end(),icon.persistentKey)!=settings.pinnedTrayItems.end();
            });});
            const auto target=ResolveStatusBarTrayDrop(visible,local,inset,stroke,window->contentLayout.tray.viewport);
            if(!target)return {};
            auto probe=settings;
            if (!tray::PlaceIcon(probe,snapshot,key,target->pinned,target->before)) return {};
            return DropTarget{window.get(),target->pinned,target->before,target->indicator};
        }
        return {};
    }
    bool IsTrayDragCapture(HWND capture) const
    {
        return capture && capture == private_pointer::Capture() && !removingWindows &&
            std::any_of(windows.begin(), windows.end(), [capture](const auto& entry) {
                const auto& window = entry.second;
                return window && window->hwnd == capture && window->trayDragging && !window->pressedTray.empty();
            });
    }
    bool PreviewDrop(std::string_view key,POINT point,Window* deferred = nullptr)
    {
        if(removingWindows)return false;
        previewDragKey = key;
        const auto target=FindDrop(key,point);
        const HWND capture = key.empty() ? nullptr : private_pointer::Capture();
        const HWND trayCapture = IsTrayDragCapture(capture) ? capture : nullptr;
        for(const auto& [id,window]:windows)
        {
            if(!window)continue;
            window->UpdateTrayScrollDrag(key, point);
            window->TrackTrayDragHover(trayCapture, point);
            const std::optional<RECT> next=target&&target->window==window.get()?std::optional(target->indicator):std::nullopt;
            if(next.has_value()!=window->dropIndicator.has_value() ||
                (next&&!EqualRect(&*next,&*window->dropIndicator)))
            {window->dropIndicator=next;if(window.get()!=deferred)window->PaintInteraction();}
        }
        return target.has_value();
    }
    bool Drop(std::string_view key,POINT point)
    {
        const auto target=FindDrop(key,point);
        if (!target) return false;
        auto next = settings;
        if (!tray::PlaceIcon(next, tray->Current(), key, target->pinned, target->before)) return false;
        if (next != settings)
        {
            UpdateItemPlacement(next);
            const auto callback = trayChanged;
            if (callback) callback(next);
        }
        return true;
    }
    void CommitOrder(StatusBarOrderPreview placement, bool buttons)
    {
        const auto changed = buttons ? leftOrderChanged : metricOrderChanged;
        if (!changed) return;
        auto next = settings;
        (buttons ? next.leftOrder : next.metricOrder) = placement.order;
        if (placement.appName)
        {
            next.foregroundAppNameBefore = placement.appName->before;
            next.foregroundAppNameAfter = placement.appName->after;
        }
        if (next == settings) return;
        UpdateItemPlacement(next);
        changed(std::move(placement.order), std::move(placement.appName));
    }
    void CommitAppNameOrder(StatusBarAppNameAnchors placement)
    {
        const auto changed = appNameOrderChanged;
        if (!changed || (placement.before == settings.foregroundAppNameBefore &&
            placement.after == settings.foregroundAppNameAfter)) return;
        auto next = settings;
        next.foregroundAppNameBefore = placement.before;
        next.foregroundAppNameAfter = placement.after;
        UpdateItemPlacement(next);
        changed(std::move(placement.before), std::move(placement.after));
    }
    void UpdateItemPlacement(const StatusBarSettings& next)
    {
        settings.pinnedTrayItems = next.pinnedTrayItems;
        settings.trayOrder = next.trayOrder;
        settings.trayHorizontalScroll = next.trayHorizontalScroll;
        settings.trayPanels = next.trayPanels;
        settings.metricOrder = next.metricOrder;
        settings.leftOrder = next.leftOrder;
        settings.foregroundAppNameBefore = next.foregroundAppNameBefore;
        settings.foregroundAppNameAfter = next.foregroundAppNameAfter;
        for (const auto& [id, window] : windows)
            if (window) window->Paint(false, true);
    }
    Impl(std::shared_ptr<widget_runtime::WidgetSystemDataProvider> source,
        Activate action, Hidden hide, Error report, DrawBackground draw, std::shared_ptr<tray::Service> shared)
        : data(std::move(source)), sharedTray(std::move(shared)), activate(std::move(action)), hidden(std::move(hide)), error(std::move(report)), drawBackground(std::move(draw)) {}
    void Close()
    {
        ClearForegroundApp();
        for (const auto& [id,window] : windows) if(window) window->EndDragFeedback();
        // A panel-origin drag can end from Window::~Window -> hidden. Its
        // cross-surface cleanup must not iterate a map during clear/erase.
        removingWindows=true;
        windows.clear();
        removingWindows=false;
        tray.reset();
        inputMethod.reset();
        volumeWheel.Reset();
        if (data) { data->RemoveConsumer("statusBar"); data->Controls()->RemoveConsumer("statusBarVolume"); }
    }
    void Demand(const char* topic, bool enabled, int interval = 1000)
    {
        if (!data) return;
        if (enabled) data->StartTopic("statusBar", topic, std::chrono::milliseconds(interval));
        else data->StopTopic("statusBar", topic);
    }
    void UpdateInformationDemand()
    {
        const bool enabled = !gameModeInformationMasked;
        Demand("system.cpu", enabled && settings.cpu);
        Demand("system.cpu.telemetry", enabled && settings.ShowsCpuDetails(), 2000);
        Demand("system.memory", enabled && settings.memory);
        Demand("system.gpu", enabled && settings.ShowsGpuDetails());
        Demand("system.gpu.telemetry", enabled && settings.processorPower, 2000);
        Demand("system.network.traffic", enabled && settings.traffic);
        Demand("system.storage.io", enabled && settings.diskIo);
    }
};

StatusBar::StatusBar(std::shared_ptr<widget_runtime::WidgetSystemDataProvider> data,
    Activate activate, Hidden hidden, Error error, DrawBackground drawBackground, std::shared_ptr<tray::Service> sharedTray)
    : impl_(std::make_unique<Impl>(std::move(data), std::move(activate), std::move(hidden), std::move(error), std::move(drawBackground), std::move(sharedTray))) {}
StatusBar::~StatusBar() { Close(); }
void StatusBar::Close() { impl_->Close(); }
void StatusBar::ReleaseGraphicsResources()
{
    auto& self = *impl_;
    for (auto& [id, window] : self.windows)
    {
        (void)id;
        if (!window) continue;
        window->Hide();
        window->tooltip.Close();
        window->backdrop.Reset();
        if (window->target) (void)window->target->SetRoot(nullptr);
        window->surface.Reset(); window->backgroundSurface.Reset();
        window->drawResources.Reset();
        window->partialHoverUpdates = true;
        window->contentVisual.Reset(); window->visual.Reset(); window->mergedOpacity.Reset(); window->target.Reset();
        window->mergedPresentation.compositorSlide = false;
        window->appearanceDirty = window->backgroundDirty = window->paintDirty = true;
    }
    self.composition.Reset(); self.text.Reset();
}
HRESULT StatusBar::ShowInputMethod(RECT anchor, bool context, bool layoutPanel)
{
    return impl_->settings.enabled && impl_->settings.inputMethod && impl_->inputMethod ?
        impl_->inputMethod->Show(anchor, context, layoutPanel) : E_UNEXPECTED;
}
std::function<status_bar_input_method::ModeAction()> StatusBar::PrepareInputModeToggle(HWND owner)
{
    if (!impl_->inputMethod || impl_->removingWindows) return {};
    // The clicked monitor can still show the previous mode when a newer
    // sample is already available. Use the item the user actually saw.
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing || window->hwnd != owner) continue;
        for (const auto& item : window->items)
            if (item.action == StatusBarAction::InputMethod && !item.widget)
                return impl_->inputMethod->PrepareModeToggle(item.text);
    }
    return {};
}
void StatusBar::RequestInputMethodSample()
{
    if (impl_->inputMethod) impl_->inputMethod->RequestSelectionSample();
}
bool StatusBar::IsInputMethodWorkerThread(DWORD thread) const noexcept
{
    return impl_->inputMethod && impl_->inputMethod->OwnsWorkerThread(thread);
}
bool StatusBar::InputMethodSampleReady() const
{
    return !impl_->inputMethod || impl_->inputMethod->SelectionSampleReady();
}
void StatusBar::RefreshInputMethodSelection(
    std::vector<status_bar_input_method::Choice>& choices, bool& menuAvailable) const
{
    if (impl_->inputMethod) impl_->inputMethod->RefreshSelection(choices, menuAvailable);
}
std::shared_ptr<tray::Service> StatusBar::Tray() const { return impl_->tray; }
void StatusBar::SetSharedTray(std::shared_ptr<tray::Service> service) { impl_->sharedTray = std::move(service); }
void StatusBar::SetTrayDragHandlers(std::function<void(const StatusBarSettings&)> changed,
    std::function<bool(std::string_view, POINT)> dropOutside)
{ impl_->trayChanged = std::move(changed); impl_->dropOutside = std::move(dropOutside); }
void StatusBar::SetMetricOrderChanged(OrderChanged changed)
{ impl_->metricOrderChanged = std::move(changed); }
void StatusBar::SetLeftOrderChanged(OrderChanged changed)
{ impl_->leftOrderChanged = std::move(changed); }
void StatusBar::SetAppNameOrderChanged(std::function<void(std::string, std::string)> changed)
{ impl_->appNameOrderChanged = std::move(changed); }
void StatusBar::SetOrderDragHint(std::function<void(std::optional<POINT>, bool)> hint)
{ impl_->orderDragHint = std::move(hint); }
bool StatusBar::DropTrayIcon(std::string_view key, POINT screen) { return impl_->Drop(key, screen); }
bool StatusBar::PreviewTrayDrop(std::string_view key, POINT screen) { return impl_->PreviewDrop(key,screen); }
bool StatusBar::IsTrayDragCapture(HWND capture) const { return impl_->IsTrayDragCapture(capture); }
void StatusBar::SetTrayDragFeedback(TrayDragFeedback feedback) { impl_->dragFeedback=std::move(feedback); }
void StatusBar::SetWidgetCallbacks(WidgetItemsProvider items, std::function<bool()> revealActive, WidgetPointerHandler pointer)
{
    impl_->widgetItems = std::move(items);
    impl_->widgetRevealActive = std::move(revealActive);
    impl_->widgetPointer = std::move(pointer);
}

void StatusBar::RefreshWidgets(bool dockOnly, HMONITOR monitor)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing || (dockOnly && !window->mergedDockHeight) ||
            (monitor && monitor != window->monitor)) continue;
        window->Paint(false, true);
    }
}

void StatusBar::SetGameModeMasks(bool dockWidgets, bool information)
{
    const bool informationChanged = impl_->gameModeInformationMasked != information;
    const bool dockChanged = impl_->gameModeDockMasked != dockWidgets;
    if (!informationChanged && !dockChanged) return;
    impl_->gameModeDockMasked = dockWidgets;
    impl_->gameModeInformationMasked = information;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && (informationChanged || window->mergedDockHeight))
            window->backgroundDirty = window->paintDirty = true;
    }
    if (informationChanged && !impl_->windows.empty()) impl_->UpdateInformationDemand();
    RefreshWidgets(!informationChanged);
}

void StatusBar::RefreshWidgetFrame(HMONITOR monitor, std::wstring_view widgetId, RECT localDamage, bool dock)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && (!dock || window->mergedDockHeight) && window->monitor == monitor)
            window->PaintWidgetFrame(widgetId, localDamage, dock);
    }
}

bool StatusBar::IsMetricOrderRevealActive() const { return impl_->metricOrderRevealActive; }

std::optional<BarWidgetDropTarget> StatusBar::FindWidgetDropTarget(POINT screen,
    std::wstring_view sourceId, BarWidgetDropCapabilities allowed, const WidgetDropMeasure& measure) const
{
    if (impl_->removingWindows || !allowed) return {};
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || !window->InputAvailable()) continue;
        RECT bounds{};
        if (!GetWindowRect(window->hwnd, &bounds) || !PtInRect(&bounds, screen)) continue;
        POINT point = screen;
        ScreenToClient(window->hwnd, &point);
        const auto& layout = window->contentLayout;
        const bool merged = window->mergedDockHeight > 0;
        RECT client{};
        if (!GetClientRect(window->hwnd, &client)) continue;
        const auto zones = StatusBarWidgetDropGuides(window->items, layout, client, window->TrayScale(), allowed, merged);
        auto zone = std::ranges::find_if(zones, [&](const auto& candidate) {
            return candidate.verticalLine && PtInRect(&candidate.bounds, point);
        });
        if (zone == zones.end())
            for (auto candidate = zones.begin(); candidate != zones.end(); ++candidate)
            {
                if (!PtInRect(&candidate->bounds, point)) continue;
                if (zone == zones.end() ||
                    candidate->bounds.right - candidate->bounds.left < zone->bounds.right - zone->bounds.left)
                    zone = candidate;
            }
        auto position = zone == zones.end() ? WidgetBarPosition::Desktop :
            kWidgetDropPositions[static_cast<size_t>(zone - zones.begin())];
        if (position == WidgetBarPosition::Desktop)
        {
            const auto& previous = window->widgetDropPreview;
            const auto stillAllowed = [&](WidgetBarPosition lane) {
                if (IsDockWidgetPosition(lane)) return merged && allowed.dock;
                return lane == WidgetBarPosition::StatusMixed ? allowed.content : allowed.icons;
            };
            if (previous && stillAllowed(previous->position) && (window->widgetDropSource == sourceId ||
                (!sourceId.empty() && previous->memberOwnerId == sourceId)) &&
                ((window->paintedInteraction.indicator && PtInRect(&*window->paintedInteraction.indicator, point)) ||
                    PtInRect(&previous->marker, screen)))
                return previous;
            if (!merged || !allowed.dock || !PtInRect(&layout.dockCenter, point)) continue;
            const LONG midpoint = layout.dockCenter.left + (layout.dockCenter.right - layout.dockCenter.left) / 2;
            position = point.x < midpoint ? WidgetBarPosition::DockLeading : WidgetBarPosition::DockTrailing;
        }
        auto target = ResolveStatusBarWidgetDropTarget(window->items, point, layout, position);
        if (!target) continue;

        const bool trailing = IsTrailingWidgetPosition(target->position);
        RECT viewport = target->position == WidgetBarPosition::StatusTrailing ? layout.statusRight.viewport :
            target->position == WidgetBarPosition::DockTrailing ? layout.dockRight.viewport : layout.left.viewport;
        const bool nativeIcon = target->position == WidgetBarPosition::StatusLeading ||
            target->position == WidgetBarPosition::StatusTrailing;
        const LONG requested = measure && !nativeIcon ? measure(target->position, window->monitor, window->dpi,
            static_cast<int>(window->height)) : 0;
        const LONG extent = requested > 0 ? requested : static_cast<LONG>(std::ceil(28.f * window->TrayScale()));
        const LONG boundary = target->marker.left;
        if (target->neighbor.empty() && target->mixedNeighbor.empty() && target->leftNeighbor.empty())
        {
            GetClientRect(window->hwnd, &viewport);
            if (merged && !IsRectEmpty(&layout.dockCenter))
            {
                if (trailing) viewport.left = layout.dockCenter.right;
                else viewport.right = layout.dockCenter.left;
            }
        }
        target->marker = BarWidgetPlacementFrame(viewport, false,
            boundary - (trailing ? extent : 0), extent, false);
        if (IsRectEmpty(&target->marker)) continue;
        target->statusMonitor = window->monitor;
        target->requestedExtent = extent;
        MapWindowPoints(window->hwnd, nullptr, reinterpret_cast<POINT*>(&target->marker), 2);
        if (!IsRectEmpty(&target->stackFrame))
            MapWindowPoints(window->hwnd, nullptr, reinterpret_cast<POINT*>(&target->stackFrame), 2);
        return target;
    }
    return {};
}

void StatusBar::SetWidgetDropPreview(const BarWidgetDropTarget* target, std::wstring_view sourceId,
    BarWidgetDropCapabilities guides)
{
    if (impl_->removingWindows) return;
    const bool guidesChanged = std::exchange(impl_->widgetDropGuides, guides) != guides;
    const auto desired = target ? std::optional(*target) : std::nullopt;
    const std::wstring source(sourceId);
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing) continue;
        const BarWidgetDropTarget* preview = nullptr;
        std::optional<RECT> indicator;
        if (desired && desired->statusMonitor == window->monitor && window->InputAvailable())
        {
            if (desired->stackTarget.empty() || desired->renderMapping)
                preview = &*desired;
            else
            {
                RECT bounds{}, marker{};
                if (GetWindowRect(window->hwnd, &bounds) && IntersectRect(&marker, &desired->marker, &bounds))
                {
                    MapWindowPoints(nullptr, window->hwnd, reinterpret_cast<POINT*>(&marker), 2);
                    indicator = marker;
                }
            }
        }
        const auto& previous = window->widgetDropPreview;
        const bool samePreview = preview ? previous && window->widgetDropSource == source &&
            static_cast<bool>(preview->renderMapping) == static_cast<bool>(previous->renderMapping) &&
            preview->stackTarget == previous->stackTarget &&
            preview->memberOwnerId == previous->memberOwnerId &&
            preview->wholeStack == previous->wholeStack &&
            preview->position == previous->position && preview->neighbor == previous->neighbor &&
            preview->mixedNeighbor == previous->mixedNeighbor && preview->leftNeighbor == previous->leftNeighbor &&
            preview->afterAppName == previous->afterAppName &&
            preview->afterNeighbor == previous->afterNeighbor && preview->requestedExtent == previous->requestedExtent &&
            (!preview->neighbor.empty() || !preview->mixedNeighbor.empty() || !preview->leftNeighbor.empty() ||
                preview->index == previous->index) :
            !previous;
        const bool sameIndicator = indicator.has_value() == window->widgetDropIndicator.has_value() &&
            (!indicator || EqualRect(&*indicator, &*window->widgetDropIndicator));
        if (samePreview && sameIndicator && !guidesChanged) continue;
        if (previous || preview || guidesChanged) window->paintDirty = true;
        window->widgetDropPreview = preview ? std::optional(*preview) : std::nullopt;
        window->widgetDropSource = preview ? source : std::wstring{};
        window->widgetDropIndicator = indicator;
        if (desired || guides) window->PaintInteraction();
        else InvalidateRect(window->hwnd, nullptr, FALSE);
    }
}

void StatusBar::SetTrayExpanded(HMONITOR monitor, bool expanded)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || window->trayExpanded == expanded) continue;
        window->trayExpanded = expanded;
        window->paintDirty = true;
        if (window->hwnd) InvalidateRect(window->hwnd, nullptr, FALSE);
    }
}
void StatusBar::SetDockChanged(std::function<void(bool)> changed) { impl_->dockChanged = std::move(changed); }
bool StatusBar::RepairReservedLayers(HMONITOR monitor, window_observation::ReservedLayerPass pass)
{
    if (impl_->removingWindows || !impl_->presentationEnabled) return true;
    bool restored = true;
    for (const auto& [id, window] : impl_->windows)
        if (window && (!monitor || window->monitor == monitor) &&
            !window->RepairReservedLayer(pass))
            restored = false;
    return restored;
}
void StatusBar::SetMergedDockContentBounds(HMONITOR monitor, RECT screenBounds)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight ||
            EqualRect(&window->dockContentScreenBounds, &screenBounds)) continue;
        window->dockContentScreenBounds = screenBounds;
        window->paintDirty = true;
        if (window->hwnd) InvalidateRect(window->hwnd, nullptr, FALSE);
    }
}
void StatusBar::SetDockStateProvider(std::function<StatusBarDockState(HMONITOR)> provider)
{ impl_->dockStateProvider = std::move(provider); }
void StatusBar::SetInteractionSessionProvider(std::function<bool(HMONITOR)> provider)
{ impl_->interactionSessionProvider = std::move(provider); }
void StatusBar::SetMergedAppearanceProvider(std::function<PersonalizationSettings(HMONITOR)> provider)
{ impl_->mergedAppearanceProvider = std::move(provider); }
void StatusBar::RefreshDockState(HMONITOR monitor, bool dockDismissed)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor) continue;
        if (dockDismissed && !window->mergedDockHeight) window->fullscreenState.DismissReveal();
        window->CheckFullscreen();
    }
}
void StatusBar::ApplyMergedDockPresentation(HMONITOR monitor, const StatusBarDockPresentation& frame)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor) window->ApplyDockPresentation(frame);
    }
}
bool StatusBar::StartMergedDockSlide(HMONITOR monitor, IDCompositionAnimation* offset,
    const popup_motion_curve::Timeline& progress)
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->mergedDockHeight)
            return window->StartDockSlide(offset, progress);
    }
    return false;
}
bool StatusBar::PrepareMergedDockPresentation(HMONITOR monitor, const StatusBarDockPresentation& frame)
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor) return window->PrepareDockPresentation(frame);
    }
    return false;
}
HWND StatusBar::MergedPresentationBottomWindow(HMONITOR monitor) const
{
    if (impl_->removingWindows) return nullptr;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight ||
            !IsWindowVisible(window->hwnd)) continue;
        const HWND next = GetWindow(window->hwnd, GW_HWNDNEXT);
        return window->backdrop.IsBackdropWindow(next) ? next : window->hwnd;
    }
    return nullptr;
}
HWND StatusBar::InteractionWindow(HMONITOR monitor) const
{
    if (impl_->removingWindows) return nullptr;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->InputAvailable()) return window->hwnd;
    }
    return nullptr;
}
bool StatusBar::DismissMergedBackground(HMONITOR monitor, POINT screen)
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight ||
            !window->InputAvailable() || !PtInRect(&window->placedBounds, screen)) continue;
        POINT local = screen;
        ScreenToClient(window->hwnd, &local);
        if (HitTestStatusBarItems(window->items, local)) return false;
        window->interaction.Press(window->items, local, false, false, [&] {
            if (impl_->pointerPressed) impl_->pointerPressed(false);
        });
        window->DismissSurfaces();
        return true;
    }
    return false;
}
bool StatusBar::IsInteractionAvailable(HMONITOR monitor) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor)
            return window->InputAvailable();
    }
    return false;
}
bool StatusBar::HasInteractionSession(HMONITOR monitor) const
{
    return !impl_->removingWindows && impl_->interactionSessionProvider &&
        impl_->interactionSessionProvider(monitor);
}
bool StatusBar::HasTrayMenuSession(HMONITOR monitor) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor) return window->ActiveTrayMenu();
    }
    return false;
}
bool StatusBar::ContainsTrayMenuPoint(HMONITOR monitor, POINT screen) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor)
            return window->ActiveTrayMenu() && window->trayMenu.ContainsPoint(screen);
    }
    return false;
}
void StatusBar::CancelTrayMenuSession(HMONITOR monitor)
{
    if (impl_->removingWindows) return;
    bool changed = false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && (!monitor || window->monitor == monitor)) changed = window->CancelTrayMenu() || changed;
    }
    // Clear every requested window before invoking policy, which can query us.
    if (changed && impl_->dockChanged) impl_->dockChanged(false);
}
namespace
{
bool IsPrivatePointerItem(const StatusBarItem& item, const StatusBarSettings& settings)
{
    if (item.gameModeMasked || IsRectEmpty(&item.bounds)) return false;
    if (item.widget) return !item.widget->id.empty();
    if (item.action == StatusBarAction::Tray) return true;
    if (item.action == StatusBarAction::ShowDesktop) return settings.showDesktop;
    if (item.action == StatusBarAction::ControlCenter)
        return ResolveStatusBarClick(item.action, false, settings, StatusBarSupportsSystemQuickSettings()) ==
            StatusBarAction::ControlCenter;
    return IsStatusBarMetric(item.action) || item.action == StatusBarAction::InputMethod ||
        (item.action == StatusBarAction::InputMethodPanel && !settings.inputMethodSystemPanel);
}
}
std::vector<StatusBar::PrivatePointerTarget> StatusBar::PrivatePointerTargets() const
{
    std::vector<PrivatePointerTarget> targets;
    if (impl_->removingWindows) return targets;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing || !window->InputAvailable()) continue;
        for (const auto& item : window->items)
        {
            if (!IsPrivatePointerItem(item, impl_->settings)) continue;
            auto bounds = item.bounds;
            MapWindowPoints(window->hwnd, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
            if (item.widget)
                targets.push_back({window->hwnd, item.widget->id, bounds, IsDockWidgetPosition(item.widget->position), item.tip,
                    item.readings.empty() ? std::wstring{} : StatusBarDisplayText(item, window->height, window->TrayScale(),
                        window->mergedDockHeight > 0)});
            else if (item.action == StatusBarAction::Tray)
                targets.push_back({window->hwnd, {}, bounds, false, {}, {}, {}, item.action, item.icon.has_value()});
            else if (IsStatusBarMetric(item.action))
                targets.push_back({window->hwnd, {}, bounds, false, item.tip,
                    StatusBarDisplayText(item, window->height, window->TrayScale(), window->mergedDockHeight > 0),
                    item.key, item.action});
            else
                targets.push_back({window->hwnd, {}, bounds, false, item.tip,
                    item.action == StatusBarAction::InputMethod ? item.text : std::wstring{}, {}, item.action});
        }
    }
    return targets;
}

bool StatusBar::OwnsPrivatePointerHost(HWND window) const
{
    return window && !impl_->removingWindows && std::ranges::any_of(impl_->windows, [window](const auto& entry) {
        return entry.second && !entry.second->closing && entry.second->hwnd == window;
    });
}

HWND StatusBar::PrivatePointerWindowAt(POINT screen) const
{
    if (impl_->removingWindows) return nullptr;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing || !window->InputAvailable()) continue;
        auto local = screen;
        if (!ScreenToClient(window->hwnd, &local) || !window->OwnsPointer(local)) continue;
        const auto hit = HitTestStatusBarItems(window->items, local);
        if (!hit || *hit >= window->items.size()) continue;
        const auto& item = window->items[*hit];
        if (IsPrivatePointerItem(item, impl_->settings)) return window->hwnd;
    }
    return nullptr;
}

bool StatusBar::ContainsPoint(POINT screen) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->closing) continue;
        auto local = screen; ScreenToClient(window->hwnd, &local);
        if (window->OwnsPointer(local)) return true;
    }
    return false;
}
std::vector<StatusBarKeyboardTarget> StatusBar::KeyboardTargets(bool horizontal) const
{
    std::vector<StatusBarKeyboardTarget> targets;
    if (impl_->removingWindows) return targets;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || !window->InputAvailable()) continue;
        const auto focused = window->InteractionVisual().focused;
        for (std::size_t i = 0; i < window->items.size(); ++i)
        {
            const auto& item = window->items[i];
            if (item.gameModeMasked || item.action == StatusBarAction::None || item.action == StatusBarAction::ShowDesktop ||
                (item.widget && item.widget->id.empty()))
                continue;
            RECT bounds = horizontal && focused && !IsRectEmpty(&item.contentBounds) ?
                item.contentBounds : item.bounds;
            if (IsRectEmpty(&bounds)) continue;
            MapWindowPoints(window->hwnd, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
            auto identity = StatusBarTargetOf(item);
            targets.push_back({window->hwnd, std::move(identity.key), identity.action, identity.tray,
                bounds, focused == i});
        }
    }
    return targets;
}

bool StatusBar::FocusFromDesktop(const StatusBarKeyboardTarget& target)
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->hwnd != target.window || !window->InputAvailable()) continue;
        const StatusBarTarget identity{target.key, target.tray, target.action};
        const auto item = std::find_if(window->items.begin(), window->items.end(), [&](const auto& item) {
            return StatusBarTargetOf(item) == identity;
        });
        if (item == window->items.end()) return false;
        window->desktopKeyboardFocus = true;
        window->interaction.focused = static_cast<std::size_t>(item - window->items.begin());
        window->ShowKeyboardFocus();
        return true;
    }
    return false;
}

bool StatusBar::InvokeDesktopKeyboardFocus(bool repeated, bool contextMenu)
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || !window->desktopKeyboardFocus || !window->keyboardFocusVisible ||
            !window->InputAvailable()) continue;
        const auto index = window->interaction.focused;
        if (!index || *index >= window->items.size() || IsRectEmpty(&window->items[*index].bounds))
            return false;
        if (!repeated)
        {
            const bool context = contextMenu ||
                window->items[*index].action == StatusBarAction::MenuForegroundAppName;
            window->ActivateItem(index, context, contextMenu);
        }
        return true;
    }
    return false;
}

bool StatusBar::ClearDesktopKeyboardFocus()
{
    bool changed = false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || !std::exchange(window->desktopKeyboardFocus, false)) continue;
        window->keyboardFocusVisible = false;
        if (window->hwnd) InvalidateRect(window->hwnd, nullptr, FALSE);
        changed = true;
    }
    return changed;
}
std::vector<RECT> StatusBar::InputBounds() const
{
    std::vector<RECT> bounds;
    if (impl_->removingWindows) return bounds;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->InputAvailable() && !IsRectEmpty(&window->placedBounds))
            bounds.push_back(window->placedBounds);
    }
    return bounds;
}
HWND StatusBar::RegisteredAppBarWindow(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->appbar.Registered())
            return window->hwnd;
    }
    return nullptr;
}
RECT StatusBar::AvailableWorkArea(HMONITOR monitor, RECT area) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor) continue;
        if (window->appbar.Registered())
            return ConstrainStatusBarWorkArea(area, window->appbar.Bounds(), window->appbar.Edge());
        // A maximized app borrows this strip from the Shell. Keep it in the
        // desktop layout so icons and Dock sizing stay put under that app.
        if (window->AllowsOverlap() && !window->mergedDockAllowsDesktopOverlap && window->positioned && !window->failed)
            return ConstrainStatusBarWorkArea(area, window->placedBounds, Edge(window->monitorLayout.position));
    }
    return area;
}
RECT StatusBar::MergedSizingWorkArea(HMONITOR monitor, RECT area) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->mergedDockHeight)
            return window->appbar.RestoreWorkArea(area);
    }
    return area;
}
void StatusBar::PrepareDockReveal(HMONITOR monitor, HWND fullscreenSource)
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor) continue;
        window->CheckFullscreen(fullscreenSource, false);
        window->fullscreenState.BeginDockReveal(!window->mergedDockHeight);
        window->dockFullscreenProcess = 0;
        if (const HWND source = window->fullscreenState.DockSource())
            GetWindowThreadProcessId(source, &window->dockFullscreenProcess);
        // The independent bar can now accept the whole down/up/open sequence,
        // even if Dock's own hover or launch session ends in the meantime.
        if (!window->mergedDockHeight) window->CheckFullscreen(fullscreenSource, false);
    }
}
bool StatusBar::HasTemporaryReveal(HMONITOR monitor) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && !window->mergedDockHeight)
            return window->fullscreenState.Revealed() || window->revealState.Revealed();
    }
    return false;
}
bool StatusBar::CanRevealFromTouch(HMONITOR monitor) const
{
    if (impl_->removingWindows) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->UsesEdgeReveal() &&
            window->positioned && !window->closing && !window->failed && !window->fullscreenObserved &&
            !window->revealState.Revealed()) return true;
    }
    return false;
}
void StatusBar::RevealFromTouch(HMONITOR monitor)
{
    if (!CanRevealFromTouch(monitor)) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && !window->mergedDockHeight)
        {
            window->revealState.Reveal();
            POINT cursor{};
            if (GetCursorPos(&cursor)) window->touchRevealCursor = cursor;
            window->CheckFullscreen();
        }
    }
}
void StatusBar::DismissTemporaryReveal(HMONITOR monitor)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || (monitor && window->monitor != monitor) || window->mergedDockHeight ||
            (!window->fullscreenState.Revealed() && !window->revealState.Revealed())) continue;
        window->revealState.Dismiss();
        window->touchRevealCursor.reset();
        window->fullscreenState.DismissReveal();
        // Let the existing popup close path consume the outside down first.
        QueueFullscreen(window->hwnd);
    }
}
void StatusBar::SetGraphicsFailureHandler(std::function<void(HRESULT)> handler) { impl_->graphicsFailure = std::move(handler); }
void StatusBar::SetPointerPressed(std::function<void(bool)> pressed) { impl_->pointerPressed = std::move(pressed); }
void StatusBar::SetSceneProvider(std::function<StatusBarSceneState(HMONITOR)> provider)
{
    impl_->sceneProvider = std::move(provider);
    for (auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->UpdateAppearance()) window->QueuePlace();
    }
}
void StatusBar::SetFullscreenSourceProvider(
    std::function<std::optional<HWND>(HMONITOR)> provider)
{
    impl_->fullscreenSourceProvider = std::move(provider);
}
void StatusBar::NotifyWindowObservations()
{
    for (const auto& [id, window] : impl_->windows)
        if (window && !window->closing)
        {
            QueueFullscreen(window->hwnd);
            return;
        }
}
void StatusBar::RefreshAdjacentDockEdge(HMONITOR monitor)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor) continue;
        window->RefreshAdjacentDockEdge();
        return;
    }
}
void StatusBar::ObserveForeground(HWND foreground, DWORD eventTime)
{
    for (const auto& [id, window] : impl_->windows)
        if (window && !window->closing)
            PostMessageW(window->hwnd, kForeground,
                reinterpret_cast<WPARAM>(foreground), static_cast<LPARAM>(eventTime));
    // A retained Dock fullscreen source also depends on foreground ownership.
    // Reconcile it even when the observed fullscreen HWND did not change.
    NotifyWindowObservations();
}
std::optional<StatusBar::WidgetPreview> StatusBar::PrepareWidgetPreview(
    HMONITOR monitor, WidgetBarPosition position, int extent, int cropWidth) const
{
    if (extent <= 0 || cropWidth <= 0 || impl_->removingWindows) return {};
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || window->failed || !window->positioned) continue;
        const auto screen = window->placedBounds;
        const LONG width = screen.right - screen.left, height = screen.bottom - screen.top;
        if (width <= 0 || height <= 0) return {};
        const float scale = window->TrayScale();
        const bool merged = window->mergedDockHeight > 0;
        const bool search = window->dockQuickSearch;
        const bool clockRight = impl_->settings.timeNotificationRightAligned;
        auto text = impl_->text;
        StatusBarDrawResources resources;
        if (FAILED(resources.PrepareText(text.Get(), scale))) return {};

        // Reuse the drop layout on a private copy. In particular, revealing
        // the new item must not scroll the live bar or change its hit targets.
        auto items = window->items;
        auto layout = window->contentLayout;
        layout.previewingOrder = true;
        BarWidgetDropTarget pending;
        pending.position = position;
        pending.requestedExtent = extent;
        pending.index = items.size();
        InsertStatusBarWidgetDropPreview(items, pending, {});
        ApplyStatusBarAppNameOrder(items, impl_->settings.foregroundAppNameBefore,
            impl_->settings.foregroundAppNameAfter, merged && search);
        const auto gap = std::find_if(items.begin(), items.end(), [](const auto& item) {
            return item.key == kStatusBarWidgetDropPreviewKey;
        });
        const auto arrange = [&] {
            return ArrangeStatusBarContent(text.Get(), resources.format.Get(), resources.readoutDigitAdvance,
                items, width, height, scale, merged, clockRight, layout, search, nullptr);
        };
        if (gap == items.end() || FAILED(arrange())) return {};
        auto& lane = position == WidgetBarPosition::StatusTrailing ? layout.statusRight :
            position == WidgetBarPosition::DockTrailing ? layout.dockRight : layout.left;
        if (lane.Reveal(gap->contentBounds) && FAILED(arrange())) return {};
        const RECT slot = gap->contentBounds;
        if (IsRectEmpty(&slot)) return {};

        // Only move the viewport. Never squeeze a monitor's worth of icons
        // into the preview. Near an end, take the extra context on the other side.
        const LONG left = std::clamp((slot.left + slot.right - cropWidth) / 2, 0L,
            std::max(0L, width - cropWidth));
        const RECT crop{left, 0, left + cropWidth, height};
        WidgetPreview result;
        result.slot = slot;
        OffsetRect(&result.slot, -left, 0);
        if (merged && IntersectRect(&result.dock, &crop, &layout.dockContent))
        {
            result.dock = layout.dockContent;
            OffsetRect(&result.dock, -left, 0);
        }
        result.screenBounds = crop;
        OffsetRect(&result.screenBounds, screen.left, screen.top);
        result.draw = [items = std::move(items), layout = std::move(layout), text, width, height,
            scale, merged, search, clockRight, crop, appearance = window->appearance,
            palette = window->retainedPalette.value_or(StatusBarPalette{})](ID2D1DeviceContext* context, RECT band) mutable {
            D2D1_MATRIX_3X2_F saved{};
            context->GetTransform(&saved);
            context->SetTransform(D2D1::Matrix3x2F::Translation(
                static_cast<float>(band.left - crop.left), static_cast<float>(band.top)));
            DrawStatusBarContent(context, text.Get(), items, width, height, scale, appearance, palette,
                {}, false, 0, merged, clockRight, &layout, search, &crop);
            context->SetTransform(saved);
        };
        return result;
    }
    return {};
}

PersonalizationSettings StatusBar::AppearanceForMonitor(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor) return window->appearance;
    }
    return ResolveStatusBarAppearance(impl_->settings.theme, impl_->globalAppearance);
}
bool StatusBar::MergedDockReservesSpace(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->mergedDockHeight)
            return window->ReservesSpace();
    }
    return false;
}
bool StatusBar::MergesDock(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->mergedDockHeight) return true;
    }
    return false;
}
std::optional<RECT> StatusBar::MergedDockArea(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight || window->failed ||
            !window->positioned) continue;
        const auto bounds = window->placedBounds;
        const LONG width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
        auto center = MergedStatusBarCenter(width, height, window->TrayScale(),
            window->contentLayout.mergedCenterWidthScalePercent);
        OffsetRect(&center, bounds.left, bounds.top); return center;
    }
    return {};
}
std::optional<RECT> StatusBar::MergedStripBounds(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor && window->mergedDockHeight &&
            !window->failed && window->positioned) return window->placedBounds;
    }
    return {};
}
bool StatusBar::HasMergedGlassBackdrop(HMONITOR monitor) const
{
    if (impl_->removingWindows || HighContrast()) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight ||
            window->failed || !window->positioned || !window->appearance.glassEnabled ||
            !window->backdrop.IsAvailable() || window->backdrop.PanelCount() == 0) continue;
        return true;
    }
    return false;
}

void StatusBar::ApplyMergedDockIconGlass(HMONITOR monitor, ID2D1Device* drawDevice,
    std::vector<PanelBackdropIcon>& screenIcons)
{
    if (impl_->removingWindows) return;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->monitor != monitor || !window->mergedDockHeight ||
            window->failed || !window->positioned || !window->backdrop.IsAvailable()) continue;
        for (auto& icon : screenIcons)
            icon.Offset(window->glassPadding.left - window->placedBounds.left,
                window->glassPadding.top - window->placedBounds.top);
        const auto key = reinterpret_cast<std::uintptr_t>(window.get());
        if (!window->backdrop.SetPanelIconRegions(key, drawDevice, screenIcons, true))
            (void)window->backdrop.SetPanelIconRegions(key, drawDevice, {}, true);
        window->backdrop.CommitDeferredFrame();
        return;
    }
}
bool StatusBar::IsFullscreen(HMONITOR monitor) const
{
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (window && window->monitor == monitor) return window->fullscreenObserved;
    }
    return false;
}
bool StatusBar::PostActivation(HWND owner, std::function<void()> callback)
{
    if (impl_->removingWindows || !owner || !callback) return false;
    for (const auto& [id, window] : impl_->windows)
    {
        (void)id;
        if (!window || window->hwnd != owner || !window->InputAvailable()) continue;
        return window->activation.Post(owner, kActivate, std::move(callback));
    }
    return false;
}
void StatusBar::Configure(StatusBarSettings settings, const PersonalizationSettings& global,
    const std::vector<StatusBarMonitor>& monitors,
    IDCompositionDesktopDevice* composition, IDWriteFactory* text,
    const PersonalizationSettings* tooltipAppearance, DrawBackground drawTooltipBackground, std::size_t physicalMonitorCount,
    const std::vector<std::wstring>& dockMaximizedApps)
{
    NormalizeStatusBarSettings(settings);
    auto& self = *impl_;
    const auto& nextTooltip = tooltipAppearance ? *tooltipAppearance : global;
    const auto monitorCount = physicalMonitorCount ? physicalMonitorCount : monitors.size();
    int availableRoles = 0;
    for (const auto& monitor : monitors)
        availableRoles |= MonitorRoleMask(monitor.role, monitorCount);
    const bool availableRolesChanged = self.availableMonitorRoles != availableRoles;
    if (settings.enabled && !monitors.empty() && self.tray &&
        self.composition.Get() == composition && self.text.Get() == text &&
        self.globalAppearance == global && self.tooltipAppearance == nextTooltip &&
        !availableRolesChanged && self.dockMaximizedApps == dockMaximizedApps &&
        (settings.pinnedTrayItems != self.settings.pinnedTrayItems || settings.trayOrder != self.settings.trayOrder ||
            settings.trayHorizontalScroll != self.settings.trayHorizontalScroll || settings.trayPanels != self.settings.trayPanels ||
            settings.metricOrder != self.settings.metricOrder) &&
        self.windows.size() == monitors.size() &&
        std::all_of(monitors.begin(), monitors.end(), [&](const auto& monitor) {
            const auto found = self.windows.find(monitor.id);
            if (found == self.windows.end() || !found->second) return false;
            const auto& window = *found->second;
            const auto layout = Impl::Window::EffectiveLayout(monitor, settings);
            return window.positioned && window.monitor == monitor.monitor && window.monitorLayout == layout &&
                window.desktopHost == monitor.desktopHost &&
                window.mergedDockAllowsDesktopOverlap == monitor.mergedDockAllowsDesktopOverlap &&
                window.reserveRequested == Impl::Window::RequestsSpace(monitor, layout) &&
                window.monitorRoles == MonitorRoleMask(monitor.role, monitorCount) &&
                window.firstAvailableMonitor == (&monitor == &monitors.front()) &&
                window.mergedDockHeight == monitor.mergedDockHeight &&
                window.contentLayout.mergedCenterWidthScalePercent == monitor.mergedCenterWidthScalePercent;
        }))
    {
        auto comparable = self.settings;
        comparable.pinnedTrayItems = settings.pinnedTrayItems;
        comparable.trayOrder = settings.trayOrder;
        comparable.trayHorizontalScroll = settings.trayHorizontalScroll;
        comparable.trayPanels = settings.trayPanels;
        comparable.metricOrder = settings.metricOrder;
        if (comparable == settings)
        {
            // Ordering changes the content frame without invalidating the AppBar or its backdrop.
            self.UpdateItemPlacement(settings);
            return;
        }
    }
    const bool changed = settings != self.settings || global != self.globalAppearance;
    self.availableMonitorRoles = availableRoles;
    self.dockMaximizedApps = dockMaximizedApps;
    self.settings = std::move(settings);
    self.globalAppearance = global;
    self.tooltipAppearance = nextTooltip;
    self.drawTooltipBackground = std::move(drawTooltipBackground);
    const bool compositionChanged = self.composition.Get() != composition;
    if (compositionChanged)
        ReleaseGraphicsResources();
    self.composition = composition; self.text = text;
    if (!self.settings.enabled || monitors.empty()) { self.Close(); return; }
    self.RefreshForegroundApp();
    const auto previousTray = self.tray;
    if (self.settings.tray)
    {
        if (!self.tray) self.tray = self.sharedTray.lock();
        if (!self.tray) self.tray = std::make_shared<tray::Service>();
    }
    else self.tray.reset();
    const bool trayChanged = self.tray != previousTray;
    if (trayChanged && previousTray)
        for (const auto& [id, window] : self.windows)
        {
            (void)id;
            if (window) { window->CancelTrayMenu(); previousTray->UnsubscribeChanges(window->hwnd); }
        }
    if (self.settings.inputMethod && !self.inputMethod)
        self.inputMethod = std::make_unique<status_bar_input_method::Service>();
    else if (!self.settings.inputMethod) self.inputMethod.reset();
    self.UpdateInformationDemand();
    self.Demand("system.network.status", true, 3000);
    self.Demand("network.wifi", true, 3000);
    self.Demand("system.power", true, 3000);
    self.Demand("audio.output.volume", true);
    self.Demand("audio.output.default", true);
    const bool builtInControlCenter = self.settings.controlCenter &&
        ResolveStatusBarClick(StatusBarAction::ControlCenter, false, self.settings,
            StatusBarSupportsSystemQuickSettings()) == StatusBarAction::ControlCenter;
    // The panel adds its own faster subscriptions while open. These slower
    // subscriptions keep the same provider's snapshots ready for its first frame.
    self.Demand("system.display.brightness", builtInControlCenter && self.settings.brightnessControls, 15000);
    self.Demand("bluetooth.devices", builtInControlCenter && self.settings.bluetoothControls, 10000);
    self.Demand("system.power.plans", builtInControlCenter && self.settings.powerControls, 5000);
    self.Demand("media.sessions", builtInControlCenter && self.settings.mediaControls, 5000);
    for(const auto& [id,window]:self.windows)
        if(window&&std::none_of(monitors.begin(),monitors.end(),[&](const auto& monitor){return monitor.id==id;}))
            window->EndDragFeedback();
    self.PreviewDrop({},{});
    self.removingWindows=true;
    std::erase_if(self.windows, [&](const auto& entry) {
        return std::none_of(monitors.begin(), monitors.end(), [&](const auto& monitor) { return monitor.id == entry.first; });
    });
    self.removingWindows=false;
    WNDCLASSEXW cls{sizeof(cls)};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = Impl::Window::Procedure;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"SnowDesktop.StatusBar";
    RegisterClassExW(&cls);
    bool restoreMergedDock = false;
    for (const auto& monitor : monitors)
    {
        auto& window = self.windows[monitor.id];
        const bool createdWindow = !window;
        if (!window)
        {
            window = std::make_unique<Impl::Window>(self);
            window->monitor = monitor.monitor;
            // USER32 can clear an external editor's foreground before it
            // sends WM_MOUSEACTIVATE. Keep the typing target throughout
            // the press, so a mode click reaches the editor's IME.
            window->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE,
                cls.lpszClassName, _LW("settings.nav.statusBar"), WS_POPUP,
                0, 0, 1, 1, nullptr, nullptr, cls.hInstance, window.get());
            if (!window->hwnd)
            {
                if (self.error) self.error(_LW("statusBar.registrationFailed"));
                window.reset();
                continue;
            }
            liveBars.emplace(window->hwnd, &self.fullscreenRequest);
            ExcludeDesktopWindowFromPeek(window->hwnd);
            GetWindowThreadProcessId(FindWindowW(L"Shell_TrayWnd", nullptr), &window->explorerPid);
            SetTimer(window->hwnd, kClockTimer, 1000, nullptr);
        }
        if (self.tray && (createdWindow || trayChanged)) self.tray->SubscribeChanges(window->hwnd);
        if (self.settings.inputMethod) SetTimer(window->hwnd, kInputMethodTimer, 200, nullptr);
        else KillTimer(window->hwnd, kInputMethodTimer);
        const bool monitorChanged = window->monitor != monitor.monitor;
        if (monitorChanged)
        {window->Hide();window->fullscreenState={};window->revealState.Reset();window->dockFullscreenProcess=0;
         window->surface.Reset();window->backgroundSurface.Reset();window->appearanceDirty=window->backgroundDirty=window->paintDirty=true;}
        window->monitor = monitor.monitor;
        const int roles = MonitorRoleMask(monitor.role, monitorCount);
        const bool firstAvailable = &monitor == &monitors.front();
        const bool itemVisibilityChanged = availableRolesChanged || roles != window->monitorRoles ||
            firstAvailable != window->firstAvailableMonitor;
        window->monitorRoles = roles;
        window->firstAvailableMonitor = firstAvailable;
        window->tooltip.Configure(window->hwnd, composition, text, self.tooltipAppearance, self.drawTooltipBackground);
        window->desktopHost = monitor.desktopHost;
        window->mergedDockAllowsDesktopOverlap = monitor.mergedDockAllowsDesktopOverlap;
        const bool wasReserved = window->ReservesSpace();
        const auto layout = Impl::Window::EffectiveLayout(monitor, self.settings);
        const bool requested = Impl::Window::RequestsSpace(monitor, layout);
        const bool overlap = self.MatchesMaximizedApp(monitor.monitor, monitor.mergedDockHeight != 0, requested);
        const bool edgeChanged = layout.position != window->monitorLayout.position;
        const bool revealChanged = edgeChanged || overlap != window->maximizedAppOverlap ||
            layout.reserveScreenSpace != window->monitorLayout.reserveScreenSpace ||
            layout.showOnlyWhenSummoned != window->monitorLayout.showOnlyWhenSummoned ||
            layout.edgeRevealGesture != window->monitorLayout.edgeRevealGesture;
        const bool layoutChanged = layout != window->monitorLayout;
        window->monitorLayout = layout;
        window->reserveRequested = requested;
        window->maximizedAppOverlap = overlap;
        const bool mergedChanged = window->mergedDockHeight != monitor.mergedDockHeight ||
            wasReserved != window->ReservesSpace();
        const bool mergedModeChanged = (window->mergedDockHeight > 0) != (monitor.mergedDockHeight > 0);
        const bool centerWidthChanged =
            window->contentLayout.mergedCenterWidthScalePercent != monitor.mergedCenterWidthScalePercent;
        const bool placeBeforeDockLayout = mergedModeChanged ||
            (monitor.mergedDockHeight && (edgeChanged || monitorChanged));
        // Appearance and visibility callbacks can read MergedDockArea during
        // configuration. Clear the old placement before publishing the mode.
        if (placeBeforeDockLayout)
        {
            window->positioned = false;
            window->dockContentScreenBounds = {};
        }
        if (mergedChanged || changed || layoutChanged || centerWidthChanged)
        {
            window->EndDragFeedback(); window->ClearHover(); window->interaction.CancelPointer();
            window->pressedTray.clear(); window->trayDragging = false;
            window->ReleasePointerIfCaptured();
        }
        window->mergedDockHeight = monitor.mergedDockHeight;
        window->contentLayout.mergedCenterWidthScalePercent = monitor.mergedCenterWidthScalePercent;
        if (revealChanged || mergedModeChanged || monitorChanged)
        {
            window->revealState.Reset();
            window->touchRevealCursor.reset();
        }
        window->SyncRevealTimer();
        if (mergedModeChanged)
        {
            if (window->mergedPresentation.compositorSlide)
                window->backdrop.StopRootTranslationAnimation(0.f, 0.f);
            window->fullscreenState.DismissReveal();
            window->mergedPresentation = {};
            if (monitor.mergedDockHeight) { window->fullscreen = true; window->Hide(false); }
            else
            {
                if (window->visual) { window->visual->SetOffsetX(0.f); window->visual->SetOffsetY(0.f); window->visual->SetEffect(nullptr); }
                window->backdrop.SetVisualOpacity(1.f);
                window->backdrop.SetVisualTranslation(0.f, 0.f);
                const RECT frame{0, 0, static_cast<LONG>(window->width), static_cast<LONG>(window->height)};
                window->backdrop.SetPanelTransform(reinterpret_cast<std::uintptr_t>(window.get()),
                    D2D1::Matrix4x4F(), frame);
            }
        }
        window->UpdateAppearance();
        window->appearanceDirty = window->appearanceDirty || changed || mergedChanged;
        window->paintDirty = window->paintDirty || changed || mergedChanged || itemVisibilityChanged || centerWidthChanged;
        if (centerWidthChanged) InvalidateRect(window->hwnd, nullptr, FALSE);
        if (mergedChanged && self.dockChanged) self.dockChanged(true);
        // The next Dock layout needs the approved AppBar bounds in this turn.
        // Keep continuous appearance and size changes on the placement queue.
        const bool restoreMergedPresentation = compositionChanged && !createdWindow && monitor.mergedDockHeight;
        restoreMergedDock = restoreMergedDock || restoreMergedPresentation;
        if (restoreMergedPresentation || placeBeforeDockLayout ||
            (!self.presentationEnabled && !window->positioned)) window->Place();
        else window->QueuePlace(changed || mergedChanged || itemVisibilityChanged);
    }
    // Report the rebuilt strip to the presentation owner even if its bounds
    // and fullscreen state are unchanged since the old device.
    if (restoreMergedDock && self.dockChanged) self.dockChanged(false);
}

void StatusBar::SetPresentationEnabled(bool enabled)
{
    auto& self = *impl_;
    if (self.presentationEnabled == enabled) return;
    self.presentationEnabled = enabled;
    for (const auto& [id, window] : self.windows)
    {
        (void)id;
        if (!window) continue;
        if (!enabled) { window->revealState.Reset(); window->Hide(false); }
        else window->CheckFullscreen();
    }
}

void StatusBar::SetSystemShowDesktopActive(bool active)
{
    auto& self = *impl_;
    const bool leavingDesktop = self.systemShowDesktopActive && !active;
    self.systemShowDesktopActive = active;
    if (leavingDesktop && !self.removingWindows)
        NotifyWindowObservations();
    // Also called after a configure rebuild: idempotent repair keeps a bar that
    // was created or replaced during the Shell transition presented.
    if (!active || self.removingWindows) return;
    for (const auto& [id, window] : self.windows)
    {
        (void)id;
        if (window && !window->closing)
            window->EnsureSystemShowDesktopPresentation();
    }
}

std::vector<StatusBar::Presentation> StatusBar::InspectPresentation() const
{
    std::vector<Presentation> result;
    if (impl_->removingWindows) return result;
    for (const auto& [id, window] : impl_->windows)
    {
        if (!window || window->closing) continue;
        result.push_back({id, window->mergedDockHeight != 0, window->appbar.Registered(),
            IsWindowVisible(window->hwnd) != FALSE && !IsIconic(window->hwnd), window->IsPresentationTopmost(),
            window->AllowsOverlap() && window->OnDesktopLayer(), window->monitorLayout.showOnlyWhenSummoned,
            window->maximizedAppOverlap, window->revealState.Revealed() || window->fullscreenState.Revealed(),
            window->monitor});
    }
    return result;
}

bool StatusBar::HasIndependentPresentation() const
{
    const auto& self = *impl_;
    if (!self.presentationEnabled) return false;
    for (const auto& [id, window] : self.windows)
    {
        (void)id;
        if (window && window->WantsPresentation() && !window->mergedDockHeight)
            return true;
    }
    return false;
}
}
