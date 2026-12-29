#include "ui/input/private_pointer.h"
#include "ui/input/touch_input.h"
#include "app/app.h"
#include "dock/dock_window_transition.h"
#include "diagnostics/diagnostic_log.h"
#include "layout/floating_popup_rules.h"
#include "app/dock/persistent_dock_host.h"
#include "dock_input_diagnostics.h"
#include "dock_platform_helpers.h"
#include "ui/render/ui_presentation_scope.h"
#include "dock_taskbar_diagnostics.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "diagnostics/performance_trace.h"
#include "drag_drop/drag_input_rules.h"
#include "desktop/desktop_hover_rules.h"
#include "app/popup/popup_window_pair_z_order.h"

#include <optional>
#include <utility>

// Floating-Dock paint and window-message dispatch.

void DesktopApp::PersistentDockHost::QueueWidgetPaint(RECT desktopDamage)
{
    if (!hwnd) return;
    OffsetRect(&desktopDamage, -sourceRect.left, -sourceRect.top);
    RECT client{}, clipped{};
    if (!GetClientRect(hwnd, &client) || !IntersectRect(&clipped, &client, &desktopDamage)) return;
    const bool pending = !IsRectEmpty(&pendingWidgetDamage);
    UnionRect(&pendingWidgetDamage, &pendingWidgetDamage, &clipped);
    if (pending) return;

    // Keep the content damage separate from geometry and Windows exposure damage.
    // An internal WM_PAINT coalesces several widget requests without dirtying the whole HWND.
    const auto requestPaint = [](PersistentDockHost& host) {
        if (!RedrawWindow(host.hwnd, nullptr, nullptr, RDW_INTERNALPAINT | RDW_NOCHILDREN))
            InvalidateRect(host.hwnd, &host.pendingWidgetDamage, FALSE);
    };
    if (owner && owner->GetCollectionPopupResizeTransition() &&
        owner->IsCollectionPopupHostedByFloatingWindow() && active && frameReady &&
        !windowRegionPending && !compositionRenderRecoveryPending && !backdropRecoveryPending &&
        owner->GetDockContainerAtPoint(owner->lastMousePoint_) != container)
    {
        // A passive widget tick can stall both clicked and drag-hover navigation.
        // Bound the delay from the first tick, as for retained desktop widgets.
        // Any intervening direct paint consumes the damage and supersedes this request.
        constexpr UINT maximumDeferralMs = 250;
        if (owner->uiAnimationScheduler_.ScheduleOnce(maximumDeferralMs,
            [app = owner, window = hwnd, revision = presentationRevision, requestPaint](snowdesktop::UiScheduleToken) {
                auto* host = app->FindPersistentDockHost(window);
                if (!host || host->presentationRevision != revision || IsRectEmpty(&host->pendingWidgetDamage)) return;
                requestPaint(*host);
            }))
        {
            snowdesktop::performance::Value("popup", "resize.dock_widgets_deferred", {}, 1);
            return;
        }
    }
    requestPaint(*this);
}

