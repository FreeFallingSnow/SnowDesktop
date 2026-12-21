#include "native_widget_layer.h"

#include "app/app.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "core/widget.h"
#include "desktop/windows_desktop_layout.h"
#include "dock/dock_task_window_actions.h"
#include "dock/floating_dock_layer_rules.h"
#include "widget/runtime/widget_engine.h"

#include <shellscalingapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace
{
namespace nw = snowdesktop::native_widgets;
constexpr wchar_t kWindowClass[] = L"SnowDesktop.NativeWidget";
constexpr UINT kUpdate = WM_APP + 1;
constexpr UINT_PTR kLayerTimer = 1, kDragTimer = 2;

BOOL CALLBACK CollectDisplay(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info) || IsRectEmpty(&info.rcWork)) return TRUE;
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    nw::Display d;
    d.id = EnumDisplayDevicesW(info.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME) &&
        device.DeviceID[0] ? device.DeviceID : info.szDevice;
    d.monitor = monitor;
    d.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    d.screen = info.rcMonitor;
    d.work = info.rcWork;
    UINT y = 96;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &d.dpi, &y)) || !d.dpi) d.dpi = 96;
    auto& displays = *reinterpret_cast<std::vector<nw::Display>*>(data);
    if (d.primary) displays.insert(displays.begin(), d);
    else displays.push_back(d);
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
    return displays;
}

