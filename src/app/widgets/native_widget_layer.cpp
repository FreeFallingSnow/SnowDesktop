#include "native_widget_layer.h"
#include "lua_floating_windows.h"

#include "desktop/display_color_mode.h"
#include "desktop/window_edge_reveal.h"
#include "app/app.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "core/widget.h"
#include "theme/flat_glass_rim.h"
#include "system/status_bar/status_bar_appbar.h"
#include "drag_drop/drop_image_data.h"
#include <dwmapi.h>
#include "common/l10n.h"
#include "desktop/desktop_hover_rules.h"
#include "desktop/windows_desktop_layout.h"
#include "desktop/windows_desktop_layout_rules.h"
#include "dock/dock_task_window_actions.h"
#include "dock/floating_dock_layer_rules.h"
#include "widget/runtime/widget_engine.h"
#include "widget/view/widget_surface_renderer.h"
#include "widgets/lua_stack.h"
#include "widgets/storage_title_bar_layout.h"
#include "widgets/widget_group_membership.h"
#include "ui/input/private_pointer.h"

#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace
{
namespace nw = snowdesktop::native_widgets;
namespace order = snowdesktop::popup_window_pair_z_order;
constexpr wchar_t kWindowClass[] = L"SnowDesktop.NativeWidget";
constexpr UINT kUpdate = WM_APP + 1;
constexpr UINT_PTR kLayerTimer = 1, kDragTimer = 2, kOrderTimer = 3, kFoldTimer = 4;
constexpr ULONGLONG kShowDesktopTransitionProtectionMs = 700;
constexpr ULONGLONG kShowDesktopRaiseSettleMs = 120;
constexpr ULONGLONG kShowDesktopRaiseWaitMs = 300;

BOOL CALLBACK CollectDisplay(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info) || IsRectEmpty(&info.rcWork)) return TRUE;
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    nw::Display d;
    d.legacyDevice = EnumDisplayDevicesW(info.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME) &&
        device.DeviceID[0] ? device.DeviceID : info.szDevice;
    d.monitor = monitor;
    d.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    d.screen = info.rcMonitor;
    d.work = info.rcWork;
    UINT y = 96;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &d.dpi, &y)) || !d.dpi) d.dpi = 96;
    auto& displays = *reinterpret_cast<std::vector<nw::Display>*>(data);
    displays.push_back(std::move(d));
    return TRUE;
}

size_t DisplayAt(const std::vector<nw::Display>& displays, POINT point)
{
    const auto m = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    const auto found = std::ranges::find(displays, m, &nw::Display::monitor);
    return found == displays.end() ? 0 : static_cast<size_t>(found - displays.begin());
}

std::vector<nw::Display> Displays()
{
    std::vector<nw::Display> displays;
    EnumDisplayMonitors(nullptr, nullptr, CollectDisplay, reinterpret_cast<LPARAM>(&displays));
    nw::AssignPages(displays);
    return displays;
}

void CopyGridLimits(nw::Item& it, const DesktopWidget& w)
{
    it.minCols = std::max(1, w.minGridSpan.columns);
    it.minRows = std::max(1, w.minGridSpan.rows);
    it.maxCols = w.maxGridSpan.columns;
    it.maxRows = w.maxGridSpan.rows;
}

nw::Item Model(const DesktopWidget& w, float zoom)
{
    nw::Item it;
    it.id = it.contentId = w.id;
    it.zoom = zoom;
    it.saved = w.nativePlacement;
    const bool storage = SupportsStorageRenderer(w.type);
    if (storage)
    {
        it.storageId = w.id;
        it.hidden = w.nativeStorageHidden;
    }
    const auto span = storage ? w.NativeSpan() : w.gridSpan;
    it.cols = span.columns;
    it.rows = span.rows;
    CopyGridLimits(it, w);
    it.locked = storage ? w.nativeStorageLocked : w.positionLocked;
    it.hoverOnly = storage ? w.nativeStorageHoverOnly : w.showOnHoverOnly;
    return it;
}
}

struct NativeWidgetLayer::Impl
{
    struct Window
    {
        Impl* host = nullptr;
        HWND hwnd{};
        DesktopBackdropCompositor scene;
        ID2D1Device* device{};
        std::wstring id;
        bool shown = false, dirty = true, full = true, hover = false, registered = false;
        bool occluded = false, contentVisible = false;
        bool storageDragPaint = false, foldedPointer = false;
        snowdesktop::desktop_hover_rules::RetainedDockLeaveTracking retainedLeave{};
        RECT damage{};
        LONG height = 0, padding = 0;
        ~Window()
        {
            if (!hwnd) return;
            if (registered) RevokeDragDrop(hwnd);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            scene.Reset();
            DestroyWindow(hwnd);
        }
    };
    struct Drag
    {
        std::wstring id;
        Item before;
        POINT start{}, last{};
        Hit hit = Hit::Content;
        bool hostControl = false;
        bool right = false;
        unsigned outsideGeneration = 0;
        unsigned modifiers = 0;
        DropPreview drop;
        std::optional<Item> remainingFrame;
        std::vector<Item> original, candidate;
        bool captured = false, started = false, joined = false;
    };
    WidgetEngine& engine;
    Services services;
    Window dispatchTag;
    HWND dispatcher{};
    std::vector<Display> displays;
    std::vector<RECT> coverage;
    std::vector<Item> items;
    std::map<std::wstring, Window> windows;
    std::optional<Drag> drag;
    bool refresh = false, posted = false, again = false;
    bool dragging = false;
    bool showDesktopProtected = false;
    OrderState lastOrder;
    DWORD showDesktopAction = 0;
    ULONGLONG showDesktopProtectStarted = 0;
    ULONGLONG showDesktopProtectUntil = 0;
    ULONGLONG showDesktopDesktopSeen = 0;
    int depth = 0;
    ULONGLONG checkUntil = 0;
    bool checkOrder = false;