bool DesktopApp::RenderFloatingDockCompositionFrame(
    PersistentDockHost& host)
{
    const RECT requestedDamage = std::exchange(host.paintDamage, RECT{});
    const bool widgetContentPaint = std::exchange(host.widgetContentPaint, false);
    snowdesktop::startup_diagnostics::Scope startup(L"Dock.RenderFrame");
    snowdesktop::performance::Scope performanceScope("dock", "floating.paint");
    if (graphicsDeviceRecovery_.Pending())
        return false;
    if (host.compositionPaintInProgress)
        return false;
    // A direct full presentation also satisfies widget requests queued before it.
    host.pendingWidgetDamage = {};
    host.compositionPaintInProgress = true;
    struct FloatingPaintScope final
    {
        DesktopApp& app;
        bool& active;
        PersistentDockHost*& renderingHost;
        PersistentDockHost* previousHost;
        bool& renderingFloating;
        bool previousFloating;
        ~FloatingPaintScope()
        {
            active = false;
            renderingHost = previousHost;
            renderingFloating = previousFloating;
            app.ScheduleDeferredDesktopWidgetPresentation();
        }
    } paintScope{
        *this,
        host.compositionPaintInProgress,
        renderingPersistentDockHost_,
        renderingPersistentDockHost_,
        renderingFloatingDock_, renderingFloatingDock_
    };
    renderingPersistentDockHost_ = &host;
    host.mergedGlassIcons.clear();
    // A hidden host can be rebound and painted before visibility resets the
    // previous merged slide. Use this frame's layout for target and opacity.
    const bool merged = host.container && host.container->IsMergedWithStatusBar();
    host.collectingMergedGlass = statusBar_ && merged && statusBar_->HasMergedGlassBackdrop(host.monitor);
    const auto revision = ++host.presentationRevision;
    const std::wstring diagnosticOwner = snowdesktop::performance::Enabled()
        ? std::to_wstring(reinterpret_cast<UINT_PTR>(host.hwnd)) : std::wstring{};
    snowdesktop::performance::Scope presentationScope("dock", "floating.presentation", diagnosticOwner, revision);
    const bool recoveringBackdrop = host.backdropRecoveryPending;
    if (recoveringBackdrop)
    {
        host.backdropRecoveryPending = false;
        // Recreate only after an actual backend failure, never on ordinary
        // animation geometry changes. Keep the helper hidden until ready.
        (void)host.backdrop.InitializePopup(host.hwnd,
            snowdesktop::popup_window_pair_z_order::IsTopmost(host.hwnd), false);
    }

    const bool preserveExistingFrame =
        host.frameReady && host.dcompSurface &&
        host.dcompVisual;
    MONITORINFO monitor{sizeof(monitor)};
    if (host.backdrop.IsAvailable() && GetMonitorInfoW(host.monitor, &monitor) &&
        !host.backdrop.SetPopupWindowPadding({}, monitor.rcMonitor))
    {
        RecoverFloatingDockCompositionFailure(host, L"Backdrop display clip", E_FAIL, preserveExistingFrame);
        return false;
    }
    const bool stagedBackdrop = host.backdrop.BeginStagedFrame();
    struct BackdropCandidateScope
    {
        DesktopBackdropCompositor& backdrop;
        ~BackdropCandidateScope() { backdrop.DiscardStagedFrame(); }
    } backdropCandidateScope{host.backdrop};
    // An available backend refusing collection must never fall through to
    // AddPanel's ordinary live path while the content surface is unfinished.
    if (!stagedBackdrop && host.backdrop.IsAvailable())
    {
        host.backdropRecoveryPending = true;
        RecoverFloatingDockCompositionFailure(host, L"Backdrop collection busy", E_UNEXPECTED, preserveExistingFrame);
        return false;
    }
    RECT guideLocal = host.guideOcclusionRect;
    if (!IsRectEmpty(&guideLocal))
        OffsetRect(&guideLocal, -host.sourceRect.left, -host.sourceRect.top);
    if (stagedBackdrop) host.backdrop.SetOcclusionRect(guideLocal);
    ComPtr<IDCompositionSurface> frameSurface;
    HRESULT hr = snowdesktop::startup_diagnostics::Call(L"Dock.CreateOrResizeSurface", [&] {
        return CreateOrResizeFloatingDockCompositionSurface(host, frameSurface);
    });
    if (FAILED(hr))
    {
        RecoverFloatingDockCompositionFailure(
            host, L"CreateOrResize", hr,
            preserveExistingFrame);
        return false;
    }
    const bool replacingSurface =
        frameSurface.Get() != host.dcompSurface.Get();

    // The DirectComposition layer carries live thumbnails underneath the
    // precomposed Dock. Its foreground stays transparent for this surface's lifetime.
    if (replacingSurface)
    {
        snowdesktop::performance::Scope initializeSurface("dock", "floating.initialize_transparent_surface");
        ComPtr<ID2D1DeviceContext> emptySurface;
        POINT offset{};
        hr = frameSurface->BeginDraw(nullptr, IID_PPV_ARGS(&emptySurface), &offset);
        if (SUCCEEDED(hr))
        {
            if (emptySurface) emptySurface->Clear(D2D1::ColorF(0, 0.f));
            const bool cleared = static_cast<bool>(emptySurface);
            emptySurface.Reset();
            hr = frameSurface->EndDraw();
            if (SUCCEEDED(hr) && !cleared) hr = E_POINTER;
        }
        if (FAILED(hr))
        {
            RecoverFloatingDockCompositionFailure(host, L"Initialize transparent surface",
                hr, preserveExistingFrame);
            return false;
        }
    }

    RECT contentFrame{};
    GetClientRect(host.hwnd, &contentFrame);
    RECT patch{};
    const bool reuseDirectSurface = preserveExistingFrame && !replacingSurface && !recoveringBackdrop &&
        !host.compositionRenderRecoveryPending && !merged && !host.presentationMerged && !host.mergedPresentationActive;
    const bool canPatch = reuseDirectSurface && !host.windowRegionPending &&
        IntersectRect(&patch, &contentFrame, &requestedDamage) && !EqualRect(&patch, &contentFrame);
    DockContainer::VisualFootprint footprint;
    const bool reuseFootprint = widgetContentPaint && canPatch;
    if (!reuseFootprint && host.container)
    {
        footprint = host.container->GetVisualFootprint(lastMousePoint_);
        if (!(footprint == host.presentedFootprint))
            host.windowRegionPending = true;
    }
    // A pending window region can expose pixels outside the paint damage.
    // Prepare the complete scene before applying the new region.
    bool partial = canPatch && !host.windowRegionPending;
    const auto srgbKey = reinterpret_cast<std::uintptr_t>(&host);
    const auto draw = [&](ID2D1DeviceContext* context, POINT origin) -> HRESULT {
        RECT drawBounds = partial ? patch : contentFrame;
        OffsetRect(&drawBounds, host.sourceRect.left, host.sourceRect.top);
        host.liveThumbnails.BeginFrame();
        host.drawLiveThumbnails = false;
        drawing_.Reset();
        context->SetDpi(96.f, 96.f);
        context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
        context->SetTransform(D2D1::Matrix3x2F::Translation(
            static_cast<float>(origin.x - drawBounds.left),
            static_cast<float>(origin.y - drawBounds.top)));
        context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        context->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(drawBounds.left),
            static_cast<float>(drawBounds.top), static_cast<float>(drawBounds.right),
            static_cast<float>(drawBounds.bottom)), D2D1_ANTIALIAS_MODE_ALIASED);
        struct SurfaceClip
        {
            ID2D1DeviceContext* context;
            ~SurfaceClip() { context->PopAxisAlignedClip(); }
        } surfaceClip{context};
        context->Clear(D2D1::ColorF(0, 0.f));
        if (host.container)
        {
            snowdesktop::startup_diagnostics::Call(L"Dock.DrawChrome", [&] {
                host.container->DrawChrome(context, lastMousePoint_);
            });
            snowdesktop::startup_diagnostics::Call(L"Dock.DrawContents", [&] {
                host.collectingPanelIcons = true;
                struct CollectionScope
                {
                    bool& collecting;
                    ~CollectionScope() { collecting = false; }
                } collection{host.collectingPanelIcons};
                host.container->DrawContents(context, partial ? &drawBounds : nullptr);
            });
        }
        if (host.explicitDismissAvailable && !IsRectEmpty(&host.explicitDismissRect))
        {
            const auto appearance = CurrentDockAppearance(host.monitor);
            const D2D1_COLOR_F background = D2D1::ColorF(appearance.widgetBgR,
                appearance.widgetBgG, appearance.widgetBgB, 0.98f);
            const float contrast = background.r * 0.2126f + background.g * 0.7152f + background.b * 0.0722f;
            const float ink = contrast > 0.55f ? 0.05f : 1.0f;
            const D2D1_COLOR_F foreground = D2D1::ColorF(ink, ink, ink, 1.0f);
            const RECT button = host.explicitDismissRect;
            const float size = static_cast<float>(button.right - button.left);
            ComPtr<ID2D1SolidColorBrush> closeBrush;
            if (SUCCEEDED(context->CreateSolidColorBrush(foreground, &closeBrush)))
            {
                const auto circle = D2D1::Ellipse(D2D1::Point2F(
                    (static_cast<float>(button.left) + static_cast<float>(button.right)) * 0.5f,
                    (static_cast<float>(button.top) + static_cast<float>(button.bottom)) * 0.5f),
                    size * 0.5f - 0.5f, size * 0.5f - 0.5f);
                closeBrush->SetColor(background);
                context->FillEllipse(circle, closeBrush.Get());
                closeBrush->SetColor(D2D1::ColorF(foreground.r, foreground.g, foreground.b, 0.35f));
                context->DrawEllipse(circle, closeBrush.Get(), 1.0f);
                closeBrush->SetColor(foreground);
                const float left = static_cast<float>(button.left) + size * 0.32f;
                const float right = static_cast<float>(button.right) - size * 0.32f;
                const float top = static_cast<float>(button.top) + size * 0.32f;
                const float bottom = static_cast<float>(button.bottom) - size * 0.32f;
                context->DrawLine(D2D1::Point2F(left, top), D2D1::Point2F(right, bottom), closeBrush.Get(), size / 16.f);
                context->DrawLine(D2D1::Point2F(right, top), D2D1::Point2F(left, bottom), closeBrush.Get(), size / 16.f);
            }
        }
        DrawDynamicOverlays(context);
        return S_OK;
    };

    const auto stageScene = [&] {
        if (partial)
        {
            snowdesktop::performance::Scope patchScope("dock", "floating.paint_damage");
            if (FAILED(host.backdrop.UpdateSrgbScene(srgbKey, patch, draw))) return false;
            if (!host.liveThumbnails.AttachmentChangePending()) return true;

            // A retry can attach a live card even during a widget update. Its
            // transparent cutout and badge can lie entirely outside the patch.
            // Rebuild the candidate once, before publishing either layer.
            partial = false;
            if (stagedBackdrop)
            {
                if (!host.backdrop.BeginStagedFrame()) return false;
                host.backdrop.SetOcclusionRect(guideLocal);
            }
        }
        return host.backdrop.StageSrgbSceneFrame(
            host.hwnd, srgbKey, contentFrame, d2dDevice_.Get(), draw);
    };
    bool staged = false;
    renderingFloatingDock_ = true;
    try
    {
        staged = stageScene();
    }
    catch (...)
    {
        staged = false;
    }
    renderingFloatingDock_ = false;
    drawing_.Reset();
    const bool srgbPresented = staged && (partial || host.backdrop.PublishSrgbContent(srgbKey,
        merged && host.presentationMerged ? host.mergedPresentation.opacity : 1.f));
    if (!srgbPresented)
    {
        host.backdropRecoveryPending = true;
        RecoverFloatingDockCompositionFailure(host, L"Draw precomposed frame",
            E_FAIL, preserveExistingFrame && !recoveringBackdrop);
        return false;
    }
    // Even a full WUC repaint can reuse the transparent DirectComposition
    // surface. Avoid a separate commit before the glass masks are applied.
    // Check after drawing so region and thumbnail changes still get published.
    const bool sceneOnly = reuseDirectSurface && !host.windowRegionPending &&
        !compositionCommitPending_ && host.liveThumbnails.Empty();
    if (!sceneOnly)
    {
        // Attach the initialized foreground after the sRGB candidate is ready.
        hr = host.backdrop.SetDirectContentForSrgb(srgbKey, srgbPresented, dcompDevice_.Get(),
            host.dcompContentVisual.Get(), frameSurface.Get());
        if (SUCCEEDED(hr))
            hr = host.liveThumbnails.Publish(*host.dcompVisual.Get(), *host.dcompContentVisual.Get());
        if (FAILED(hr))
        {
            RecoverFloatingDockCompositionFailure(
                host, L"SetContent or live thumbnails", hr,
                preserveExistingFrame && replacingSurface);
            return false;
        }
        if (replacingSurface)
        {
            RECT client{};
            GetClientRect(host.hwnd, &client);
            host.dcompSurface = frameSurface;
            host.compWidth = static_cast<UINT>(
                std::max<LONG>(1, client.right - client.left));
            host.compHeight = static_cast<UINT>(
                std::max<LONG>(1, client.bottom - client.top));
        }
        if (!CommitCompositionAnimationFrame())
        {
            RecoverFloatingDockCompositionFailure(
                host, L"Queue Commit", E_FAIL);
            return false;
        }
        if (!ApplyFloatingDockWindowRegion(host, reuseFootprint ? host.presentedFootprint : footprint))
        {
            RecoverFloatingDockCompositionFailure(host, L"Window region", E_FAIL, true);
            return false;
        }
        if (!reuseFootprint)
            host.presentedFootprint = std::move(footprint);
        // Both backends now have complete candidate data. Publish from this same
        // synchronous presentation endpoint, including native/menu message loops;
        // do not leave content queued until the outer message pump returns.
        // These independent devices cannot guarantee one common DWM display frame.
        if (!FlushPendingCompositionCommit()) return false;
        host.backdrop.OnDirectContentCommitted(dcompDevice_.Get());
    }
    // A widget-only patch changes foreground pixels inside an existing slot. Keep
    // the committed backdrop panels and their icon masks until a scene paint.
    if (stagedBackdrop && !(partial && widgetContentPaint))
    {
        snowdesktop::performance::Scope backdropScope("dock", "floating.backdrop_apply", diagnosticOwner, revision);
        // Keep an island's glass and its precomposed scene in a single
        // Composition target. Native DWM thumbnails need the input HWND
        // between the glass and the scene that decorates them.
        const bool presentOnBackdrop = host.container && !merged && !host.liveThumbnails.HasAttachedVisuals();
        if (!host.backdrop.ApplyStagedFrame(d2dDevice_.Get(), presentOnBackdrop))
        {
            std::wstring message = L"Floating Dock backdrop candidate failed: " + host.backdrop.LastError();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message.c_str(), DiagnosticLogLevel::Warning);
            host.backdropRecoveryPending = true;
            RecoverFloatingDockCompositionFailure(host, L"Backdrop candidate", E_FAIL, true);
            return false;
        }
    }
    if (!host.backdrop.CommitSrgbContent())
    {
        RecoverFloatingDockCompositionFailure(host, L"Precomposed content", E_FAIL, true);
        return false;
    }
    host.liveThumbnails.RetireAfterCommit(*dcompDevice_.Get());
    if (host.collectingMergedGlass && statusBar_)
        statusBar_->ApplyMergedDockIconGlass(host.monitor, d2dDevice_.Get(), host.mergedGlassIcons);
    if (recoveringBackdrop && host.backdrop.IsAvailable())
    {
        host.backdrop.SetVisible(IsWindowVisible(host.hwnd) != FALSE);
        ApplyFloatingDockLayerPolicy(host);
    }
    if (snowdesktop::performance::Enabled())
    {
        if (host.container)
        {
            const RECT base = host.container->GetBounds();
            const RECT visual = host.container->GetVisualPanelBounds(lastMousePoint_);
            const bool vertical = host.container->Position() == DockPosition::Left ||
                host.container->Position() == DockPosition::Right;
            snowdesktop::performance::Value("dock", "floating.panel_axis_scale", diagnosticOwner,
                vertical ? static_cast<double>(visual.bottom - visual.top) / std::max<LONG>(1, base.bottom - base.top)
                    : static_cast<double>(visual.right - visual.left) / std::max<LONG>(1, base.right - base.left), revision);
            const auto state = host.container->CapturePresentationState();
            const bool focused = !IsRectEmpty(&state.focusRect);
            const RECT focusedVisual = focused
                ? host.container->GetElementVisualRect(state.focusRect, lastMousePoint_)
                : RECT{};
            snowdesktop::performance::Value("dock", "floating.focus_active", diagnosticOwner,
                focused ? 1 : 0, revision);
            snowdesktop::performance::Value("dock", "floating.focus_scale", diagnosticOwner,
                focused ? static_cast<double>(focusedVisual.right - focusedVisual.left) /
                    std::max<LONG>(1, state.focusRect.right - state.focusRect.left) : 1.0, revision);
            snowdesktop::performance::Value("dock", "floating.pointer_x", diagnosticOwner,
                lastMousePoint_.x, revision);
            snowdesktop::performance::Value("dock", "floating.pointer_y", diagnosticOwner,
                lastMousePoint_.y, revision);
        }
        snowdesktop::performance::Value("dock", "floating.frame_ready", diagnosticOwner, 1, revision);
        snowdesktop::performance::Value("dock", "floating.topmost", diagnosticOwner,
            snowdesktop::popup_window_pair_z_order::IsTopmost(host.hwnd) ? 1 : 0, revision);
        snowdesktop::performance::Value("dock", "floating.visible", diagnosticOwner,
            IsWindowVisible(host.hwnd) ? 1 : 0, revision);
    }
    host.frameReady = true;
    host.compositionRenderRecoveryPending =
        false;
    SyncDockTitleTooltip();
    if (dockWindowTransition_ && dockWindowTransition_->GetPresentationWindow())
    {
        ApplyFloatingDockLayerPolicy(host);
        dockWindowTransition_->RefreshOcclusion();
    }
    return true;
}

