#include "app/widgets/native_widget_layer.h"
#include "lua_floating_windows.h"

#include "app/app.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "common/l10n.h"
#include "common/utils.h"
#include "ui/input/low_level_mouse_hook.h"
#include "ui/input/private_pointer.h"
#include "ui/menu/menu_fluent_glyphs.h"
#include "widget/view/widget_clip_geometry.h"
#include "platform/foreground_fullscreen.h"
#include "widget/runtime/widget_engine.h"
#include "widget/storage/widget_storage_runtime.h"

#include <windowsx.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <sstream>
#include <utility>
#include <vector>

using snowdesktop::widget_runtime::FloatingOptions;
using snowdesktop::widget_runtime::FloatingDrop;
using snowdesktop::widget_runtime::FloatingWindow;

namespace
{
constexpr wchar_t kFloatingClass[] = L"SnowDesktop.LuaFloating";
constexpr UINT kSync = WM_APP + 1;
constexpr UINT kDragWheel = WM_APP + 2;
constexpr UINT kDragTimer = 1;
constexpr UINT kPolicyTimer = 2;
constexpr UINT kMoveFlags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING;
constexpr UINT kFirstCommand = 46700;
constexpr int kHeader = 40;

struct Display
{
    HMONITOR monitor{};
    RECT screen{};
    POINT positionOrigin{};
    UINT dpi = 96;
    explicit Display(POINT point) : Display(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST)) {}
    explicit Display(HMONITOR handle) : monitor(handle)
    {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info))
        {
            screen = info.rcMonitor;
            // Retain the Lua position coordinate system and saved offsets.
            // Only the physical monitor edges constrain the outer frame.
            positionOrigin = {info.rcWork.left, info.rcWork.top};
        }
        else screen = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        UINT y = 96;
        if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &y)) || !dpi) dpi = 96;
    }
    int Px(LONG value) const { return MulDiv(value, static_cast<int>(dpi), 96); }
    int Dip(LONG value) const { return MulDiv(value, 96, static_cast<int>(dpi)); }

    static Display ForDrop(const RECT& bounds, POINT pointer)
    {
        const Display target(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST));
        const Display underPointer(pointer);
        if (target.monitor == underPointer.monitor) return target;
        const auto area = [&](const RECT& rect) {
            RECT intersection{};
            if (!IntersectRect(&intersection, &bounds, &rect)) return 0L;
            return (intersection.right - intersection.left) * (intersection.bottom - intersection.top);
        };
        const auto covered = area(target.screen);
        return covered > 0 && area(underPointer.screen) == covered ? underPointer : target;
    }
};

POINT Cursor()
{
    POINT p{};
    snowdesktop::private_pointer::CursorPosition(&p);
    return p;
}

// SetCapture on a non-activating layer cannot keep wheel input when the
// pointer outruns the last painted region. Only the active desktop drag
// with an explicit wheel action can own this short-lived route.
class DragWheel
{
    inline static std::atomic<HWND> receiver{nullptr};
    snowdesktop::LowLevelMouseHook hook;

    static LRESULT CALLBACK Forward(int code, WPARAM message, LPARAM data)
    {
        // Each drag has a fresh hook thread. Stop at physical release even
        // if the UI thread has yet to process its button-up or cancel.
        static thread_local bool released = false;
        if (code == HC_ACTION)
        {
            if (message == WM_LBUTTONUP) released = true;
            if (!released && message == WM_MOUSEWHEEL && data)
            {
                const HWND target = receiver.load();
                const auto* event = reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
                if (target && PostMessageW(target, kDragWheel, event->mouseData, 0))
                    return 1;
            }
        }
        return CallNextHookEx(nullptr, code, message, data);
    }
public:
    void Start(HWND window)
    {
        HWND empty = nullptr;
        if (!receiver.compare_exchange_strong(empty, window)) return;
        if (!hook.Start(GetModuleHandleW(nullptr), Forward))
            receiver.store(nullptr);
    }

    void Stop(HWND window)
    {
        if (window && receiver.compare_exchange_strong(window, nullptr))
            hook.Stop();
    }
};

// The input HWND is independent of the visual. Intersect even explicit
// hit regions with the same smooth outline as the material and blur.
bool ClipToPanel(HRGN area, RECT frame, int radius)
{
    if (!radius) return true;
    const snowdesktop::smooth_corners::Corner corner(static_cast<float>(radius),
        static_cast<float>(std::min(frame.right - frame.left, frame.bottom - frame.top)) * .5f);
    constexpr int samples = 48;
    std::array<POINT, 4 * (samples + 1)> points{};
    for (int i = 0; i <= samples; ++i)
    {
        const auto p = corner.Point(static_cast<float>(i) / samples);
        const LONG x = std::lround(p.x), y = std::lround(p.y);
        points[i] = {frame.right - x, frame.top + y};
        points[samples + 1 + i] = {frame.right - y, frame.bottom - x};
        points[2 * (samples + 1) + i] = {frame.left + x, frame.bottom - y};
        points[3 * (samples + 1) + i] = {frame.left + y, frame.top + x};
    }
    HRGN mask = CreatePolygonRgn(points.data(), static_cast<int>(points.size()), WINDING);
    if (!mask) return false;
    const bool ok = CombineRgn(area, area, mask, RGN_AND) != ERROR;
    DeleteObject(mask);
    return ok;
}

bool AddHit(HRGN target, RECT rect, int radius, const RECT* clip = nullptr)
{
    if (IsRectEmpty(&rect)) return true;
    HRGN shape = radius ? CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1,
        radius * 2, radius * 2) : CreateRectRgnIndirect(&rect);
    if (!shape) return false;
    bool ok = true;
    if (clip)
    {
        HRGN fence = CreateRectRgnIndirect(clip);
        ok = fence && CombineRgn(shape, shape, fence, RGN_AND) != ERROR;
        if (fence) DeleteObject(fence);
    }
    ok = ok && CombineRgn(target, target, shape, RGN_OR) != ERROR;
    DeleteObject(shape);
    return ok;
}
}

struct LuaFloatingWindows::Impl
{
    struct Layer
    {
        Impl& owner;
        std::wstring id;
        std::string surface;
        FloatingWindow actual;
        HWND visual = nullptr, input = nullptr;
        DesktopBackdropCompositor scene;
        Display display{Cursor()};
        RECT bounds{}, content{}, close{}, resize{};
        bool dirty = true, shown = false, pinned = false, locked = false;
        bool topmost = false, reset = false, busy = false, closing = false;
        bool down = false, moving = false, sizing = false, pressedClose = false, resolvingDrop = false;
        bool dragCandidate = false, control = false, desktopDrag = false;
        std::optional<bool> through;
        POINT press{}, grab{}, lastMotion{};
        RECT original{};
        std::string dragKey;
        std::uint64_t followedBy = 0;
        std::string wheelKey;
        DragWheel dragWheel;
        std::uint64_t geometryRevision = 0;
        bool geometryDirty = true, layoutPending = false;
        std::string preference;
        ID2D1Device* renderedDevice = nullptr;

        Layer(Impl& host, const std::wstring& widgetId, const std::string& key, const FloatingWindow& request)
            : owner(host), id(widgetId), surface(key), actual(request), pinned(request.options.defaultTopmost),
              preference(WideToUtf8(id) + ".__host.floating." + key.substr(9))
        {
            actual.visible = actual.opened = actual.focused = actual.dragging = false;
        }
        ~Layer()
        {
            closing = true;
            dragWheel.Stop(input);
            if (input)
            {
                SetWindowLongPtrW(input, GWLP_USERDATA, 0);
                DestroyWindow(input);
            }
            scene.Reset();
            if (visual) DestroyWindow(visual);
        }

