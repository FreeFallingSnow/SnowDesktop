#include "app/app.h"
#include "app/lifecycle/startup_diagnostics.h"
#include "app/render/desktop_highlight_tiles.h"
#include "common/utils.h"
#include "diagnostics/diagnostic_log.h"
#include "app/render/desktop_backdrop_update_rules.h"
#include "widget/view/widget_accessibility_provider.h"
#include "diagnostics/performance_trace.h"
#include "dock/dock_appbar.h"

// Desktop composition paint transaction.

namespace highlight_tiles = snowdesktop::desktop_highlight_tiles;
namespace startup = snowdesktop::startup_diagnostics;

HRESULT DesktopApp::RenderDesktopOutputScene(
    bool foreground, const RECT* updateRect,
    const std::function<void(ID2D1DeviceContext*)>& draw)
{
    const auto generation = desktopOutputGeneration_;
    if (desktopOutputCompositions_.empty() || !d2dDevice_) return E_UNEXPECTED;

    const auto layer = [foreground](auto& output) -> auto& {
        return foreground ? output.foreground : output.background;
    };
    const bool initializing = std::any_of(
        desktopOutputCompositions_.begin(), desktopOutputCompositions_.end(),
        [&](const auto& output) { return !layer(output).initialized; });
    const bool full = initializing || !updateRect;
    const RECT update = full ? desktopOutputClientBounds_ : *updateRect;
    struct OutputPaint
    {
        RECT bounds;
        RECT dirty;
    };
    std::vector<OutputPaint> paints;
    paints.reserve(desktopOutputCompositions_.size());
    for (const auto& output : desktopOutputCompositions_)
    {
        RECT dirty = output.bounds;
        if (!full && !IntersectRect(&dirty, &output.bounds, &update)) continue;
        paints.push_back({output.bounds, dirty});
    }
    if (paints.empty()) return S_OK;

    if (!desktopSceneRecorder_)
    {
        const auto device = d2dDevice_;
        ComPtr<ID2D1DeviceContext> recorder;
        const HRESULT hr = device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &recorder);
        if (FAILED(hr)) return hr;
        if (generation != desktopOutputGeneration_) return E_ABORT;
        desktopSceneRecorder_ = std::move(recorder);
    }

    // Keep the recording context alive across a reentrant output reset.
    // Close the single desktop-coordinate command list before tile replay.
    const auto context = desktopSceneRecorder_;
    ComPtr<ID2D1CommandList> scene;
    HRESULT hr = context->CreateCommandList(&scene);
    if (FAILED(hr)) return hr;
    if (generation != desktopOutputGeneration_) return E_ABORT;

    context->SetTarget(scene.Get());
    context->BeginDraw();
    context->SetDpi(96.0f, 96.0f);
    context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    context->SetTransform(D2D1::Matrix3x2F::Identity());
    context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    const auto finishRecording = [&] {
        const HRESULT result = context->EndDraw();
        context->SetTarget(nullptr);
        drawing_.Reset();
        return result;
    };
    try
    {
        draw(context.Get());
    }
    catch (...)
    {
        (void)finishRecording();
        throw;
    }
    hr = finishRecording();
    if (FAILED(hr)) return hr;
    hr = scene->Close();
    if (FAILED(hr)) return hr;
    if (generation != desktopOutputGeneration_) return E_ABORT;

    auto& tiles = foreground ? foregroundSrgbTiles_ : desktopSrgbTiles_;
    // Tile publication can call into the compositor. Keep its working list
    // valid if a Windows callback clears the live tile list mid-transaction.
    auto nextTiles = tiles;
    std::vector<DesktopSrgbTile> candidates;
    struct PendingTiles
    {
        DesktopBackdropCompositor& compositor;
        const std::vector<DesktopSrgbTile>& retained;
        const std::vector<DesktopSrgbTile>& candidates;
        bool published = false;
        ~PendingTiles()
        {
            if (published) return;
            for (const auto& candidate : candidates)
                if (std::none_of(retained.begin(), retained.end(),
                        [&](const auto& previous) { return previous.key == candidate.key; }))
                    compositor.RemoveSrgbContent(candidate.key);
        }
    } pending{desktopBackdropCompositor_, tiles, candidates};
    for (const auto& [bounds, dirty] : paints)
    {
        const bool staged = highlight_tiles::Stage(desktopBackdropCompositor_, hwnd_, context.Get(),
            scene.Get(), bounds, dirty, {dirty.left, dirty.top}, nextTiles, nextDesktopSrgbKey_, candidates);
        if (generation != desktopOutputGeneration_) return E_ABORT;
        if (!staged) return E_FAIL;
        snowdesktop::performance::Value("desktop",
            foreground ? "output_foreground_dirty_pixels" : "output_background_dirty_pixels", {},
            static_cast<double>(dirty.right - dirty.left) * (dirty.bottom - dirty.top));
    }
    highlight_tiles::Publish(desktopBackdropCompositor_, update, full, candidates, nextTiles);
    if (generation != desktopOutputGeneration_) return E_ABORT;
    tiles = std::move(nextTiles);
    if (initializing)
        for (auto& output : desktopOutputCompositions_) layer(output).initialized = true;
    pending.published = true;
    return S_OK;
}

