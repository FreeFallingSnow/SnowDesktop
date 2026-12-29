#include "app_font.h"
#include <ole2.h>
#include <commctrl.h>
#include <UIAutomation.h>
#include <UIAutomationCoreApi.h>
#include "native_tooltip.h"
#include "native_tooltip_content.h"
#include "native_tooltip_visibility.h"
#include "drag_drop/drag_hint_rules.h"
#include "common/constants.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/performance_trace.h"
#include "platform/window_peek_policy.h"
#include <dcomp.h>
#include <d2d1_1.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace snowdesktop
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr UINT_PTR kHoverTimer = 1;
constexpr unsigned kHoverDelay = 400;
constexpr UINT kRepairFeedbackPresentation = WM_APP + 0x69e;
constexpr UINT kCheckFeedbackOrder = WM_APP + 0x69f;
constexpr UINT_PTR kReleaseDragSurfaceTimer = 2;
// Dragging across a folder or its Back button temporarily hides the tip.
// Keep its graphics through one dwell plus the page change, so showing the
// next hint does not rebuild the compositor during the first resize frame.
constexpr UINT kDragSurfaceIdleMs = kCollectionPopupDwellDelayMs + 400;
constexpr UINT_PTR kBackdropVisibilitySubclass = 1;
bool HighContrast()
{
    HIGHCONTRASTW value{sizeof(value)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(value), &value, 0) &&
        (value.dwFlags & HCF_HIGHCONTRASTON);
}
D2D1_COLOR_F SystemColor(int index)
{
    const auto color = GetSysColor(index);
    return D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f, GetBValue(color) / 255.f);
}
struct AccessibleState
{
    std::mutex mutex;
    HWND window = nullptr;
    std::wstring name;
    bool visible = false;
};
// UIA clients may retain this provider after its popup closes. Its snapshot
// never owns or calls back into the host, including from a UIA worker thread.
class TooltipProvider final : public IRawElementProviderSimple
{
public:
    explicit TooltipProvider(std::shared_ptr<AccessibleState> state) : state_(std::move(state)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override
    {
        if (!value) return E_POINTER;
        *value = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IRawElementProviderSimple)) return E_NOINTERFACE;
        *value = static_cast<IRawElementProviderSimple*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* value) override
    {
        if (!value) return E_POINTER;
        *value = ProviderOptions_ServerSideProvider; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** value) override
    { if (!value) return E_POINTER; *value = nullptr; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* value) override
    {
        if (!value) return E_POINTER;
        VariantInit(value);
        std::lock_guard guard(state_->mutex);
        if (!state_->window) return UIA_E_ELEMENTNOTAVAILABLE;
        if (property == UIA_ControlTypePropertyId)
        { value->vt = VT_I4; value->lVal = UIA_ToolTipControlTypeId; }
        else if (property == UIA_NamePropertyId)
        {
            value->vt = VT_BSTR; value->bstrVal = SysAllocString(state_->name.c_str());
            if (!value->bstrVal) return E_OUTOFMEMORY;
        }
        else if (property == UIA_IsKeyboardFocusablePropertyId || property == UIA_HasKeyboardFocusPropertyId ||
            property == UIA_IsOffscreenPropertyId || property == UIA_IsControlElementPropertyId ||
            property == UIA_IsContentElementPropertyId || property == UIA_IsEnabledPropertyId)
        {
            value->vt = VT_BOOL;
            const bool enabled = property == UIA_IsControlElementPropertyId ||
                property == UIA_IsContentElementPropertyId || property == UIA_IsEnabledPropertyId ||
                (property == UIA_IsOffscreenPropertyId && !state_->visible);
            value->boolVal = enabled ? VARIANT_TRUE : VARIANT_FALSE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** value) override
    {
        if (!value) return E_POINTER;
        HWND window = nullptr;
        { std::lock_guard guard(state_->mutex); window = state_->window; }
        *value = nullptr;
        return window ? UiaHostProviderFromHwnd(window, value) : UIA_E_ELEMENTNOTAVAILABLE;
    }
private:
    std::atomic<ULONG> references_{1};
    std::shared_ptr<AccessibleState> state_;
};
}