        const LuaFloatingPanel* Frame() const
        {
            return owner.engine.GetFloating(id, surface, actual.generation);
        }
        bool Through() const { return through.value_or(actual.options.hit == FloatingOptions::Hit::None); }
        bool CanDrag() const { return actual.options.draggable && !locked; }

        void Notify(const char* action = nullptr, const char* reason = nullptr)
        {
            owner.engine.ReportFloating(id, surface, actual, action, reason, dragKey);
        }

        void Remember(bool clear)
        {
            using namespace snowdesktop::widget_runtime;
            auto& storage = MutablePersistentStorage();
            if (clear)
            {
                if (!storage.erase(preference)) return;
            }
            else
            {
                if (!actual.options.rememberSize && !actual.options.rememberPosition) return;
                std::ostringstream data;
                data << display.positionOrigin.x << ' ' << display.positionOrigin.y << ' ' << actual.position.x << ' '
                     << actual.position.y << ' ' << actual.size.cx << ' ' << actual.size.cy;
                if (!StorageWriteWithinQuota(WideToUtf8(id) + ".__host.floating", surface.substr(9), data.str())) return;
                storage[preference] = data.str();
            }
            (void)SaveStorageFile();
        }

        void LayoutChrome()
        {
            const auto& options = actual.options;
            const LONG w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
            actual.cornerRadius = options.popup ?
                snowdesktop::widget_api::ResolvePanelCornerRadius(options.cornerRadius, w, h) : 0;
            const LONG pad = display.Px(options.padding);
            const LONG header = options.header ? display.Px(kHeader) : 0;
            content = {pad, header + pad, w - pad, h - pad};
            // Keep header actions and the resize affordance inside large corners.
            const snowdesktop::smooth_corners::Corner corner(static_cast<float>(actual.cornerRadius),
                static_cast<float>(std::min(w, h)) * .5f);
            const LONG inset = static_cast<LONG>(std::ceil(corner.Inset(static_cast<float>(display.Px(12)))));
            close = {w - inset - display.Px(36), display.Px(4), w - inset - display.Px(4), display.Px(36)};
            const LONG grip = std::lround(corner.radius * (1.f - std::sqrt(.5f)));
            resize = {w - grip - display.Px(14), h - grip - display.Px(14), w - grip, h - grip};
        }

        RECT PlacementRect(const RECT& frame) const
        {
            const auto& area = actual.options.placementBounds;
            if (!area) return frame;
            const auto w = frame.right - frame.left, h = frame.bottom - frame.top;
            return {frame.left + static_cast<LONG>(std::floor(w * area->left)),
                frame.top + static_cast<LONG>(std::floor(h * area->top)),
                frame.left + static_cast<LONG>(std::ceil(w * area->right)),
                frame.top + static_cast<LONG>(std::ceil(h * area->bottom))};
        }

        enum class Placement { Settled, Drop, Drag, DragCenter };

        void Layout(Display next, POINT origin, SIZE size, Placement placement = Placement::Settled)
        {
            const auto& options = actual.options;
            int minW = std::max(options.minWidth, 2 * options.padding + 1);
            int minH = std::max(options.minHeight, 2 * options.padding + (options.header ? kHeader : 0) + 1);
            LONG w = std::min(4096, next.Px(std::clamp<int>(size.cx, minW, 2048)));
            LONG h = std::min(4096, next.Px(std::clamp<int>(size.cy, minH, 2048)));
            if (placement == Placement::Settled || placement == Placement::Drop)
            {
                const auto& screen = next.screen;
                w = std::min(w, screen.right - screen.left);
                h = std::min(h, screen.bottom - screen.top);
                const RECT box = PlacementRect({origin.x, origin.y, origin.x + w, origin.y + h});
                // Preserve the crossed edge when the drop monitor changes DPI.
                // A fully visible axis does not snap, even inside the margin.
                const RECT before = placement == Placement::Drop ? PlacementRect(bounds) : box;
                const LONG margin = options.placementBounds ? options.placementBounds->marginPx : 0;
                const auto correction = [margin](LONG low, LONG high, LONG start, LONG end, LONG wasStart, LONG wasEnd) {
                    const LONG gap = std::min(margin, high - low - (end - start));
                    if (wasStart < low || start < low) return low + gap - start;
                    if (wasEnd > high || end > high) return high - gap - end;
                    return 0L;
                };
                origin.x += correction(screen.left, screen.right, box.left, box.right, before.left, before.right);
                origin.y += correction(screen.top, screen.bottom, box.top, box.bottom, before.top, before.bottom);
            }
            else if (placement == Placement::DragCenter)
            {
                origin.x -= w / 2;
                origin.y -= h / 2;
            }
            const bool resized = w != bounds.right - bounds.left || h != bounds.bottom - bounds.top ||
                next.dpi != display.dpi || next.monitor != display.monitor;
            const bool changed = resized || bounds.left != origin.x || bounds.top != origin.y;
            display = next;
            actual.position = {display.Dip(origin.x - display.positionOrigin.x),
                display.Dip(origin.y - display.positionOrigin.y)};
            actual.size = {display.Dip(w), display.Dip(h)};
            bounds = {origin.x, origin.y, origin.x + w, origin.y + h};
            if (resized)
            {
                LayoutChrome();
                dirty = geometryDirty = true;
            }
            if (!changed || !visual || !input) return;
            // The input window is owned by the visual. On affected desktops
            // ending a deferred move of this pair fails with ERROR_INVALID_DWP_HANDLE
            // and strands one USER object per pointer sample. Keep the Z order.
            for (const HWND window : {visual, input})
                SetWindowPos(window, nullptr, origin.x, origin.y, w, h, kMoveFlags | SWP_NOZORDER);
            scene.Reattach(visual);
        }

        bool Settle(POINT pointer)
        {
            const RECT box = PlacementRect(bounds);
            const auto target = Display::ForDrop(box, pointer);
            const RECT& screen = target.screen;
            if (display.monitor == target.monitor && display.dpi == target.dpi &&
                box.left >= screen.left && box.right <= screen.right &&
                box.top >= screen.top && box.bottom <= screen.bottom)
                return false;
            Layout(target, {bounds.left, bounds.top}, actual.size, Placement::Drop);
            return true;
        }

        void Position(bool first, bool place, bool sizeChanged)
        {
            auto& o = actual.options;
            POINT cursor = Cursor();
            Display next = first || reset ? Display(cursor) : Display::ForDrop(PlacementRect(bounds), cursor);
            SIZE size = first || sizeChanged ? SIZE{o.width, o.height} : actual.size;
            auto position = o.position;
            const auto center = (first || place || reset) && o.anchor == "widget" && !position
                ? owner.services.desktopCenter(id) : std::nullopt;
            if (center) next = Display(*center);
            if (first && (o.rememberPosition || o.rememberSize))
            {
                const auto& storage = snowdesktop::widget_runtime::PersistentStorage();
                if (auto it = storage.find(preference); it != storage.end())
                {
                    POINT monitor{}, location{};
                    SIZE saved{};
                    std::istringstream data(it->second);
                    if (data >> monitor.x >> monitor.y >> location.x >> location.y >> saved.cx >> saved.cy)
                    {
                        if (o.rememberPosition && !o.startDrag && !center)
                        {
                            next = Display(monitor);
                            position = location;
                        }
                        if (o.rememberSize) size = saved;
                    }
                }
            }
            POINT origin{bounds.left, bounds.top};
            if (first && o.startDrag)
            {
                Layout(Display(cursor), cursor, size, Placement::DragCenter);
                return;
            }
            if (first || place || reset)
            {
                const auto& screen = next.screen;
                const auto w = next.Px(size.cx), h = next.Px(size.cy);
                const LONG gap = next.Px(o.inset);
                if (reset)
                {
                    Remember(true);
                    position.reset();
                }
                if (position)
                    origin = {next.positionOrigin.x + next.Px(position->x), next.positionOrigin.y + next.Px(position->y)};
                else
                {
                    origin = {(screen.left + screen.right - w) / 2, (screen.top + screen.bottom - h) / 2};
                    if (center) origin = {center->x - w / 2, center->y - h / 2};
                    if (o.anchor == "cursor") origin = cursor;
                    if (o.anchor.starts_with("top")) origin.y = screen.top + gap;
                    if (o.anchor.starts_with("bottom")) origin.y = screen.bottom - gap - h;
                    if (o.anchor.ends_with("Left")) origin.x = screen.left + gap;
                    if (o.anchor.ends_with("Right")) origin.x = screen.right - gap - w;
                    origin.x += next.Px(o.offsetX);
                    origin.y += next.Px(o.offsetY);
                }
                reset = false;
            }
            Layout(next, origin, size);
        }