nw::Item Model(const DesktopWidget& w)
{
    nw::Item it;
    it.id = w.id;
    it.saved = w.nativePlacement;
    it.cols = w.gridSpan.columns;
    it.rows = w.gridSpan.rows;
    it.minCols = std::clamp(w.minGridSpan.columns, 1, 8);
    it.minRows = std::clamp(w.minGridSpan.rows, 1, 8);
    it.maxCols = std::clamp(w.maxGridSpan.columns ? w.maxGridSpan.columns : 8, it.minCols, 8);
    it.maxRows = std::clamp(w.maxGridSpan.rows ? w.maxGridSpan.rows : 8, it.minRows, 8);
    it.locked = w.positionLocked;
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
        bool shown = false, dirty = true, full = true, hover = false;
        RECT damage{};
        ~Window()
        {
            if (!hwnd) return;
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
    };
    WidgetEngine& engine;
    Services services;
    Window dispatchTag;
    HWND dispatcher{};
    std::vector<Display> displays;
    std::vector<Item> items;
    std::map<std::wstring, Window> windows;
    std::optional<Drag> drag;
    bool refresh = false, posted = false, again = false;
    int depth = 0;

    Impl(WidgetEngine& value, Services callbacks) : engine(value), services(std::move(callbacks))
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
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
        const auto data = GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (!data) return DefWindowProcW(hwnd, msg, wp, lp);
        auto& window = *reinterpret_cast<Window*>(data);
        if (window.host->dispatcher == hwnd)
        {
            auto& self = *window.host;
            if (msg == kUpdate || (msg == WM_TIMER && wp == kLayerTimer))
            {
                if (msg == kUpdate) self.posted = false;
                if (self.depth) { self.again = true; return 0; }
                ++self.depth;
                if (msg == kUpdate) self.Update();
                else
                {
                    self.RestoreOrder();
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

    void RestoreOrder()
    {
        namespace layer = snowdesktop::floating_dock_rules;
        const auto desktop = services.desktop();
        if (!desktop || !IsWindow(desktop)) return;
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

    bool Paint(Window& win, const Item& item)
    {
        auto* device = services.device();
        if (!device) return false;
        const auto key = reinterpret_cast<std::uintptr_t>(&win);
        if (win.device != device)
        {
            win.scene.Reset();
            win.device = device;
            win.full = true;
        }
        const RECT frame{0, 0, item.rect.right - item.rect.left, item.rect.bottom - item.rect.top};
        const RECT dirty = std::exchange(win.damage, RECT{});
        RECT patch{};
        bool partial = !std::exchange(win.full, false) && win.shown && IntersectRect(&patch, &frame, &dirty);
        win.dirty = false;
        const auto draw = [&](ID2D1DeviceContext* ctx, POINT origin) -> HRESULT {
            const auto& region = partial ? patch : frame;
            ctx->SetDpi(96.f, 96.f);
            ctx->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            ctx->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(origin.x), static_cast<float>(origin.y),
                static_cast<float>(origin.x + region.right - region.left),
                static_cast<float>(origin.y + region.bottom - region.top)), D2D1_ANTIALIAS_MODE_ALIASED);
            ctx->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
            services.draw(item, ctx, displays[item.screen], {origin.x - region.left, origin.y - region.top});
            ctx->PopAxisAlignedClip();
            return S_OK;
        };
        if (partial && SUCCEEDED(win.scene.UpdateSrgbScene(key, patch, draw)) &&
            win.scene.CommitSrgbContent()) return true;
        partial = false;
        const auto blur = services.blur();
        if (blur > 0 && !win.scene.IsAvailable()) win.scene.InitializePopup(win.hwnd, false, win.shown);
        if (win.scene.IsAvailable())
        {
            win.scene.BeginFrame(true);
            if (blur > 0) win.scene.AddPanel(frame, services.radius() * item.scale, blur, key);
            win.scene.EndFrame(false);
        }
        return win.scene.StageSrgbSceneFrame(win.hwnd, key, frame, device, draw) &&
            win.scene.PublishSrgbContent(key) && win.scene.CommitSrgbContent();
    }

    void Position(Window& win, const Item& it)
    {
        const auto& r = it.rect;
        SetWindowPos(win.hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
        if (win.scene.IsAvailable()) win.scene.Reattach(win.hwnd);
    }

    void Update()
    {
        const bool layout = refresh && (!drag || !services.enabled());
        if (layout)
        {
            refresh = false;
            auto next = services.enabled() ? services.collect() : std::vector<Item>{};
            if (!next.empty()) displays = Displays();
            if (displays.empty()) next.clear();
            nw::Project(next, displays);
            if (next.empty() && drag)
            {
                engine.CancelInteractionPointerPress("desktop");
                drag.reset();
            }
            for (const auto& it : items)
                if (std::ranges::find(next, it.id, &Item::id) == next.end())
                    engine.SetWidgetDesktopVisible(it.id, false);
            items = std::move(next);
            std::erase_if(windows, [&](const auto& entry) {
                return std::ranges::find(items, entry.first, &Item::id) == items.end();
            });
            if (items.empty()) KillTimer(dispatcher, kLayerTimer);
            else SetTimer(dispatcher, kLayerTimer, 800, nullptr);
        }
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
            }
            if (layout)
            {
                Position(win, it);
                win.dirty = win.full = true;
            }
            if (!win.dirty) continue;
            if (!Paint(win, it))
            {
                win.device = nullptr;
                win.full = true;
                continue;
            }
            if (layout || !win.shown) engine.SetWidgetDesktopVisible(it.id, true);
            if (!win.shown)
            {
                win.scene.ShowPopupWindowPair(win.hwnd);
                win.shown = true;
                reorder = true;
            }
        }
        if (reorder) RestoreOrder();
    }

    void Move(Window& win, size_t index, POINT screen)
    {
        if (!drag || drag->hit == Hit::Content ||
            (drag->last.x == screen.x && drag->last.y == screen.y)) return;
        drag->last = screen;
        auto& it = items[index];
        const auto& before = drag->before;
        const auto previous = it;
        const auto target = drag->hit == Hit::Resize ? before.screen : DisplayAt(displays, screen);
        POINT origin{before.rect.left, before.rect.top};
        if (drag->hit == Hit::Resize)
        {
            const float dx = (screen.x - drag->start.x) / before.scale;
            const float dy = (screen.y - drag->start.y) / before.scale;
            it.cols = std::clamp(before.cols + static_cast<int>(std::lround(dx / 100.f)), it.minCols, it.maxCols);
            it.rows = std::clamp(before.rows + static_cast<int>(std::lround(dy / (it.saved.legacy ? 124.f : 100.f))),
                it.minRows, it.maxRows);
            if (it.cols == previous.cols && it.rows == previous.rows) return;
        }
        else
        {
            const auto from = static_cast<int>(displays[before.screen].dpi);
            const auto to = static_cast<int>(displays[target].dpi);
            origin = {screen.x - MulDiv(drag->start.x - origin.x, to, from),
                screen.y - MulDiv(drag->start.y - origin.y, to, from)};
        }
        if (!nw::Place(items, index, displays, target, origin, false))
        {
            it = previous;
            return;
        }
        if (EqualRect(&it.rect, &previous.rect)) return;
        Position(win, it);
        if (it.screen != previous.screen || it.cols != previous.cols || it.rows != previous.rows ||
            it.scale != previous.scale)
        {
            win.full = win.dirty = true;
            Wake();
        }
    }

    LRESULT Input(Window& win, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_CLOSE) return 0;
        if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE || msg == WM_DPICHANGED)
        {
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
        if (!win.shown || depth > 1) return DefWindowProcW(win.hwnd, msg, wp, lp);
        const auto found = std::ranges::find(items, win.id, &Item::id);
        if (found == items.end()) return DefWindowProcW(win.hwnd, msg, wp, lp);
        const auto index = static_cast<size_t>(found - items.begin());
        auto& it = *found;
        POINT screen{};
        GetCursorPos(&screen);
        POINT local{screen.x - it.rect.left, screen.y - it.rect.top};
        const bool down = drag && drag->id == it.id;
        const auto finish = [&](bool cancel) {
            if (!down) return;
            auto state = std::move(*drag);
            drag.reset();
            KillTimer(win.hwnd, kDragTimer);
            if (GetCapture() == win.hwnd) ReleaseCapture();
            if (state.hit != Hit::Content)
            {
                if (cancel) it = state.before;
                else if (!EqualRect(&it.rect, &state.before.rect))
                {
                    nw::Commit(items, index, displays);
                    services.save(items);
                }
                Wake(true);
            }
            else if (cancel) engine.CancelInteractionPointerPress("desktop");
            else
            {
                const bool handled = engine.HandleHostInputPointerUp(it.id, local.x, local.y);
                if (!state.hostControl && !handled)
                {
                    engine.InvokeMouseEvent(it.id, "onMouseUp", local.x, local.y, 1);
                    if (PtInRect(&it.rect, screen) && !services.placeholder(it, local, screen))
                        engine.InvokeClick(it.id, local.x, local.y);
                }
            }
            if (refresh) Wake();
        };
        if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE || services.modal())
        {
            finish(true);
            return 0;
        }
        switch (msg)
        {
        case WM_SETCURSOR:
        {
            const auto hit = services.hit(it, local);
            const auto cursor = engine.InteractionCursorAt(it.id, local.x, local.y, "desktop");
            SetCursor(LoadCursorW(nullptr, hit == Hit::Move ? IDC_SIZEALL : hit == Hit::Resize ?
                IDC_SIZENWSE : cursor == "hand" ? IDC_HAND : cursor == "text" ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        case WM_LBUTTONDOWN:
        case WM_MBUTTONDOWN:
        {
            if (drag || (it.locked && msg == WM_MBUTTONDOWN)) return 0;
            const auto hit = msg == WM_MBUTTONDOWN ? Hit::Move : services.hit(it, local);
            drag = Drag{it.id, it, screen, screen, hit};
            SetCapture(win.hwnd);
            SetTimer(win.hwnd, kDragTimer, 35, nullptr);
            if (hit == Hit::Content)
            {
                drag->hostControl = engine.HandleHostUiPointer(it.id, local.x, local.y, 0, false);
                if (!drag->hostControl) engine.InvokeMouseEvent(it.id, "onMouseDown", local.x, local.y, 1);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (down && drag->hit != Hit::Content) Move(win, index, screen);
            else
            {
                if (!win.hover)
                {
                    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, win.hwnd, 0};
                    TrackMouseEvent(&track);
                    win.hover = win.full = win.dirty = true;
                    Wake();
                }
                if (!engine.HandleHostInputPointerMove(it.id, local.x, local.y))
                    engine.InvokeMouseEvent(it.id, "onMouseMove", local.x, local.y);
            }
            return 0;
        case WM_MOUSELEAVE:
            win.hover = false;
            win.dirty = win.full = true;
            if (!down) engine.InvokeMouseEvent(it.id, "onMouseMove", -1, -1);
            Wake();
            return 0;
        case WM_TIMER:
            if (wp == kDragTimer && down)
            {
                if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) finish(true);
                else
                {
                    // A no-activate window may stop receiving mouse moves outside
                    // its client area even while it owns thread-local capture.
                    Move(win, index, screen);
                    if (!((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000))
                        finish(false);
                }
            }
            return 0;
        case WM_LBUTTONUP:
        case WM_MBUTTONUP:
            if (down) Move(win, index, screen);
            finish(false);
            return 0;
        case WM_RBUTTONUP:
            if (drag) finish(true);
            else
            {
                services.menu(it.id, screen, local);
                Wake(true);
            }
            return 0;
        case WM_MOUSEWHEEL:
        {
            const auto delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (!engine.HandleHostUiPointer(it.id, local.x, local.y, delta, true))
                engine.InvokeMouseEvent(it.id, "onWheel", local.x, local.y, 0, delta);
            return 0;
        }
        }
        return DefWindowProcW(win.hwnd, msg, wp, lp);
    }
};

NativeWidgetLayer::NativeWidgetLayer(WidgetEngine& engine, Services services)
    : impl_(std::make_unique<Impl>(engine, std::move(services))) {}
NativeWidgetLayer::~NativeWidgetLayer() = default;

void NativeWidgetLayer::Refresh() { impl_->Wake(true); }

void NativeWidgetLayer::Invalidate(const std::wstring& id, const std::optional<RECT>& dirty)
{
    const auto found = impl_->windows.find(id);
    if (found == impl_->windows.end()) return;
    auto& win = found->second;
    win.dirty = true;
    if (!dirty) win.full = true;
    else UnionRect(&win.damage, &win.damage, &*dirty);
    impl_->Wake();
}

bool NativeWidgetLayer::Add(DesktopWidget& widget, POINT point)
{
    const auto displays = Displays();
    if (displays.empty() || !impl_->dispatcher) return false;
    const auto target = DisplayAt(displays, point);
    auto items = impl_->services.collect();
    nw::Project(items, displays);
    if (!items.empty()) widget.nativePlacement.zoom = items.front().saved.zoom;
    items.push_back(Model(widget));
    const size_t index = items.size() - 1;
    std::vector<RECT> icons;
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
    if (!nw::Place(items, index, displays, target, point, true, icons)) return false;
    nw::Commit(items, index, displays);
    widget.nativePlacement = items.back().saved;
    impl_->services.save(items);
    return true;
}

void DesktopApp::RefreshNativeWidgets()
{
    if (!widgetEngine_ || exitRequested_) return;
    if (!nativeWidgets_)
    {
        NativeWidgetLayer::Services s;
        s.enabled = [this] {
            return !customDesktopVisible_ && !generalSettings_.softwareDesktopEnabled &&
                !ExplorerRecoveryActive() && !exitRequested_ && !gameMode_.active;
        };
        s.modal = [this] { return !luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.modal; };
        s.desktop = [this] {
            const HWND host = IsWindow(desktopWindows_.host) ? desktopWindows_.host : FindDesktopWindows().host;
            return host ? GetAncestor(host, GA_ROOT) : nullptr;
        };
        s.dock = [this](HWND w) { return IsPersistentDockHostWindow(w) || IsPersistentDockBackdropWindow(w); };
        s.device = [this] { return d2dDevice_.Get(); };
        s.radius = [this] { return CurrentPersonalization().cornerRadius; };
        s.blur = [this] {
            const auto& theme = CurrentPersonalization();
            return theme.glassEnabled ? std::clamp(theme.glassBlurRadius, 4.f, 48.f) : 0.f;
        };
        s.collect = [this] {
            std::vector<nw::Item> items;
            for (auto& widget : widgets_)
            {
                if (!widget.barPlacement.Native()) continue;
                ConfigureWidgetGridLimits(widget);
                items.push_back(Model(widget));
            }
            return items;
        };
        s.save = [this](std::span<const nw::Item> items) {
            for (const auto& it : items)
            {
                const auto index = FindWidgetIndexById(it.id);
                if (index >= widgets_.size() || !widgets_[index].barPlacement.Native()) continue;
                widgets_[index].nativePlacement = it.saved;
                widgets_[index].gridSpan = {it.cols, it.rows};
            }
            RequestLayoutSave();
        };
        s.draw = [this](const nw::Item& it, ID2D1DeviceContext* ctx, const nw::Display& d, POINT origin) {
            const auto index = FindWidgetIndexById(it.id);
            if (index >= widgets_.size()) return;
            DesktopWidget copy = widgets_[index];
            copy.bounds = it.rect;
            MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&copy.bounds), 2);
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
            widgetEngine_->SetWidgetLayoutMetrics(copy.id, it.cols, it.rows, std::lround(92.f * it.scale),
                std::lround((it.saved.legacy ? 116.f : 92.f) * it.scale), std::lround(8.f * it.scale),
                static_cast<int>(CurrentPersonalization().barHeight), GetItemFontWeight(), it.scale,
                {CurrentPersonalization().luaWidgetContentRowHeight});
            widgetEngine_->EnsureWidgetLoaded(copy.id, copy.packageId);
            widgetEngine_->SetWidgetSurfaceContext(copy.id, context);
            LuaScript renderer(&copy, this);
            renderer.DrawCompositionSurface(ctx, copy.bounds, 0, false, nullptr);
        };
        s.hit = [this](const nw::Item& it, POINT point) {
            using Hit = NativeWidgetLayer::Hit;
            if (it.locked) return Hit::Content;
            const auto index = FindWidgetIndexById(it.id);
            if (index >= widgets_.size()) return Hit::Content;
            DesktopWidget frame;
            frame.type = DesktopWidgetType::LuaScript;
            frame.id = it.id;
            frame.cellScale = it.scale;
            frame.bounds = {0, 0, it.rect.right - it.rect.left, it.rect.bottom - it.rect.top};
            frame.showTitle = widgets_[index].showTitle;
            const auto resize = GetStandaloneWidgetResizeHandleRect(frame);
            if (PtInRect(&resize, point)) return Hit::Resize;
            const auto handle = frame.showTitle ? GetStandaloneWidgetMoveHandleRect(frame) :
                GetStandaloneWidgetCompactMoveHandleRect(frame);
            return PtInRect(&handle, point) ? Hit::Move : Hit::Content;
        };
        s.placeholder = [this](const nw::Item& it, POINT local, POINT screen) {
            const auto index = FindWidgetIndexById(it.id);
            if (index >= widgets_.size()) return true;
            const auto package = widgets_[index].packageId;
            using namespace snowdesktop::widget_runtime;
            const auto action = HostActionFor(widgetEngine_->GetWidgetHostState(it.id, package).kind);
            if (action == WidgetHostAction::None) return false;
            DesktopWidget frame;
            frame.id = it.id;
            frame.type = DesktopWidgetType::LuaScript;
            frame.cellScale = it.scale;
            frame.bounds = {0, 0, it.rect.right - it.rect.left, it.rect.bottom - it.rect.top};
            const auto rect = GetLuaWidgetHostActionRect(frame);
            if (!PtInRect(&rect, local)) return true;
            if (action == WidgetHostAction::RequestPermission)
                BeginLuaWidgetConsent(screen, package, it.id);
            else if (action == WidgetHostAction::Reload)
                (void)widgetEngine_->RetryWidget(it.id, package);
            else if (action == WidgetHostAction::IgnorePackageImageQuota)
                (void)widgetEngine_->IgnorePackageImageQuotaAndRetry(it.id, package);
            else ShowWidgetEditorHost(index);
            RefreshNativeWidgets();
            return true;
        };
        s.menu = [this](const std::wstring& id, POINT screen, POINT local) {
            const auto index = FindWidgetIndexById(id);
            if (index < widgets_.size()) ShowWidgetContextMenu(screen, index, std::nullopt, local);
        };
        nativeWidgets_ = std::make_shared<NativeWidgetLayer>(*widgetEngine_, std::move(s));
    }
    nativeWidgets_->Refresh();
}