struct NativeTooltip::Impl
{
    HWND owner = nullptr, window = nullptr;
    ComPtr<IDCompositionDesktopDevice> composition;
    ComPtr<IDWriteFactory> text;
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual2> visual;
    ComPtr<IDCompositionSurface> surface;
    ComPtr<IDCompositionEffectGroup> opacityEffect;
    DesktopBackdropCompositor backdrop;
    PersonalizationSettings appearance;
    DrawBackground drawBackground;
    OnPanelPlaced onPanelPlaced;
    NativeTooltipState state;
    NativeTooltipTextLayout measured;
    RECT anchor{}, bounds{}, fixedPanel{};
    NativeTooltipTextLayout fixedLayout;
    std::optional<POINT> hoverPosition;
    bool allowCapture = false;
    float opacity = 1.0f;
    NativeTooltipPlacement placement = NativeTooltipPlacement::Below;
    std::optional<int> visibleGapDip;
    UINT dpi = 96;
    HMONITOR dragMonitor = nullptr;
    UINT width = 0, height = 0;
    float measuredWidth = 0, measuredHeight = 0;
    bool contentDirty = true, paintDirty = true, highContrast = false, visible = false;
    bool backdropDirty = true;
    bool dragFeedback = false, menuFeedback = false, hidingWindow = false;
    bool retainFeedback = false, feedbackRepairQueued = false;
    ULONGLONG dragSurfaceReleaseDue = 0;
    HRESULT lastError = S_OK;
    std::shared_ptr<AccessibleState> accessible;
    ComPtr<IRawElementProviderSimple> provider;

    LONG SurfaceInset() const
    {
        // Edge-light halos and antialiasing extend outside the panel. The
        // popup surface must retain that coverage on all four sides.
        return static_cast<LONG>(std::ceil(std::max(3.f,
            appearance.widgetBorderWidth * static_cast<float>(dpi) / 192.f + 1.f)));
    }