        bool Create()
        {
            constexpr DWORD common = WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP;
            visual = CreateWindowExW(common | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                kFloatingClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!visual) return false;
            input = CreateWindowExW(common, kFloatingClass, L"", WS_POPUP | WS_CLIPSIBLINGS,
                0, 0, 1, 1, visual, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!input) return false;
            SetWindowLongPtrW(input, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            Position(true, true, true);
            Notify();
            return true;
        }

        bool ApplyInputRegion()
        {
            using namespace snowdesktop::widget_runtime;
            const auto* frame = Frame();
            if (!frame) return false;
            const auto& o = actual.options;
            RECT client{};
            GetClientRect(input, &client);
            HRGN area = CreateRectRgn(0, 0, 0, 0);
            if (!area) return false;
            bool ok = true;
            if (!Through() && !owner.services.modal())
            {
                if (o.hit != FloatingOptions::Hit::Regions)
                    ok = SetRectRgn(area, client.left, client.top, client.right, client.bottom) != FALSE;
                else
                {
                    if (o.header) ok = AddHit(area, {0, 0, client.right, display.Px(kHeader)}, 0);
                    const auto box = [this](float x, float y, float w, float h) {
                        const auto px = [](float value) {
                            return std::lround(std::clamp(value, -65535.f, 65535.f));
                        };
                        return RECT{content.left + px(x), content.top + px(y),
                            content.left + px(x + w), content.top + px(y + h)};
                    };
                    for (const auto& region : frame->panelInteractionRegions.Regions())
                    {
                        if (!region.enabled) continue;
                        RECT clip = content;
                        if (region.clip)
                        {
                            const auto& c = *region.clip;
                            RECT rect = box(c.x, c.y, c.width, c.height);
                            if (!IntersectRect(&clip, &rect, &content)) continue;
                        }
                        const auto addShape = [&](const InteractionShape& shape) {
                            const bool circle = shape.type == InteractionShapeType::Circle;
                            const float r = std::clamp(shape.radius, 0.f, 8192.f);
                            const RECT rect = circle ? box(shape.x-r, shape.y-r, r*2, r*2) :
                                box(shape.x, shape.y, shape.width, shape.height);
                            return AddHit(area, rect, shape.type == InteractionShapeType::Rect ? 0 :
                                static_cast<int>(std::lround(r)), &clip);
                        };
                        if (region.hitFragments.empty()) ok = ok && addShape(region.shape);
                        else for (const auto& part : region.hitFragments) ok = ok && addShape(part);
                    }
                    for (const auto& widget : owner.engine.GetWidgets())
                    {
                        if (widget.widgetId != id) continue;
                        for (const auto& field : widget.hostControls)
                        {
                            if (field.surface != surface || !field.enabled) continue;
                            RECT rect = field.rect;
                            if (field.clipRect && !IntersectRect(&rect, &field.rect, &*field.clipRect)) continue;
                            OffsetRect(&rect, content.left, content.top);
                            ok = ok && AddHit(area, rect, 0, &content);
                        }
                    }
                    if (o.resizable && !locked) ok = ok && AddHit(area, resize, 0);
                }
                ok = ok && ClipToPanel(area, client, actual.cornerRadius);
            }
            if (!ok || !SetWindowRgn(input, area, FALSE))
            {
                DeleteObject(area);
                return false;
            }
            geometryDirty = false;
            geometryRevision = frame->panelInteractionRegions.Generation();
            return true;
        }

        bool Paint()
        {
            auto* device = owner.services.device();
            if (!device || IsRectEmpty(&content)) return false;
            if (renderedDevice != device)
            {
                scene.Reset();
                renderedDevice = device;
            }
            RECT client{};
            GetClientRect(visual, &client);
            auto& o = actual.options;
            const auto key = reinterpret_cast<std::uintptr_t>(this);
            const float radius = static_cast<float>(actual.cornerRadius);
            const float blur = o.popup ? owner.services.blur() : 0.f;
            if (blur > 0 && !scene.IsAvailable() && !scene.InitializePopup(visual, topmost, shown)) return false;
            if (scene.IsAvailable())
            {
                scene.BeginFrame(true);
                if (blur > 0) scene.AddPanel(client, radius, blur, key);
                scene.EndFrame(false);
            }
            bool accepted = false;
            const bool staged = scene.StageSrgbSceneFrame(visual, key, client, device,
                [&](ID2D1DeviceContext* ctx, POINT origin) -> HRESULT {
                    ctx->SetDpi(96.f, 96.f);
                    ctx->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
                    ctx->SetTransform(D2D1::Matrix3x2F::Translation(
                        static_cast<float>(origin.x), static_cast<float>(origin.y)));
                    ctx->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
                    owner.services.chrome(ctx, client, close, display.dpi, actual);
                    {
                        snowdesktop::WidgetPanelCornerClip clip(ctx, client, content, radius);
                        accepted = owner.engine.RenderWidgetPanel(id, ctx, content, surface, nullptr,
                            false, display.monitor, display.dpi, display.dpi);
                    }
                    if (o.resizable && !locked)
                    {
                        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
                        if (SUCCEEDED(ctx->CreateSolidColorBrush(D2D1::ColorF(0x808080, .9f), &brush)))
                            for (int i : {5, 9})
                                ctx->DrawLine(D2D1::Point2F(static_cast<float>(resize.right - display.Px(i)),
                                    static_cast<float>(resize.bottom - display.Px(3))),
                                    D2D1::Point2F(static_cast<float>(resize.right - display.Px(3)),
                                    static_cast<float>(resize.bottom - display.Px(i))), brush.Get(), 1.5f);
                    }
                    return S_OK;
                });
            if (!staged || !accepted || !scene.PublishSrgbContent(key, o.opacity) ||
                !scene.CommitSrgbContent()) return false;
            const auto* frame = Frame();
            if (!frame) return false;
            if (o.hit == FloatingOptions::Hit::Regions &&
                geometryRevision != frame->panelInteractionRegions.Generation())
                geometryDirty = true;
            return true;
        }

        void Raise(bool force)
        {
            bool above = pinned && !owner.services.modal() && !owner.services.suppressed();
            if (above)
            {
                const auto full = snowdesktop::fullscreen::ObserveForeground();
                if (full && full->monitor == display.monitor) above = false;
            }
            if (!force && above == topmost) return;
            topmost = above;
            constexpr UINT flags = kMoveFlags | SWP_NOMOVE | SWP_NOSIZE;
            SetWindowPos(visual, above ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, flags);
            SetWindowPos(input, above ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0, flags);
            scene.SetPopupTopmost(above);
            scene.Reattach(visual);
        }

        void Hide()
        {
            if (!shown) return;
            if (down) Release(true, Cursor());
            shown = false;
            ShowWindow(input, SW_HIDE);
            scene.HidePopupWindowPair(visual);
            actual.visible = false;
            actual.focused = false;
            Notify("visibilityChanged");
        }

        void Mouse(const char* name, POINT local, int button = 1, int delta = 0)
        {
            owner.engine.InvokeMouseEvent(id, name, local.x, local.y, button, delta, surface);
        }

        void Press(POINT screen)
        {
            if (down || owner.services.modal()) return;
            owner.services.outside();
            const auto* frame = Frame();
            if (!frame || frame->window.closing) return;
            Raise(true);
            followedBy = 0;
            const POINT point{screen.x - bounds.left, screen.y - bounds.top};
            const auto& o = actual.options;
            const POINT local{point.x - content.left, point.y - content.top};
            owner.engine.DismissExpandedSelectsAt(id, surface, local.x, local.y, 1);
            pressedClose = o.header && PtInRect(&close, point);
            sizing = !locked && o.resizable && PtInRect(&resize, point);
            const bool header = o.header && point.y < display.Px(kHeader);
            dragCandidate = header && CanDrag() && !pressedClose;
            control = false;
            dragKey.clear();
            if (!header && !sizing && PtInRect(&content, point))
            {
                if (owner.engine.HasFocusedHostInput() && !owner.engine.IsFocusedHostInputAt(id, local.x, local.y, surface))
                    owner.engine.BlurHostInput();
                control = owner.engine.HandleHostUiPointer(id, local.x, local.y, 0, false, surface);
                if (!control)
                {
                    const auto& regions = frame->panelInteractionRegions;
                    const auto key = regions.TargetAt(static_cast<float>(local.x), static_cast<float>(local.y));
                    const auto* region = regions.Find(key);
                    dragCandidate = CanDrag() && region && region->dragWindow && !region->capturePointer &&
                        region->dragImage.empty() && region->controlKind == snowdesktop::widget_runtime::InteractionControlKind::None;
                    if (dragCandidate) dragKey = key;
                    Mouse("onPanelMouseDown", local);
                }
            }
            down = true;
            lastMotion = press = screen;
            grab = point;
            original = bounds;
            snowdesktop::private_pointer::SetPointerCapture(input);
            // A non-activating window can lose out-of-bounds mouse messages.
            // Only observe the physical button while handling its own press.
            SetTimer(input, kDragTimer, 16, nullptr);
        }

        void Move(POINT screen)
        {
            if (!down || (screen.x == lastMotion.x && screen.y == lastMotion.y)) return;
            lastMotion = screen;
            const LONG dx = screen.x - press.x, dy = screen.y - press.y;
            if ((sizing || dragCandidate) && !moving &&
                (std::abs(dx) >= GetSystemMetricsForDpi(SM_CXDRAG, display.dpi) ||
                 std::abs(dy) >= GetSystemMetricsForDpi(SM_CYDRAG, display.dpi)))
            {
                moving = actual.dragging = true;
                owner.engine.CancelFloatingPress(id, surface);
                Notify("dragStart", sizing ? "resize" : "move");
            }
            if (moving)
            {
                if (sizing)
                    Layout(display, {original.left, original.top},
                        {display.Dip(original.right - original.left + dx),
                         display.Dip(original.bottom - original.top + dy)});
                else if (desktopDrag)
                    Layout(Display(screen), screen, initialSize, Placement::DragCenter);
                else
                {
                    Display next(screen);
                    POINT anchor{screen.x - MulDiv(grab.x, static_cast<int>(next.dpi), static_cast<int>(pressDpi)),
                        screen.y - MulDiv(grab.y, static_cast<int>(next.dpi), static_cast<int>(pressDpi))};
                    Layout(next, anchor, initialSize, Placement::Drag);
                }
                Notify();
                if (dirty) owner.Wake();
            }
            else if (!sizing && !pressedClose)
            {
                const POINT local{screen.x - bounds.left - content.left, screen.y - bounds.top - content.top};
                if (!owner.engine.HandleHostInputPointerMove(id, local.x, local.y, surface) && !control)
                    Mouse("onPanelMouseMove", local);
            }
        }

        UINT pressDpi = 96;
        SIZE initialSize{};
        ULONGLONG lastFollow = 0, lastPose = 0;
        POINT lastSample{};
        double followVelocity = 0;

        void SampleDrag(POINT pointer)
        {
            if (!desktopDrag || !actual.options.dragMotion ||
                (pointer.x == lastSample.x && pointer.y == lastSample.y)) return;
            actual.travel = POINT{display.Dip(pointer.x - lastSample.x), display.Dip(pointer.y - lastSample.y)};
            actual.dragPoint = POINT{display.Dip(pointer.x - bounds.left), display.Dip(pointer.y - bounds.top)};
            lastSample = pointer;
            Notify("dragMove", "move");
        }

        void Follow(POINT pointer)
        {
            if (!desktopDrag || !actual.options.followerGeneration) return;
            const bool motion = actual.options.dragMotion;
            if (motion)
            {
                const auto* source = Frame();
                if (!source || source->window.closing) return;
                if (const auto& point = source->window.followPoint)
                    pointer = {bounds.left + display.Px(point->x), bounds.top + display.Px(point->y)};
            }
            const auto it = owner.layers.find(actual.options.followerGeneration);
            if (it == owner.layers.end()) return;
            auto& follower = *it->second;
            const auto* frame = follower.Frame();
            if (!frame || frame->window.closing || !follower.shown || follower.closing ||
                follower.id != id || follower.down || !follower.CanDrag()) return;

            const ULONGLONG now = GetTickCount64();
            const double elapsed = static_cast<double>(std::min<ULONGLONG>(now - lastFollow, 64));
            lastFollow = now;
            const RECT rect = follower.bounds;
            const POINT oldPosition = follower.actual.position;
            const auto oldMonitor = follower.display.monitor;
            const POINT center{rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2};
            const LONG dx = pointer.x - center.x, dy = pointer.y - center.y;
            const double distance = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
            const double gap = follower.display.Px(motion ? 45 : 56);
            if (distance > gap)
            {
                double step = elapsed * follower.display.Px(850) / 1000.;
                if (motion)
                {
                    // Ramp up over 120 ms and brake over the last fraction of a stride.
                    const double seconds = elapsed / 1000.;
                    const double maximum = follower.display.Px(actual.options.followSpeed);
                    const double acceleration = maximum / 0.12;
                    followVelocity = std::min({maximum, followVelocity + seconds * acceleration,
                        std::sqrt(2. * acceleration * (distance - gap))});
                    step = std::max(1., seconds * followVelocity);
                }
                step = std::min(distance - gap, step);
                POINT next{center.x + std::lround(dx * step / distance), center.y + std::lround(dy * step / distance)};
                follower.followedBy = actual.generation;
                follower.Layout(Display(next), next, follower.actual.size, Placement::DragCenter);
                if (follower.dirty) owner.Wake();
            }
            else followVelocity = 0;
            const RECT moved = follower.bounds;
            const POINT offset{follower.display.Dip(pointer.x - moved.left - (moved.right - moved.left) / 2),
                follower.display.Dip(pointer.y - moved.top - (moved.bottom - moved.top) / 2)};
            const auto previous = follower.actual.followOffset;
            const bool changed = !EqualRect(&rect, &moved);
            const bool pose = (motion || now - lastPose >= 65) &&
                (offset.x != previous.x || offset.y != previous.y || !lastPose || (motion && changed));
            if (pose)
            {
                follower.actual.followOffset = offset;
                // Difference of rounded positions preserves sub-DIP movement over a whole stride.
                follower.actual.travel.reset();
                if (motion)
                    follower.actual.travel = oldMonitor == follower.display.monitor ?
                        POINT{follower.actual.position.x - oldPosition.x,
                            follower.actual.position.y - oldPosition.y} : POINT{};
                lastPose = now;
            }
            if (pose || changed) follower.Notify(pose ? "followMove" : nullptr);
        }

        // The drag window can close or disappear without another pointer
        // event. Finish only the original follower, never a replacement ID.
        void FinishFollow(POINT pointer)
        {
            followedBy = 0;
            if (!down && Settle(pointer))
                Notify("boundsChanged", "move");
        }

        FloatingDrop DropAt(POINT screen)
        {
            // Let the platform perform the same hit test as an ordinary click
            // through the dragged layer. Never drop through a different app.
            resolvingDrop = true;
            const HWND hit = owner.services.dropWindow(screen, input);
            resolvingDrop = false;
            if (!hit) return {};
            // Only the frontmost input surface can accept this drop. A miss
            // in its content must not expose a target behind it.
            for (const auto& entry : owner.layers)
            {
                const auto& layer = *entry.second;
                if (layer.input != hit) continue;
                if (&layer == this || layer.id != id || !layer.shown || layer.closing || layer.Through()) return {};
                const auto* frame = layer.Frame();
                if (!frame || frame->window.closing) return {};
                const POINT point{screen.x - layer.bounds.left, screen.y - layer.bounds.top};
                if (!PtInRect(&layer.content, point)) return {};
                // ReportFloating resolves the region key for this surface.
                return {layer.surface, {point.x - layer.content.left, point.y - layer.content.top}};
            }
            if (const auto local = owner.services.desktopDrop(id, screen, hit)) return {"desktop", *local};
            return {};
        }

        void StopDragWheel()
        {
            dragWheel.Stop(input);
            wheelKey.clear();
        }

        // Use the last committed grip even during a DPI change. Cursor()
        // can already be over another app.
        std::optional<POINT> WheelGrip() const
        {
            if (!desktopDrag || wheelKey.empty() || Through()) return std::nullopt;
            const auto* frame = Frame();
            if (!frame || frame->window.closing) return std::nullopt;
            const auto& regions = frame->panelInteractionRegions;
            const auto* grip = regions.Find(wheelKey);
            if (!grip || !grip->enabled || !grip->events.contains("wheel")) return std::nullopt;
            const auto& shape = grip->shape;
            const bool circle = shape.type == snowdesktop::widget_runtime::InteractionShapeType::Circle;
            const POINT point{std::lround(circle ? shape.x : shape.x + shape.width * .5f),
                std::lround(circle ? shape.y : shape.y + shape.height * .5f)};
            if (regions.TargetAt(static_cast<float>(point.x), static_cast<float>(point.y)) != wheelKey)
                return std::nullopt;
            return point;
        }

        void ContinueDesktopDrag()
        {
            const auto* frame = Frame();
            if (!frame || frame->window.closing) return;
            press = lastMotion = Cursor();
            // The pointer can travel during the initial paint.
            Layout(Display(press), press, actual.size, Placement::DragCenter);
            if (dirty) owner.Wake();
            pressDpi = display.dpi;
            initialSize = actual.size;
            grab = {(bounds.right - bounds.left) / 2, (bounds.bottom - bounds.top) / 2};
            original = bounds;
            down = moving = actual.dragging = desktopDrag = true;
            if (actual.options.dragMotion)
            {
                lastSample = press;
                actual.dragPoint = POINT{display.Dip(press.x - bounds.left), display.Dip(press.y - bounds.top)};
                if (!Through() && !frame->panelInteractionRegions.ActionAt(
                        static_cast<float>(grab.x - content.left), static_cast<float>(grab.y - content.top),
                        "wheel", &wheelKey))
                    wheelKey.clear();
            }
            lastFollow = GetTickCount64();
            Notify("dragStart", "move");
            if (!(snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000))
            {
                Release(false, press);
                return;
            }
            snowdesktop::private_pointer::SetPointerCapture(input);
            if (!snowdesktop::private_pointer::Active() && WheelGrip()) dragWheel.Start(input);
            if (!(snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000)) Release(false, Cursor());
            else if (!SetTimer(input, kDragTimer, 16, nullptr)) Release(true, press);
        }

        void Release(bool cancel, POINT screen)
        {
            if (!down) return;
            if (!cancel && moving && !sizing) Move(screen);
            down = false;
            StopDragWheel();
            KillTimer(input, kDragTimer);
            if (snowdesktop::private_pointer::Capture() == input) snowdesktop::private_pointer::ReleasePointerCapture();
            const POINT point{screen.x - bounds.left, screen.y - bounds.top};
            const POINT local{point.x - content.left, point.y - content.top};
            if (moving)
            {
                moving = actual.dragging = false;
                actual.dragPoint.reset();
                actual.travel.reset();
                if (cancel && !desktopDrag)
                    Layout(Display::ForDrop(PlacementRect(original), press), {original.left, original.top}, initialSize);
                const auto drop = !cancel && !sizing ? DropAt(screen) : FloatingDrop{};
                owner.engine.ReportFloating(id, surface, actual, cancel ? "dragCancel" : "dragEnd",
                    sizing ? "resize" : "move", dragKey, drop.surface.empty() ? nullptr : &drop);
                if (cancel && desktopDrag) RequestClose();
                desktopDrag = false;
                if (const auto it = owner.layers.find(actual.options.followerGeneration);
                    it != owner.layers.end() && it->second->followedBy == actual.generation)
                {
                    auto& follower = *it->second;
                    const auto* frame = follower.Frame();
                    if (frame && !frame->window.closing && !follower.closing)
                        follower.FinishFollow(screen);
                }
                // Dropping onto the originating component can close the layer.
                // Preserve its last free position in that case.
                if (const auto* frame = Frame(); !cancel && frame && !frame->window.closing)
                {
                    if (!sizing) Settle(screen);
                    Remember(false);
                    Notify("boundsChanged", sizing ? "resize" : "move");
                }
                owner.Wake();
            }
            else if (cancel) owner.engine.CancelFloatingPress(id, surface);
            else if (pressedClose)
            {
                if (PtInRect(&close, point)) RequestClose();
            }
            else if (!sizing)
            {
                const bool handled = owner.engine.HandleHostInputPointerUp(id, local.x, local.y, surface);
                if (!control && !handled && contentDown)
                {
                    Mouse("onPanelMouseUp", local);
                    if (PtInRect(&content, point)) Mouse("onPanelClick", local);
                }
            }
            sizing = dragCandidate = control = pressedClose = contentDown = false;
            dragKey.clear();
        }
        bool contentDown = false;

        void RequestClose()
        {
            closing = true;
            owner.Wake();
        }

        LRESULT Message(UINT msg, WPARAM wp, LPARAM lp)
        {
            // Cancellation can arrive reentrantly during paint or a modal
            // transition, before ordinary pointer messages are accepted.
            if (!wheelKey.empty() && (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE ||
                    msg == WM_CLOSE || msg == WM_LBUTTONUP))
                StopDragWheel();
            if (msg == WM_NCHITTEST && resolvingDrop) return HTTRANSPARENT;
            if (msg == WM_ERASEBKGND) return 1;
            if (msg == WM_PAINT) { ValidateRect(input, nullptr); return 0; }
            if (msg == WM_CLOSE) { RequestClose(); return 0; }
            if (msg == WM_MOUSEACTIVATE)
                return actual.options.focusable && !owner.services.modal() ? MA_ACTIVATE : MA_NOACTIVATE;
            if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE || msg == WM_DPICHANGED)
            {
                owner.relayout = true;
                owner.Wake();
                return 0;
            }
            if (closing || !shown || !Frame() || owner.services.modal() || busy)
                return DefWindowProcW(input, msg, wp, lp);
            const POINT screen = Cursor();
            POINT local{screen.x - bounds.left - content.left, screen.y - bounds.top - content.top};
            switch (msg)
            {
            case WM_SETCURSOR:
            {
                if (actual.options.resizable && !locked && PtInRect(&resize,
                        POINT{screen.x - bounds.left, screen.y - bounds.top}))
                {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZENWSE));
                    return TRUE;
                }
                const auto cursor = owner.engine.InteractionCursorAt(id, local.x, local.y, surface);
                SetCursor(LoadCursorW(nullptr, cursor == "hand" ? IDC_HAND : cursor == "text" ?
                    IDC_IBEAM : cursor == "crosshair" ? IDC_CROSS : IDC_ARROW));
                return TRUE;
            }
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
                owner.engine.DismissExpandedSelectsAt(id, surface, local.x, local.y, 1);
                break;
            case WM_LBUTTONDOWN:
                pressDpi = display.dpi;
                initialSize = actual.size;
                contentDown = PtInRect(&content, POINT{screen.x - bounds.left, screen.y - bounds.top}) != FALSE;
                Press(screen);
                return 0;
            case WM_MOUSEMOVE:
                if (down) Move(screen);
                else
                {
                    TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, input, 0};
                    snowdesktop::private_pointer::TrackLeave(&track);
                    Mouse("onPanelMouseMove", local, 0);
                }
                return 0;
            case WM_MOUSELEAVE:
                if (!down) Mouse("onPanelMouseMove", {-1, -1}, 0);
                return 0;
            case WM_LBUTTONUP:
                Release(false, screen);
                return 0;
            case WM_CAPTURECHANGED:
            case WM_CANCELMODE:
                Release(true, screen);
                return 0;
            case WM_TIMER:
                if (wp == kDragTimer && down)
                {
                    if (moving && (snowdesktop::private_pointer::AsyncKeyState(VK_ESCAPE) & 0x8000)) Release(true, screen);
                    else if (!(snowdesktop::private_pointer::AsyncKeyState(VK_LBUTTON) & 0x8000)) Release(false, screen);
                    else if (moving || dragCandidate || sizing)
                    {
                        Move(screen);
                        SampleDrag(screen);
                        Follow(screen);
                    }
                }
                return 0;
            case kDragWheel:
            case WM_MOUSEWHEEL:
            {
                if (const auto grip = WheelGrip()) local = *grip;
                else if (msg == kDragWheel) return 0;
                const int delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (!owner.engine.HandleHostUiPointer(id, local.x, local.y, delta, true, surface))
                    Mouse("onPanelWheel", local, 0, delta);
                return 0;
            }
            case WM_RBUTTONUP:
                owner.services.outside();
                owner.services.menu(id, screen, local, surface);
                return 0;
            case WM_SETFOCUS:
            case WM_KILLFOCUS:
                actual.focused = msg == WM_SETFOCUS;
                if (!actual.focused && owner.engine.FloatingHasInput(id, surface)) owner.engine.BlurHostInput();
                Notify("focusChanged");
                return 0;
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE && down) { Release(true, screen); return 0; }
                if (owner.engine.FloatingHasInput(id, surface) && owner.engine.HandleHostInputKey(wp)) return 0;
                if (owner.engine.HandleHostViewKey(id, wp, GetKeyState(VK_CONTROL) < 0,
                    GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0, surface, (lp & (1LL << 30)) != 0)) return 0;
                if (wp == VK_ESCAPE && actual.options.closeOnEscape) { RequestClose(); return 0; }
                break;
            case WM_CHAR:
                if (owner.engine.FloatingHasInput(id, surface) && owner.engine.HandleHostInputChar(static_cast<wchar_t>(wp)))
                    return 0;
                break;
            }
            return DefWindowProcW(input, msg, wp, lp);
        }
    };

    WidgetEngine& engine;
    Services services;
    HWND dispatcher = nullptr;
    bool polling = false;
    bool pending = false, syncing = false, relayout = false, again = false;
    unsigned dispatchDepth = 0;
    std::map<std::uint64_t, std::unique_ptr<Layer>> layers;
    Impl(WidgetEngine& source, Services hooks) : engine(source), services(std::move(hooks))
    {
        WNDCLASSW wc{};
        wc.cbWndExtra = sizeof(LONG_PTR);
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = WindowProc;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kFloatingClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        dispatcher = CreateWindowExW(0, kFloatingClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
            nullptr, wc.hInstance, nullptr);
        if (!dispatcher) return;
        SetWindowLongPtrW(dispatcher, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetWindowLongPtrW(dispatcher, 0, 1);
        engine.SetFloatingWake([this]() { Wake(); });
    }
    ~Impl()
    {
        engine.SetFloatingWake({});
        layers.clear();
        if (dispatcher)
        {
            SetWindowLongPtrW(dispatcher, GWLP_USERDATA, 0);
            DestroyWindow(dispatcher);
        }
    }

    static LRESULT CALLBACK WindowProc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (!snowdesktop::private_pointer::MessageAllowed(window, msg, wp, lp)) return 0;
        const auto data = GetWindowLongPtrW(window, GWLP_USERDATA);
        if (!data) return DefWindowProcW(window, msg, wp, lp);
        if (GetWindowLongPtrW(window, 0))
        {
            auto& host = *reinterpret_cast<Impl*>(data);
            if (msg == kSync || msg == WM_TIMER)
            {
                if (msg == kSync) host.pending = false;
                if (host.syncing || host.dispatchDepth) host.again = true;
                else host.Sync();
                return 0;
            }
            return DefWindowProcW(window, msg, wp, lp);
        }
        auto& layer = *reinterpret_cast<Layer*>(data);
        auto& host = layer.owner;
        ++host.dispatchDepth;
        const auto result = layer.Message(msg, wp, lp);
        if (--host.dispatchDepth == 0 && host.again) host.Wake();
        return result;
    }

    void Wake()
    {
        if (!pending && dispatcher) pending = PostMessageW(dispatcher, kSync, 0, 0) != FALSE;
    }

    void Sync()
    {
        syncing = true;
        again = false;
        const bool layout = std::exchange(relayout, false);
        const bool allHidden = services.suppressed();
        const bool modal = services.modal();
        struct Request
        {
            std::wstring id;
            std::string surface;
            FloatingWindow window;
        };
        std::vector<Request> requests;
        for (const auto& widget : engine.GetWidgets())
            if (widget.valid)
                for (const auto& [key, frame] : widget.floating)
                    requests.push_back({widget.widgetId, key, frame.window});
        std::erase_if(layers, [](const auto& item) { return !item.second->Frame(); });
        for (const auto& request : requests)
        {
            const auto& window = request.window;
            auto& slot = layers[window.generation];
            const bool first = !slot;
            if (first) slot = std::make_unique<Layer>(*this, request.id, request.surface, window);
            auto& layer = *slot;
            if (layer.closing || window.closing || !layer.Frame())
            {
                layer.Notify("closed", layer.closing ? "user" : "widget");
                layers.erase(window.generation);
                continue;
            }
            // A display broadcast can arrive while this layer is hidden or
            // captured. Keep it until this particular layer can be positioned.
            layer.layoutPending |= layout && !first;
            const bool suppressed = allHidden || services.pageHidden(request.id);
            if (first && window.options.startDrag && (suppressed || modal))
            {
                layer.Notify("failed", "hidden");
                layers.erase(window.generation);
                continue;
            }
            if (first && !layer.Create())
            {
                layer.Notify("failed", "window");
                layers.erase(window.generation);
                continue;
            }
            if (suppressed)
            {
                layer.Hide();
                continue;
            }
            if (modal && layer.down) layer.Release(true, Cursor());
            if (layer.followedBy)
            {
                const auto source = layers.find(layer.followedBy);
                const auto* leader = source == layers.end() ? nullptr : source->second->Frame();
                if (!leader || leader->window.closing || !source->second->desktopDrag || source->second->closing)
                    layer.FinishFollow(Cursor());
            }
            if (!first && !layer.down && (window.revision != layer.actual.revision || layer.reset || layer.layoutPending))
            {
                const bool updateDisplay = std::exchange(layer.layoutPending, false);
                const auto& old = layer.actual.options;
                const auto& next = window.options;
                const bool sizeChanged = next.width != old.width || next.height != old.height;
                const bool reposition = window.placementRevision != layer.actual.placementRevision;
                const bool paint = sizeChanged || updateDisplay || layer.reset || old.header != next.header ||
                    old.popup != next.popup || old.cornerRadius != next.cornerRadius ||
                    old.padding != next.padding || old.title != next.title ||
                    old.resizable != next.resizable || old.opacity != next.opacity;
                if (paint || next.hit != old.hit) layer.geometryDirty = true;
                layer.dirty |= paint;
                layer.actual.options = next;
                layer.actual.revision = window.revision;
                layer.actual.placementRevision = window.placementRevision;
                if ((!layer.locked || layer.reset || updateDisplay) &&
                    (!layer.followedBy || reposition || sizeChanged || layer.reset || updateDisplay))
                    layer.Position(false, reposition, sizeChanged);
                if (paint) layer.LayoutChrome();
                layer.Notify();
            }
            layer.busy = true;
            bool ok = true;
            if (std::exchange(layer.dirty, false) || !layer.shown)
                ok = layer.Paint();
            if (ok && layer.geometryDirty) ok = layer.ApplyInputRegion();
            layer.busy = false;
            if (!ok)
            {
                if (!layer.shown)
                {
                    layer.Notify("failed", "render");
                    layers.erase(window.generation);
                }
                continue;
            }
            if (layer.down && !layer.moving && !layer.dragKey.empty())
            {
                const auto* frame = layer.Frame();
                if (!frame || !frame->panelInteractionRegions.Find(layer.dragKey)) layer.Release(true, Cursor());
            }
            if (!layer.wheelKey.empty() && !layer.WheelGrip()) layer.StopDragWheel();
            if (!layer.shown)
            {
                layer.scene.ShowPopupWindowPair(layer.visual);
                ShowWindow(layer.input, SW_SHOWNOACTIVATE);
                layer.shown = true;
                layer.Raise(true);
                layer.actual.visible = layer.actual.opened = true;
                layer.Notify(window.opened ? "visibilityChanged" : "opened");
                if (first && window.options.startDrag) layer.ContinueDesktopDrag();
            }
            else layer.Raise(false);
        }
        if (layers.empty() && polling)
        {
            KillTimer(dispatcher, kPolicyTimer);
            polling = false;
        }
        else if (!layers.empty() && !polling)
            polling = SetTimer(dispatcher, kPolicyTimer, 750, nullptr) != 0;
        syncing = false;
        if (again) Wake();
    }
};