bool DesktopApp::OnPaint(const RECT* updateRect)
{
    TraceDesktopPresentation(L"paint-enter", S_OK, updateRect);
    // Shell enumeration and COM initialization can pump WM_PAINT before the
    // model and widget engine are complete. One prepared first frame replaces
    // those partial bootstrap frames; runtime paints keep their normal path.
    if (graphicsDeviceRecovery_.Pending())
        return false;
    if (!startupInitializationComplete_)
        return false;
    if (widgetGroupTransition_.ShouldDeferPaint())
        return false; // The dispatch boundary invalidates and paints the final model.
    snowdesktop::performance::Scope performanceScope("desktop", "paint");
    if (updateRect)
        snowdesktop::performance::Value("desktop", "dirty_pixels", {},
            static_cast<double>(std::max(0L, updateRect->right - updateRect->left)) *
            std::max(0L, updateRect->bottom - updateRect->top));
    RecordShellHoverTrace(ShellHoverTraceEvent::PaintBegin);
    // COM calls made while resolving glass wallpaper sources may dispatch a
    // nested WM_PAINT on this same UI thread. D2D/DComp drawing is not
    // re-entrant, so defer that invalidation until the active frame ends.
    if (compositionPaintInProgress_)
    {
        if (hwnd_ && IsWindow(hwnd_))
            InvalidateRect(hwnd_, updateRect, FALSE);
        return false;
    }
    if (desktopWidgetCompositionFailurePending_)
    {
        desktopWidgetCompositionFailurePending_ = false;
        RecoverCompositionRenderFailure(
            L"Desktop widget composition", E_FAIL);
        return false;
    }
    compositionPaintInProgress_ = true;
    struct PaintScope final
    {
        DesktopApp& app;
        ~PaintScope() { app.FinishDesktopCompositionPaint(); }
    } paintScope{ *this };

    HRESULT hr = startup::Call(L"Paint.PrepareOutputs", [&] {
        return EnsureDesktopOutputComposition();
    });
    if (FAILED(hr))
    {
        RecoverCompositionRenderFailure(
            L"EnsureDesktopOutputComposition", hr);
        return false;
    }
    PruneDesktopWidgetCompositions();

    RECT clientRect{};
    GetClientRect(hwnd_, &clientRect);
    RECT clippedUpdate{};
    const RECT* dcompUpdate = nullptr;
    if (hr != S_FALSE && updateRect &&
        IntersectRect(&clippedUpdate, updateRect, &clientRect) &&
        !IsRectEmpty(&clippedUpdate))
    {
        dcompUpdate = &clippedUpdate;
    }

    const bool widgetPreviewActive =
        widgetAction_ == WidgetAction::Move ||
        widgetAction_ == WidgetAction::Resize;
    const bool desktopMarqueeActive =
        marqueeActive_ &&
        !marqueeDockFolderPopup_ &&
        marqueeWidgetIndex_ >= widgets_.size();
    const bool forceCompleteGlassCollection =
        desktopBackdropFullCollectionPending_;
    snowdesktop::performance::Value("desktop", "backdrop_full_requested_for_paint", {},
        forceCompleteGlassCollection ? 1.0 : 0.0);
    const bool completeGlassCollection =
        snowdesktop::desktop_backdrop_update_rules::
            ShouldCollectAllPanels(
                forceCompleteGlassCollection,
                dragSession_.IsActive(),
                widgetPreviewActive,
                desktopMarqueeActive,
                dcompUpdate,
                clientRect);
    bool backdropFrameStarted = false;
    const auto beginBackdropFrame = [&] {
        desktopBackdropCompositor_.BeginFrame(completeGlassCollection, dcompUpdate ? dcompUpdate : &clientRect);
        backdropFrameStarted = true;
        if (widgetPreviewActive && mouseDownWidgetIndex_ < widgets_.size() && !luaStackMemberDrag_.Armed())
        {
            desktopBackdropCompositor_.RemovePanel(
                GetStandaloneWidgetFrameRect(
                    widgets_[mouseDownWidgetIndex_]));
        }
    };
    hr = startup::Call(L"Paint.Background", [&] {
        return RenderDesktopOutputScene(false, dcompUpdate, [&](ID2D1DeviceContext* context) {
            // A surface or command-list setup failure must leave the old glass in place.
            beginBackdropFrame();
            RenderFrame(context, forceCompleteGlassCollection ? nullptr : dcompUpdate, desktopIconsHidden_);
        });
    });
    if (FAILED(hr))
    {
        if (backdropFrameStarted) desktopBackdropCompositor_.CancelFrame();
        RecoverCompositionRenderFailure(L"Desktop output background", hr,
            CompositionRecoveryScope::DesktopOutputs);
        return false;
    }
    // A dirty rectangle in a gap between physical outputs does not invoke the draw callback.
    if (!backdropFrameStarted) beginBackdropFrame();

    if (!startup::Call(L"Paint.WidgetSurfaces", [&] { return FlushPendingDesktopWidgetComposition(true); }) ||
        desktopWidgetCompositionFailurePending_)
    {
        desktopWidgetCompositionFailurePending_ = false;
        RecoverCompositionRenderFailure(
            L"Desktop widget composition", E_FAIL);
        return false;
    }

    if (!startup::Call(L"Paint.Foreground", [&] {
            return RenderDesktopForegroundComposition(
                forceCompleteGlassCollection ? nullptr : dcompUpdate, desktopIconsHidden_);
        }))
    {
        RecoverCompositionRenderFailure(
            L"Desktop foreground composition", E_FAIL);
        return false;
    }

    startup::Scope backdrop(L"Paint.BackdropFinalize");
    KeepDesktopWidgetBackdropPanels();
    std::vector<RECT> dockBackdropFrames;
    if (generalSettings_.dockEnabled && dockSettings_.blurReservedSpace && dockAppBars_)
    {
        for (const auto& [monitor, state] : observedMonitorWindows_)
        {
            if (!state.maximized || !dockSettings_.UsesReservedSpaceBackdrop(BarRoleForMonitor(monitor)))
                continue;
            auto area = dockAppBars_->ApprovedArea(monitor);
            if (!area) continue;
            OffsetRect(&*area, -virtualLeft_, -virtualTop_);
            RECT clipped{};
            if (IntersectRect(&clipped, &*area, &clientRect))
                dockBackdropFrames.push_back(clipped);
        }
    }
    constexpr float kDockReservedSpaceBlur = 5.0f;
    desktopBackdropCompositor_.SetBackgroundPanels(dockBackdropFrames, kDockReservedSpaceBlur);
    desktopBackdropCompositor_.EndFrame(false);
    backdrop.Finish();
    if (forceCompleteGlassCollection)
        desktopBackdropFullCollectionPending_ = false;
    if (!nativeGlassPanelReadyLogged_ &&
        desktopBackdropCompositor_.IsAvailable() &&
        desktopBackdropCompositor_.PanelCount() > 0)
    {
        std::wstring message =
            L"Native desktop CompositionBackdropBrush active, panels=";
        message += std::to_wstring(
            desktopBackdropCompositor_.PanelCount());
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message.c_str());
        nativeGlassPanelReadyLogged_ = true;
    }

    if (!FlushPendingWidgetMarqueeComposition())
    {
        RecoverCompositionRenderFailure(
            L"Widget marquee composition", E_FAIL);
        return false;
    }
    if (!SyncWidgetMarqueeCompositionVisibility())
    {
        RecoverCompositionRenderFailure(
            L"Widget marquee visibility", E_FAIL);
        return false;
    }

    if (!CommitCompositionAnimationFrame())
    {
        RecoverCompositionRenderFailure(
            L"Queue Paint Commit", E_FAIL);
        return false;
    }
    // The floating popup can commit the shared backdrop controller when its
    // bounds change. Submit the completed desktop pair before touching it.
    if (!FlushPendingCompositionCommit())
        return false;
    compositionRenderRecoveryPending_ = false;
    // Publish interaction state when the prepared desktop becomes visible.
    if (!desktopStartupPresentationPending_ && !ExplorerRecoveryActive())
    {
        if (widgetAccessibilityProvider_)
            widgetAccessibilityProvider_->RefreshEvents();
        UpdateFloatingPopupWindowBounds(false);
        SyncDockTitleTooltip();
        SyncPageNavHotEdgeTooltip();
        SyncLuaWidgetTooltip();
    }
    if (desktopIconsHidden_) ResetPageNotify();
    RecordShellHoverTrace(ShellHoverTraceEvent::PaintEnd);
    TraceDesktopPresentation(L"paint-queued", S_OK, updateRect);
    return true;
}