    bool EnsureWindow()
    {
        if (window) return true;
        if (!owner || !composition || !text) return false;
        WNDCLASSEXW cls{sizeof(cls)};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = Procedure;
        cls.lpszClassName = L"SnowDesktop.NativeTooltip";
        RegisterClassExW(&cls);
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
            WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST,
            cls.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, owner, nullptr, cls.hInstance, this);
        if (!window) return false;
        ExcludeDesktopWindowFromPeek(window);
        nativeTooltipWindows.push_back(window);
        accessible = std::make_shared<AccessibleState>();
        accessible->window = window;
        provider.Attach(new TooltipProvider(accessible));
        return true;
    }
    void CancelDragSurfaceRelease()
    {
        if (std::exchange(dragSurfaceReleaseDue, 0) && window)
            KillTimer(window, kReleaseDragSurfaceTimer);
    }
    void ReleaseGraphics()
    {
        CancelDragSurfaceRelease();
        surface.Reset(); opacityEffect.Reset(); visual.Reset(); target.Reset();
        width = height = 0; paintDirty = true;
        backdrop.Reset();
    }
    void HideWindow()
    {
        if (hidingWindow) return;
        hidingWindow = true;
        if (window) KillTimer(window, kHoverTimer);
        const bool wasVisible = std::exchange(visible, false);
        if (wasVisible)
        {
            {
                performance::Scope hide("input", "tooltip.hide_window");
                backdrop.HidePopupWindowPair(window);
            }
            performance::Scope notify("input", "tooltip.hide_accessibility");
            if (accessible)
            {
                std::lock_guard guard(accessible->mutex);
                accessible->visible = false;
            }
            if (const auto closedProvider = provider; closedProvider && UiaClientsAreListening())
                UiaRaiseAutomationEvent(closedProvider.Get(), UIA_ToolTipClosedEventId);
        }
        // Retire input and accessibility immediately. Only the hidden opaque
        // surface may survive a rapid re-grab. WM_TIMER lets queued input and
        // the release paint run before this optional graphics cleanup.
        if (wasVisible && dragFeedback && window && !backdrop.PopupBackdropWindow() &&
            !backdrop.IsAvailable() && SetTimer(window, kReleaseDragSurfaceTimer, kDragSurfaceIdleMs, nullptr))
            dragSurfaceReleaseDue = GetTickCount64() + kDragSurfaceIdleMs;
        if (!dragSurfaceReleaseDue) backdrop.Reset();
        paintDirty = true;
        hidingWindow = false;
    }
    void Hide()
    {
        SetFeedbackRetention(false);
        HideWindow();
        state.Leave();
        onPanelPlaced = {};
        fixedPanel = {};
        fixedLayout = {};
        hoverPosition.reset();
        allowCapture = false;
    }

    bool RetainsPresentation() const noexcept
    {
        return retainFeedback && visible && !hidingWindow && owner && IsWindow(owner);
    }

    void QueueFeedbackRepair()
    {
        if (window && !feedbackRepairQueued)
            feedbackRepairQueued = PostMessageW(window, kRepairFeedbackPresentation, 0, 0) != FALSE;
    }

    bool HandleExternalVisibilityChange(UINT message, WPARAM wp, LPARAM lp)
    {
        if (!RetainsPresentation()) return false;
        if (message == WM_WINDOWPOSCHANGING && lp)
        {
            auto& position = *reinterpret_cast<WINDOWPOS*>(lp);
            if (position.flags & SWP_HIDEWINDOW)
            {
                position.flags &= ~static_cast<UINT>(SWP_HIDEWINDOW);
                QueueFeedbackRepair();
                return true;
            }
        }
        if (message == WM_SHOWWINDOW && !wp)
        {
            // ShowWindow can notify before the veto above, or complete the
            // change without that message. Inspect the settled window pair.
            QueueFeedbackRepair();
            return true;
        }
        if (message == WM_WINDOWPOSCHANGED && lp)
        {
            const UINT flags = reinterpret_cast<const WINDOWPOS*>(lp)->flags;
            const bool hidden = (flags & SWP_HIDEWINDOW) != 0;
            if (hidden || !(flags & SWP_NOZORDER)) QueueFeedbackRepair();
            return hidden;
        }
        return false;
    }

    static LRESULT CALLBACK BackdropVisibilityProcedure(HWND window, UINT message,
        WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR reference)
    {
        if (message == WM_NCDESTROY)
            RemoveWindowSubclass(window, BackdropVisibilityProcedure, id);
        else
            reinterpret_cast<Impl*>(reference)->HandleExternalVisibilityChange(message, wp, lp);
        return DefSubclassProc(window, message, wp, lp);
    }

    void ApplyBackdropFeedbackRetention()
    {
        if (const HWND glass = backdrop.PopupBackdropWindow())
        {
            if (retainFeedback)
                SetWindowSubclass(glass, BackdropVisibilityProcedure,
                    kBackdropVisibilitySubclass, reinterpret_cast<DWORD_PTR>(this));
            else
                RemoveWindowSubclass(glass, BackdropVisibilityProcedure, kBackdropVisibilitySubclass);
        }
    }

    void SetFeedbackRetention(bool retained)
    {
        if (retainFeedback == retained) return;
        retainFeedback = retained;
        ApplyBackdropFeedbackRetention();
    }

    void RepairFeedbackPresentation()
    {
        if (RetainsPresentation() && window)
        {
            const HWND glass = backdrop.PopupBackdropWindow();
            const bool hidden = !IsWindowVisible(window) || (glass && !IsWindowVisible(glass));
            if (hidden || (glass && GetWindow(glass, GW_HWNDPREV) != window))
                backdrop.SetPopupWindowPairZOrder(window, HWND_TOPMOST, true);
            if (hidden) backdrop.ShowPopupWindowPair(window);
        }
        // SetWindowPos sends notifications during this repair. Keep them
        // coalesced until both window placements have settled.
        feedbackRepairQueued = false;
    }
    void Close()
    {
        Hide();
        if (window) DestroyWindow(window);
        ReleaseGraphics(); measured = {}; format.Reset();
        composition.Reset(); text.Reset(); owner = nullptr;
    }
    void Error(HRESULT result)
    {
        if (lastError != result)
        {
            wchar_t message[160]{};
            swprintf_s(message, L"NativeTooltip drawing failed HRESULT=0x%08X", static_cast<unsigned>(result));
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message, DiagnosticLogLevel::Warning); lastError = result;
        }
        Hide(); ReleaseGraphics();
    }
    void PublishName()
    {
        if (!accessible || !window) return;
        const auto name = state.title.empty() ? state.text : state.title + L"\n" + state.text;
        std::wstring previous;
        { std::lock_guard guard(accessible->mutex); previous = std::exchange(accessible->name, name); }
        if (previous == name) return;
        SetWindowTextW(window, name.c_str());
        if (const auto nameProvider = provider; visible && nameProvider && UiaClientsAreListening())
        {
            VARIANT oldValue{}, newValue{};
            oldValue.vt = newValue.vt = VT_BSTR;
            oldValue.bstrVal = SysAllocString(previous.c_str()); newValue.bstrVal = SysAllocString(name.c_str());
            if (oldValue.bstrVal && newValue.bstrVal)
                UiaRaiseAutomationPropertyChangedEvent(nameProvider.Get(), UIA_NamePropertyId, oldValue, newValue);
            VariantClear(&oldValue); VariantClear(&newValue);
        }
    }
    HRESULT Paint()
    {
        const UINT w = static_cast<UINT>(bounds.right - bounds.left), h = static_cast<UINT>(bounds.bottom - bounds.top);
        HRESULT result = S_OK;
        if (!target && FAILED(result = composition->CreateTargetForHwnd(window, FALSE, &target))) return result;
        if (!visual)
        {
            if (FAILED(result = composition->CreateVisual(&visual))) return result;
            if (FAILED(result = target->SetRoot(visual.Get()))) return result;
            if (FAILED(result = composition->CreateEffectGroup(&opacityEffect))) return result;
            if (FAILED(result = visual->SetEffect(opacityEffect.Get()))) return result;
        }
        if (!surface || width != w || height != h)
        {
            surface.Reset();
            if (FAILED(result = composition->CreateSurface(w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                DXGI_ALPHA_MODE_PREMULTIPLIED, &surface))) return result;
            width = w; height = h;
        }
        POINT origin{};
        ComPtr<ID2D1DeviceContext> context;
        if (FAILED(result = surface->BeginDraw(nullptr, IID_PPV_ARGS(&context), &origin))) return result;
        const float scale = static_cast<float>(dpi) / 96.f;
        const auto translation = D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x), static_cast<float>(origin.y));
        context->SetDpi(96, 96); context->SetTransform(translation);
        context->Clear(D2D1::ColorF(0, 0.f));
        context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        DesktopBackdropCompositor::SrgbSceneRecording scene(context.Get());
        ComPtr<ID2D1SolidColorBrush> brush;
        result = context->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
        if (SUCCEEDED(result))
        {
            const LONG inset = SurfaceInset();
            const RECT frame{inset, inset, static_cast<LONG>(w) - inset, static_cast<LONG>(h) - inset};
            auto tooltipAppearance = appearance;
            tooltipAppearance.cornerRadius = NativeTooltipCornerRadius(appearance,
                static_cast<float>(frame.right - frame.left), static_cast<float>(frame.bottom - frame.top), scale) / scale;
            if (!highContrast && drawBackground) drawBackground(context.Get(), frame, tooltipAppearance, scale);
            else
            {
                const float radius = tooltipAppearance.cornerRadius * scale;
                const float stroke = highContrast ? 1.f : appearance.widgetBorderWidth * scale;
                const auto panel = D2D1::RectF(static_cast<float>(frame.left), static_cast<float>(frame.top),
                    static_cast<float>(frame.right), static_cast<float>(frame.bottom));
                const auto shape = D2D1::RoundedRect(panel, radius, radius);
                brush->SetColor(highContrast ? SystemColor(COLOR_INFOBK) : D2D1::ColorF(
                    appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB, appearance.widgetAlpha));
                if (highContrast || !DrawPanelGradient(context.Get(), shape.rect, radius, appearance.panelGradient))
                    smooth_corners::Fill(context.Get(), shape.rect, radius, brush.Get());
                brush->SetColor(highContrast ? SystemColor(COLOR_INFOTEXT) : D2D1::ColorF(
                    appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB, appearance.widgetBorderAlpha));
                const float halfStroke = stroke / 2;
                smooth_corners::Stroke(context.Get(), D2D1::RectF(panel.left + halfStroke,
                    panel.top + halfStroke, panel.right - halfStroke, panel.bottom - halfStroke),
                    std::max(0.f, radius - halfStroke), brush.Get(), stroke);
            }
            // Background callbacks share application brushes and can alter the
            // context. Restore the tooltip text contract before drawing it.
            context->SetDpi(96, 96);
            const float textScale = fixedLayout.layout ? 1.f : scale;
            context->SetTransform(D2D1::Matrix3x2F::Scale(textScale, textScale) * translation);
            context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            const auto& layout = fixedLayout.layout ? fixedLayout : measured;
            const float offset = static_cast<float>(inset) / textScale;
            DrawNativeTooltipText(context.Get(), D2D1::RectF(offset, offset,
                offset + layout.width, offset + layout.height), layout, appearance);
        }
        const auto recorded = scene.Finish();
        const RECT frame{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
        const bool prepared = SUCCEEDED(result) && SUCCEEDED(recorded) && backdrop.PublishSrgbScene(
            window, reinterpret_cast<std::uintptr_t>(this), frame, context.Get(), origin, scene.Scene(), opacity);
        context.Reset();
        const HRESULT ended = surface->EndDraw();
        if (!prepared && SUCCEEDED(result)) result = FAILED(recorded) ? recorded : E_FAIL;
        if (FAILED(result)) return result;
        if (FAILED(ended)) return ended;
        if (FAILED(result = visual->SetContent(surface.Get()))) return result;
        if (FAILED(result = opacityEffect->SetOpacity(opacity))) return result;
        result = composition->Commit();
        return FAILED(result) || backdrop.CommitSrgbContent() ? result : E_FAIL;
    }
    bool KeepsHoverDuringCapture(HWND capture, POINT pointer, bool hasPointer) const
    {
        if (!visible || !hoverPosition || !hasPointer ||
            (capture != owner && !IsChild(owner, capture)))
            return false;
        const int toleranceX = std::max(1, GetSystemMetricsForDpi(SM_CXDRAG, dpi) / 2);
        const int toleranceY = std::max(1, GetSystemMetricsForDpi(SM_CYDRAG, dpi) / 2);
        return std::abs(pointer.x - hoverPosition->x) <= toleranceX &&
            std::abs(pointer.y - hoverPosition->y) <= toleranceY;
    }
    void Sync(bool show)
    {
        GUITHREADINFO input{sizeof(input)};
        const bool inMenu = GetGUIThreadInfo(GetCurrentThreadId(), &input) &&
            (input.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE));
        if (state.key.empty() || state.text.empty() || !owner || !composition || !text)
        { Hide(); return; }
        if (!IsWindowVisible(owner))
        {
            if (!RetainsPresentation()) Hide();
            return;
        }
        const HWND capture = GetCapture();
        POINT pointer{};
        const bool hasPointer = !dragFeedback && GetCursorPos(&pointer) != FALSE;
        const bool blockedByCapture = !dragFeedback && !menuFeedback && !allowCapture &&
            capture && !KeepsHoverDuringCapture(capture, pointer, hasPointer);
        if (blockedByCapture || (!menuFeedback && inMenu)) { Hide(); return; }
        if (!EnsureWindow()) return;
        CancelDragSurfaceRelease();
        MONITORINFO monitor{sizeof(monitor)};
        const auto handle = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(handle, &monitor)) { Hide(); return; }
        // WM_DPICHANGED, WM_DISPLAYCHANGE, WM_THEMECHANGED and WM_SETTINGCHANGE
        // invalidate paint. A plain move on the same monitor can reuse both
        // system values while still reading the current work area above.
        const bool reuseEnvironment = dragFeedback && visible && !paintDirty && dragMonitor == handle;
        UINT xDpi = dpi, yDpi = dpi;
        if (!reuseEnvironment &&
            (FAILED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &xDpi, &yDpi)) || !xDpi)) xDpi = 96;
        const bool hc = reuseEnvironment ? highContrast : HighContrast();
        dragMonitor = dragFeedback ? handle : nullptr;
        const bool environmentChanged = dpi != xDpi || highContrast != hc;
        dpi = xDpi; highContrast = hc;
        const float scale = static_cast<float>(dpi) / 96.f;
        const auto work = monitor.rcWork;
        const float maximumWidth = std::max(1.f, std::min(dragFeedback ? 520.f : 280.f, static_cast<float>(work.right - work.left) / scale - 8.f));
        const float maximumHeight = std::max(1.f, std::min(192.f, static_cast<float>(work.bottom - work.top) / scale - 8.f));
        RECT next = fixedPanel;
        if (fixedLayout.layout)
        {
            const LONG inset = SurfaceInset();
            InflateRect(&next, inset, inset);
        }
        else
        {
            if (format && format->GetFontSize() != NativeTooltipFontSize())
            { format.Reset(); measured = {}; contentDirty = true; }
            if (!format)
            {
                const auto result = CreateNativeTooltipTextFormat(text.Get(), &format);
                if (FAILED(result)) { Error(result); return; }
                format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            }
            if (contentDirty || maximumWidth != measuredWidth || maximumHeight != measuredHeight || !measured.layout)
            {
                const auto result = MeasureNativeTooltip(text.Get(), format.Get(), state.title, state.text,
                    maximumWidth, maximumHeight, measured);
                if (FAILED(result)) { Error(result); return; }
                measuredWidth = maximumWidth; measuredHeight = maximumHeight;
                contentDirty = false; paintDirty = true;
            }
            const LONG inset = SurfaceInset();
            auto placementArea = work;
            LONG gap = static_cast<LONG>(std::ceil(6.f * scale));
            if (visibleGapDip)
            {
                gap = static_cast<LONG>(std::ceil(static_cast<float>(*visibleGapDip) * scale)) - inset;
                // Allow the transparent border to extend to the AppBar, while
                // keeping the measured panel in the work area and the HWND on this monitor.
                InflateRect(&placementArea, inset, inset);
                IntersectRect(&placementArea, &placementArea, &monitor.rcMonitor);
            }
            next = PlaceNativeTooltip(anchor,
                {static_cast<LONG>(std::ceil(measured.width * scale)) + 2 * inset,
                    static_cast<LONG>(std::ceil(measured.height * scale)) + 2 * inset},
                placementArea, placement, gap, static_cast<LONG>(std::ceil(4.f * scale)));
        }
        if (dragFeedback)
        {
            const LONG w = next.right - next.left, h = next.bottom - next.top;
            const auto point = drag_hint_rules::ResolveWindowPosition({anchor.left, anchor.top}, {w, h},
                {work.left, work.top, work.right, work.bottom}, static_cast<LONG>(std::ceil(48 * scale)),
                static_cast<LONG>(std::ceil(22 * scale)), static_cast<LONG>(std::ceil(4 * scale)));
            next = {point.x, point.y, point.x + w, point.y + h};
        }
        const bool glass = appearance.glassEnabled && !highContrast;
        const bool moved = !EqualRect(&next, &bounds);
        bool raisedWithMove = false;
        if (moved)
        {
            const bool resized = (next.right - next.left != bounds.right - bounds.left) ||
                (next.bottom - next.top != bounds.bottom - bounds.top);
            paintDirty = paintDirty || resized;
            bounds = next;
            // Keep the drag tip above newer popups, but avoid requesting a
            // resize and a restack on every pixel when it is already first.
            const bool opaqueDrag = dragFeedback && visible && !glass;
            const bool raiseOnMove = opaqueDrag && (GetWindow(window, GW_HWNDPREV) != nullptr ||
                !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST));
            UINT flags = SWP_NOACTIVATE | (raiseOnMove ? SWP_NOOWNERZORDER : SWP_NOZORDER);
            if (opaqueDrag && !resized && !environmentChanged) flags |= SWP_NOSIZE;
            const BOOL positioned = SetWindowPos(window, raiseOnMove ? HWND_TOPMOST : nullptr,
                bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top, flags);
            raisedWithMove = opaqueDrag && positioned;
        }
        if (!glass) backdrop.ResetBackdrop();
        else if (moved || environmentChanged || backdropDirty || !backdrop.IsAvailable())
        {
            if (!backdrop.IsAvailable() && backdrop.InitializePopup(window, true, false))
                ApplyBackdropFeedbackRetention();
            backdrop.Reattach(window); backdrop.BeginFrame(true);
            const LONG inset = SurfaceInset();
            const RECT frame{inset, inset, bounds.right - bounds.left - inset, bounds.bottom - bounds.top - inset};
            backdropDirty = !backdrop.AddPanel(frame, NativeTooltipCornerRadius(appearance,
                static_cast<float>(frame.right - frame.left), static_cast<float>(frame.bottom - frame.top), scale),
                appearance.glassBlurRadius * scale, reinterpret_cast<std::uintptr_t>(this));
            backdrop.EndFrame(false);
            backdrop.SetVisualOpacity(opacity);
            backdrop.CommitVisualChanges();
        }
        if (paintDirty || environmentChanged)
        {
            const auto result = Paint();
            if (FAILED(result)) { Error(result); return; }
            paintDirty = false; lastError = S_OK;
        }
        PublishName();
        if ((show || visible) && (!visible || (moved && !raisedWithMove)))
        {
            // A reused tooltip can already be paired in the TOPMOST band
            // behind a newer popup. Pair synchronization preserves that
            // order, so explicitly raise the content before repairing glass.
            SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            backdrop.SetPopupWindowPairZOrder(window, HWND_TOPMOST, true);
        }
        const bool firstShow = show && !visible;
        if (firstShow)
        {
            KillTimer(window, kHoverTimer);
            backdrop.ShowPopupWindowPair(window);
            visible = IsWindowVisible(window) != FALSE;
            { std::lock_guard guard(accessible->mutex); accessible->visible = visible; }
            if (const auto openedProvider = provider; visible && openedProvider && UiaClientsAreListening())
                UiaRaiseAutomationEvent(openedProvider.Get(), UIA_ToolTipOpenedEventId);
        }
        else if (visible && glass) backdrop.SetVisible(true);
        if (visible && !capture && hasPointer)
            hoverPosition = pointer;
        if (visible && onPanelPlaced && (firstShow || moved))
        {
            RECT panel = bounds;
            const LONG inset = SurfaceInset();
            InflateRect(&panel, -inset, -inset);
            auto callback = onPanelPlaced;
            callback(panel);
        }
    }
    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE)
        {
            self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(window, message, wp, lp);
        const bool retained = self->HandleExternalVisibilityChange(message, wp, lp);
        switch (message)
        {
        case native_tooltip_visibility::kSetFeedbackRetention:
            self->SetFeedbackRetention(wp != FALSE);
            return 0;
        case kCheckFeedbackOrder:
            if (self->RetainsPresentation()) self->QueueFeedbackRepair();
            return 0;
        case kRepairFeedbackPresentation:
            self->RepairFeedbackPresentation();
            return 0;
        case WM_SHOWWINDOW:
            if (!wp && !self->hidingWindow && !retained) self->Hide();
            break;
        case WM_WINDOWPOSCHANGED:
            if (lp && (reinterpret_cast<const WINDOWPOS*>(lp)->flags & SWP_HIDEWINDOW) &&
                !self->hidingWindow && !retained)
                self->Hide();
            break;
        case WM_DESTROY:
            // An owner-driven destroy follows the same UIA cleanup as Close.
            // Remove the provider first so a reentrant WM_GETOBJECT cannot
            // register it again while UIA clears the raised-event map.
            if (auto provider = std::move(self->provider))
            {
                {
                    std::lock_guard guard(self->accessible->mutex);
                    self->accessible->window = nullptr;
                    self->accessible->visible = false;
                }
                UiaReturnRawElementProvider(window, 0, 0, nullptr);
            }
            break;
        case WM_NCDESTROY:
            self->window = nullptr;
            self->feedbackRepairQueued = false;
            self->Hide();
            std::erase(nativeTooltipWindows, window);
            self->accessible.reset();
            self->ReleaseGraphics();
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint); EndPaint(window, &paint); return 0;
        }
        case WM_GETOBJECT:
            if (const auto provider = self->provider; static_cast<LONG>(lp) == UiaRootObjectId && provider)
                return UiaReturnRawElementProvider(window, wp, lp, provider.Get());
            break;
        case WM_TIMER:
            if (wp == kHoverTimer) { KillTimer(window, kHoverTimer); self->Sync(true); }
            // Killing a timer cannot withdraw a message already in the queue.
            if (wp == kReleaseDragSurfaceTimer && self->dragSurfaceReleaseDue &&
                GetTickCount64() >= self->dragSurfaceReleaseDue)
            {
                self->CancelDragSurfaceRelease();
                if (!self->visible)
                {
                    performance::Scope release("input", "tooltip.release_surface");
                    self->backdrop.Reset();
                }
            }
            return 0;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            self->paintDirty = self->backdropDirty = true;
            if (self->visible) self->Sync(true);
            return 0;
        case kNativeTooltipPreferencesChanged:
            if (!self->dragFeedback) self->appearance = NativeTooltipAppearance();
            self->format.Reset(); self->measured = {};
            self->contentDirty = self->paintDirty = self->backdropDirty = true;
            if (self->visible) self->Sync(true);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }
};