LuaFloatingWindows::LuaFloatingWindows(WidgetEngine& engine, Services services)
    : impl_(std::make_unique<Impl>(engine, std::move(services))) {}
LuaFloatingWindows::~LuaFloatingWindows() = default;

bool LuaFloatingWindows::Owns(HWND window) const
{
    return window && std::ranges::any_of(impl_->layers, [window](const auto& entry) {
        return entry.second && entry.second->input == window;
    });
}

HWND LuaFloatingWindows::WindowAt(POINT screen) const
{
    // The virtual device considers only actual input regions, never a
    // floating layer's transparent padding, shadow or visual window.
    HWND best = nullptr;
    std::uint64_t generation = 0;
    bool pinned = false;
    for (const auto& [token, layer] : impl_->layers)
    {
        if (!layer || !layer->shown || layer->closing || layer->Through() ||
            layer->resolvingDrop || !PtInRect(&layer->bounds, screen)) continue;
        HRGN area = CreateRectRgn(0, 0, 0, 0);
        if (!area) continue;
        const bool hit = GetWindowRgn(layer->input, area) != ERROR &&
            PtInRegion(area, screen.x - layer->bounds.left, screen.y - layer->bounds.top);
        DeleteObject(area);
        if (!hit || (best && (pinned != layer->topmost ? pinned : generation > token))) continue;
        best = layer->input;
        generation = token;
        pinned = layer->topmost;
    }
    return best;
}