    Impl(WidgetEngine& value, Services callbacks) : engine(value), services(std::move(callbacks))
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.style = CS_DBLCLKS;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kWindowClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        dispatcher = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
            nullptr, wc.hInstance, nullptr);
        dispatchTag.host = this;
        if (dispatcher) SetWindowLongPtrW(dispatcher, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&dispatchTag));
    }
    ~Impl()
    {
        windows.clear();
        if (dispatcher) DestroyWindow(dispatcher);
    }

    void Wake(bool layout = false)
    {
        refresh |= layout;
        if (!posted && dispatcher) posted = PostMessageW(dispatcher, kUpdate, 0, 0) != FALSE;
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (!snowdesktop::private_pointer::MessageAllowed(hwnd, msg, wp, lp)) return 0;
        const auto data = GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (!data) return DefWindowProcW(hwnd, msg, wp, lp);
        auto& window = *reinterpret_cast<Window*>(data);
        if (window.host->dispatcher == hwnd)
        {
            auto& self = *window.host;
            if (snowdesktop::private_pointer::Active() && self.services.enabled() &&
                (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN ||
                    msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDOWN))
            {
                POINT screen{};
                snowdesktop::private_pointer::CursorPosition(&screen);
                return self.services.storageInput(nullptr, {}, msg, wp, lp, screen);
            }
            if (msg == WM_TIMER && wp == kFoldTimer)
            {
                if (!self.depth)
                {
                    ++self.depth;
                    self.ObserveFoldedArea();
                    --self.depth;
                    if (std::exchange(self.again, false)) self.Wake();
                }
                return 0;
            }
            if (msg == kUpdate || (msg == WM_TIMER && (wp == kLayerTimer || wp == kOrderTimer)))
            {
                if (msg == kUpdate) self.posted = false;
                if (msg == WM_TIMER && wp == kOrderTimer)
                {
                    const ULONGLONG limit = std::max(self.checkUntil,
                        self.showDesktopProtected ? self.showDesktopProtectUntil : 0ULL);
                    if (GetTickCount64() >= limit) KillTimer(hwnd, kOrderTimer);
                }
                if (self.depth) { self.again = true; return 0; }
                ++self.depth;
                if (msg == kUpdate) self.Update();
                else
                {
                    self.RestoreOrder();
                    if (wp == kLayerTimer) self.CheckHover();
                    for (auto& [id, win] : self.windows)
                        if (!win.shown || win.device != self.services.device())
                        {
                            win.dirty = win.full = true;
                            self.Wake();
                        }
                }
                --self.depth;
                if (std::exchange(self.again, false)) self.Wake();
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        auto& host = *window.host;
        ++host.depth;
        const auto result = host.Input(window, msg, wp, lp);
        if (--host.depth == 0 && std::exchange(host.again, false)) host.Wake();
        return result;
    }

    void SetHover(Window& win, bool inside, bool foldedPointer = false)
    {
        const bool handoff = std::exchange(win.foldedPointer, foldedPointer) != foldedPointer;
        if (std::exchange(win.hover, inside) == inside && !handoff) return;
        win.full = win.dirty = true;
        win.retainedLeave = {};
        if (inside && !foldedPointer)
        {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, win.hwnd, 0};
            snowdesktop::private_pointer::TrackLeave(&track);
        }
        Wake();
    }

    // A height change can queue a leave while the pointer remains on the
    // same native surface. Check the live hit as well as the input bounds:
    // the pass-through visual window also spans the rolled-up area.
    static bool PointerOnCard(Window& win, POINT screen, bool rearm = false)
    {
        namespace hover = snowdesktop::desktop_hover_rules;
        const HWND hit = snowdesktop::ResolveNativeTooltipHoverWindow(
            snowdesktop::private_pointer::WindowAtPoint(screen));
        return hover::RetainPairedSurfaceMouseLeave(hit == win.hwnd, win.scene.IsBackdropWindow(hit), [&] {
            if (!rearm || !hover::TryRearmRetainedDockLeave(win.retainedLeave, true, screen.x, screen.y))
                return;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, win.hwnd, 0};
            snowdesktop::private_pointer::TrackLeave(&track);
        });
    }

    // A rolled-up HWND ends at its title. Observe only the missing part of
    // the original slot, without extending the input window over Explorer.
    bool observingFolded = false;

    bool CanObserve(const Item& item, const Window& win) const
    {
        return win.shown && !win.occluded && !item.storageId.empty() &&
            win.height < item.rect.bottom - item.rect.top && services.usesFoldedFrame(item) &&
            (item.hoverOnly || services.expandOnHover(item));
    }

    void SyncFoldTimer()
    {
        const bool needed = std::ranges::any_of(items, [&](const Item& item) {
            const auto it = windows.find(item.id);
            return it != windows.end() && (it->second.foldedPointer || CanObserve(item, it->second));
        });
        if (std::exchange(observingFolded, needed) == needed) return;
        if (needed) SetTimer(dispatcher, kFoldTimer, 50, nullptr);
        else KillTimer(dispatcher, kFoldTimer);
    }

    void ObserveFoldedArea()
    {
        POINT screen{};
        if (drag || !services.enabled() || services.modal() || services.dragging() ||
            !snowdesktop::private_pointer::CursorPosition(&screen)) return;
        bool changed = false;
        for (const auto& item : items)
        {
            if (item.storageId.empty()) continue;
            const auto it = windows.find(item.id);
            if (it == windows.end()) continue;
            auto& win = it->second;
            const bool inside = PtInRect(&item.rect, screen) != FALSE;
            const bool overWindow = inside && screen.y < item.rect.top + win.height;
            if (overWindow)
            {
                // Growing underneath a stationary cursor does not deliver a
                // move to this HWND. Keep observing until Input actually takes
                // over; a jump straight back to Explorer may have no leave.
                if (!win.foldedPointer || (win.shown && !win.occluded && PointerOnCard(win, screen))) continue;
            }
            const bool overSlot = inside && !overWindow && CanObserve(item, win) && services.desktopAt(screen);
            if (overSlot == win.foldedPointer) continue;
            SetHover(win, overSlot, overSlot);
            changed = true;
        }
        if (changed) services.expansionPointer(screen);
    }

    // TrackMouseEvent can lose the leave during capture, menu handoff or
    // an HWND resize. Reconcile only a previously hovered frame, using the
    // existing desktop-band check. Never reveal by coordinates through an app.
    void CheckHover()
    {
        if (drag) return;
        for (auto& [id, win] : windows)
        {
            if (!win.shown || win.foldedPointer || (!win.hover && !win.contentVisible)) continue;
            const auto item = std::ranges::find(items, id, &Item::id);
            if (item == items.end()) continue;
            if (!win.hover)
            {
                // A popup or selection can outlive the leave notification.
                // Re-evaluate visibility after that last retention ends.
                if (item->hoverOnly && !services.reveal(*item, false)) Wake();
                continue;
            }
            POINT screen{};
            if (!snowdesktop::private_pointer::CursorPosition(&screen)) continue;
            if (PtInRect(&item->rect, screen) && screen.y < item->rect.top + win.height &&
                PointerOnCard(win, screen)) continue;
            SetHover(win, false);
            if (item->contentId == item->storageId)
                services.storageInput(win.hwnd, item->storageId, WM_MOUSELEAVE, 0, 0, screen);
            else
            {
                engine.InvokeMouseEvent(item->contentId, "onMouseMove", -1, -1);
                services.syncTooltip();
            }
        }
    }

    void CheckOrder()
    {
        if (windows.empty()) return;
        checkOrder = true;
        const auto now = GetTickCount64();
        if (now >= checkUntil) SetTimer(dispatcher, kOrderTimer, 40, nullptr);
        checkUntil = now + 480;
        Wake();
    }

    bool HasPresentedWindows() const
    {
        return std::ranges::any_of(windows, [](const auto& entry) {
            return entry.second.shown && entry.second.hwnd && IsWindow(entry.second.hwnd);
        });
    }

    struct PresentationBoundary
    {
        HWND tail = nullptr;
        bool animation = false, pending = false;
    };

    PresentationBoundary ShowDesktopBoundary() const
    {
        const DWORD process = GetCurrentProcessId();
        PresentationBoundary result;
        // A staged image can still be next to its source when preparation
        // exhausts the Shell deadline. Only look through the ordinary band
        // before the first promotion. Subsequent refreshes visit topmost UI.
        // Classic protection lasts until focus changes and has no expiry
        // tick. It must also wait for a staged image on the first pass.
        const bool preparing = showDesktopAction && !lastOrder.passes;
        HWND window = GetTopWindow(nullptr);
        for (unsigned visited = 0; window && visited < 4096; ++visited, window = GetWindow(window, GW_HWNDNEXT))
        {
            const bool topmost = order::IsTopmost(window);
            if (!topmost && !preparing) break;
            if (!IsWindowVisible(window)) continue;
            // The administrator provider tags its images with the same
            // action. Its lowest image can be below every host-process HWND.
            if (snowdesktop::WindowEdgeReveal::IsOutgoingPresentation(window, showDesktopAction))
            {
                if (!topmost)
                {
                    result.pending = true;
                    break;
                }
                result.animation = true;
                result.tail = window;
                continue;
            }
            if (!topmost) continue;
            DWORD owner = 0;
            if (!GetWindowThreadProcessId(window, &owner) || owner != process) continue;
            bool widget = false;
            for (const auto& [id, win] : windows)
                if (win.hwnd == window || win.scene.IsBackdropWindow(window))
                {
                    widget = true;
                    break;
                }
            if (widget) continue;
            result.tail = window;
        }
        return result;
    }

    void ApplyShowDesktopOrder()
    {
        if (!HasPresentedWindows()) return;
        const auto boundary = ShowDesktopBoundary();
        if (boundary.pending)
        {
            // The scheduled alignment and the existing order checks will
            // retry. Do not overtake a first frame still in the ordinary band.
            ++lastOrder.deferred;
            return;
        }
        ++lastOrder.passes;
        if (boundary.animation) ++lastOrder.withAnimation;
        HWND after = boundary.tail;
        for (auto& [id, win] : windows)
        {
            if (!win.shown || !win.hwnd || !IsWindow(win.hwnd)) continue;
            if ((after && !order::IsTopmost(after)) ||
                !win.scene.SetPopupWindowPairZOrder(win.hwnd, after ? after : HWND_TOPMOST, true))
            {
                ++lastOrder.failures;
                return; // Resolve a fresh boundary on the next order check.
            }
            const HWND backdrop = win.scene.PopupBackdropWindow();
            after = backdrop && win.scene.IsAvailable() ? backdrop : win.hwnd;
        }
    }

    void BeginShowDesktopProtection(DWORD action)
    {
        if (!showDesktopProtected || showDesktopAction != action)
            lastOrder = OrderState{lastOrder.sequence + 1};
        showDesktopAction = action;
        showDesktopProtected = true;
        showDesktopProtectStarted = 0;
        showDesktopProtectUntil = 0;
        showDesktopDesktopSeen = 0;
        ApplyShowDesktopOrder();
        CheckOrder();
    }

    void ProtectShowDesktopOrder(DWORD action)
    {
        if (!services.enabled() || !HasPresentedWindows()) return;
        // Prepare and the pre-raise hook describe the same transition.
        // Refresh the boundary without restarting the release clock.
        if (showDesktopProtected && showDesktopProtectUntil && showDesktopAction == action)
        {
            SyncDesktopOrder();
            return;
        }
        lastOrder = OrderState{lastOrder.sequence + 1};
        const ULONGLONG now = GetTickCount64();
        showDesktopAction = action;
        showDesktopProtected = true;
        showDesktopProtectStarted = now;
        showDesktopProtectUntil = now + kShowDesktopTransitionProtectionMs;
        showDesktopDesktopSeen = 0;
        ApplyShowDesktopOrder();
        CheckOrder();
        checkUntil = std::max(checkUntil, showDesktopProtectUntil);
        if (dispatcher) SetTimer(dispatcher, kOrderTimer, 40, nullptr);
    }

    bool IsDesktopForegroundWindow(HWND foreground) const
    {
        if (!foreground || !IsWindow(foreground)) return false;
        const HWND desktop = services.desktop();
        if (desktop && IsWindow(desktop) &&
            (foreground == desktop || foreground == GetAncestor(desktop, GA_ROOT)))
            return true;
        wchar_t className[32]{};
        if (!GetClassNameW(foreground, className, static_cast<int>(std::size(className))))
            return false;
        return _wcsicmp(className, L"Progman") == 0 ||
            _wcsicmp(className, L"WorkerW") == 0;
    }

    bool ShowDesktopProtectionExpired(ULONGLONG now)
    {
        if (!showDesktopProtected || !showDesktopProtectUntil) return false;
        if (now >= showDesktopProtectUntil) return true;
        const bool desktopForeground = IsDesktopForegroundWindow(GetForegroundWindow());
        if (desktopForeground)
        {
            if (!showDesktopDesktopSeen) showDesktopDesktopSeen = now;
            return now - showDesktopDesktopSeen >= kShowDesktopRaiseSettleMs;
        }
        if (showDesktopDesktopSeen)
            return now - showDesktopDesktopSeen >= 30;
        return now - showDesktopProtectStarted >= kShowDesktopRaiseWaitMs;
    }

    void ClearShowDesktopProtection()
    {
        showDesktopProtected = false;
        showDesktopAction = 0;
        showDesktopProtectStarted = 0;
        showDesktopProtectUntil = 0;
        showDesktopDesktopSeen = 0;
    }

    void ReleaseShowDesktopTransitionProtection()
    {
        if (!showDesktopProtected || !showDesktopProtectUntil) return;
        if (GetTickCount64() - showDesktopProtectStarted < 150) return;
        EndShowDesktopProtection();
    }

    void EndShowDesktopProtection(DWORD action = 0)
    {
        if (action && showDesktopAction != action) return;
        if (!showDesktopProtected && !showDesktopAction) return;
        ClearShowDesktopProtection();
        RestoreOrder();
        if (!windows.empty()) CheckOrder();
    }

    void ReconcileShowDesktopProtection(DWORD currentAction)
    {
        if (showDesktopProtected && showDesktopAction && showDesktopAction != currentAction)
            EndShowDesktopProtection(showDesktopAction);
    }

    void SyncDesktopOrder()
    {
        if (!services.enabled()) return;
        if (showDesktopProtected)
        {
            if (!ShowDesktopProtectionExpired(GetTickCount64()))
            {
                ApplyShowDesktopOrder();
                return;
            }
            ClearShowDesktopProtection();
        }
        RestoreOrder();
    }

    void RestoreOrder()
    {
        if (showDesktopProtected)
        {
            if (!ShowDesktopProtectionExpired(GetTickCount64()))
            {
                ApplyShowDesktopOrder();
                return;
            }
            ClearShowDesktopProtection();
        }
        namespace layer = snowdesktop::floating_dock_rules;
        const auto desktop = services.desktop();
        if (!desktop || !IsWindow(desktop))
        {
            // A released pair must not remain topmost while Explorer's desktop
            // host is between moves.
            for (auto& [id, win] : windows)
                if (win.shown && win.hwnd && IsWindow(win.hwnd) &&
                    (GetWindowLongPtrW(win.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST))
                    win.scene.SetPopupWindowPairZOrder(win.hwnd, HWND_NOTOPMOST, false);
            return;
        }
        const auto application = [&](HWND w) {
            return IsWindowVisible(w) && !IsIconic(w) && (services.dock(w) || IsDockTaskWindow(w));
        };
        const auto own = [&](HWND w) {
            return std::ranges::any_of(windows, [w](const auto& entry) {
                return entry.second.hwnd == w || entry.second.scene.IsBackdropWindow(w);
            });
        };
        for (auto& [id, win] : windows)
        {
            if (!win.shown) continue;
            if (layer::IsDesktopLayerRestored(win.hwnd, desktop, application, own) &&
                (!win.scene.IsAvailable() || win.scene.IsBackdropWindow(GetWindow(win.hwnd, GW_HWNDNEXT)))) continue;
            layer::RestoreDesktopLayer(win.hwnd, desktop, application, own,
                [&](HWND after) { return win.scene.SetPopupWindowPairZOrder(win.hwnd, after, false); },
                GetForegroundWindow());
        }
    }

    const std::wstring& PresentedId(const Item& item) const
    {
        // A whole-card drop leaves the source transparent while its HWND
        // retains capture. A detached page leaves the next member in place.
        if (drag && drag->id == item.id && drag->drop.Transferring()) return drag->drop.remainingMember;
        return item.contentId;
    }

    const Item& PresentedFrame(const Item& item) const
    {
        return drag && drag->id == item.id && drag->remainingFrame ? *drag->remainingFrame : item;
    }

    void ProjectStorageViews()
    {
        if (!drag || !drag->remainingFrame)
        {
            services.projectStorage(items);
            return;
        }
        auto preview = items;
        const auto frame = std::ranges::find(preview, drag->id, &Item::id);
        if (frame != preview.end()) *frame = *drag->remainingFrame;
        services.projectStorage(preview);
    }

    // Keep the no-activate input window and its capture. Hide both retained
    // visuals in a single composition commit when entering a drop target.
    bool HideContent(Window& win)
    {
        if (!win.shown || !win.contentVisible || !win.device) return false;
        if (win.scene.IsAvailable() && !win.scene.SetVisualOpacity(0.f)) return false;
        win.scene.SetSrgbContentOpacity(reinterpret_cast<std::uintptr_t>(&win), 0.f);
        if (!win.scene.CommitSrgbContent()) return false;
        win.contentVisible = false;
        win.full = true;
        return true;
    }

    // The rim is centered on the panel edge. Allocate its outer samples on
    // the color surface only. The layout, input and blur keep the card bounds.
    static LONG RimPadding(const Item& item)
    {
        return !item.storageId.empty() && item.storageId == item.contentId
            ? snowdesktop::flat_glass_rim::kPanelOverdraw : 0;
    }

    bool Paint(Window& win, const Item& item, bool visible)
    {
        auto* device = services.device();
        if (!device) return false;
        const auto key = reinterpret_cast<std::uintptr_t>(&win);
        // A transparent hover-only card still owns its input window. Fold the
        // hit region along with the animation even when painting can be skipped.
        if (win.padding != RimPadding(item) ||
            (!item.storageId.empty() && win.height != services.visibleHeight(item)))
        {
            Position(win, item);
            win.full = true;
        }
        if (!visible && win.shown && win.device == device && (!win.contentVisible || HideContent(win)))
        {
            win.damage = {};
            win.dirty = false;
            win.full = true;
            return true;
        }
        if (win.device != device)
        {
            win.scene.Reset();
            win.device = device;
            win.full = true;
        }
        const LONG pad = win.padding;
        const RECT panel{pad, pad, pad + item.rect.right - item.rect.left, pad + win.height};
        const RECT frame{0, 0, panel.right + pad, panel.bottom + pad};
        RECT dirty = std::exchange(win.damage, RECT{});
        OffsetRect(&dirty, pad, pad);
        if (pad && !IsRectEmpty(&dirty)) InflateRect(&dirty, pad, pad);
        RECT patch{};
        bool partial = !std::exchange(win.full, false) && win.shown && IntersectRect(&patch, &frame, &dirty);
        win.dirty = false;
        snowdesktop::widget_runtime::WidgetSurfacePaint paint;
        const auto draw = [&](ID2D1DeviceContext* ctx, POINT origin) -> HRESULT {
            const auto& region = partial ? patch : frame;
            ctx->SetDpi(96.f, 96.f);
            ctx->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            ctx->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(origin.x), static_cast<float>(origin.y),
                static_cast<float>(origin.x + region.right - region.left),
                static_cast<float>(origin.y + region.bottom - region.top)), D2D1_ANTIALIAS_MODE_ALIASED);
            ctx->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
            if (visible)
            {
                const POINT offset{origin.x + pad - region.left, origin.y + pad - region.top};
                services.draw(item, ctx, displays[item.screen], offset, partial ? nullptr : &paint);
            }
            ctx->PopAxisAlignedClip();
            return S_OK;
        };
        if (partial && SUCCEEDED(win.scene.UpdateSrgbScene(key, patch, draw)) &&
            win.scene.CommitSrgbContent()) return true;
        partial = false;
        if (!win.scene.StageSrgbSceneFrame(win.hwnd, key, frame, device, draw)) return false;
        // The Lua renderer resolves authored presets and follow-personalization
        // once. Use that exact material and outline for the real backdrop.
        const float blur = paint.appearance && paint.appearance->glassEnabled
            ? std::clamp(paint.appearance->glassBlurRadius, 4.f, 48.f) : 0.f;
        // HWND clipping is immediate. Present the title, body and glass in
        // the same target so resizing the input window cannot cut the old
        // frame in half. Only the visible panel contributes blur samples.
        const LONG reserveBelow = item.rect.bottom - item.rect.top - win.height;
        // A drag temporarily opens every folded card. Keep the same composition
        // target throughout the gesture, including the first full-height frame.
        const bool onBackdrop = !item.storageId.empty() && (reserveBelow > 0 || services.usesFoldedFrame(item));
        if (blur > 0 || onBackdrop)
        {
            if (!win.scene.IsAvailable())
            {
                if (!win.scene.InitializePopup(win.hwnd, false, win.shown))
                    return win.scene.PublishSrgbContent(key) && win.scene.CommitSrgbContent();
                win.scene.SetExcludedFromPeek(true);
                checkOrder = true;
            }
            if (!win.scene.SetPopupWindowPadding({0, 0, 0, reserveBelow}, {},
                    DesktopBackdropCompositor::PopupSampling::PanelBounds) ||
                !win.scene.BeginPopupSceneFrame(onBackdrop)) return false;
            if (!win.contentVisible) win.scene.SetVisualOpacity(1.f);
            if (blur > 0)
            {
                if (paint.outline) win.scene.AddClippedPanel(frame, paint.outline.Get(), blur, key);
                else win.scene.AddPanel(panel, std::round(paint.appearance->cornerRadius * item.scale), blur, key);
            }
            win.scene.EndFrame(false);
        }
        else if (win.scene.IsAvailable()) win.scene.ResetBackdrop();
        return win.scene.PublishSrgbContent(key) && win.scene.CommitSrgbContent();
    }

    void Position(Window& win, const Item& it)
    {
        const auto& r = it.rect;
        win.height = it.storageId.empty() ? r.bottom - r.top : services.visibleHeight(it);
        win.padding = RimPadding(it);
        RECT window{r.left, r.top, r.right, r.top + win.height};
        InflateRect(&window, win.padding, win.padding);
        win.scene.PositionPopupWindowPair(win.hwnd, window, r.bottom - r.top - win.height);
    }

    bool Covered(const Item& item, const Window& win) const
    {
        // Hidden hover-only content already uses the runtime's hidden policy.
        // Keep interactions live while a window is moving or awaiting a fresh scan.
        if (item.hoverOnly || win.hover || (drag && drag->id == item.id)) return false;
        return std::ranges::any_of(coverage, [&](const RECT& r) {
            return r.left <= item.rect.left && r.top <= item.rect.top &&
                r.right >= item.rect.right && r.bottom >= item.rect.bottom;
        });
    }

    void SetOcclusion(Window& win, const Item& item, bool covered)
    {
        win.occluded = covered;
        engine.SetWidgetDesktopOccluded(item.contentId, covered);
        if (covered)
        {
            const auto key = reinterpret_cast<std::uintptr_t>(&win);
            const bool spin = win.scene.PauseSrgbImageSpin(key);
            if (win.scene.PauseSrgbMarquees(key) || spin) (void)win.scene.CommitSrgbContent();
        }
        else
        {
            // The first live draw consumes the runtime's resume flag and
            // starts the next frame. Discard partial damage accumulated in hiding.
            win.full = win.dirty = true;
        }
    }

    POINT iconPitch{};
    UINT pitchDpi = 96;
    bool pitchRequested = false;

    std::vector<Display> DisplayMetrics(bool capturePitch = true)
    {
        namespace shell = snowdesktop::windows_desktop_layout;
        // A metrics-only read can dispatch messages. Do it off the drag path,
        // and share the same sample with placement, previews and size labels.
        if (capturePitch && !pitchRequested && !drag)
        {
            iconPitch = {};
            pitchRequested = true;
            const auto metrics = shell::CaptureGridMetrics();
            if (metrics.Available())
            {
                iconPitch = metrics.spacing;
                pitchDpi = metrics.spacingDpi;
            }
        }
        auto result = services.displays();
        for (auto& display : result)
        {
            const auto dpi = display.dpi;
            display.iconSpacing = iconPitch.x > 0
                ? POINT{shell::MonitorSpacing(iconPitch.x, pitchDpi, dpi),
                        shell::MonitorSpacing(iconPitch.y, pitchDpi, dpi)}
                : POINT{GetSystemMetricsForDpi(SM_CXICONSPACING, dpi),
                        GetSystemMetricsForDpi(SM_CYICONSPACING, dpi)};
        }
        return result;
    }

    // First use only. Reserve all previously saved cards first. A disconnected
    // page is a saved placement, not an invitation to migrate it to a new page.
    void ProjectCards(std::vector<Item>& next)
    {
        std::vector<Item> fresh;
        for (const auto& it : next)
            if (!it.hidden && !it.storageId.empty() && it.saved.display.empty()) fresh.push_back(it);
        nw::Project(next, displays);
        if (fresh.empty() || displays.empty()) return;
        std::vector<RECT> icons;
        const auto snapshot = snowdesktop::windows_desktop_layout::Capture(std::chrono::milliseconds(80));
        if (snapshot.Available())
            for (const auto& entry : snapshot.items)
            {
                const auto p = entry.screenPosition;
                icons.push_back({p.x, p.y, p.x + snapshot.spacing.x, p.y + snapshot.spacing.y});
            }
        for (auto& card : fresh)
        {
            next.push_back(card);
            // Keep the first available Windows role. With no space, retain
            // the full size on page one so the ordinary overflow menu owns it.
            for (size_t page = 0; page < displays.size(); ++page)
            {
                auto& candidate = next.back();
                candidate.compacted = false;
                if (!nw::Place(next, next.size() - 1, displays, page, {}, true, icons)) continue;
                if (candidate.compacted)
                {
                    if (!page) card = candidate;
                    continue;
                }
                // An automatic first placement must not regroup existing rows.
                nw::Commit(std::span<Item>{&candidate, 1}, 0, displays);
                card = candidate;
                break;
            }
            if (card.compacted) next.pop_back();
        }
        services.save(fresh);
    }

    void Update()
    {
        if (!services.enabled() && (showDesktopProtected || showDesktopAction))
        {
            ClearShowDesktopProtection();
            RestoreOrder();
        }
        const bool layout = refresh && (!drag || !services.enabled());
        if (layout)
        {
            refresh = false;
            auto next = services.enabled() ? services.collect() : std::vector<Item>{};
            if (!next.empty()) displays = DisplayMetrics();
            else pitchRequested = false;
            if (displays.empty()) next.clear();
            ProjectCards(next);
            if (next.empty() && drag)
            {
                engine.CancelInteractionPointerPress("desktop");
                if (!drag->drop.remainingMember.empty()) engine.SetWidgetDesktopVisible(drag->drop.remainingMember, false);
                drag.reset();
                services.release(0);
            }
            for (const auto& it : items)
            {
                const auto survivor = std::ranges::find(next, it.contentId, &Item::contentId);
                if (survivor == next.end())
                {
                    engine.SetWidgetDesktopVisible(it.contentId, false);
                    continue;
                }
                // Creating a stack keeps the target on screen, just as
                // dissolving one keeps its last member. Only the owner ID
                // changes. GWLP_USERDATA and the scene key both point at Window.
                const auto& member = it.storageId.empty() ? it.contentId : it.storageId;
                if (it.id == survivor->id || it.storageId != survivor->storageId ||
                    (it.id != member && survivor->id != member) || windows.contains(survivor->id) ||
                    !EqualRect(&it.rect, &survivor->rect) ||
                    std::ranges::find(next, it.id, &Item::id) != next.end()) continue;
                if (auto node = windows.extract(it.id); node)
                {
                    node.key() = survivor->id;
                    node.mapped().id = survivor->id;
                    windows.insert(std::move(node));
                }
            }
            items = std::move(next);
            services.projectStorage(items);
            std::erase_if(windows, [&](const auto& entry) {
                return std::ranges::find(items, entry.first, &Item::id) == items.end();
            });
            if (items.empty())
            {
                coverage.clear();
                KillTimer(dispatcher, kLayerTimer);
                KillTimer(dispatcher, kOrderTimer);
                checkUntil = 0;
            }
            else SetTimer(dispatcher, kLayerTimer, 800, nullptr);
        }
        const bool wasDragging = std::exchange(dragging, services.dragging());
        bool reorder = layout;
        for (const auto& it : items)
        {
            auto& win = windows[it.id];
            if (!win.hwnd)
            {
                win.host = this;
                win.id = it.id;
                win.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
                    kWindowClass, L"", WS_POPUP | WS_CLIPSIBLINGS, 0, 0, 1, 1, nullptr,
                    nullptr, GetModuleHandleW(nullptr), nullptr);
                if (!win.hwnd) continue;
                SetWindowLongPtrW(win.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&win));
                win.registered = services.registerDrop(win.hwnd);
                const BOOL disableTransitions = TRUE;
                DwmSetWindowAttribute(win.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                    &disableTransitions, sizeof(disableTransitions));
            }
            const bool visible = !PresentedId(it).empty() && (!it.hoverOnly ||
                (drag && drag->id == it.id) || services.reveal(it, win.hover));
            const bool visibilityChanged = win.contentVisible != visible;
            if (visibilityChanged || (dragging != wasDragging && visible && services.changesOnDrag(it)))
                win.full = win.dirty = true;
            const bool covered = Covered(it, win);
            if (win.occluded && !covered) SetOcclusion(win, it, false);
            if (layout)
            {
                Position(win, it);
                win.dirty = win.full = true;
            }
            else if (covered && win.shown && !visibilityChanged)
            {
                if (!win.occluded) SetOcclusion(win, it, true);
                continue;
            }
            if (!win.dirty) continue;
            if (!Paint(win, PresentedFrame(it), visible))
            {
                win.device = nullptr;
                win.full = true;
                continue;
            }
            win.contentVisible = visible;
            // Move already hid the source on entry. A repaint belongs only
            // to the presented member, even if the source window stayed open.
            const auto& presented = PresentedId(it);
            if (!presented.empty() && (layout || !win.shown || visibilityChanged || presented != it.contentId))
                engine.SetWidgetDesktopVisible(presented, visible);
            // Initial presentation and a changed layout need a valid surface
            // even behind a maximized app (including a newly selected member).
            if (covered) SetOcclusion(win, it, true);
            if (!win.shown)
            {
                if (showDesktopProtected)
                {
                    const auto boundary = ShowDesktopBoundary();
                    if (!boundary.pending && (!boundary.tail || order::IsTopmost(boundary.tail)))
                        win.scene.SetPopupWindowPairZOrder(win.hwnd,
                            boundary.tail ? boundary.tail : HWND_TOPMOST, true);
                }
                else
                {
                    const auto desktop = services.desktop();
                    if (desktop && IsWindow(desktop))
                    {
                        auto after = GetWindow(desktop, GW_HWNDPREV);
                        win.scene.SetPopupWindowPairZOrder(win.hwnd,
                            after && !(GetWindowLongPtrW(after, GWL_EXSTYLE) & WS_EX_TOPMOST)
                                ? after : HWND_NOTOPMOST, false);
                    }
                }
                win.scene.SetExcludedFromPeek(true);
                win.scene.ShowPopupWindowPair(win.hwnd);
                win.shown = true;
                reorder = true;
            }
        }
        SyncFoldTimer();
        if (std::exchange(checkOrder, false) || reorder) RestoreOrder();
        if (layout)
        {
            services.syncTooltip();
            services.layoutChanged();
        }
    }

    // Preview all affected windows together. Keep item references stable
    // across mouse messages and redraw only surfaces whose scale or span changed.
    void Preview(std::span<const Item> layout)
    {
        for (size_t i = 0; i < layout.size(); ++i)
        {
            auto& it = items[i];
            const auto& next = layout[i];
            const bool move = !EqualRect(&it.rect, &next.rect);
            const bool repaint = it.screen != next.screen || it.cols != next.cols ||
                it.rows != next.rows || it.scale != next.scale ||
                it.rect.right - it.rect.left != next.rect.right - next.rect.left ||
                it.rect.bottom - it.rect.top != next.rect.bottom - next.rect.top;
            if (!move && !repaint && it.saved.group == next.saved.group &&
                it.saved.display == next.saved.display && it.saved.fitAxis == next.saved.fitAxis &&
                it.saved.anchorX == next.saved.anchorX && it.saved.anchorY == next.saved.anchorY &&
                it.saved.x == next.saved.x && it.saved.y == next.saved.y) continue;
            it = next;
            if (!move && !repaint) continue;
            if (!it.storageId.empty()) services.moveStorage(it);
            auto& win = windows.at(it.id);
            if (move && win.hwnd) Position(win, it);
            if (repaint)
            {
                win.full = win.dirty = true;
                Wake();
            }
        }
    }

    void Move(Window& win, size_t index, POINT screen)
    {
        if (!drag || drag->hit == Hit::Content) return;
        const auto held = [](int key) { return snowdesktop::private_pointer::AsyncKeyState(key) < 0; };
        const unsigned modifiers = (held(VK_CONTROL) ? 1u : 0u) | (held(VK_SPACE) ? 2u : 0u) |
            (held(VK_SHIFT) ? 4u : 0u) | (held(VK_MENU) ? 8u : 0u);
        if (drag->last.x == screen.x && drag->last.y == screen.y && drag->modifiers == modifiers) return;
        if (!drag->started && std::abs(screen.x - drag->start.x) < GetSystemMetrics(SM_CXDRAG) &&
            std::abs(screen.y - drag->start.y) < GetSystemMetrics(SM_CYDRAG)) return;
        const bool starting = !std::exchange(drag->started, true);
        drag->modifiers = modifiers;
        drag->last = screen;
        if (drag->hit == Hit::Move)
        {
            if (starting)
            {
                drag->outsideGeneration = 0;
                services.beginMove();
                if (!drag) return;
            }
            auto drop = services.dragHint(drag->before, screen, drag->right);
            if (!drag) return;
            const bool presentationChanged = drop.Transferring() != drag->drop.Transferring() ||
                drop.remainingMember != drag->drop.remainingMember;
            if (presentationChanged)
            {
                // A stationary member swap can replace the pixels and blur
                // together. Only hide before moving the old frame or leaving
                // the source empty.
                if (!drag->drop.remainingMember.empty())
                    engine.SetWidgetDesktopVisible(drag->drop.remainingMember, false);
                const bool hideSource = !drag->drop.Transferring() && drop.Transferring() && win.contentVisible;
                if ((drop.Transferring() && drop.remainingMember.empty()) ||
                    drop.kind == DropPreview::Kind::Place || !EqualRect(&items[index].rect, &drag->before.rect))
                    (void)HideContent(win);
                if (hideSource)
                    engine.SetWidgetDesktopVisible(items[index].contentId, false);
                else if (!drop.Transferring() && win.contentVisible)
                    // Returning in place has no window visibility change.
                    engine.SetWidgetDesktopVisible(items[index].contentId, true);
            }
            drag->drop = std::move(drop);
            if (drag->drop.kind != DropPreview::Kind::Place && !drag->candidate.empty())
            {
                Preview(drag->original);
                drag->candidate.clear();
                drag->joined = false;
            }
            if (presentationChanged)
            {
                drag->remainingFrame.reset();
                if (!drag->drop.remainingMember.empty())
                {
                    auto& frame = drag->remainingFrame.emplace(drag->before);
                    frame.contentId = drag->drop.remainingMember;
                    services.resolveStorage(frame);
                }
                ProjectStorageViews();
                Position(win, PresentedFrame(items[index]));
                win.full = win.dirty = true;
                Wake();
            }
            if (drag->drop.kind != DropPreview::Kind::Place) return;
        }
        // Reuse the working buffer while the pointer moves, including
        // transitions between a fitted row and a normal free placement.
        auto& next = drag->candidate;
        if (next.empty() || drag->joined) next = drag->original;
        else next[index] = drag->before;
        auto& it = next[index];
        const auto& before = drag->before;
        const auto& previous = items[index];
        const auto target = drag->hit == Hit::Resize ? before.screen : DisplayAt(displays, screen);
        POINT origin{before.rect.left, before.rect.top};
        if (drag->hit == Hit::Resize)
        {
            const auto& display = displays[target];
            const auto grid = nw::SizeGrid::For(display.work, display.dpi, it.zoom, display.iconSpacing, display.gridCounts);
            const auto dx = (screen.x - drag->start.x) / grid.x.step;
            const auto dy = (screen.y - drag->start.y) / grid.y.step;
            const auto upper = [](int extent, int minimum, int maximum) {
                return std::max(minimum, maximum > 0 ? std::min(extent, maximum) : extent);
            };
            const int columns = before.cols + static_cast<int>(std::lround(dx));
            const int rows = before.rows + static_cast<int>(std::lround(dy));
            it.cols = std::clamp(columns,
                it.minCols, upper(grid.x.count, it.minCols, it.maxCols));
            it.rows = std::clamp(rows,
                it.minRows, upper(grid.y.count, it.minRows, it.maxRows));
            if (!it.storageId.empty() && it.id == it.storageId && columns <= 1 && rows <= 1)
                it.cols = it.rows = 1;
            if (it.cols == previous.cols && it.rows == previous.rows) return;
        }
        else
        {
            const auto from = static_cast<int>(displays[before.screen].dpi);
            const auto to = static_cast<int>(displays[target].dpi);
            origin = {screen.x - MulDiv(drag->start.x - origin.x, to, from),
                screen.y - MulDiv(drag->start.y - origin.y, to, from)};
        }
        const bool joined = nw::JoinEdges(next, index, displays, target, origin);
        if (!joined && !nw::Place(next, index, displays, target, origin, false))
        {
            Preview(drag->original);
            drag->candidate.clear();
            drag->joined = false;
            drag->drop.kind = DropPreview::Kind::Restore;
            return;
        }
        drag->drop.kind = DropPreview::Kind::Place;
        drag->joined = joined;
        Preview(next);
    }

    void CancelInput()
    {
        if (!drag) return;
        auto state = std::move(*drag);
        drag.reset();
        const auto window = windows.find(state.id);
        if (!state.drop.remainingMember.empty()) engine.SetWidgetDesktopVisible(state.drop.remainingMember, false);
        if (state.started)
        {
            Preview(state.original);
            if (state.remainingFrame) ProjectStorageViews();
        }
        if (window != windows.end())
        {
            KillTimer(window->second.hwnd, kDragTimer);
            if (snowdesktop::private_pointer::Capture() == window->second.hwnd) snowdesktop::private_pointer::ReleasePointerCapture();
        }
        services.release(0);
        engine.CancelInteractionPointerPress("desktop");
        Wake(true);
    }

    LRESULT Input(Window& win, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_NCHITTEST && win.padding)
        {
            RECT client{};
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (GetClientRect(win.hwnd, &client) && ScreenToClient(win.hwnd, &pt))
            {
                InflateRect(&client, -win.padding, -win.padding);
                if (!PtInRect(&client, pt)) return HTTRANSPARENT;
            }
        }
        if (msg == WM_CLOSE) return 0;
        if (msg == WM_ERASEBKGND) return TRUE;
        if (msg == WM_WINDOWPOSCHANGED && depth == 1 && win.shown && lp &&
            !(reinterpret_cast<WINDOWPOS*>(lp)->flags & SWP_NOZORDER))
            CheckOrder();
        if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE || msg == WM_DPICHANGED)
        {
            if (msg == WM_DISPLAYCHANGE) CancelInput();
            if (msg != WM_DPICHANGED) pitchRequested = false;
            Wake(true);
            return 0;
        }
        if (msg == WM_PAINT)
        {
            PAINTSTRUCT ps{};
            BeginPaint(win.hwnd, &ps);
            EndPaint(win.hwnd, &ps);
            return 0;
        }
        if (!win.shown || depth > 1 || !services.enabled()) return DefWindowProcW(win.hwnd, msg, wp, lp);
        const auto found = std::ranges::find(items, win.id, &Item::id);
        if (found == items.end()) return DefWindowProcW(win.hwnd, msg, wp, lp);
        const auto index = static_cast<size_t>(found - items.begin());
        auto& it = *found;
        POINT screen{};
        if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL)
        {
            screen = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(win.hwnd, &screen);
        }
        else snowdesktop::private_pointer::CursorPosition(&screen);
        POINT local{screen.x - it.rect.left, screen.y - it.rect.top};
        const bool down = drag && drag->id == it.id;
        if (!drag && !services.modal() && it.storageId == it.contentId &&
            ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MBUTTONDOWN &&
                msg != WM_MBUTTONUP && msg != WM_MBUTTONDBLCLK) || msg == WM_MOUSELEAVE ||
                msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE || msg == WM_SETCURSOR))
        {
            const bool right = msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK;
            const bool press = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || right;
            if ((!press && msg != WM_SETCURSOR) || services.hit(it, local, right) == Hit::Content)
            {
                if (msg == WM_MOUSEMOVE || press)
                {
                    SetHover(win, PtInRect(&it.rect, screen) && local.y < win.height);
                    snowdesktop::desktop_hover_rules::ObserveRetainedDockLeavePointer(
                        win.retainedLeave, screen.x, screen.y);
                }
                else if (msg == WM_MOUSELEAVE)
                {
                    if (win.hover && !win.occluded && PtInRect(&it.rect, screen) && local.y < win.height &&
                        !snowdesktop::private_pointer::Capture() && PointerOnCard(win, screen, true))
                        return 0;
                    SetHover(win, false);
                }
                return services.storageInput(win.hwnd, it.storageId, msg, wp, lp, screen);
            }
        }
        const auto finish = [&](bool cancel) {
            if (!down || !drag) return;
            auto state = std::move(*drag);
            drag.reset();
            KillTimer(win.hwnd, kDragTimer);
            if (snowdesktop::private_pointer::Capture() == win.hwnd) snowdesktop::private_pointer::ReleasePointerCapture();
            bool committedTransfer = false;
            if (state.hit != Hit::Content)
            {
                if (cancel || state.drop.kind == DropPreview::Kind::Restore) Preview(state.original);
                else if (state.right && !state.started)
                {
                    Preview(state.original);
                    services.menu(it.id, screen, local);
                }
                else if (state.hit == Hit::Move && state.started && (state.right || state.drop.Transferring()))
                {
                    if (!services.drop(state.before, screen, state.right, state.drop)) Preview(state.original);
                    else committedTransfer = true;
                }
                else if (state.joined) services.save(items);
                else if (!EqualRect(&it.rect, &state.before.rect))
                {
                    nw::Commit(items, index, displays);
                    services.save(items);
                }
                if (state.remainingFrame)
                {
                    if (committedTransfer)
                    {
                        // Keep the presented identity until Update reconciles
                        // the committed layout, including a dissolved stack.
                        it = std::move(*state.remainingFrame);
                    }
                    else
                    {
                        // Repaint the prior member before the preview overlay is
                        // hidden so cancellation cannot expose a blank frame.
                        engine.SetWidgetDesktopVisible(state.drop.remainingMember, false);
                        Position(win, it);
                        win.full = win.dirty = true;
                        const bool visible = !PresentedId(it).empty() && (!it.hoverOnly ||
                            (drag && drag->id == it.id) || services.reveal(it, win.hover));
                        if (Paint(win, it, visible))
                        {
                            win.contentVisible = visible;
                            engine.SetWidgetDesktopVisible(it.contentId, visible);
                        }
                    }
                    ProjectStorageViews();
                }
                // A free move already updated this window, its slots and all
                // saved anchors. Avoid restacking or repainting other cards.
                const bool simpleMove = state.hit == Hit::Move && !state.right && !state.joined &&
                    !state.drop.Transferring() && it.screen == state.before.screen;
                if (simpleMove) win.dirty = win.full = true;
                Wake(!simpleMove);
            }
            else if (cancel) engine.CancelInteractionPointerPress("desktop");
            else
            {
                const bool handled = engine.HandleHostInputPointerUp(it.contentId, local.x, local.y);
                if (!state.hostControl && !handled)
                {
                    engine.InvokeMouseEvent(it.contentId, "onMouseUp", local.x, local.y, 1);
                    if (PtInRect(&it.rect, screen) && !services.placeholder(it, local, screen))
                        engine.InvokeClick(it.contentId, local.x, local.y);
                }
            }
            if (!PtInRect(&it.rect, screen))
            {
                SetHover(win, false);
                engine.InvokeMouseEvent(state.before.contentId, "onMouseMove", -1, -1);
            }
            services.release(state.outsideGeneration);
            if (!refresh && state.started) services.layoutChanged();
            services.syncTooltip();
            if (refresh) Wake();
        };
        const auto transferDrag = [&] {
            if (!down || drag->hit != Hit::Content ||
                (std::abs(screen.x - drag->start.x) < GetSystemMetrics(SM_CXDRAG) &&
                 std::abs(screen.y - drag->start.y) < GetSystemMetrics(SM_CYDRAG))) return false;
            auto transfer = services.takeDrag(it.contentId);
            if (!transfer && (drag->hostControl ||
                !engine.BeginDesktopFloatingDrag(it.contentId, local.x, local.y))) return false;
            if (!drag) return true;
            const unsigned generation = drag->outsideGeneration;
            drag.reset();
            KillTimer(win.hwnd, kDragTimer);
            if (snowdesktop::private_pointer::Capture() == win.hwnd) snowdesktop::private_pointer::ReleasePointerCapture();
            services.release(generation);
            if (transfer) transfer();
            return true;
        };
        if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE || services.modal())
        {
            if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN)
                services.press(it.contentId, false);
            finish(true);
            if (msg < WM_MOUSEFIRST || msg > WM_MOUSELAST) return DefWindowProcW(win.hwnd, msg, wp, lp);
            return 0;
        }
        switch (msg)
        {
        case WM_SETCURSOR:
        {
            const auto hit = services.hit(it, local, false);
            const auto cursor = engine.InteractionCursorAt(it.contentId, local.x, local.y, "desktop");
            SetCursor(LoadCursorW(nullptr, hit == Hit::Move ? IDC_SIZEALL : hit == Hit::Resize ?
                IDC_SIZENWSE : cursor == "hand" ? IDC_HAND : cursor == "text" ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        {
            const bool middle = msg == WM_MBUTTONDOWN || msg == WM_MBUTTONDBLCLK;
            const bool right = msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK;
            if (drag)
            {
                engine.DismissExpandedSelects();
                return 0;
            }
            if (it.locked && middle)
            {
                engine.DismissExpandedSelects();
                return 0;
            }
            if (right && it.storageId != it.contentId)
            {
                engine.DismissExpandedSelects();
                services.press(it.contentId, false);
                return 0;
            }
            const auto hit = middle || right ? Hit::Move : services.hit(it, local, false);
            if (!right && !middle && hit == Hit::Content)
                engine.DismissExpandedSelectsAt(
                    it.contentId, "desktop", local.x, local.y, 1);
            else
                engine.DismissExpandedSelects();
            drag.emplace();
            drag->right = right;
            drag->id = it.id;
            drag->before = it;
            drag->start = drag->last = screen;
            drag->hit = hit;
            if (hit != Hit::Content) drag->original = items;
            const bool selectStorage = !right && !middle && hit != Hit::Content &&
                !it.storageId.empty() && it.storageId == it.contentId;
            const auto generation = services.press(it.contentId, hit == Hit::Content);
            // Content presses already go through HandleNativeStorageInput.
            // Native move and resize handles bypass that selection path.
            if (drag && selectStorage) services.selectStorage(drag->before.storageId);
            if (!drag) return 0;
            drag->outsideGeneration = generation;
            snowdesktop::private_pointer::SetPointerCapture(win.hwnd);
            if (!drag) return 0;
            drag->captured = snowdesktop::private_pointer::Capture() == win.hwnd;
            // A no-activate drag needs a logical destination for private
            // modifier events. Never activate the real desktop window.
            if (hit != Hit::Content && snowdesktop::private_pointer::Active())
                snowdesktop::private_pointer::SetInputFocus(win.hwnd);
            SetTimer(win.hwnd, kDragTimer, hit == Hit::Content ? 35 : 16, nullptr);
            if (hit == Hit::Content)
            {
                if (engine.HasFocusedHostInput() && !engine.IsFocusedHostInputAt(it.contentId, local.x, local.y))
                    engine.BlurHostInput();
                drag->hostControl = engine.HandleHostUiPointer(it.contentId, local.x, local.y, 0, false);
                if (drag->hostControl && engine.HasFocusedHostInput()) services.focusInput();
                if (drag && !drag->hostControl)
                {
                    engine.InvokeMouseEvent(it.contentId, "onMouseDown", local.x, local.y, 1);
                    if (msg == WM_LBUTTONDBLCLK)
                        engine.InvokeMouseEvent(it.contentId, "onDoubleClick", local.x, local.y, 1);
                }
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (transferDrag()) return 0;
            if (down && drag->hit != Hit::Content)
            {
                // The capture HWND moves with the card. Its queued client
                // coordinates may have been computed before the last move.
                snowdesktop::private_pointer::CursorPosition(&screen);
                Move(win, index, screen);
            }
            else
            {
                SetHover(win, PtInRect(&it.rect, screen) && local.y < win.height);
                if (!down && it.id != it.contentId) services.hover(screen);
                if (!engine.HandleHostInputPointerMove(it.contentId, local.x, local.y))
                    engine.InvokeMouseEvent(it.contentId, "onMouseMove", local.x, local.y);
                services.syncTooltip();
            }
            return 0;
        case WM_MOUSELEAVE:
            SetHover(win, false);
            if (!down) engine.InvokeMouseEvent(it.contentId, "onMouseMove", -1, -1);
            services.syncTooltip();
            Wake();
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (down && wp == VK_ESCAPE) { finish(true); return 0; }
            [[fallthrough]];
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (down && drag->hit != Hit::Content) Move(win, index, screen);
            break;
        case WM_TIMER:
            if (wp == kDragTimer && down)
            {
                if ((drag->captured && snowdesktop::private_pointer::Capture() != win.hwnd) ||
                    (snowdesktop::private_pointer::AsyncKeyState(VK_ESCAPE) & 0x8000)) finish(true);
                else
                {
                    // A no-activate window may stop receiving mouse moves outside
                    // its client area even while it owns thread-local capture.
                    if (transferDrag()) return 0;
                    Move(win, index, screen);
                    if (drag && !(drag->right ? snowdesktop::private_pointer::AsyncKeyState(VK_RBUTTON) < 0 :
                        (snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) < 0 ||
                            snowdesktop::private_pointer::AsyncKeyState(VK_MBUTTON) < 0)))
                        finish(false);
                }
            }
            return 0;
        case WM_LBUTTONUP:
        case WM_MBUTTONUP:
            if (down && drag->right) return 0;
            if (down) Move(win, index, screen);
            finish(false);
            return 0;
        case WM_RBUTTONUP:
            if (down && drag->right)
            {
                Move(win, index, screen);
                finish(false);
            }
            else if (drag) finish(true);
            else
            {
                services.menu(it.id, screen, local);
                Wake(true);
            }
            return 0;
        case WM_MOUSEWHEEL:
        {
            if (drag && drag->hit != Hit::Content) return 0;
            const auto delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (it.contentId != it.id && !engine.OwnsSurfaceWheel(it.contentId, local.x, local.y, delta))
                services.scroll(it.id, delta);
            else if (!engine.HandleHostUiPointer(it.contentId, local.x, local.y, delta, true))
                engine.InvokeMouseEvent(it.contentId, "onWheel", local.x, local.y, 0, delta);
            return 0;
        }
        }
        return DefWindowProcW(win.hwnd, msg, wp, lp);
    }
};

NativeWidgetLayer::NativeWidgetLayer(WidgetEngine& engine, Services services)
    : impl_(std::make_unique<Impl>(engine, std::move(services))) {}
NativeWidgetLayer::~NativeWidgetLayer() = default;

void NativeWidgetLayer::Refresh()
{
    // Retire native views before the software desktop's first frame. A
    // callback inside a pointer handler must keep its window references alive.
    if (!impl_->depth && !impl_->items.empty() && !impl_->services.enabled())
    {
        impl_->refresh = true;
        ++impl_->depth;
        impl_->Update();
        --impl_->depth;
        if (std::exchange(impl_->again, false)) impl_->Wake();
        return;
    }
    impl_->Wake(true);
}
HWND NativeWidgetLayer::PrivateDesktopTarget() const
{
    return impl_->services.enabled() ? impl_->dispatcher : nullptr;
}

void NativeWidgetLayer::MarkStorageDragPaint(const std::wstring& owner)
{
    const auto found = impl_->windows.find(owner);
    if (found != impl_->windows.end()) found->second.storageDragPaint = true;
}

void NativeWidgetLayer::InvalidateStorageDragPaint()
{
    // The last painted target may already have been detached or replaced.
    // Track the actual HWND owner rather than retaining a slot pointer.
    bool changed = false;
    for (auto& [id, window] : impl_->windows)
    {
        if (!std::exchange(window.storageDragPaint, false)) continue;
        window.full = window.dirty = changed = true;
    }
    if (changed) impl_->Wake();
}

void NativeWidgetLayer::UpdateGridLimits(const DesktopWidget& widget)
{
    const auto update = [&](Item& item) {
        if (item.id == widget.id) CopyGridLimits(item, widget);
    };
    for (auto& item : impl_->items) update(item);
    // Both commit and cancellation can restore a model captured before reload.
    if (auto& drag = impl_->drag)
    {
        update(drag->before);
        for (auto& item : drag->original) update(item);
        for (auto& item : drag->candidate) update(item);
        if (drag->remainingFrame) update(*drag->remainingFrame);
    }
}

void NativeWidgetLayer::RefreshInteraction() { if (!impl_->items.empty()) impl_->Wake(); }

std::optional<NativeWidgetLayer::Presentation> NativeWidgetLayer::Inspect(const std::wstring& owner) const
{
    const auto win = impl_->windows.find(owner);
    if (win == impl_->windows.end() || !win->second.shown) return {};
    return Presentation{win->second.contentVisible, win->second.occluded,
        impl_->drag && impl_->drag->id == owner && impl_->drag->started,
        win->second.hover, win->second.height,
        PresentedContentId(owner)};
}


void NativeWidgetLayer::SyncStorageViews()
{
    impl_->ProjectStorageViews();
}

void NativeWidgetLayer::CheckOrder() { impl_->CheckOrder(); }
NativeWidgetLayer::OrderState NativeWidgetLayer::InspectOrder() const
{
    auto state = impl_->lastOrder;
    state.protecting = impl_->showDesktopProtected;
    for (const auto& [id, win] : impl_->windows)
    {
        if (!win.shown || !IsWindow(win.hwnd)) continue;
        ++state.shown;
        const bool topmost = order::IsTopmost(win.hwnd);
        if (topmost) ++state.topmost;
        const HWND backdrop = win.scene.PopupBackdropWindow();
        if (backdrop && win.scene.IsAvailable() &&
            (!order::IsPaired(win.hwnd, backdrop) || order::IsTopmost(backdrop) != topmost))
            ++state.unpaired;
    }
    return state;
}
bool NativeWidgetLayer::HasPresentedWindows() const { return impl_->HasPresentedWindows(); }
void NativeWidgetLayer::BeginShowDesktopProtection(DWORD action) { impl_->BeginShowDesktopProtection(action); }
void NativeWidgetLayer::ProtectShowDesktopOrder(DWORD action) { impl_->ProtectShowDesktopOrder(action); }
void NativeWidgetLayer::ReleaseShowDesktopTransitionProtection()
{
    impl_->ReleaseShowDesktopTransitionProtection();
}
void NativeWidgetLayer::EndShowDesktopProtection(DWORD action) { impl_->EndShowDesktopProtection(action); }
void NativeWidgetLayer::ReconcileShowDesktopProtection(DWORD currentAction)
{
    impl_->ReconcileShowDesktopProtection(currentAction);
}
void NativeWidgetLayer::SyncDesktopOrder() { impl_->SyncDesktopOrder(); }

HWND NativeWidgetLayer::CoverageRoot() const
{
    // Native cards share the desktop band. Let the existing window observer
    // stop at a real, visible card rather than at the hidden software desktop.
    for (const auto& [id, win] : impl_->windows)
        if (win.shown && IsWindowVisible(win.hwnd)) return win.hwnd;
    return nullptr;
}

void NativeWidgetLayer::SetCoverage(std::span<const RECT> screenRects)
{
    if (std::ranges::equal(impl_->coverage, screenRects,
        [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; })) return;
    impl_->coverage.assign(screenRects.begin(), screenRects.end());
    impl_->Wake();
}

void NativeWidgetLayer::CancelInput() { impl_->CancelInput(); }

std::wstring NativeWidgetLayer::PresentedContentId(const std::wstring& owner) const
{
    const auto item = std::ranges::find(impl_->items, owner, &Item::id);
    return item == impl_->items.end() ? std::wstring{} : impl_->PresentedId(*item);
}

std::optional<float> NativeWidgetLayer::ScaleFor(const std::wstring& id) const
{
    for (const auto& item : impl_->items)
        if (item.id == id || item.storageId == id || impl_->PresentedId(item) == id) return item.scale;
    return {};
}

std::optional<RECT> NativeWidgetLayer::Bounds(const std::wstring& id) const
{
    for (const auto& item : impl_->items)
        if (item.id == id || item.storageId == id || impl_->PresentedId(item) == id) return item.rect;
    return {};
}

bool NativeWidgetLayer::Hovered(const std::wstring& owner) const
{
    const auto win = impl_->windows.find(owner);
    return win != impl_->windows.end() && win->second.hover;
}

bool NativeWidgetLayer::Owns(HWND window) const
{
    return window && std::ranges::any_of(impl_->windows, [window](const auto& entry) {
        return entry.second.hwnd == window;
    });
}

HWND NativeWidgetLayer::WindowFor(const std::wstring& id) const
{
    for (const auto& item : impl_->items)
    {
        const auto& presented = impl_->PresentedId(item);
        if (presented.empty() || (item.id != id && item.storageId != id && presented != id)) continue;
        const auto window = impl_->windows.find(item.id);
        if (window != impl_->windows.end() && window->second.shown)
            return window->second.hwnd;
    }
    return nullptr;
}

HWND NativeWidgetLayer::WindowAt(POINT screen) const
{
    if (!impl_->services.enabled()) return nullptr;
    for (const auto& item : impl_->items)
    {
        if (!PtInRect(&item.rect, screen)) continue;
        const auto found = impl_->windows.find(item.id);
        if (found != impl_->windows.end() && screen.y < item.rect.top + found->second.height)
            return WindowFor(item.id);
    }
    return nullptr;
}

bool NativeWidgetLayer::ContentAt(HWND hit, POINT screen, std::wstring& id, RECT& frame) const
{
    for (const auto& item : impl_->items)
    {
        const auto window = impl_->windows.find(item.id);
        if (window == impl_->windows.end() || window->second.hwnd != hit || !window->second.shown ||
            !PtInRect(&item.rect, screen)) continue;
        // ContentAt is a Lua routing query. File, search and text drops on
        // a storage container are resolved through its real slot surface.
        if (item.contentId == item.storageId || screen.y >= item.rect.top + window->second.height) return false;
        if (impl_->services.hit(item, {screen.x - item.rect.left, screen.y - item.rect.top}, false) != Hit::Content)
            return false;
        frame = item.rect;
        id = item.contentId;
        return true;
    }
    return false;
}

std::wstring NativeWidgetLayer::TargetAt(POINT screen, const std::wstring& except) const
{
    for (const auto& item : impl_->items)
    {
        if (item.id == except) continue;
        RECT middle = item.rect;
        InflateRect(&middle, -(middle.right - middle.left) / 5, -(middle.bottom - middle.top) / 5);
        if (PtInRect(&middle, screen)) return item.id;
    }
    return {};
}

void NativeWidgetLayer::Invalidate(const std::wstring& id, const std::optional<RECT>& dirty)
{
    if (impl_->drag && impl_->drag->drop.Transferring() && id == impl_->drag->before.contentId) return;
    const auto item = std::ranges::find_if(impl_->items, [&](const auto& it) {
        return it.contentId == id || (!it.storageId.empty() && it.storageId == id);
    });
    const auto& owner = impl_->drag && !id.empty() && impl_->drag->drop.remainingMember == id ? impl_->drag->id :
        item == impl_->items.end() ? id : item->id;
    const auto found = impl_->windows.find(owner);
    if (found == impl_->windows.end()) return;
    auto& win = found->second;
    if (win.occluded) return;
    win.dirty = true;
    if (!dirty) win.full = true;
    else UnionRect(&win.damage, &win.damage, &*dirty);
    impl_->Wake();
}

std::vector<NativeWidgetLayer::Display> NativeWidgetLayer::PageDisplays() const
{
    // A settings snapshot must not pump Shell messages while inspecting layout.
    return impl_->DisplayMetrics(false);
}

nw::SizeGrid NativeWidgetLayer::GridFor(HMONITOR monitor) const
{
    const auto displays = impl_->DisplayMetrics();
    if (displays.empty()) return {};
    const auto found = std::ranges::find(displays, monitor, &Display::monitor);
    const auto& d = found != displays.end() ? *found : displays.front();
    return nw::SizeGrid::For(d.work, d.dpi, impl_->services.zoom(), d.iconSpacing, d.gridCounts);
}

std::vector<NativeWidgetLayer::OverflowItem> NativeWidgetLayer::Overflow() const
{
    const auto displays = impl_->DisplayMetrics();
    if (displays.empty()) return {};
    const auto all = impl_->services.collect();
    auto visible = all;
    nw::Project(visible, displays);
    std::vector<OverflowItem> result;
    for (const auto& item : all)
    {
        if (std::ranges::find(visible, item.id, &Item::id) != visible.end()) continue;
        // Recheck actual space on the primary page before offering a move.
        visible.push_back(item);
        const bool canMove = nw::Place(visible, visible.size() - 1, displays, 0, {}, true) &&
            !visible.back().compacted;
        visible.pop_back();
        result.push_back({item.id, item.contentId, nw::PageNumber(item.saved.display), canMove});
    }
    std::ranges::stable_sort(result, {}, &OverflowItem::page);
    return result;
}

bool NativeWidgetLayer::MoveOverflowToPrimary(DesktopWidget& widget)
{
    // The menu can outlive a display change. Recheck both the source and destination.
    const auto displays = impl_->DisplayMetrics();
    if (displays.empty() || !displays.front().primary || !impl_->services.enabled() ||
        (!widget.barPlacement.Native() && !SupportsStorageRenderer(widget.type))) return false;
    const auto hidden = Overflow();
    const auto source = std::ranges::find(hidden, widget.id, &OverflowItem::id);
    if (source == hidden.end() || !source->canMove) return false;
    const auto& work = displays.front().work;
    auto returning = widget;
    returning.nativeStorageHidden = false;
    returning.nativePlacement = {};
    if (!Add(returning, {work.left, work.top})) return false;
    Refresh();
    return true;
}

bool NativeWidgetLayer::Add(DesktopWidget& widget, POINT point, bool automatic, RECT* preview)
{
    const bool dragging = preview && impl_->drag && impl_->drag->hit == Hit::Move;
    const bool reuse = dragging || (preview && !impl_->items.empty() && !impl_->refresh);
    const auto freshDisplays = reuse ? std::vector<Display>{} : impl_->DisplayMetrics();
    const auto& displays = reuse ? impl_->displays : freshDisplays;
    if (displays.empty() || !impl_->dispatcher) return false;
    const auto target = DisplayAt(displays, point);
    auto items = dragging ? impl_->drag->original : reuse ? impl_->items : impl_->services.collect();
    if (!reuse) nw::Project(items, displays);
    // A card being repositioned may already own a slot on this desktop.
    std::erase_if(items, [&](const Item& item) { return item.id == widget.id; });
    items.push_back(Model(widget, impl_->services.zoom()));
    const size_t index = items.size() - 1;
    std::vector<RECT> icons;
    // Only automatic placement searches Explorer for empty icon slots.
    // A deliberate drop must match the preview without polling Explorer on move.
    if (automatic)
    {
        const auto snapshot = snowdesktop::windows_desktop_layout::Capture(std::chrono::milliseconds(80));
        if (snapshot.Available())
        {
            for (const auto& entry : snapshot.items)
            {
                const auto p = entry.screenPosition;
                if (!PtInRect(&displays[target].work, p)) continue;
                icons.push_back({p.x, p.y, p.x + snapshot.spacing.x, p.y + snapshot.spacing.y});
                if (icons.size() >= 128) break;
            }
        }
    }
    if (!automatic)
    {
        const auto& display = displays[target];
        const auto& item = items[index];
        const auto grid = nw::SizeGrid::For(display.work, display.dpi, item.zoom, display.iconSpacing, display.gridCounts);
        point.x -= grid.Width(item.cols) / 2;
        point.y -= grid.Height(item.rows) / 2;
    }
    if (automatic || !nw::JoinEdges(items, index, displays, target, point))
    {
        if (!nw::Place(items, index, displays, target, point, automatic, icons)) return false;
        if (!preview && !items[index].compacted) nw::Commit(items, index, displays);
    }
    if (items[index].compacted && (preview || !automatic)) return false;
    if (preview)
    {
        *preview = items[index].rect;
        return true;
    }
    widget.nativePlacement = items.back().saved;
    impl_->services.save(items);
    return true;
}

bool DesktopApp::IsNativeStorageCard(const DesktopWidget& widget) const
{
    return generalSettings_.nativeStorageWidgetsEnabled && SupportsStorageRenderer(widget.type) &&
        widget.gridCell.pageId != kDockPageId && !IsDockExclusiveWidgetId(widget.id) &&
        !snowdesktop::widget_groups::HasNativeGroup(widgets_, widget) &&
        snowdesktop::lua_stack::StorageOwner(widgets_, widget.id, true) >= widgets_.size();
}

std::vector<snowdesktop::PageLayoutEntry> DesktopApp::CaptureNativeWidgetPages() const
{
    std::vector<snowdesktop::PageLayoutEntry> result;
    if (!nativeWidgets_) return result;
    std::unordered_map<std::wstring, size_t> counts;
    for (const auto& widget : widgets_)
    {
        if (SupportsStorageRenderer(widget.type))
        {
            if (widget.nativeStorageHidden || !IsNativeStorageCard(widget)) continue;
        }
        else if (!widget.barPlacement.Native()) continue;
        // Keep temporarily overflowing cards editable even if the whole row
        // is waiting for space. Do not invent a page for a disconnected role.
        ++counts[widget.nativePlacement.display.empty() ? L"windows-page:1" : widget.nativePlacement.display];
    }
    if (counts.empty()) return result;
    const auto displays = nativeWidgets_->PageDisplays();
    const auto& monitors = snowdesktop::display_color::Configurations();
    for (const auto& display : displays)
    {
        const auto count = counts.find(display.id);
        if (count == counts.end()) continue;
        const auto grid = nw::SizeGrid::For(display.work, display.dpi,
            personalizationSettings_.nativeWidgetScale, display.iconSpacing, display.gridCounts);
        auto& entry = result.emplace_back();
        entry.id = display.id;
        entry.role = snowdesktop::PageLayoutRole::NativeDesktop;
        entry.monitorOrdinal = nw::PageNumber(entry.id);
        entry.widgetCount = count->second;
        entry.columns = grid.x.count;
        entry.rows = grid.y.count;
        entry.maxColumns = std::max(1L, display.work.right - display.work.left);
        entry.maxRows = std::max(1L, display.work.bottom - display.work.top);
        entry.visible = !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled;
        entry.gridConfigured = nativePageGrids_.contains(display.id);
        // Names describe today's hardware. Only the role ID owns the grid.
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(display.monitor, &info))
        {
            std::wstring source = info.szDevice;
            const auto match = std::ranges::find(monitors, source, &snowdesktop::display_color::Configuration::sourceName);
            const auto slash = source.find_last_of(L'\\');
            entry.name = source.substr(slash == std::wstring::npos ? 0 : slash + 1);
            if (match != monitors.end() && !match->displayName.empty())
                entry.name += L" · " + match->displayName;
            entry.name += L" · ";
        }
        const auto& rect = display.screen;
        entry.name += std::to_wstring(rect.right - rect.left) + L" × " + std::to_wstring(rect.bottom - rect.top);
        if (!display.primary)
        {
            const auto& primary = displays.front().screen;
            const bool above = rect.bottom <= primary.top, below = rect.top >= primary.bottom;
            const bool left = rect.right <= primary.left, right = rect.left >= primary.right;
            const wchar_t* direction = above ? (left ? L"↖ " : right ? L"↗ " : L"↑ ") :
                below ? (left ? L"↙ " : right ? L"↘ " : L"↓ ") : left ? L"← " : L"→ ";
            entry.name.insert(0, direction);
        }
    }
    return result;
}

void DesktopApp::RefreshNativeWidgets()
{
    if (!widgetEngine_ || exitRequested_) return;
    // Convert connected legacy device paths once, before a later primary
    // switch can reassign the physical displays. Preserve disconnected records.
    if (std::ranges::any_of(widgets_, [](const auto& widget) {
        return widget.barPlacement.Native() && !nw::PageNumber(widget.nativePlacement.display);
    }))
    {
        const auto displays = Displays();
        bool migrated = false;
        for (auto& widget : widgets_)
        {
            auto& home = widget.nativePlacement.display;
            if (!widget.barPlacement.Native() || nw::PageNumber(home)) continue;
            const auto found = home.empty() ? displays.begin() :
                std::ranges::find(displays, home, &nw::Display::legacyDevice);
            if (found == displays.end()) continue;
            home = found->id;
            migrated = true;
        }
        if (migrated) RequestLayoutSave();
    }
    if (!nativeWidgets_)
    {
        NativeWidgetLayer::Services s;
        s.enabled = [this] {
            return !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled &&
                !ExplorerRecoveryActive() && !exitRequested_ && !gameMode_.active;
        };
        s.modal = [this] { return !luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.modal; };
        s.desktop = [this] {
            const HWND cached = desktopWindows_.host;
            if (cached && IsWindow(cached) &&
                FindWindowExW(cached, nullptr, L"SHELLDLL_DefView", nullptr))
                return GetAncestor(cached, GA_ROOT);
            const HWND live = FindDesktopWindows().host;
            const HWND host = IsWindow(live) ? live :
                IsWindow(cached) ? cached : nullptr;
            return host ? GetAncestor(host, GA_ROOT) : nullptr;
        };
        s.dock = [this](HWND w) { return IsPersistentDockHostWindow(w) || IsPersistentDockBackdropWindow(w); };
        s.device = [this] { return d2dDevice_.Get(); };
        s.registerDrop = [this](HWND hwnd) {
            auto* adapter = EnsureOleDragDropAdapter();
            return adapter && SUCCEEDED(RegisterDragDrop(hwnd, static_cast<IDropTarget*>(adapter)));
        };
        s.takeDrag = [this](const std::wstring& id) -> std::function<void()> {
            if (widgetTextDragSource_ || widgetImageDragActive_ || dragDropController_.IsTransportActive() ||
                snowdesktop::private_pointer::Active()) return {};
            WidgetTextDragSource source;
            auto selected = widgetEngine_->TakeHostInputTextDrag(source.widgetId, source.controlId, source.surface);
            if (selected && source.widgetId == id && source.surface == "desktop")
            {
                source.selection = std::move(*selected);
                return [this, source = std::move(source)]() mutable { RunWidgetTextDrag(std::move(source)); };
            }
            if (auto pixels = widgetEngine_->TakeInteractionImageDrag(id, "desktop"))
            {
                Microsoft::WRL::ComPtr<IDataObject> data;
                (void)snowdesktop::drop_image_data::CreateDragDataObject(std::move(pixels), data.GetAddressOf());
                if (data) return [this, data] { RunWidgetImageDrag(data.Get()); };
            }
            return {};
        };
        s.displays = [this] {
            auto displays = Displays();
            for (auto& display : displays)
                if (const auto it = nativePageGrids_.find(display.id); it != nativePageGrids_.end())
                    display.gridCounts = {it->second.columns, it->second.rows};
            // rcWork only includes shell reservations. Apply the desktop-only
            // strips in screen space as well, without subtracting an AppBar twice.
            for (auto& display : displays)
                for (auto [strip, edge] : dockReservedAreas_)
                {
                    OffsetRect(&strip, virtualLeft_, virtualTop_);
                    const auto work = snowdesktop::ConstrainStatusBarWorkArea(display.work, strip, edge);
                    if (!IsRectEmpty(&work)) display.work = work;
                }
            return displays;
        };
        s.hover = [this](POINT screen) {
            lastMousePoint_ = {screen.x - virtualLeft_, screen.y - virtualTop_};
            UpdateLuaStackIndicator(lastMousePoint_);
        };
        s.focusInput = [this] {
            RestoreInteractionInputFocus(true);
            UpdateHostInputImePosition();
        };
        s.zoom = [this] { return personalizationSettings_.nativeWidgetScale; };
        s.syncTooltip = [this] { SyncLuaWidgetTooltip(); };
        s.layoutChanged = [this] {
            if (luaFloatingWindows_) luaFloatingWindows_->Refresh();
            if (const auto* popup = GetOpenPopupWidget(); NativeStorageActive() && popup &&
                !dockFolderPopupOpen_ && !IsDockExclusiveWidgetId(popup->id) && popup->gridCell.pageId != kDockPageId &&
                SupportsStorageRenderer(popup->type) && IsRectEmpty(&popup->bounds))
                CloseCollectionPopup(true, false);
            if (!nativeWidgets_ || customDesktopVisible_ || luaWidgetPanelRequest_.widgetId.empty()) return;
            const auto index = FindWidgetIndexById(luaWidgetPanelRequest_.widgetId);
            if (index >= widgets_.size()) return;
            const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[index]);
            if (owner.barPlacement.Native() && !owner.barPlacement.OnBar() && !nativeWidgets_->Bounds(owner.id))
                CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "hidden");
        };
        s.press = [this](const std::wstring& id, bool content) -> unsigned {
            luaWidgetTooltip_.Hide();
            if (IsCollectionPopupHostedByFloatingWindow()) CloseCollectionPopup(true, false);
            if (luaWidgetPanelRequest_.widgetId.empty() || !luaWidgetPanelRequest_.dismissOnOutside)
                return 0;
            if (content && !luaWidgetPanelRequest_.modal && luaWidgetPanelRequest_.widgetId == id)
                return floatingPopupMouseHookGeneration_;
            CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
            return 0;
        };
        s.release = [this](unsigned generation) {
            if (std::exchange(barWidgetDesktopPreview_, false))
            {
                if (!nativeStorageDragId_.empty())
                {
                    SetWidgetDockPlacement(nullptr);
                    UpdateWidgetGroupPlacement(static_cast<size_t>(-1), {});
                    nativeStorageDragId_.clear();
                }
                SetNativeWidgetDropPreview();
                SetBarWidgetDropTarget({});
                if (StopBarWidgetRevealTracking() && !exitRequested_) RefreshBarWidgetPresentation();
            }
            HideDragHintWindow();
            // Like the software desktop, allow the opener to replace the panel.
            // A blank press or a repeat click leaves the same generation open.
            if (generation && generation == floatingPopupMouseHookGeneration_ &&
                !luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.dismissOnOutside)
                CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
        };
        using Preview = NativeWidgetLayer::DropPreview;
        using Destination = Preview::Kind;
        s.beginMove = [this] { DismissWidgetPopupsForDrag(); };
        s.dragHint = [this](const nw::Item& it, POINT screen, bool right) {
            Preview preview;
            const auto restore = [this] {
                SetNativeWidgetDropPreview();
                SetBarWidgetDropTarget({});
                HideDragHintWindow();
                Preview cancelled;
                cancelled.kind = Destination::Restore;
                return cancelled;
            };
            if (!std::exchange(barWidgetDesktopPreview_, true))
            {
                HideLuaStackIndicator();
                nativeWidgets_->RefreshInteraction();
            }
            UpdateBarWidgetReveal();
            if (IsOtherApplicationAtPoint(screen)) return restore();
            const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
            snowdesktop::lua_stack::MemberDrag detach;
            if (it.storageId == it.id)
            {
                if (RouteNativeStoragePlacement(FindWidgetIndexById(it.id), screen, false))
                    preview.kind = Destination::Storage;
                return preview;
            }
            const auto index = FindWidgetIndexById(it.id);
            if (index >= widgets_.size()) return restore();
            const bool stack = widgets_[index].type == DesktopWidgetType::LuaStack;
            const auto* member = !right && stack && WantsLuaStackMemberDrag() ? &detach : nullptr;
            if (member)
            {
                // An owner is excluded by TargetAt. Recognize returning home
                // before the free-space search can put the child beside it.
                if (PtInRect(&it.rect, screen) || !detach.Begin(widgets_, index)) return restore();
                const auto active = member->MemberIndex(widgets_);
                const auto next = member->PreviewMemberIndex(widgets_);
                if (active >= widgets_.size() || next >= widgets_.size()) return restore();
                preview.memberId = widgets_[active].id;
                if (preview.memberId != (it.storageId.empty() ? it.contentId : it.storageId)) return restore();
                preview.remainingMember = widgets_[next].HasCollectionRenderer()
                    ? widgets_[next].collectionRendererId : widgets_[next].id;
            }
            snowdesktop::BarWidgetDropCapabilities guides;
            auto bar = FindBarWidgetDropTarget(member ? preview.memberId : it.id, desktop, member, &guides);
            SetBarWidgetDropTarget(std::move(bar), guides);
            if (barWidgetDrop_)
            {
                SetNativeWidgetDropPreview();
                ShowBarWidgetDropHint(desktop);
                preview.kind = Destination::Bar;
                return preview;
            }
            preview.target = NativeWidgetStackTarget(it.id, screen, member);
            RECT frame{};
            if (!preview.target.empty())
            {
                preview.kind = Destination::Stack;
                frame = nativeWidgets_->Bounds(preview.target).value_or(RECT{});
                ShowDragHintWindowScreen(screen, _LW("core.drag.lua_stack_hint"), true);
            }
            else if (stack)
            {
                if (member)
                {
                    if (!CanDropBarWidgetOnNativeDesktop(screen) ||
                        !nativeWidgets_->TargetAt(screen, it.id).empty() ||
                        !MoveWidgetToNativeDesktop(it.id, screen, member, false, &frame)) return restore();
                    preview.kind = Destination::Detach;
                }
                ShowDragHintWindowScreen(screen, _LW("core.drag.lua_stack_detach_hint"), member != nullptr);
            }
            else HideDragHintWindow();
            SetNativeWidgetDropPreview(frame, preview.kind == Destination::Stack);
            return preview;
        };
        s.scroll = [this](const std::wstring& id, int delta) { ScrollLuaWidgetStack(id, delta); };
        s.drop = [this](const nw::Item& it, POINT screen, bool right, const Preview& preview) {
            const auto index = FindWidgetIndexById(it.id);
            if (index >= widgets_.size() || (!widgets_[index].barPlacement.Native() && !widgets_[index].IsProjectedStorage())) return false;
            if (right) return it.storageId != it.id || RouteNativeStorageRightDrop(index, screen);
            if (preview.kind == Destination::Storage) return RouteNativeStoragePlacement(index, screen, true);
            snowdesktop::lua_stack::MemberDrag detach;
            const auto* member = preview.memberId.empty() ? nullptr : &detach;
            if (member)
            {
                if (!detach.Begin(widgets_, index)) return false;
                const auto active = member->MemberIndex(widgets_);
                if (active >= widgets_.size() || widgets_[active].id != preview.memberId) return false;
            }
            if (preview.kind == Destination::Bar)
            {
                const POINT desktop{screen.x - virtualLeft_, screen.y - virtualTop_};
                const auto& moving = member ? preview.memberId : it.id;
                const auto bar = FindBarWidgetDropTarget(moving, desktop, member);
                return bar && DropDesktopWidgetOnBar(*bar, screen, member);
            }
            if (preview.kind == Destination::Stack)
                return nativeWidgets_->TargetAt(screen, it.id) == preview.target &&
                    CommitLuaWidgetStack(index, FindWidgetIndexById(preview.target), member);
            return preview.kind == Destination::Detach && member && CanDropBarWidgetOnNativeDesktop(screen) &&
                MoveWidgetToNativeDesktop(it.id, screen, member);
        };
        s.collect = [this] {
            std::vector<nw::Item> items;
            for (auto& widget : widgets_)
            {
                if (NativeStorageActive() && SupportsStorageRenderer(widget.type))
                {
                    if (!IsNativeStorageCard(widget)) continue;
                    ConfigureWidgetGridLimits(widget);
                    auto& it = items.emplace_back(Model(widget, personalizationSettings_.nativeWidgetScale));
                    if (widget.HasCollectionRenderer()) it.contentId = widget.collectionRendererId;
                    continue;
                }
                if (!widget.barPlacement.Native()) continue;
                ConfigureWidgetGridLimits(widget);
                const auto* active = widget.type == DesktopWidgetType::LuaStack
                    ? ResolveDesktopStackMember(widget) : &widget;
                if (!active) continue;
                auto& item = items.emplace_back(Model(widget, personalizationSettings_.nativeWidgetScale));
                if (SupportsStorageRenderer(active->type)) item.storageId = active->id;
                item.contentId = active->HasCollectionRenderer() ? active->collectionRendererId : active->id;
            }
            return items;
        };
        s.save = [this](std::span<const nw::Item> items) {
            for (const auto& it : items)
            {
                const auto index = FindWidgetIndexById(it.id);
                if (index >= widgets_.size()) continue;
                auto& widget = widgets_[index];
                if (SupportsStorageRenderer(widget.type))
                {
                    if (!NativeStorageActive()) continue;
                    widget.nativeStorageSpan = {it.cols, it.rows};
                    widget.nativeStorageHidden = it.hidden;
                }
                else if (widget.barPlacement.Native()) widget.gridSpan = {it.cols, it.rows};
                else continue;
                widget.nativePlacement = it.saved;
            }
            RequestLayoutSave();
        };
        s.resolveStorage = [this](nw::Item& frame) {
            frame.storageId.clear();
            const auto index = FindWidgetIndexById(frame.contentId);
            if (index >= widgets_.size()) return;
            const auto& widget = ResolveLuaWidgetFrameOwner(widgets_[index]);
            if (SupportsStorageRenderer(widget.type)) frame.storageId = widget.id;
        };
        s.projectStorage = [this](std::span<const nw::Item> items) { ProjectNativeStorage(items); };
        s.moveStorage = [this](const nw::Item& item) {
            const auto index = FindWidgetIndexById(item.storageId);
            if (!customDesktopVisible_ && index < widgets_.size() && SupportsStorageRenderer(widgets_[index].type))
                ProjectNativeStorageItem(widgets_[index], &item);
        };
        s.storageInput = [this](HWND window, const auto& id, UINT msg, WPARAM wp, LPARAM lp, POINT point) {
            return HandleNativeStorageInput(window, id, msg, wp, lp, point);
        };
        s.dragging = [this] {
            return dragSession_.HasContext() || dragDropController_.IsExternalDragActive() ||
                WidgetPlacementDragActive();
        };
        s.changesOnDrag = [this](const nw::Item& it) {
            const auto index = FindWidgetIndexById(it.storageId.empty() ? it.id : it.storageId);
            if (index >= widgets_.size()) return false;
            const auto& widget = widgets_[index];
            return widget.privacyMode || widget.ViewCollapsed() || widget.HasCollectionRenderer() ||
                (widget.type == DesktopWidgetType::Collection && !widget.scrollContainerMode);
        };
        s.reveal = [this](const nw::Item& it, bool hover) {
            const auto index = FindWidgetIndexById(it.storageId.empty() ? it.id : it.storageId);
            if (index >= widgets_.size()) return false;
            const auto owner = FindWidgetIndexById(it.id);
            const bool retained = (owner < widgets_.size() && widgets_[owner].selected) ||
                (!luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.widgetId == it.contentId) ||
                (luaStackIndicator_.stackId == it.id && IsLuaStackIndicatorVisible()) ||
                (it.id != it.storageId && !it.storageId.empty() && revealDesktopStackStorage_);
            return ShouldRevealWidgetContents(widgets_[index], index, hover, retained);
        };
        s.usesFoldedFrame = [this](const nw::Item& it) {
            const auto index = FindWidgetIndexById(it.storageId);
            if (index >= widgets_.size()) return false;
            const auto& widget = widgets_[index];
            return widget.IsProjectedStorage() && widget.ViewCollapsed() &&
                snowdesktop::storage_title_bar::UsesTop(widget, CurrentPersonalization().scrollableTitleBarOnTop);
        };
        s.expandOnHover = [this](const nw::Item& it) {
            const auto index = FindWidgetIndexById(it.storageId);
            return index < widgets_.size() && (widgets_[index].ViewExpandOnHover() || widgets_[index].ViewHoverOnly());
        };
        s.desktopAt = [this](POINT screen) {
            namespace pointer = snowdesktop::private_pointer;
            if (mouseDown_ || HasActiveContextMenuSession() || pointer::Capture() ||
                pointer::AsyncKeyState(VK_LBUTTON) < 0 || pointer::AsyncKeyState(VK_RBUTTON) < 0)
                return false;
            return IsBaseDesktopHoverSurfaceWindow(
                snowdesktop::ResolveNativeTooltipHoverWindow(pointer::WindowAtPoint(screen)));
        };
        s.expansionPointer = [this](POINT screen) {
            lastMousePoint_ = {screen.x - virtualLeft_, screen.y - virtualTop_};
            UpdateWidgetHoverExpansion(lastMousePoint_);
        };
        s.visibleHeight = [this](const nw::Item& it) {
            const LONG height = it.rect.bottom - it.rect.top;
            const auto index = FindWidgetIndexById(it.storageId);
            if (index >= widgets_.size() || !CanFoldWidget(widgets_[index])) return height;
            const auto frame = GetStandaloneWidgetFrameRect(widgets_[index]);
            return std::clamp(frame.bottom - frame.top, 1L, height);
        };
        s.draw = [this](const nw::Item& it, ID2D1DeviceContext* ctx, const nw::Display& d, POINT origin,
            snowdesktop::widget_runtime::WidgetSurfacePaint* paint) {
            if (!it.storageId.empty())
            {
                const auto* view = NativeStorageContainer(it.storageId);
                if (it.storageId == it.contentId || (view && view->UsesNativeDragPresentation()))
                    return DrawNativeStorage(it, ctx, origin, paint);
            }
            const auto index = FindWidgetIndexById(it.contentId);
            if (index >= widgets_.size()) return;
            DesktopWidget copy = widgets_[index];
            copy.barPlacement.position = snowdesktop::WidgetBarPosition::NativeDesktop;
            copy.nativePlacement = it.saved;
            copy.positionLocked = it.locked;
            copy.bounds = it.rect;
            OffsetRect(&copy.bounds, -virtualLeft_, -virtualTop_);
            copy.cellScale = it.scale;
            copy.gridSpan = {it.cols, it.rows};
            ctx->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x - copy.bounds.left),
                static_cast<float>(origin.y - copy.bounds.top)));
            LuaWidgetSurfaceContext context;
            context.dpiX = context.dpiY = d.dpi;
            context.monitorBounds = d.screen;
            context.workArea = d.work;
            context.monitorAvailable = true;
            context.primaryMonitor = d.primary;
            const auto grid = nw::SizeGrid::For(d.work, d.dpi, it.zoom, d.iconSpacing, d.gridCounts);
            widgetEngine_->SetWidgetLayoutMetrics(copy.id, it.cols, it.rows, grid.Width(1),
                grid.Height(1), grid.gap,
                static_cast<int>(CurrentPersonalization().barHeight), GetItemFontWeight(), it.scale,
                {CurrentPersonalization().luaWidgetContentRowHeight});
            widgetEngine_->EnsureWidgetLoaded(copy.id, copy.packageId);
            widgetEngine_->SetWidgetSurfaceContext(copy.id, context);
            LuaScript renderer(&copy, this);
            renderer.DrawCompositionSurface(ctx, copy.bounds, 0, false, paint);
        };
        s.hit = [this](const nw::Item& it, POINT point, bool right) {
            using Hit = NativeWidgetLayer::Hit;
            if (it.locked) return Hit::Content;
            if (it.storageId == it.contentId)
            {
                const auto* view = NativeStorageContainer(it.storageId);
                if (!view) return Hit::Content;
                const POINT client{it.rect.left + point.x - virtualLeft_, it.rect.top + point.y - virtualTop_};
                const auto hit = view->HitTestWidget(client);
                if (right) return hit == WidgetHit::MoveHandle || hit == WidgetHit::CollectionOpenBtn
                    ? Hit::Move : Hit::Content;
                if (hit == WidgetHit::ResizeHandle) return Hit::Resize;
                // The inline title is a command. Let the shared header handler
                // activate an inactive preview and return to the original view.
                if (hit == WidgetHit::MoveHandle &&
                    (GetInlineFolderPreviewData(*view->GetWidgetData()) || inactiveInlineFolderPreviews_.contains(it.storageId)))
                {
                    const auto title = view->GetTitleRect();
                    if (PtInRect(&title, client)) return Hit::Content;
                }
                return hit == WidgetHit::MoveHandle ? Hit::Move : Hit::Content;
            }
            const auto index = FindWidgetIndexById(it.contentId);
            if (index >= widgets_.size()) return Hit::Content;
            DesktopWidget frame;
            frame.type = DesktopWidgetType::LuaScript;
            frame.id = it.contentId;
            frame.cellScale = it.scale;
            // The shared chrome helpers return virtual desktop coordinates,
            // whereas the Lua widget and its pointer use client coordinates.
            frame.bounds = it.rect;
            OffsetRect(&frame.bounds, -virtualLeft_, -virtualTop_);
            point.x += frame.bounds.left;
            point.y += frame.bounds.top;
            frame.showTitle = widgets_[index].showTitle;
            const auto resize = GetStandaloneWidgetResizeHandleRect(frame);
            if (PtInRect(&resize, point)) return Hit::Resize;
            const auto handle = frame.showTitle ? GetStandaloneWidgetMoveHandleRect(frame) :
                GetStandaloneWidgetCompactMoveHandleRect(frame);
            return PtInRect(&handle, point) ? Hit::Move : Hit::Content;
        };
        s.placeholder = [this](const nw::Item& it, POINT local, POINT screen) {
            const auto index = FindWidgetIndexById(it.contentId);
            if (index >= widgets_.size()) return true;
            const auto package = widgets_[index].packageId;
            using namespace snowdesktop::widget_runtime;
            const auto action = HostActionFor(widgetEngine_->GetWidgetHostState(it.contentId, package).kind);
            if (action == WidgetHostAction::None) return false;
            DesktopWidget frame;
            frame.id = it.contentId;
            frame.type = DesktopWidgetType::LuaScript;
            frame.cellScale = it.scale;
            frame.bounds = {0, 0, it.rect.right - it.rect.left, it.rect.bottom - it.rect.top};
            frame.showTitle = widgets_[index].showTitle;
            const auto rect = GetLuaWidgetHostActionRect(frame);
            local.x += it.rect.left - virtualLeft_;
            local.y += it.rect.top - virtualTop_;
            if (!PtInRect(&rect, local)) return true;
            if (action == WidgetHostAction::RequestPermission)
                BeginLuaWidgetConsent(screen, package, it.contentId);
            else if (action == WidgetHostAction::Reload)
                (void)widgetEngine_->RetryWidget(it.contentId, package);
            else if (action == WidgetHostAction::IgnorePackageImageQuota)
                (void)widgetEngine_->IgnorePackageImageQuotaAndRetry(it.contentId, package);
            else ShowWidgetEditorHost(index);
            RefreshNativeWidgets();
            return true;
        };
        s.selectStorage = [this](const std::wstring& id) {
            const auto index = FindWidgetIndexById(id);
            if (index < widgets_.size() && widgets_[index].IsProjectedStorage() && !widgets_[index].selected)
                UpdateWidgetControlSelection(&widgets_[index], [&] { SelectWidgetOnly(index); });
        };
        s.menu = [this, selectStorage = s.selectStorage](const std::wstring& id, POINT screen, POINT local) {
            selectStorage(id);
            const auto index = FindWidgetIndexById(id);
            if (index < widgets_.size()) ShowWidgetContextMenu(screen, index, std::nullopt, local);
        };
        nativeWidgets_ = std::make_shared<NativeWidgetLayer>(*widgetEngine_, std::move(s));
    }
    nativeWidgets_->Refresh();
}