void native_tooltip_visibility::QueueFeedbackOrderCheck()
{
    for (const HWND window : nativeTooltipWindows)
        SendMessageW(window, kCheckFeedbackOrder, 0, 0);
}

NativeTooltip::NativeTooltip() : impl_(std::make_unique<Impl>()) {}
NativeTooltip::~NativeTooltip() { Close(); }
HWND ResolveNativeTooltipHoverWindow(HWND hit)
{
    if (hit && std::find(nativeTooltipWindows.begin(), nativeTooltipWindows.end(), hit) != nativeTooltipWindows.end())
        if (const HWND owner = GetWindow(hit, GW_OWNER)) return owner;
    return hit;
}

void NativeTooltip::RestackHoveredAbove(HWND popup)
{
    POINT pointer{};
    RECT popupBounds{};
    if (GetCapture() || !GetCursorPos(&pointer) || !GetWindowRect(popup, &popupBounds)) return;
    const HWND hit = ResolveNativeTooltipHoverWindow(WindowFromPoint(pointer));
    if (!hit || hit == popup || IsChild(popup, hit)) return;
    for (const HWND window : nativeTooltipWindows)
    {
        const auto tip = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!tip || !tip->visible || tip->dragFeedback || tip->menuFeedback || tip->allowCapture ||
            (hit != tip->owner && !IsChild(tip->owner, hit))) continue;
        RECT overlap{};
        if (!IntersectRect(&overlap, &tip->bounds, &popupBounds)) continue;
        tip->backdrop.SetPopupWindowPairZOrder(window, HWND_TOPMOST, true, nullptr, true);
        return;
    }
}