std::vector<LuaFloatingWindows::InputSurface> LuaFloatingWindows::InputSurfaces() const
{
    std::vector<InputSurface> targets;
    for (const auto& [token, layer] : impl_->layers)
    {
        (void)token;
        if (!layer || !layer->shown || layer->closing || layer->Through() || !layer->input) continue;
        targets.push_back({layer->input, layer->id, layer->surface, layer->bounds, layer->CanDrag()});
    }
    return targets;
}

bool LuaFloatingWindows::HasInput() const
{
    for (const auto& entry : impl_->layers)
        if (impl_->engine.FloatingHasInput(entry.second->id, entry.second->surface)) return true;
    return false;
}

void LuaFloatingWindows::Refresh(const std::wstring& id, std::string_view surface)
{
    for (auto& [generation, layer] : impl_->layers)
    {
        if (!id.empty() && (layer->id != id || layer->surface != surface)) continue;
        layer->dirty = true;
        if (surface.empty()) layer->geometryDirty = true;
    }
    if (!impl_->layers.empty()) impl_->Wake();
}

std::function<bool(UINT)> LuaFloatingWindows::AppendLayerMenu(HMENU menu, const std::wstring& id, const Icon& icon)
{
    namespace glyph = snowdesktop::menu_fluent_glyphs;
    std::vector<std::uint64_t> tokens;
    for (const auto& [token, layer] : impl_->layers)
        if (layer->id == id && !layer->closing && layer->Frame()) tokens.push_back(token);
    if (tokens.empty()) return {};
    HMENU group = CreatePopupMenu();
    if (!group) return {};
    const auto item = [&](HMENU target, UINT command, const char* label, const wchar_t* glyph) {
        AppendMenuW(target, MF_STRING, command, _LW(label));
        icon(target, command, glyph);
    };
    UINT command = kFirstCommand;
    for (const auto token : tokens)
    {
        const auto& layer = *impl_->layers.at(token);
        HMENU child = group;
        if (tokens.size() > 1)
        {
            child = CreatePopupMenu();
            if (!child) { DestroyMenu(group); return {}; }
            const auto& title = layer.actual.options.title;
            std::wstring caption = Utf8ToWide(layer.surface.substr(9));
            if (!title.empty() && caption != title) caption = title + L"  ·  " + caption;
            std::replace_if(caption.begin(), caption.end(), [](wchar_t c) { return c < 32 || c == L'&'; }, L' ');
            AppendMenuW(group, MF_POPUP, reinterpret_cast<UINT_PTR>(child), caption.c_str());
            icon(group, reinterpret_cast<UINT_PTR>(child), L"\uF8BC");
        }
        item(child, command++, layer.pinned ? "app.floating.unpin" : "app.floating.pin", glyph::kPin);
        item(child, command++, layer.locked ? "app.floating.unlock" : "app.floating.lock", layer.locked ? glyph::kWidgetPrivacyOff : glyph::kWidgetPrivacyOn);
        item(child, command++, layer.Through() ? "app.floating.interactive" : "app.floating.through", glyph::kBarHover);
        item(child, command++, "app.floating.reset", glyph::kBarPosition);
        item(child, command++, "app.floating.close", L"\uF369");
    }
    if (tokens.size() > 1)
    {
        AppendMenuW(group, MF_SEPARATOR, 0, nullptr);
        item(group, command, "app.floating.close_all", L"\uF369");
    }
    if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(group), _LW("app.floating.windows")))
    {
        DestroyMenu(group);
        return {};
    }
    icon(menu, reinterpret_cast<UINT_PTR>(group), L"\uF8BC");
    return [this, tokens, command](UINT choice) {
        if (choice < kFirstCommand || choice > command || (choice == command && tokens.size() == 1)) return false;
        const auto index = (choice - kFirstCommand) / 5;
        for (std::size_t i = 0; i < tokens.size(); ++i)
        {
            if (choice != command && i != index) continue;
            auto it = impl_->layers.find(tokens[i]);
            if (it == impl_->layers.end()) continue;
            auto& layer = *it->second;
            if (choice == command) layer.RequestClose();
            else switch ((choice - kFirstCommand) % 5)
            {
            case 0: layer.pinned = !layer.pinned; break;
            case 1: layer.locked = !layer.locked; break;
            case 2: layer.through = !layer.Through(); break;
            case 3: layer.reset = true; break;
            case 4: layer.RequestClose(); break;
            }
            layer.dirty = layer.geometryDirty = true;
        }
        impl_->Wake();
        return true;
    };
}