void DesktopApp::PaintFloatingDockWindow(
    PersistentDockHost& host,
    HWND hwnd)
{
    RECT windowDamage{};
    const bool windowDirty = GetUpdateRect(hwnd, &windowDamage, FALSE) != FALSE;
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    if (!dc)
        return;
    const RECT widgetDamage = host.pendingWidgetDamage;
    const bool active = snowdesktop::floating_dock_rules::ShouldRenderFloatingDockFrame(host.active);
    const bool mayRender = active && (windowDirty || !IsRectEmpty(&widgetDamage));
    if (!active) host.pendingWidgetDamage = {};
    bool rendered = false;
    if (mayRender)
    {
        if (windowDirty) UnionRect(&windowDamage, &windowDamage, &paint.rcPaint);
        UnionRect(&host.paintDamage, &windowDamage, &widgetDamage);
        host.widgetContentPaint = !windowDirty && !IsRectEmpty(&widgetDamage) && !host.windowRegionPending;
        rendered = RenderFloatingDockCompositionFrame(host);
    }
    EndPaint(hwnd, &paint);
    if (mayRender && !rendered)
        InvalidateRect(hwnd, nullptr, FALSE);
}

namespace
{
bool IsWindowsSearchForeground(HWND foreground)
{
    DWORD process = 0;
    GetWindowThreadProcessId(foreground, &process);
    // Hit testing can run on every mouse move. Resolve each foreground
    // window's process image once, and check identity again when it changes.
    static thread_local HWND lastWindow = nullptr;
    static thread_local DWORD lastProcess = 0;
    static thread_local bool wasSearch = false;
    if (lastWindow == foreground && lastProcess == process) return wasSearch;

    lastWindow = foreground;
    lastProcess = process;
    const auto path = QueryDockProcessExecutablePath(process);
    const auto slash = path.find_last_of(L"\\/");
    const auto* name = path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1);
    wasSearch = _wcsicmp(name, L"SearchHost.exe") == 0 || _wcsicmp(name, L"SearchApp.exe") == 0;
    return wasSearch;
}