void NativeTooltip::Configure(HWND owner, IDCompositionDesktopDevice* composition,
    IDWriteFactory* text, const PersonalizationSettings& appearance, DrawBackground drawBackground)
{
    auto& self = *impl_;
    if (self.owner != owner) self.Close();
    if (self.composition.Get() != composition) self.ReleaseGraphics();
    if (self.text.Get() != text) { self.format.Reset(); self.measured = {}; self.contentDirty = true; }
    if (self.appearance != appearance)
    {
        self.paintDirty = self.backdropDirty = true;
        self.appearance = appearance;
    }
    self.owner = owner; self.composition = composition; self.text = text;
    self.drawBackground = std::move(drawBackground);
    // Drag feedback immediately calls SetTarget with its latest anchor.
    // Present the updated appearance and placement together there.
    if (self.visible && !self.fixedLayout.layout && !self.dragFeedback) self.Sync(true);
}
void NativeTooltip::SetTarget(std::string key, std::wstring body, RECT screenAnchor,
    NativeTooltipPlacement placement, bool immediate, std::wstring title,
    std::optional<int> visibleGapDip, OnPanelPlaced onPlaced)
{
    auto& self = *impl_;
    if (key.empty() || body.empty() || IsRectEmpty(&screenAnchor)) { self.Hide(); return; }
    self.SetFeedbackRetention(false);
    self.fixedPanel = {}; self.fixedLayout = {}; self.allowCapture = false;
    const bool contentChanged = self.state.text != body || self.state.title != title;
    const bool targetChanged = self.state.Enter(std::move(key), std::move(body), std::move(title), GetTickCount64(), kHoverDelay);
    if (targetChanged) self.HideWindow();
    self.contentDirty = self.contentDirty || contentChanged;
    self.anchor = screenAnchor; self.placement = placement; self.visibleGapDip = visibleGapDip;
    self.onPanelPlaced = std::move(onPlaced);
    if (!self.window && !self.dragFeedback)
        if (const auto current = nativeTooltipAppearance.load()) self.appearance = *current;
    if (!self.EnsureWindow()) return;
    const auto now = GetTickCount64();
    if (immediate || self.visible || now >= self.state.readyAt) self.Sync(true);
    else if (targetChanged)
        SetTimer(self.window, kHoverTimer, static_cast<UINT>(std::max<std::uint64_t>(1, self.state.readyAt - now)), nullptr);
}
void NativeTooltip::ShowAt(std::wstring body, RECT screenBounds,
    const NativeTooltipTextLayout& measured, bool allowCapture)
{
    auto& self = *impl_;
    if (body.empty() || IsRectEmpty(&screenBounds) || !measured.layout)
    { self.Hide(); return; }
    self.contentDirty = true;
    if (self.fixedLayout.layout.Get() != measured.layout.Get()) self.paintDirty = true;
    self.state.Enter("fixed", std::move(body));
    self.anchor = self.fixedPanel = screenBounds;
    self.fixedLayout = measured;
    self.onPanelPlaced = {};
    self.allowCapture = allowCapture;
    self.Sync(true);
}
bool NativeTooltip::SetOpacity(float opacity)
{
    auto& self = *impl_;
    self.opacity = std::clamp(opacity, 0.f, 1.f);
    if (!self.visible || !self.opacityEffect) return false;
    if (FAILED(self.opacityEffect->SetOpacity(self.opacity)) ||
        FAILED(self.composition->Commit())) return false;
    if (self.backdrop.IsAvailable())
    {
        self.backdrop.SetVisualOpacity(self.opacity);
        self.backdrop.CommitVisualChanges();
    }
    self.backdrop.SetSrgbContentOpacity(reinterpret_cast<std::uintptr_t>(&self), self.opacity);
    return self.backdrop.CommitSrgbContent();
}
void NativeTooltip::Hide() { impl_->Hide(); }
void NativeTooltip::Close() { impl_->Close(); }
bool NativeTooltip::Visible() const { return impl_->visible; }
HWND NativeTooltip::Window() const { return impl_->window; }
void NativeTooltip::SetDragFeedback(bool enabled) { impl_->dragFeedback = enabled; }
void NativeTooltip::SetMenuFeedback(bool enabled) { impl_->menuFeedback = enabled; }
void NativeTooltip::Invalidate()
{
    impl_->format.Reset(); impl_->measured = {};
    impl_->contentDirty = impl_->paintDirty = true;
    if (impl_->visible) impl_->Sync(true);
}
}