std::function<bool(UINT)> DesktopApp::AppendFloatingMenu(HMENU menu, const std::wstring& widgetId)
{
    if (!luaFloatingWindows_) return {};
    return luaFloatingWindows_->AppendLayerMenu(menu, widgetId,
        [this](HMENU target, UINT_PTR command, const wchar_t* glyph) {
            SetMenuItemIcon(target, command, glyph, MenuIconFont::FluentRegular);
        });
}

void DesktopApp::InitializeLuaFloatingWindows()
{
    LuaFloatingWindows::Services services;
    services.device = [this] { return d2dDevice_.Get(); };
    services.modal = [this] { return !luaWidgetPanelRequest_.widgetId.empty() && luaWidgetPanelRequest_.modal; };
    services.suppressed = [this] {
        return exitRequested_ || ExplorerRecoveryActive() || gameMode_.active;
    };
    services.pageHidden = [this](const std::wstring& id) {
        if (customDesktopVisible_ || !nativeWidgets_) return false;
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) return false;
        const auto& owner = ResolveLuaWidgetFrameOwner(widgets_[index]);
        return owner.barPlacement.Native() && !nativeWidgets_->Bounds(owner.id);
    };
    services.outside = [this] {
        if (!luaWidgetPanelRequest_.widgetId.empty() && !luaWidgetPanelRequest_.modal &&
            luaWidgetPanelRequest_.dismissOnOutside && luaWidgetPanelAnimation_.IsInteractive())
            CloseLuaWidgetPanel(luaWidgetPanelRequest_.widgetId, "outside");
        if (IsCollectionPopupHostedByFloatingWindow()) CloseCollectionPopup(true, false);
    };
    services.menu = [this](const std::wstring& id, POINT screen, POINT local, std::string_view surface) {
        const auto index = FindWidgetIndexById(id);
        if (index < widgets_.size()) ShowWidgetContextMenu(screen, index, std::nullopt, local, surface);
    };
    services.dropWindow = [this](POINT point, HWND draggedInput) {
        if (snowdesktop::private_pointer::Active()) return PrivatePointerWindowAt(point);
        const HWND hit = WindowFromPoint(point);
        if (hit && hit != draggedInput && !IsDragPresentationOnlyWindow(hit)) return hit;
        return ResolveWindowBelowDragPreviewAt(point, draggedInput);
    };
    services.desktopDrop = [this](const std::wstring& id, POINT point, HWND hit) -> std::optional<POINT> {
        if (!customDesktopVisible_ && nativeWidgets_)
        {
            RECT bounds{};
            std::wstring target;
            if (!nativeWidgets_->ContentAt(hit, point, target, bounds) || id != target) return std::nullopt;
            return POINT{point.x - bounds.left, point.y - bounds.top};
        }
        if (!IsWindowVisible(hwnd_) || !IsBaseDesktopHoverSurfaceWindow(hit)) return std::nullopt;
        if (!ScreenToClient(hwnd_, &point) || IsPointOccludedByOpenPopup(point)) return std::nullopt;
        const auto index = HitTestStandaloneWidgetIndex(point);
        if (index >= widgets_.size() || HitTestStandaloneWidget(index, point) != WidgetHit::Content)
            return std::nullopt;
        const auto* content = ResolveLuaWidgetContent(&widgets_[index]);
        if (!content || content->id != id) return std::nullopt;
        const RECT frame = GetStandaloneWidgetFrameRect(widgets_[index]);
        return POINT{point.x - frame.left, point.y - frame.top};
    };
    services.desktopCenter = [this](const std::wstring& id) -> std::optional<POINT> {
        if (!customDesktopVisible_ && nativeWidgets_)
            if (const auto bounds = nativeWidgets_->Bounds(id))
                return POINT{(bounds->left + bounds->right) / 2, (bounds->top + bounds->bottom) / 2};
        const auto index = FindWidgetIndexById(id);
        if (index >= widgets_.size()) return std::nullopt;
        const RECT frame = GetStandaloneWidgetFrameRect(widgets_[index]);
        if (IsRectEmpty(&frame)) return std::nullopt;
        POINT center{(frame.left + frame.right) / 2, (frame.top + frame.bottom) / 2};
        if (!ClientToScreen(hwnd_, &center)) return std::nullopt;
        return center;
    };
    services.blur = [this] {
        return collectionPopupAppearance_.glassEnabled ?
            std::clamp(collectionPopupAppearance_.glassBlurRadius, 4.f, 48.f) : 0.f;
    };
    services.chrome = [this](ID2D1DeviceContext* ctx, RECT frame, RECT close,
        UINT dpi, const FloatingWindow& window) {
        const auto& theme = collectionPopupAppearance_;
        const float scale = static_cast<float>(dpi) / 96.f;
        if (window.options.popup)
            DrawWidgetPanelBackground(ctx, frame, static_cast<float>(window.cornerRadius),
                D2D1::ColorF(theme.widgetBgR, theme.widgetBgG, theme.widgetBgB, theme.widgetAlpha),
                D2D1::ColorF(theme.widgetBorderR, theme.widgetBorderG, theme.widgetBorderB, theme.widgetBorderAlpha),
                false, theme.widgetBorderWidth, &theme, false, 0, scale);
        if (!window.options.header) return;
        const auto ink = D2D1::ColorF(theme.contentTheme == 1 ? 0x182028 : 0xFFFFFF);
        const LONG left = frame.right - close.right + std::lround(10.f * scale);
        RECT label{left, 0, close.left, std::lround(kHeader * scale)};
        if (!IsRectEmpty(&label))
            DrawD2DTextEllipsis(ctx, window.options.title, label, GetCollectionPopupTextFormat(scale, true), ink);
        DrawD2DTextEllipsis(ctx, L"\u00D7", close, GetCollectionPopupTextFormat(scale, false),
            ink, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    };
    widgetEngine_->SetPanelTheme(collectionPopupAppearance_, snowdesktop::widget_api::kPanelCornerRadius, true);
    luaFloatingWindows_ = std::make_shared<LuaFloatingWindows>(*widgetEngine_, std::move(services));
}