void SetDockMouseActivationAllowed(HWND hwnd, bool allowed)
{
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR updated = allowed ? style & ~WS_EX_NOACTIVATE : style | WS_EX_NOACTIVATE;
    if (updated != style) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, updated);
}
}

LRESULT DesktopApp::HandleFloatingDockMessage(
    PersistentDockHost& host,
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    // The control window dismisses all hosts once, outside the broadcast.
    if (msg == WM_DISPLAYCHANGE) return 0;
    if (!snowdesktop::private_pointer::MessageAllowed(hwnd, msg, wp, lp)) return 0;
    ObserveDesktopTouch(hwnd, msg, wp, lp);
    if (HandleDockTouch(hwnd, msg, wp, lp) || HandleDesktopTouchEdge(hwnd, msg, wp, lp)) return 0;
    const snowdesktop::UiImmediatePresentationScope immediatePresentation;
    if (host.active && host.explicitDismissAvailable && !IsRectEmpty(&host.explicitDismissRect) &&
        (msg == WM_NCHITTEST || msg == WM_MOUSEACTIVATE || msg == WM_LBUTTONDOWN) &&
        (!host.mergedPresentationActive || host.mergedPresentation.inputEnabled))
    {
        POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (msg == WM_MOUSEACTIVATE) snowdesktop::private_pointer::CursorPosition(&screen);
        else if (msg != WM_NCHITTEST) ClientToScreen(hwnd, &screen);
        POINT point = screen;
        if (hwnd_) ScreenToClient(hwnd_, &point);
        else { point.x -= virtualLeft_; point.y -= virtualTop_; }
        if (snowdesktop::floating_dock_rules::IsPointOnExplicitDismiss(host.explicitDismissRect, point))
        {
            SetDockMouseActivationAllowed(hwnd, false);
            if (msg == WM_NCHITTEST) return HTCLIENT;
            if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            floatingDockEdgeSwipeDetector_.SuppressUntilEdgeLeave();
            CloseFloatingDock(host, FloatingDockCloseFocusPolicy::PreserveCurrent);
            return 0;
        }
    }
    if ((msg == WM_MOUSEACTIVATE || msg == WM_NCHITTEST ||
            (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_CONTEXTMENU ||
            msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR) &&
        FullscreenBlocksDockReveal(DockRevealSource::AssociatedSurface, host.monitor))
    {
        if (msg == WM_MOUSEACTIVATE || msg == WM_NCHITTEST) SetDockMouseActivationAllowed(hwnd, false);
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        return 0;
    }
    struct NativeMenuPresentationScope final
    {
        DesktopApp& app;
        ~NativeMenuPresentationScope()
        {
            app.FlushNativeMenuPresentation();
        }
    } nativeMenuPresentationScope{ *this };

    auto desktopPoint = [&]() {
        return FloatingDockClientToDesktop(
            host,
            POINT{ GET_X_LPARAM(lp),
                GET_Y_LPARAM(lp) });
    };
    auto desktopLParam = [&]() {
        const POINT point = desktopPoint();
        return MAKELPARAM(point.x, point.y);
    };
    const auto screenToDesktop = [&](POINT point) {
        if (!hwnd_ || !ScreenToClient(hwnd_, &point))
        {
            point.x -= virtualLeft_;
            point.y -= virtualTop_;
        }
        return point;
    };
    const auto hitsBackgroundTask = [&](POINT point) {
        auto* dock = host.container;
        if (!host.active || !dock || snowdesktop::private_pointer::Active() ||
            (host.mergedPresentationActive && !host.mergedPresentation.inputEnabled) ||
            dragSession_.HasContext() || dragDropController_.IsTransportActive() ||
            !dock->ContainsInteractivePoint(point) || IsPointOccludedByOpenPopup(point) ||
            dock->IsWindowsButtonPoint(point) || dock->IsSearchPoint(point) ||
            dock->WidgetAtPoint(point) || dock->WindowTitleAtPoint(point)) return false;

        if (const auto* item = dock->EntryAtPoint(point))
        {
            const auto index = item->GetEntryIndex();
            return index < dockEntries_.size() && dockEntries_[index].type == DockEntryType::DesktopItem &&
                GetDockWindowVisualState(FindItemIndexByKey(dockEntries_[index].reference)) == DockWindowVisualState::Running;
        }
        if (const auto* item = dock->RunningItemAtPoint(point))
        {
            const auto index = item->GetRunningIndex();
            if (index >= dockUnpinnedRunningApps_.size()) return false;
            const HWND target = dock->RunningWindowForMonitor(dockUnpinnedRunningApps_[index]);
            return target && IsWindowVisible(target) && !IsIconic(target);
        }
        if (const auto* item = dock->FrequentItemAtPoint(point))
            return GetDockWindowVisualState(item->GetItemIndex()) == DockWindowVisualState::Running;
        return false;
    };
    auto latestDesktopPointer = [&]() {
        const bool nativeDragActive =
            snowdesktop::drag_input_rules::IsNativeDragActive(
                dragSession_.IsActive(),
                dragDropController_.IsTransportActive());
        const bool primaryButtonDown =
            nativeDragActive &&
            (snowdesktop::private_pointer::AsyncKeyState(PointerGestureVirtualKey()) & 0x8000) != 0;
        POINT point{};
        if (snowdesktop::drag_input_rules::
                ShouldSampleFloatingWindowPointer(
                    nativeDragActive, primaryButtonDown) &&
            snowdesktop::private_pointer::CursorPosition(&point) &&
            hwnd_ && IsWindow(hwnd_) &&
            ScreenToClient(hwnd_, &point))
        {
            return point;
        }
        return desktopPoint();
    };

    if (host.mergedPresentationActive && !host.mergedPresentation.inputEnabled &&
        ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_CONTEXTMENU ||
            msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR ||
            msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP || msg == WM_SYSCHAR)) return 0;
    switch (msg)
    {
    case WM_KEYDOWN:
        if (wp == VK_RETURN && !(lp & (1LL << 30)) && host.active &&
            !barWidgetPointer_.dragging && !dragSession_.HasContext())
        {
            // Keyboard lParam contains scan codes, not Dock client coordinates.
            POINT screen{};
            if (snowdesktop::private_pointer::CursorPosition(&screen))
            {
                const POINT point = screenToDesktop(screen);
                auto* dock = host.container;
                if (dock && dock == GetDockContainerAtPoint(point) && dock->WidgetAtPoint(point) &&
                    RouteDockBarWidgetPointer(hwnd, msg, wp, point)) return 0;
            }
        }
        break;
    case WM_WINDOWPOSCHANGED:
        if (lp && IsWindowVisible(hwnd))
        {
            const UINT flags = reinterpret_cast<const WINDOWPOS*>(lp)->flags;
            if (((flags & SWP_SHOWWINDOW) || !(flags & SWP_NOZORDER)) &&
                (host.ShouldKeepReservedFloatingLayer() ||
                    (host.presentationMerged && statusBar_ && statusBar_->RegisteredAppBarWindow(host.monitor))))
                ScheduleReservedLayerCheck();
        }
        if ((host.topmostLayerExpected || host.promoted) &&
            !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST))
        {
            // ApplyFloatingDockLayerPolicy checks the result of its own
            // transaction. Defer external demotions to the existing retry.
            if (host.topmostLayerExpected && !dockWindowTransitionLayerUpdateActive_)
                host.desktopLayerRestorePending = true;
            if (host.promoted)
                snowdesktop::dock_input_diagnostics::RecordLayer(L"observed-low-while-promoted", hwnd, host.promoted);
        }
        break;
    case WM_WINDOWPOSCHANGING:
        if (lp)
            PreserveModernMenuHostZOrder(
                hwnd, *reinterpret_cast<WINDOWPOS*>(lp));
        break;
    case WM_POINTERACTIVATE:
        return PA_NOACTIVATE;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_CLICKACTIVE && !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE))
        {
            SetDockMouseActivationAllowed(hwnd, false);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock,
                L"Dock accepted native mouse activation from Windows Search", DiagnosticLogLevel::Debug);
        }
        break;
    case WM_MOUSEACTIVATE:
    {
        const bool armed = !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE);
        const UINT press = HIWORD(lp);
        const HWND foreground = armed ? GetForegroundWindow() : nullptr;
        POINT screen{};
        // User32 may already have cleared the old foreground while it is
        // delivering WM_MOUSEACTIVATE for the qualified hit.
        if (armed && (press == WM_LBUTTONDOWN || press == WM_LBUTTONDBLCLK) &&
            (!foreground || IsWindowsSearchForeground(foreground)) &&
            !((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_MENU) |
               GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) &&
            GetCursorPos(&screen) && hitsBackgroundTask(screenToDesktop(screen)))
            return MA_ACTIVATE;
        if (armed) SetDockMouseActivationAllowed(hwnd, false);
        return MA_NOACTIVATE;
    }
    case WM_NCHITTEST:
    {
        const POINT point = screenToDesktop({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        const bool hit = host.active && (!host.mergedPresentationActive || host.mergedPresentation.inputEnabled) &&
            (host.presentedFootprint.ContainsPoint(point) || PtInRect(&host.popupRect, point));
        const HWND foreground = hit ? GetForegroundWindow() : nullptr;
        const bool awaitingActivation = !foreground && !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE);
        SetDockMouseActivationAllowed(hwnd, hit &&
            (awaitingActivation || (foreground && IsWindowsSearchForeground(foreground))) && hitsBackgroundTask(point));
        return hit ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintFloatingDockWindow(host, hwnd);
        return 0;
    case WM_MOUSEMOVE:
    {
        if (!snowdesktop::touch_input::CanHover() && !snowdesktop::private_pointer::Active() &&
            !(wp & (MK_LBUTTON | MK_RBUTTON)) && barWidgetPointer_.window != hwnd) return 0;
        snowdesktop::performance::Scope pointerScope("dock.input", "mouse.move");
        POINT livePointer{};
        const bool cursorKnown = snowdesktop::private_pointer::CursorPosition(&livePointer) != FALSE;
        if (cursorKnown)
            snowdesktop::desktop_hover_rules::ObserveRetainedDockLeavePointer(
                host.retainedLeaveTracking, livePointer.x, livePointer.y);
        constexpr WPARAM buttons = MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2;
        if (!(wp & buttons) && cursorKnown && host.promoted && !host.promotionInputPointerRetryUsed &&
            host.promotionInputCapabilityMissing == true && snowdesktop::private_pointer::WindowAtPoint(livePointer) == hwnd)
        {
            auto* identity = &host;
            RefreshFloatingDockPromotionInput(host, false, true);
            // Activation and immediate presentation can dispatch native work.
            if (FindPersistentDockHost(hwnd) != identity || !identity->active) return 0;
        }
        SelectPersistentDockHost(&host);
        floatingDockHoverHandoffPending_ = false;
        floatingDockHoverHandoffRect_ = {};
        TRACKMOUSEEVENT tracking{ sizeof(tracking) };
        tracking.dwFlags = TME_LEAVE;
        tracking.hwndTrack = hwnd;
        snowdesktop::private_pointer::TrackLeave(&tracking);
        handlingFloatingDockInput_ = true;
        handlingPersistentDockHost_ = &host;
        bool dragPreviewSynced = false;
        bool pointerUpdated;
        {
            snowdesktop::performance::Scope routeScope("dock.input", "mouse.route");
            pointerUpdated = OnNativeMouseMoveAt(
                wp, latestDesktopPointer(), &dragPreviewSynced);
        }
        handlingFloatingDockInput_ = false;
        handlingPersistentDockHost_ = nullptr;
        if (!pointerUpdated) return 0;
        // The pointer presenter refreshes both region and pixels at its
        // deadline. An invalidation here would bypass that limit and feed
        // stationary region-generated moves back into WM_PAINT.
        snowdesktop::performance::Scope presentScope("dock.input", "mouse.present");
        PresentPointerInteractionFrame(dragPreviewSynced);
        return 0;
    }
    case WM_MOUSELEAVE:
    {
        SetDockMouseActivationAllowed(hwnd, false);
        snowdesktop::performance::Scope leaveScope("dock.input", "mouse.leave");
        // Hiding the floating HWND generates a synthetic leave before the
        // desktop HWND receives its hand-off move. Dynamic title/rounded HRGN
        // updates can also post a stale leave while User32 still resolves the
        // pointer to the content/backdrop pair. Retain that sample without
        // replaying input or painting: region changes during presentation can
        // otherwise create a posted-message loop.
        if (floatingDockHoverHandoffPending_ &&
            !host.active)
        {
            if (rightButtonDownDockHost_ == &host)
                rightButtonDownDockHost_ = nullptr;
            floatingDockHoverHandoffPending_ = false;
            floatingDockHoverHandoffRect_ = {};
            return 0;
        }
        if (floatingDockHoverHandoffPending_)
        {
            floatingDockHoverHandoffPending_ = false;
            floatingDockHoverHandoffRect_ = {};
        }
        POINT cursorScreen{};
        if (snowdesktop::private_pointer::CursorPosition(&cursorScreen))
        {
            const HWND hitWindow = snowdesktop::private_pointer::WindowAtPoint(cursorScreen);
            POINT desktopCursor = cursorScreen;
            const bool dockPointKnown = hwnd_ && ScreenToClient(hwnd_, &desktopCursor);
            const bool pointerInDockInput = dockPointKnown &&
                (host.presentedFootprint.ContainsPoint(desktopCursor) || PtInRect(&host.popupRect, desktopCursor));
            const bool pointerOnBaseDesktopDockSurface =
                pointerInDockInput && hitWindow == hwnd_ && ShouldShowPersistentDockHost(host);
            if (snowdesktop::desktop_hover_rules::RetainDockSurfaceMouseLeave(
                    pointerInDockInput && hitWindow == hwnd,
                    pointerInDockInput && host.backdrop.IsBackdropWindow(hitWindow),
                    pointerOnBaseDesktopDockSurface,
                    [this, hwnd, &host, cursorScreen](bool trackDockContent) {
                        if (!snowdesktop::desktop_hover_rules::TryRearmRetainedDockLeave(
                                host.retainedLeaveTracking, trackDockContent,
                                cursorScreen.x, cursorScreen.y)) return;
                        // A native hit can belong to the window's nonclient
                        // edge. TME_LEAVE tracks the client area only.
                        const HWND target = trackDockContent ? hwnd : hwnd_;
                        POINT clientPointer = cursorScreen;
                        RECT clientRect{};
                        if (!ScreenToClient(target, &clientPointer) ||
                            !GetClientRect(target, &clientRect) ||
                            !PtInRect(&clientRect, clientPointer)) return;
                        TRACKMOUSEEVENT tracking{ sizeof(tracking) };
                        tracking.dwFlags = TME_LEAVE;
                        tracking.hwndTrack = target;
                        snowdesktop::private_pointer::TrackLeave(&tracking);
                    }))
            {
                snowdesktop::dock_taskbar_diagnostics::Record(
                    pointerOnBaseDesktopDockSurface
                        ? L"Dock mouse-leave retained on desktop Dock surface"
                        : hitWindow == hwnd
                        ? L"Dock mouse-leave retained on content"
                        : L"Dock mouse-leave retained on backdrop",
                    hitWindow);
                return 0;
            }
            // The gaps between protruding icons are transparent to input.
            // Give the next native move a chance to cross that gap without
            // restarting the zoom. The Dock pointer timer clears a real exit.
            if (!pointerInDockInput && dockPointKnown && host.container &&
                floatingDockHoverTargetOwner_ == host.container &&
                PtInRect(&host.dockRect, desktopCursor) &&
                floatingDockEdgeSwipeHwnd_ && !snowdesktop::private_pointer::Active() &&
                snowdesktop::touch_input::CanHover() && !mouseDown_ &&
                !snowdesktop::private_pointer::Capture())
                return 0;
            snowdesktop::dock_taskbar_diagnostics::Record(
                L"Dock mouse-leave outside interactive surface", hitWindow);
        }
        if (rightButtonDownDockHost_ == &host)
            rightButtonDownDockHost_ = nullptr;
        RouteBarWidgetPointer(hwnd, WM_MOUSELEAVE, 0, {}, {}, {});
        OnMouseLeave();
        return 0;
    }
    case WM_LBUTTONDOWN:
    {
        snowdesktop::performance::Scope clickScope("dock.input", "button.down");
        POINT screenPoint{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(hwnd, &screenPoint);
        if (DismissMergedDockBackground(host, desktopPoint(), screenPoint)) return 0;
        // Empty Dock surfaces keep the current foreground. Dismiss any
        // modern context menu explicitly before routing the press.
        DismissActiveContextMenuForPopupTransition();
        SelectPersistentDockHost(&host);
        handlingFloatingDockInput_ = true;
        handlingPersistentDockHost_ = &host;
        OnLeftButtonDown(wp, desktopLParam());
        handlingFloatingDockInput_ = false;
        handlingPersistentDockHost_ = nullptr;
        InvalidateFloatingDockWindow(host, true);
        return 0;
    }
    case WM_LBUTTONUP:
    {
        snowdesktop::performance::Scope clickScope("dock.input", "button.up");
        SelectPersistentDockHost(&host);
        const POINT point = desktopPoint();
        bool promotionPresented = false;
        {
            std::optional<PersistentDockHost::PopupReleasePresentation> presentation;
            if (host.active && host.frameReady && IsWindowVisible(hwnd) &&
                host.container && dockPressedContainer_ == host.container &&
                dockPressedEntry_ < dockEntries_.size() &&
                !GetOpenPopupWidget() && !HasActiveContextMenuSession() &&
                !dragSession_.HasContext() && !dragDropController_.IsTransportActive())
            {
                const auto* releasedEntry = host.container->EntryAtPoint(point);
                const auto& pressed = dockEntries_[dockPressedEntry_];
                if (releasedEntry && releasedEntry->GetEntryIndex() == dockPressedEntry_ &&
                    (IsLogicalDockEntryType(pressed.type) || IsFolderDockEntry(pressed)))
                {
                    // Gather the popup's Dock damage until the promotion frame
                    // or the release-tail layout presents it.
                    presentation.emplace(host);
                }
            }
            handlingFloatingDockInput_ = true;
            handlingPersistentDockHost_ = &host;
            OnLeftButtonUpAt(wp, point);
            if (!snowdesktop::touch_input::CanHover()) OnMouseLeave();
            handlingFloatingDockInput_ = false;
            handlingPersistentDockHost_ = nullptr;
            promotionPresented = presentation && presentation->promotionPresented;
        }
        UpdateFloatingDockWindowBounds(host, true, false, !promotionPresented);
        return 0;
    }
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        SetDockMouseActivationAllowed(hwnd, false);
        if (RouteDockBarWidgetPointer(hwnd, msg, wp, desktopPoint())) return 0;
        if (msg == WM_CANCELMODE) CancelRenameClick();
        if (snowdesktop::floating_popup_rules::ShouldCancelPointerPressForHostMessage(
                msg == WM_CANCELMODE, hwnd, snowdesktop::private_pointer::Capture(),
                IsOwnedPointerCaptureWindow(snowdesktop::private_pointer::Capture()),
                IsOwnedPointerCaptureWindow(reinterpret_cast<HWND>(lp))))
        {
            if (rightButtonDownDockHost_ == &host)
                rightButtonDownDockHost_ = nullptr;
            if (CanCancelPointerPressAfterCaptureLoss())
            {
                CancelPointerPressWithoutCaptureRelease();
            }
            if (msg == WM_CANCELMODE && snowdesktop::private_pointer::Capture() == hwnd)
                ReleaseCapturePreservingPointerState();
        }
        return 0;
    case WM_LBUTTONDBLCLK:
    {
        const snowdesktop::private_pointer::ForwardScope forward(hwnd_, msg);
        SelectPersistentDockHost(&host);
        handlingFloatingDockInput_ = true;
        handlingPersistentDockHost_ = &host;
        const LRESULT result = HandleMessage(
            hwnd_, msg, wp, desktopLParam());
        handlingFloatingDockInput_ = false;
        handlingPersistentDockHost_ = nullptr;
        InvalidateFloatingDockWindow(host, true);
        return result;
    }
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
        SelectPersistentDockHost(&host);
        if (RouteDockBarWidgetPointer(hwnd, WM_MBUTTONDOWN, wp, desktopPoint())) return 0;
        OnMiddleButtonDown(wp, desktopLParam());
        return 0;
    case WM_MBUTTONUP:
        SelectPersistentDockHost(&host);
        if (RouteDockBarWidgetPointer(hwnd, msg, wp, desktopPoint())) return 0;
        OnMiddleButtonUpAt(wp, desktopPoint());
        return 0;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        SelectPersistentDockHost(&host);
        OnRightButtonDown(&host, desktopPoint());
        return 0;
    case WM_RBUTTONUP:
        SelectPersistentDockHost(&host);
        handlingPersistentDockHost_ = &host;
        OnRightButtonUp(desktopLParam());
        handlingPersistentDockHost_ = nullptr;
        InvalidateFloatingDockWindow(host, true);
        return 0;
    case WM_CONTEXTMENU:
        if (!snowdesktop::touch_input::CanHover() && lp != -1 && !HasActiveContextMenuSession())
        {
            POINT point = snowdesktop::touch_input::ScreenPoint(lp);
            if (hwnd_ && ScreenToClient(hwnd_, &point))
            {
                SelectPersistentDockHost(&host);
                OnRightButtonUp(MAKELPARAM(point.x, point.y));
            }
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        SelectPersistentDockHost(&host);
        handlingFloatingDockInput_ = true;
        handlingPersistentDockHost_ = &host;
        OnMouseWheel(wp, lp);
        handlingFloatingDockInput_ = false;
        handlingPersistentDockHost_ = nullptr;
        UpdateFloatingDockWindowBounds(host);
        return 0;
    case WM_DPICHANGED:
        // Dock geometry is also already expressed in physical desktop pixels.
        // A cross-monitor handoff changes the reusable HWND's DPI but must not
        // turn that ordinary move into a Dock close.
        InvalidateFloatingDockWindow(host, false);
        return 0;
    case WM_CLOSE:
        CloseFloatingDock(host);
        return 0;
    case WM_DESTROY:
        if (rightButtonDownDockHost_ == &host)
            rightButtonDownDockHost_ = nullptr;
        host.hwnd = nullptr;
        if (floatingDockHost_ == &host)
            SelectPersistentDockHost(nullptr);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