std::wstring DesktopApp::NativeWidgetStackTarget(const std::wstring& source, POINT screen,
    const snowdesktop::lua_stack::MemberDrag* member) const
{
    if (!nativeWidgets_) return {};
    const auto target = nativeWidgets_->TargetAt(screen, source);
    if (target.empty() || !CanStackLuaWidgets(FindWidgetIndexById(source), FindWidgetIndexById(target), member))
        return {};
    return target;
}

// Move a complete bar widget or the current stack member. Work on a copy
// until placement succeeds so a failed drop leaves the source intact.
bool DesktopApp::MoveWidgetToNativeDesktop(const std::wstring& id, POINT screen,
    const snowdesktop::lua_stack::MemberDrag* member, bool automatic, RECT* preview)
{
    if (!nativeWidgets_ || customDesktopVisible_ || generalSettings_.softwareDesktopEnabled ||
        ExplorerRecoveryActive() || gameMode_.active || layoutReload_.Pending()) return false;
    const auto owner = FindWidgetIndexById(id);
    const auto index = member ? member->MemberIndex(widgets_) : owner;
    if (owner >= widgets_.size() || index >= widgets_.size() ||
        (member && member->OwnerIndex(widgets_) != owner) ||
        (!member && !widgets_[owner].barPlacement.OnBar()) ||
        !snowdesktop::lua_stack::IsDesktopSurface(widgets_[index].type)) return false;
    const bool storage = SupportsStorageRenderer(widgets_[index].type);
    if (storage && (!member || !NativeStorageActive() || !widgets_[owner].barPlacement.Native())) return false;
    const auto span = ResolveBarWidgetDesktopSpan(widgets_[index]);
    if (!span) return false;
    const bool status = widgets_[owner].barPlacement.OnBar() &&
        !snowdesktop::IsDockWidgetPosition(widgets_[owner].barPlacement.position);
    DesktopWidget moving;
    if (preview)
    {
        // A storage member can own thousands of files. Placement needs
        // geometry and locking only, never a copy of its contents.
        const auto& source = widgets_[index];
        moving.id = source.id;
        moving.type = source.type;
        moving.positionLocked = source.positionLocked;
        moving.nativeStorageLocked = source.nativeStorageLocked;
    }
    else moving = widgets_[index];
    if (storage)
    {
        moving.nativeStorageSpan = widgets_[owner].gridSpan;
        moving.nativeStorageHidden = false;
    }
    else
    {
        moving.barPlacement = {};
        moving.barPlacement.position = snowdesktop::WidgetBarPosition::NativeDesktop;
        moving.gridCell = {};
        moving.gridSpan = member && widgets_[owner].barPlacement.Native() ? widgets_[owner].gridSpan : *span;
    }
    moving.nativePlacement = {};
    moving.selected = false;
    // The preview uses the source span. Only a committed model needs to
    // resolve the package's resizing limits.
    if (!preview) ConfigureWidgetGridLimits(moving);
    if (!nativeWidgets_->Add(moving, screen, automatic, preview)) return false;
    if (preview) return true;
    const std::wstring movedId = moving.id;
    auto proposed = widgets_;
    if (member) std::erase(proposed[owner].childWidgetIds, movedId);
    proposed[index] = std::move(moving);
    if (member)
    {
        snowdesktop::lua_stack::Normalize(proposed);
        snowdesktop::lua_stack::Dissolve(proposed);
    }
    widgets_.swap(proposed);
    if (status) UpdateBarWidgetStatusOrder(movedId, nullptr);
    LayoutItems();
    RequestLayoutSave();
    RefreshBarWidgetPresentation();
    return true;
}
