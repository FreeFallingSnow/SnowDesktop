#include "app/app.h"
#include "app/widgets/native_widget_layer.h"
#include "common/utils.h"
#include "core/desktop.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_transition.h"
#include "common/utils.h"
#include "app/dock/persistent_dock_host.h"
#include "drag_drop/drag_visual_rules.h"
#include "system/tray/tray_service.h"
#include "ui/input/private_pointer.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "widgets/group_tab_drag_preview.h"
#include "ui/render/placement_preview.h"
#include <dwmapi.h>
#include <cwchar>
#include <iterator>

// Compact top-level DComp surface used only for the custom drag ghost. The
// desktop, floating Dock and popup surfaces keep rendering drop guidance, but
// no longer submit a second copy of the dragged item on every pointer move.

namespace
{
bool IsDesktopRootWindow(HWND window, HWND desktopRoot)
{
    if (!window) return false;
    if (window == GetDesktopWindow() || (desktopRoot && window == desktopRoot)) return true;
    wchar_t className[64]{};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    return _wcsicmp(className, L"Progman") == 0 || _wcsicmp(className, L"WorkerW") == 0 ||
        _wcsicmp(className, L"#32769") == 0 || _wcsicmp(className, L"SHELLDLL_DefView") == 0 ||
        _wcsicmp(className, L"SysListView32") == 0;
}

HWND DesktopRootTopLevel(const DesktopWindows& windows)
{
    const HWND host = windows.host && IsWindow(windows.host) ? windows.host : FindDesktopWindows().host;
    return host && IsWindow(host) ? GetAncestor(host, GA_ROOT) : nullptr;
}

bool IsOtherProcessApplicationWindow(HWND window)
{
    if (!window || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window) ||
        GetAncestor(window, GA_ROOT) != window)
        return false;
    if (IsDesktopRootWindow(window, nullptr)) return false;
    DWORD process = 0;
    if (!GetWindowThreadProcessId(window, &process) || !process || process == GetCurrentProcessId())
        return false;
    if ((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    return true;
}
}

bool DesktopApp::NativeLandingPreviewActive() const
{
    return !IsRectEmpty(&nativeWidgetDropPreview_) && dragPreviewItemIndices_.empty() &&
        !fileDropDrag_.dragging && !trayDragPreview_;
}

HWND DesktopApp::LowestDesktopBandApplicationWindow() const
{
    const HWND desktopRoot = DesktopRootTopLevel(desktopWindows_);
    HWND lowest = nullptr;
    for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT))
    {
        if (IsDesktopRootWindow(window, desktopRoot)) break;
        if (!IsOtherProcessApplicationWindow(window)) continue;
        if ((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) continue;
        RECT bounds{};
        if (!GetWindowRect(window, &bounds) || IsRectEmpty(&bounds)) continue;
        lowest = window;
    }
    return lowest;
}

bool DesktopApp::IsOtherApplicationAtPoint(POINT screenPoint) const
{
    const HWND desktopRoot = DesktopRootTopLevel(desktopWindows_);
    for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT))
    {
        if (IsDesktopRootWindow(window, desktopRoot)) break;
        if (!IsOtherProcessApplicationWindow(window)) continue;
        RECT bounds{};
        if (GetWindowRect(window, &bounds) && PtInRect(&bounds, screenPoint)) return true;
    }
    return false;
}

bool DesktopApp::CreateDragPreviewWindow()
{
    if (dragPreviewHwnd_ && IsWindow(dragPreviewHwnd_))
        return true;

    dragPreviewHwnd_ = CreateWindowExW(
        snowdesktop::drag_visual_rules::kPreviewWindowExStyle,
        kDragPreviewWindowClassName,
        L"SnowDesktop drag preview",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, instance_, this);
    if (!dragPreviewHwnd_)
        return false;
    dragPreviewWindowBoundsValid_ = false;

    const BOOL disableTransitions = TRUE;
    DwmSetWindowAttribute(
        dragPreviewHwnd_, DWMWA_TRANSITIONS_FORCEDISABLED,
        &disableTransitions, sizeof(disableTransitions));
    return true;
}

void DesktopApp::ResetDragPreviewCompositionResources()
{
    dragPreviewHighlights_.Reset();
    dragPreviewMaterialMonitor_ = nullptr;
    if (trayDragPreview_) trayDragPreview_->dirty = true;
    if (dragPreviewDcompVisual_)
        dragPreviewDcompVisual_->SetContent(nullptr);
    dragPreviewDcompSurface_.Reset();
    dragPreviewCompWidth_ = 0;
    dragPreviewCompHeight_ = 0;
    dragPreviewItemIndices_.clear();
    dragPreviewItemBounds_.clear();
    dragPreviewRenderRevision_ = 0;
    dragPreviewContentBounds_ = {};
    dragPreviewWindowBoundsValid_ = false;
}

void DesktopApp::SetNativeWidgetDropPreview(RECT screen, bool stack)
{
    if (IsRectEmpty(&screen))
    {
        if (!IsRectEmpty(&nativeWidgetDropPreview_)) HideDragPreviewWindow();
        return;
    }
    if (fileDropDrag_.dragging || trayDragPreview_ || (dragSession_.IsActive() &&
        (!NativeStorageActive() || GetWidgetPairDragSource().widgetIndex >= widgets_.size()))) return;
    OffsetRect(&screen, -virtualLeft_, -virtualTop_);
    auto kind = stack ? NativeWidgetPreviewKind::Combine : NativeWidgetPreviewKind::Single;
    if (!stack && barWidgetPointer_.dragging && !barWidgetPointer_.DesktopMember())
    {
        const auto index = FindWidgetIndexById(barWidgetPointer_.id);
        if (index < widgets_.size() && widgets_[index].type == DesktopWidgetType::LuaStack)
            kind = NativeWidgetPreviewKind::WholeStack;
    }
    if (dragPreviewItemIndices_.empty() && EqualRect(&screen, &nativeWidgetDropPreview_) &&
        kind == nativeWidgetPreviewKind_ && IsWindowVisible(dragPreviewHwnd_)) return;
    if (!dragPreviewItemIndices_.empty() || kind != nativeWidgetPreviewKind_ || IsRectEmpty(&nativeWidgetDropPreview_))
        dragPreviewRenderRevision_ = ~dragSession_.StaticSceneRevision();
    // A bare destination (including a stack) must never reuse drag items
    // left over from an earlier desktop, Dock or group-tab preview.
    dragPreviewItemIndices_.clear();
    dragPreviewItemBounds_.clear();
    nativeWidgetPreviewKind_ = kind;
    nativeWidgetDropPreview_ = screen;
    PresentDragPreviewWindow(screen, false);
}

void DesktopApp::HideDragPreviewWindow()
{
    nativeWidgetDropPreview_ = {};
    if (dragPreviewHwnd_ &&
        IsWindow(dragPreviewHwnd_) &&
        IsWindowVisible(dragPreviewHwnd_))
    {
        ShowWindow(dragPreviewHwnd_, SW_HIDE);
    }
}

void DesktopApp::ApplyDragPreviewLayerPolicy()
{
    namespace zOrder = snowdesktop::popup_window_pair_z_order;
    const HWND visiblePreview = dragPreviewHwnd_ && IsWindowVisible(dragPreviewHwnd_)
        ? dragPreviewHwnd_ : nullptr;
    const HWND visibleHint = hintHwnd_ && IsWindowVisible(hintHwnd_) ? hintHwnd_ : nullptr;
    const HWND visiblePopup = floatingPopupHwnd_ && IsWindowVisible(floatingPopupHwnd_)
        ? floatingPopupHwnd_ : nullptr;
    if (!visiblePreview && !visibleHint) return;
    const auto aboveHosts = [&](HWND window) {
        if (visiblePopup && !zOrder::IsAbove(window, visiblePopup)) return false;
        for (const auto& host : persistentDockHosts_)
            if (host && host->active && host->hwnd && IsWindowVisible(host->hwnd) &&
                zOrder::IsTopmost(host->hwnd) && !zOrder::IsAbove(window, host->hwnd))
                return false;
        return true;
    };
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (NativeLandingPreviewActive())
    {
        if (visiblePreview)
        {
            const HWND lowest = LowestDesktopBandApplicationWindow();
            const bool wrongBand =
                (GetWindowLongPtrW(visiblePreview, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
            if (wrongBand || (lowest && !zOrder::IsAbove(lowest, visiblePreview)))
                SetWindowPos(visiblePreview, lowest ? lowest : HWND_NOTOPMOST,
                    0, 0, 0, 0, flags);
        }
        if (visibleHint && (!zOrder::IsTopmost(visibleHint) || !aboveHosts(visibleHint)))
            SetWindowPos(visibleHint, HWND_TOPMOST, 0, 0, 0, 0, flags);
        return;
    }
    const bool previewOrdered = !visiblePreview ||
        (zOrder::IsTopmost(visiblePreview) && aboveHosts(visiblePreview));
    const bool hintOrdered = !visibleHint ||
        (zOrder::IsTopmost(visibleHint) &&
            (!visiblePreview || zOrder::IsAbove(visibleHint, visiblePreview)) &&
            aboveHosts(visibleHint));
    if (previewOrdered && hintOrdered) return;
    // Normalize both bands explicitly, bottom to top. An HWND that is itself
    // crossing the TOPMOST boundary is not a reliable insertion anchor.
    HDWP batch = BeginDeferWindowPos((visibleHint ? 1 : 0) + (visiblePreview ? 1 : 0));
    if (batch && visiblePreview) batch = DeferWindowPos(batch, visiblePreview, HWND_TOPMOST, 0, 0, 0, 0, flags);
    if (batch && visibleHint) batch = DeferWindowPos(batch, visibleHint, HWND_TOPMOST, 0, 0, 0, 0, flags);
    if (batch && EndDeferWindowPos(batch)) return;
    if (visiblePreview) SetWindowPos(visiblePreview, HWND_TOPMOST, 0, 0, 0, 0, flags);
    if (visibleHint) SetWindowPos(visibleHint, HWND_TOPMOST, 0, 0, 0, 0, flags);
}

void DesktopApp::DestroyDragPreviewWindow()
{
    trayDragPreview_.reset();
    HideDragPreviewWindow();
    ResetDragPreviewCompositionResources();
    if (dragPreviewDcompTarget_)
        dragPreviewDcompTarget_->SetRoot(nullptr);
    dragPreviewDcompVisual_.Reset();
    dragPreviewDcompTarget_.Reset();
    if (dragPreviewHwnd_ && IsWindow(dragPreviewHwnd_))
        DestroyWindow(dragPreviewHwnd_);
    dragPreviewHwnd_ = nullptr;
    dragPreviewWindowBounds_ = {};
    dragPreviewWindowBoundsValid_ = false;
}

HRESULT DesktopApp::CreateOrResizeDragPreviewCompositionSurface(
    UINT width, UINT height)
{
    if (!dcompDevice_ || !dragPreviewHwnd_ ||
        !IsWindow(dragPreviewHwnd_))
        return E_UNEXPECTED;

    if (!dragPreviewDcompTarget_)
    {
        HRESULT hr = dcompDevice_->CreateTargetForHwnd(
            dragPreviewHwnd_, FALSE,
            &dragPreviewDcompTarget_);
        if (FAILED(hr))
            return hr;
    }
    if (!dragPreviewDcompVisual_)
    {
        HRESULT hr = dcompDevice_->CreateVisual(
            &dragPreviewDcompVisual_);
        if (FAILED(hr) || !dragPreviewDcompVisual_)
            return FAILED(hr) ? hr : E_FAIL;
        hr = dragPreviewDcompTarget_->SetRoot(
            dragPreviewDcompVisual_.Get());
        if (FAILED(hr))
            return hr;
    }
    if (dragPreviewDcompSurface_ &&
        dragPreviewCompWidth_ == width &&
        dragPreviewCompHeight_ == height)
        return S_OK;

    ComPtr<IDCompositionSurface> surface;
    HRESULT hr = dcompDevice_->CreateSurface(
        width, height,
        DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_ALPHA_MODE_PREMULTIPLIED,
        &surface);
    if (FAILED(hr) || !surface)
        return FAILED(hr) ? hr : E_FAIL;
    hr = dragPreviewDcompVisual_->SetContent(surface.Get());
    if (FAILED(hr))
        return hr;

    dragPreviewDcompSurface_ = std::move(surface);
    dragPreviewCompWidth_ = width;
    dragPreviewCompHeight_ = height;
    dragPreviewRenderRevision_ = 0;
    return S_OK;
}

bool DesktopApp::RenderDragPreviewCompositionFrame(
    const RECT& desktopBounds, bool pendingFile)
{
    if (graphicsDeviceRecovery_.Pending())
        return false;
    if (dragPreviewCompositionPaintInProgress_)
        return false;
    dragPreviewCompositionPaintInProgress_ = true;
    struct PaintScope final
    {
        bool& active;
        ~PaintScope() { active = false; }
    } paintScope{ dragPreviewCompositionPaintInProgress_ };

    const UINT width = static_cast<UINT>(std::max<LONG>(
        1, desktopBounds.right - desktopBounds.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(
        1, desktopBounds.bottom - desktopBounds.top));
    HRESULT hr = CreateOrResizeDragPreviewCompositionSurface(
        width, height);
    if (FAILED(hr) || !dragPreviewDcompSurface_)
    {
        ResetDragPreviewCompositionResources();
        return false;
    }

    ID2D1DeviceContext* rawContext = nullptr;
    POINT updateOffset{};
    hr = dragPreviewDcompSurface_->BeginDraw(
        nullptr, __uuidof(ID2D1DeviceContext),
        reinterpret_cast<void**>(&rawContext),
        &updateOffset);
    if (FAILED(hr) || !rawContext)
    {
        ResetDragPreviewCompositionResources();
        return false;
    }

    ComPtr<ID2D1DeviceContext> context;
    context.Attach(rawContext);
    constexpr std::uintptr_t materialKey = 1;
    const RECT client{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    context->SetDpi(96.0f, 96.0f);
    context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    context->SetTransform(D2D1::Matrix3x2F::Translation(
        static_cast<float>(updateOffset.x - desktopBounds.left),
        static_cast<float>(updateOffset.y - desktopBounds.top)));
    context->SetAntialiasMode(
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    context->Clear(D2D1::ColorF(0, 0, 0, 0));

    DesktopBackdropCompositor::SrgbSceneRecording scene(context.Get());
    drawing_.Reset();
    const auto& dragItems = dragSession_.Items();
    snowdesktop::SystemIconPlaceholderDemand::Paint placeholderPaint(systemIconDemand_,
        snowdesktop::SystemIconPlaceholderDemand::Host::Drag, dragPreviewHwnd_);
    const bool widgetPreview = !pendingFile && !IsRectEmpty(&nativeWidgetDropPreview_);
    if (widgetPreview)
    {
        // This is the destination panel's outer contour. Keep the entire
        // highlight inside it even for a one-cell widget on a different DPI.
        const auto monitor = MonitorFromWindow(dragPreviewHwnd_, MONITOR_DEFAULTTONEAREST);
        const float scale = nativeWidgets_ ? nativeWidgets_->GridFor(monitor).scale : 1.f;
        const float radius = static_cast<float>(ScaleWidgetCu(CurrentPersonalization().cornerRadius, scale));
        const bool combine = nativeWidgetPreviewKind_ == NativeWidgetPreviewKind::Combine;
        const unsigned color = nativeWidgetPreviewKind_ == NativeWidgetPreviewKind::WholeStack
            ? snowdesktop::kWholeStackMoveColor : 0x459BFF;
        const float strokeWidth = std::max(1.f, (combine ? 2.5f : 2.f) * scale);
        const float inset = strokeWidth * .5f;
        const auto& r = nativeWidgetDropPreview_;
        const auto outline = D2D1::RectF(r.left + inset, r.top + inset, r.right - inset, r.bottom - inset);
        DrawD2DRoundedRectangle(context.Get(), outline, std::max(0.f, radius - inset),
            combine ? snowdesktop::kWidgetStackPlacementFill : D2D1::ColorF(color, .2f),
            combine ? snowdesktop::kWidgetStackPlacementStroke : D2D1::ColorF(color, .95f),
            strokeWidth);
    }
    else if (pendingFile)
    {
        const auto& drag = fileDropDrag_;
        const auto appearance = drag.concealed ? nullptr : drag.appearance;
        if (appearance)
        {
            FolderEntryIcon icon(appearance.get(), nullptr, this);
            icon.Draw(context.Get(), dragPreviewItemBounds_.front(), 3);
        }
        else DrawPendingFile(context.Get(), dragPreviewItemBounds_.front(), nullptr);
    }
    const std::size_t previewItemCount = pendingFile ? 0 : std::min(
        dragPreviewItemIndices_.size(),
        dragPreviewItemBounds_.size());
    for (std::size_t previewIndex = 0;
         previewIndex < previewItemCount; ++previewIndex)
    {
        const std::size_t itemIndex =
            dragPreviewItemIndices_[previewIndex];
        if (itemIndex >= dragItems.size())
            continue;
        Item* item = dragItems[itemIndex];
        if (!item)
            continue;
        const RECT destination = dragPreviewItemBounds_[previewIndex];
        auto* icon = dynamic_cast<DesktopIcon*>(item);
        const auto* data = icon ? icon->GetDesktopItem() : nullptr;
        if (dragIconsOnly_)
        {
            if (icon)
            {
                const auto* source = dynamic_cast<const WidgetContainer*>(item->GetContainer());
                icon->Draw(context.Get(), destination, 3, false, false, false,
                    source ? source->GetWidgetData() : nullptr, false, true,
                    static_cast<int>(destination.right - destination.left));
            }
            else
            {
                // FolderEntryIcon normally lays out a grid cell. Map only its
                // icon into the retained square; do not reuse the fan row AABB.
                const RECT natural = GetItemIconRect(destination);
                D2D1_MATRIX_3X2_F previous{};
                context->GetTransform(&previous);
                context->SetTransform(D2D1::Matrix3x2F::Translation(
                    -static_cast<float>(natural.left), -static_cast<float>(natural.top)) *
                    D2D1::Matrix3x2F::Scale(
                        static_cast<float>(destination.right - destination.left) / std::max(1L, natural.right - natural.left),
                        static_cast<float>(destination.bottom - destination.top) / std::max(1L, natural.bottom - natural.top)) *
                    D2D1::Matrix3x2F::Translation(
                        static_cast<float>(destination.left), static_cast<float>(destination.top)) * previous);
                item->Draw(context.Get(), destination, 3);
                context->SetTransform(previous);
            }
        }
        else if (data && data->largeIcon && dynamic_cast<DesktopGrid*>(item->GetContainer()))
        {
            const RECT source = dragSession_.ResolveDraggedBounds(itemIndex, item->GetBounds(), dragSession_.CurrentPoint());
            DesktopWidget geometry; geometry.bounds = source; geometry.gridCell = data->gridCell;
            const RECT frame = GetStandaloneWidgetFrameRect(geometry);
            const float sx = static_cast<float>(destination.right - destination.left) / std::max(1L, frame.right - frame.left);
            const float sy = static_cast<float>(destination.bottom - destination.top) / std::max(1L, frame.bottom - frame.top);
            context->SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(frame.left), -static_cast<float>(frame.top)) *
                D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(
                    static_cast<float>(destination.left + updateOffset.x - desktopBounds.left),
                    static_cast<float>(destination.top + updateOffset.y - desktopBounds.top)));
            item->Draw(context.Get(), source, 3);
            context->SetTransform(D2D1::Matrix3x2F::Translation(
                static_cast<float>(updateOffset.x - desktopBounds.left),
                static_cast<float>(updateOffset.y - desktopBounds.top)));
        }
        else item->Draw(context.Get(), destination, 3);
    }
    const auto sceneResult = scene.Finish();
    const bool presentingHighlights = SUCCEEDED(sceneResult) && dragPreviewHighlights_.PublishSrgbScene(
        dragPreviewHwnd_, materialKey, client, context.Get(), updateOffset, scene.Scene());
    context->SetTransform(D2D1::Matrix3x2F::Identity());
    context.Reset();
    drawing_.Reset();

    hr = dragPreviewDcompSurface_->EndDraw();
    if (FAILED(hr) || !presentingHighlights)
    {
        ResetDragPreviewCompositionResources();
        return false;
    }
    if (FAILED(dragPreviewHighlights_.SetDirectContentForSrgb(
        materialKey, presentingHighlights, dcompDevice_.Get(),
        dragPreviewDcompVisual_.Get(), dragPreviewDcompSurface_.Get())))
    {
        ResetDragPreviewCompositionResources();
        return false;
    }
    if (!CommitCompositionAnimationFrame())
    {
        ResetDragPreviewCompositionResources();
        return false;
    }
    dragPreviewContentBounds_ = desktopBounds;
    dragPreviewRenderRevision_ =
        dragSession_.StaticSceneRevision();
    return true;
}

void DesktopApp::SyncDragPreviewWindow()
{
    RECT tabLanding{};
    if (NativeStorageActive() && dragSession_.IsActive() &&
        GetWidgetPairDragSource().widgetIndex < widgets_.size() &&
        IsNativeDockDropAt(dragSession_.CurrentPoint(), dragSession_.SourceList()))
    {
        RECT preview{};
        if (ReturnNativeStorageWidget(dragSession_.CurrentPoint(), &preview))
        {
            const auto& source = dragSession_.SourceList();
            if (!(source.hasCollectionGroupEntries || source.hasFileGroupSourceLabels) ||
                !snowdesktop::group_tab_drag_preview::ShouldShowFloatingPreview(dragSession_))
            {
                SetNativeWidgetDropPreview(preview);
                return;
            }
            // Reuse the software desktop's retained label bounds and stacking.
            // Both cues share one scene until the pointer leaves the landing.
            tabLanding = preview;
            OffsetRect(&tabLanding, -virtualLeft_, -virtualTop_);
        }
    }
    if (IsRectEmpty(&tabLanding) && !IsRectEmpty(&nativeWidgetDropPreview_))
    {
        if (!fileDropDrag_.dragging && !dragSession_.IsActive() && !trayDragPreview_ &&
            (barWidgetPointer_.dragging || barWidgetDesktopPreview_)) return;
        HideDragPreviewWindow();
    }
    if (fileDropDrag_.dragging && !dragSession_.IsActive())
    {
        const auto& drag = fileDropDrag_;
        RECT bounds = drag.sourceBounds;
        OffsetRect(&bounds, drag.current.x - drag.down.x, drag.current.y - drag.down.y);
        dragPreviewItemBounds_.assign(1, bounds);
        PresentDragPreviewWindow(bounds, true);
        return;
    }
    if (trayDragPreview_)
    {
        if (!dragSession_.IsActive()) { SyncTrayDragPreviewWindow(); return; }
        // Desktop drag ownership takes priority. Never replace its payload or
        // leave a stale tray bitmap in the shared presentation surface.
        EndTrayDragPreview();
    }
    const auto& dragItems = dragSession_.Items();
    if (!snowdesktop::group_tab_drag_preview::ShouldShowFloatingPreview(dragSession_))
    {
        HideDragPreviewWindow();
        return;
    }

    const POINT current = dragSession_.CurrentPoint();
    std::size_t validItemCount = 0;
    std::size_t firstValidIndex = dragItems.size();
    RECT firstValidBounds{};
    std::size_t primaryItemIndex = dragItems.size();
    RECT primaryBounds{};
    for (std::size_t itemIndex = 0;
         itemIndex < dragItems.size(); ++itemIndex)
    {
        Item* item = dragItems[itemIndex];
        if (!item)
            continue;
        // A source slot may disappear while the pointer crosses a popup
        // or another card. Prefer the bounds retained at drag start.
        const RECT draggedBounds =
            dragSession_.ResolveDraggedBounds(itemIndex, item->GetBounds(), current);
        if (IsRectEmptyRect(draggedBounds))
            continue;
        ++validItemCount;
        if (firstValidIndex == dragItems.size())
        {
            firstValidIndex = itemIndex;
            firstValidBounds = draggedBounds;
        }
        if (primaryItemIndex == dragItems.size() &&
            dragSession_.IsPrimaryVisualItem(itemIndex, draggedBounds, current))
        {
            primaryItemIndex = itemIndex;
            primaryBounds = draggedBounds;
        }
    }
    if (validItemCount == 0)
    {
        HideDragPreviewWindow();
        return;
    }
    if (primaryItemIndex == dragItems.size())
    {
        primaryItemIndex = firstValidIndex;
        primaryBounds = firstValidBounds;
    }

    const auto compactLargeIcon = [&](std::size_t index, RECT bounds) {
        auto* icon = dynamic_cast<DesktopIcon*>(dragItems[index]);
        const auto* data = icon ? icon->GetDesktopItem() : nullptr;
        if (dragIconsOnly_ || !data || !data->largeIcon ||
            !dynamic_cast<DesktopGrid*>(icon->GetContainer())) return bounds;
        DesktopWidget geometry; geometry.gridCell = data->gridCell; geometry.bounds = bounds;
        const RECT sourceFrame = GetStandaloneWidgetFrameRect(geometry);
        geometry.bounds = GetGridRect(gridPages_, data->gridCell, {1, 1});
        const RECT cellFrame = GetStandaloneWidgetFrameRect(geometry);
        return snowdesktop::drag_visual_rules::FitPreviewInCell(sourceFrame,
            {cellFrame.right - cellFrame.left, cellFrame.bottom - cellFrame.top}, current);
    };
    firstValidBounds = compactLargeIcon(firstValidIndex, firstValidBounds);
    primaryBounds = compactLargeIcon(primaryItemIndex, primaryBounds);

    const auto relativeToLanding = [](RECT bounds, RECT landing) {
        OffsetRect(&bounds, -landing.left, -landing.top);
        return bounds;
    };
    const RECT previousLabel = !IsRectEmpty(&nativeWidgetDropPreview_) && dragPreviewItemBounds_.size() == 1
        ? relativeToLanding(dragPreviewItemBounds_.front(), nativeWidgetDropPreview_) : RECT{};
    dragPreviewItemIndices_.clear();
    dragPreviewItemBounds_.clear();
    dragPreviewItemIndices_.reserve(
        snowdesktop::drag_visual_rules::
            kMaximumStackedPreviewItems);
    dragPreviewItemBounds_.reserve(
        snowdesktop::drag_visual_rules::
            kMaximumStackedPreviewItems);
    if (!snowdesktop::drag_visual_rules::ShouldCompactPreview(
            validItemCount))
    {
        dragPreviewItemIndices_.push_back(firstValidIndex);
        dragPreviewItemBounds_.push_back(firstValidBounds);
    }
    else
    {
        constexpr std::size_t kMaximumSecondaryItems =
            snowdesktop::drag_visual_rules::
                kMaximumStackedPreviewItems - 1;
        std::array<std::size_t,
            kMaximumSecondaryItems> secondaryIndices{};
        std::array<RECT,
            kMaximumSecondaryItems> secondaryBounds{};
        std::size_t secondaryCount = 0;
        for (std::size_t itemIndex = 0;
             itemIndex < dragItems.size() &&
             secondaryCount < kMaximumSecondaryItems;
             ++itemIndex)
        {
            Item* item = dragItems[itemIndex];
            if (!item || itemIndex == primaryItemIndex)
                continue;
            const RECT draggedBounds =
                dragSession_.ResolveDraggedBounds(itemIndex, item->GetBounds(), current);
            if (IsRectEmptyRect(draggedBounds))
                continue;
            secondaryIndices[secondaryCount] = itemIndex;
            secondaryBounds[secondaryCount] = compactLargeIcon(itemIndex, draggedBounds);
            ++secondaryCount;
        }

        for (std::size_t stackIndex = 0;
             stackIndex < secondaryCount;
             ++stackIndex)
        {
            const RECT sourceBounds =
                secondaryBounds[stackIndex];
            const LONG depth = static_cast<LONG>(
                secondaryCount - stackIndex);
            const LONG left = primaryBounds.left -
                depth * snowdesktop::drag_visual_rules::
                    kStackedPreviewOffset;
            const LONG top = primaryBounds.top -
                depth * snowdesktop::drag_visual_rules::
                    kStackedPreviewOffset;
            dragPreviewItemIndices_.push_back(
                secondaryIndices[stackIndex]);
            dragPreviewItemBounds_.push_back({
                left,
                top,
                left + sourceBounds.right - sourceBounds.left,
                top + sourceBounds.bottom - sourceBounds.top });
        }
        dragPreviewItemIndices_.push_back(primaryItemIndex);
        dragPreviewItemBounds_.push_back(primaryBounds);
    }

    RECT contentBounds = dragPreviewItemBounds_.front();
    for (std::size_t index = 1;
         index < dragPreviewItemBounds_.size(); ++index)
    {
        const RECT& itemBounds =
            dragPreviewItemBounds_[index];
        contentBounds.left = std::min(
            contentBounds.left, itemBounds.left);
        contentBounds.top = std::min(
            contentBounds.top, itemBounds.top);
        contentBounds.right = std::max(
            contentBounds.right, itemBounds.right);
        contentBounds.bottom = std::max(
            contentBounds.bottom, itemBounds.bottom);
    }

    if (!IsRectEmpty(&tabLanding))
    {
        // Reuse a translated scene unless snapping changed the label's
        // position within the outline. Multiple labels share a compact stack.
        const auto label = relativeToLanding(contentBounds, tabLanding);
        if (dragPreviewItemBounds_.size() != 1 || !EqualRect(&label, &previousLabel) ||
            tabLanding.right - tabLanding.left != nativeWidgetDropPreview_.right - nativeWidgetDropPreview_.left ||
            tabLanding.bottom - tabLanding.top != nativeWidgetDropPreview_.bottom - nativeWidgetDropPreview_.top)
            dragPreviewRenderRevision_ = ~dragSession_.StaticSceneRevision();
        nativeWidgetDropPreview_ = tabLanding;
        nativeWidgetPreviewKind_ = NativeWidgetPreviewKind::Single;
        UnionRect(&contentBounds, &contentBounds, &tabLanding);
    }
    PresentDragPreviewWindow(contentBounds, false);
}

void DesktopApp::PresentDragPreviewWindow(RECT contentBounds, bool pendingFile)
{
    // Preserve icon shadows and Dock bounce overdraw without allocating a
    // desktop-sized transparent target.
    constexpr LONG kOverdraw = 8;
    InflateRect(&contentBounds, kOverdraw, kOverdraw);
    if (!CreateDragPreviewWindow())
        return;

    const UINT width = static_cast<UINT>(std::max<LONG>(
        1, contentBounds.right - contentBounds.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(
        1, contentBounds.bottom - contentBounds.top));
    POINT screenOrigin{ contentBounds.left, contentBounds.top };
    if (!hwnd_ || !IsWindow(hwnd_) ||
        !ClientToScreen(hwnd_, &screenOrigin))
    {
        HideDragPreviewWindow();
        return;
    }

    const bool geometryChanged =
        width != dragPreviewCompWidth_ ||
        height != dragPreviewCompHeight_;
    const RECT requestedWindowBounds{
        screenOrigin.x,
        screenOrigin.y,
        screenOrigin.x + static_cast<LONG>(width),
        screenOrigin.y + static_cast<LONG>(height),
    };
    const bool previewWasVisible =
        IsWindowVisible(dragPreviewHwnd_) != FALSE;
    const bool landing = NativeLandingPreviewActive();
    const auto landingAnchor = [&] {
        const HWND lowest = landing ? LowestDesktopBandApplicationWindow() : nullptr;
        return lowest ? lowest : HWND_NOTOPMOST;
    };
    if (snowdesktop::drag_visual_rules::
            ShouldApplyPreviewWindowPlacement(
                previewWasVisible,
                dragPreviewWindowBoundsValid_,
                dragPreviewWindowBounds_,
                requestedWindowBounds))
    {
        const auto zOrder = snowdesktop::drag_visual_rules::
            ResolvePreviewWindowZOrderPolicy(
                previewWasVisible, hintHwnd_ && IsWindowVisible(hintHwnd_) ? hintHwnd_ : nullptr);
        const HWND insertAfter = landing ? landingAnchor() : zOrder.insertAfter;
        const UINT orderFlags = landing
            ? SWP_NOACTIVATE | SWP_NOOWNERZORDER
            : zOrder.flags;
        const bool placementSizeChanged =
            !dragPreviewWindowBoundsValid_ ||
            dragPreviewWindowBounds_.right -
                    dragPreviewWindowBounds_.left !=
                static_cast<LONG>(width) ||
            dragPreviewWindowBounds_.bottom -
                    dragPreviewWindowBounds_.top !=
                static_cast<LONG>(height);
        const UINT placementFlags = orderFlags |
            (placementSizeChanged ? 0 : SWP_NOSIZE);
        if (!SetWindowPos(
                dragPreviewHwnd_, insertAfter,
                screenOrigin.x, screenOrigin.y,
                static_cast<int>(width),
                static_cast<int>(height),
                placementFlags))
        {
            dragPreviewWindowBoundsValid_ = false;
            HideDragPreviewWindow();
            return;
        }
        dragPreviewWindowBounds_ = requestedWindowBounds;
        dragPreviewWindowBoundsValid_ = true;
    }
    // Geometry changes preserve the current band/order. Repair only when a
    // Dock or popup actually crossed above the presentation windows.
    ApplyDragPreviewLayerPolicy();

    // Native input stays captured and external-window classification already
    // resolves below this presentation-only HWND. While OLE owns routing the
    // custom preview is hidden before DoDragDrop starts and remains hidden
    // until that nested loop has fully unwound. A moving one-pixel window
    // region is therefore unnecessary; avoiding SetWindowRgn here also avoids
    // the synchronous WM_WINDOWPOSCHANGING/WM_WINDOWPOSCHANGED pair it emits
    // for every pointer pixel.

    const auto materialMonitor = MonitorFromWindow(dragPreviewHwnd_, MONITOR_DEFAULTTONULL);
    const bool needsRender =
        !dragPreviewDcompSurface_ || !previewWasVisible ||
        geometryChanged ||
        materialMonitor != dragPreviewMaterialMonitor_ ||
        (pendingFile ? fileDropDrag_.previewDirty :
            dragPreviewRenderRevision_ != dragSession_.StaticSceneRevision());
    if (needsRender &&
        !RenderDragPreviewCompositionFrame(contentBounds, pendingFile))
    {
        HideDragPreviewWindow();
        return;
    }
    if (needsRender)
    {
        if (pendingFile) fileDropDrag_.previewDirty = false;
        // Submit the compact surface before any desktop/Dock feedback paint.
        // The outer pointer message may still have larger work to do, but the
        // compositor can start presenting the ghost immediately.
        FlushPendingCompositionCommit();
        dragPreviewMaterialMonitor_ = materialMonitor;
    }
    if (!previewWasVisible)
    {
        if (landing)
        {
            SetWindowPos(dragPreviewHwnd_, landingAnchor(), 0, 0, 0, 0,
                SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        }
        else
        {
            const auto policy = snowdesktop::drag_visual_rules::ResolvePreviewWindowZOrderPolicy(false,
                hintHwnd_ && IsWindowVisible(hintHwnd_) ? hintHwnd_ : nullptr);
            SetWindowPos(dragPreviewHwnd_, policy.insertAfter, 0, 0, 0, 0,
                policy.flags | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        }
        ApplyDragPreviewLayerPolicy();
    }
}

bool DesktopApp::BeginTrayDragPreview(HWND captureOwner, const snowdesktop::tray::Icon& icon,
    POINT screen, UINT iconSizePx)
{
    if (dragSession_.IsActive() || !captureOwner || snowdesktop::private_pointer::Capture() != captureOwner ||
        !icon.width || !icon.height || icon.width > snowdesktop::tray::kIconSize ||
        icon.height > snowdesktop::tray::kIconSize ||
        icon.Pixels().size() < static_cast<std::size_t>(icon.width) * icon.height) return false;
    DWORD process = 0;
    if (GetWindowThreadProcessId(captureOwner, &process) != GetCurrentThreadId() ||
        process != GetCurrentProcessId()) return false;
    TrayDragPreview preview;
    preview.captureOwner = captureOwner; preview.screen = screen;
    preview.width = icon.width; preview.height = icon.height;
    preview.iconSize = (std::clamp)(iconSizePx, 16u, 256u);
    preview.pixels.assign(icon.Pixels().begin(), icon.Pixels().begin() +
        static_cast<std::size_t>(icon.width) * icon.height);
    // The icon can belong to a panel being refreshed by dismissal. Copy it
    // first and keep the tray itself available as a source and a drop target.
    DismissPopupsForDrag(true);
    if (snowdesktop::private_pointer::Capture() != captureOwner) return false;
    trayDragPreview_ = std::move(preview);
    // Invalidate the shared surface even when this icon has the same size as
    // the last desktop preview; no previous drag's pixels may be reused.
    dragPreviewRenderRevision_ = 0;
    SyncTrayDragPreviewWindow();
    return trayDragPreview_.has_value();
}

void DesktopApp::UpdateTrayDragPreview(POINT screen, bool accepted)
{
    if (!trayDragPreview_) return;
    if (!trayDragPreview_->dirty && trayDragPreview_->accepted == accepted &&
        trayDragPreview_->screen.x == screen.x && trayDragPreview_->screen.y == screen.y &&
        IsWindowVisible(dragPreviewHwnd_)) return;
    trayDragPreview_->screen = screen;
    if (trayDragPreview_->accepted != accepted)
    { trayDragPreview_->accepted = accepted; trayDragPreview_->dirty = true; }
    SyncTrayDragPreviewWindow();
}

void DesktopApp::EndTrayDragPreview()
{
    if (!trayDragPreview_) return;
    trayDragPreview_.reset();
    HideDragPreviewWindow();
    // A subsequent desktop drag must render its own Item payload even if its
    // cached revision or dimensions happen to match the former tray bitmap.
    ResetDragPreviewCompositionResources();
}

bool DesktopApp::RenderTrayDragPreviewFrame()
{
    if (!trayDragPreview_ || graphicsDeviceRecovery_.Pending() ||
        dragPreviewCompositionPaintInProgress_) return false;
    dragPreviewCompositionPaintInProgress_ = true;
    struct PaintScope { bool& active; ~PaintScope() { active = false; } } scope{dragPreviewCompositionPaintInProgress_};
    const auto& preview = *trayDragPreview_;
    const UINT extent = preview.iconSize + (std::max)(8u, preview.iconSize / 3u) + 4u;
    if (FAILED(CreateOrResizeDragPreviewCompositionSurface(extent, extent))) return false;
    ComPtr<ID2D1DeviceContext> context;
    POINT offset{};
    if (FAILED(dragPreviewDcompSurface_->BeginDraw(nullptr, IID_PPV_ARGS(&context), &offset))) return false;
    context->SetDpi(96, 96);
    context->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    context->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y)));
    context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    context->Clear(D2D1::ColorF(0, 0.f));
    DesktopBackdropCompositor::SrgbSceneRecording scene(context.Get());
    ComPtr<ID2D1Bitmap> bitmap;
    const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    HRESULT result = context->CreateBitmap(D2D1::SizeU(preview.width, preview.height), preview.pixels.data(),
        preview.width * static_cast<UINT>(sizeof(std::uint32_t)), properties, &bitmap);
    const float size = static_cast<float>(preview.iconSize);
    if (SUCCEEDED(result)) context->DrawBitmap(bitmap.Get(), D2D1::RectF(2, 2, 2 + size, 2 + size), .85f);
    const float radius = static_cast<float>((std::max)(8u, preview.iconSize / 3u)) / 2.f;
    const D2D1_POINT_2F center{size + radius, size + radius};
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const auto color = [](COLORREF value) {
        return D2D1::ColorF(GetRValue(value) / 255.f, GetGValue(value) / 255.f, GetBValue(value) / 255.f);
    };
    ComPtr<ID2D1SolidColorBrush> background, ink;
    if (SUCCEEDED(result)) result = context->CreateSolidColorBrush(highContrast ? color(GetSysColor(COLOR_HIGHLIGHT)) :
        D2D1::ColorF(preview.accepted ? 0x176b36u : 0x9b2525u), &background);
    if (SUCCEEDED(result)) result = context->CreateSolidColorBrush(highContrast ? color(GetSysColor(COLOR_HIGHLIGHTTEXT)) :
        D2D1::ColorF(D2D1::ColorF::White), &ink);
    if (SUCCEEDED(result))
    {
        context->FillEllipse(D2D1::Ellipse(center, radius, radius), background.Get());
        context->DrawEllipse(D2D1::Ellipse(center, radius, radius), ink.Get(), 1.f);
        const float stroke = (std::max)(1.5f, radius / 4.f);
        if (preview.accepted)
        {
            const D2D1_POINT_2F middle{center.x - radius * .1f, center.y + radius * .4f};
            context->DrawLine({center.x - radius * .55f, center.y}, middle, ink.Get(), stroke);
            context->DrawLine(middle, {center.x + radius * .55f, center.y - radius * .4f}, ink.Get(), stroke);
        }
        else context->DrawLine({center.x - radius * .5f, center.y + radius * .5f},
            {center.x + radius * .5f, center.y - radius * .5f}, ink.Get(), stroke);
    }
    const auto recorded = scene.Finish();
    const RECT frame{0, 0, static_cast<LONG>(extent), static_cast<LONG>(extent)};
    const bool prepared = SUCCEEDED(recorded) && SUCCEEDED(result) && dragPreviewHighlights_.PublishSrgbScene(
        dragPreviewHwnd_, 1, frame, context.Get(), offset, scene.Scene());
    context.Reset();
    const auto end = dragPreviewDcompSurface_->EndDraw();
    if (!prepared || FAILED(end) ||
        !CommitCompositionAnimationFrame())
    { ResetDragPreviewCompositionResources(); return false; }
    trayDragPreview_->dirty = false;
    FlushPendingCompositionCommit();
    return true;
}

void DesktopApp::SyncTrayDragPreviewWindow()
{
    if (!trayDragPreview_) return;
    if (dragSession_.IsActive() || snowdesktop::private_pointer::Capture() != trayDragPreview_->captureOwner ||
        !IsWindowVisible(trayDragPreview_->captureOwner))
    { EndTrayDragPreview(); return; }
    if (graphicsDeviceRecovery_.Pending() || !CreateDragPreviewWindow())
    { HideDragPreviewWindow(); return; }
    const auto& preview = *trayDragPreview_;
    const LONG extent = static_cast<LONG>(preview.iconSize + (std::max)(8u, preview.iconSize / 3u) + 4u);
    const LONG left = preview.screen.x - static_cast<LONG>(preview.iconSize / 2u) - 2;
    const LONG top = preview.screen.y - static_cast<LONG>(preview.iconSize / 2u) - 2;
    const RECT bounds{left, top, left + extent, top + extent};
    const bool visible = IsWindowVisible(dragPreviewHwnd_) != FALSE;
    const auto policy = snowdesktop::drag_visual_rules::ResolvePreviewWindowZOrderPolicy(visible);
    if (snowdesktop::drag_visual_rules::ShouldApplyPreviewWindowPlacement(
        visible, dragPreviewWindowBoundsValid_, dragPreviewWindowBounds_, bounds))
    {
        const bool sameSize = dragPreviewWindowBoundsValid_ &&
            dragPreviewWindowBounds_.right - dragPreviewWindowBounds_.left == extent &&
            dragPreviewWindowBounds_.bottom - dragPreviewWindowBounds_.top == extent;
        if (!SetWindowPos(dragPreviewHwnd_, policy.insertAfter, left, top, extent, extent,
            policy.flags | (sameSize ? SWP_NOSIZE : 0u)))
        { dragPreviewWindowBoundsValid_ = false; HideDragPreviewWindow(); return; }
        dragPreviewWindowBounds_ = bounds; dragPreviewWindowBoundsValid_ = true;
    }
    if ((!dragPreviewDcompSurface_ || preview.dirty) && !RenderTrayDragPreviewFrame())
    { HideDragPreviewWindow(); return; }
    if (!visible) SetWindowPos(dragPreviewHwnd_, policy.insertAfter, 0, 0, 0, 0,
        policy.flags | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    ApplyDragPreviewLayerPolicy();
}

bool DesktopApp::IsDragPresentationOnlyWindow(HWND window) const
{
    if (!window) return false;
    if (window == dragPreviewHwnd_ ||
        window == hintHwnd_ ||
        desktopBackdropCompositor_.IsBackdropWindow(window) ||
        IsPersistentDockBackdropWindow(window) ||
        collectionPopupBackdropCompositor_.IsBackdropWindow(window) ||
        quickNavigation_->backdropCompositor.IsBackdropWindow(window) ||
        (dockWindowTransition_ &&
            dockWindowTransition_->IsPresentationWindow(window)))
        return true;

    const DWORD extendedStyle = static_cast<DWORD>(
        GetWindowLongPtrW(window, GWL_EXSTYLE));
    return snowdesktop::drag_visual_rules::
        IsLayeredTransparentPresentationWindow(extendedStyle);
}

HWND DesktopApp::ResolveWindowBelowDragPreviewAt(
    POINT screenPoint, HWND draggedInput) const
{
    HWND first = nullptr;
    if (draggedInput)
    {
        // A captured floating window may have a hole at the grip or be
        // below another window. Start at the top, not below the source.
        first = GetTopWindow(nullptr);
    }
    else
    {
        const HWND hit = WindowFromPoint(screenPoint);
        const HWND overlay = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
        // A hint can overlap the pointer as it moves or when the tip is clamped
        // to a monitor edge. It must not change the drop target it describes.
        if (!overlay || (overlay != dragPreviewHwnd_ && overlay != hintHwnd_ &&
            !(overlay == floatingPopupHwnd_ && IsOutsideCapturedPopupPanel(screenPoint))))
            return hit;
        first = GetWindow(overlay, GW_HWNDNEXT);
    }

    // Z order can change during the walk. Fail closed if it never settles.
    HWND candidate = first;
    for (unsigned visited = 0; candidate && visited < 4096;
         ++visited, candidate = GetWindow(candidate, GW_HWNDNEXT))
    {
        // The paired visual is already presentation-only. A disabled but
        // visible window still occludes a floating drop.
        if (candidate == draggedInput || !IsWindowVisible(candidate) ||
            (candidate == floatingPopupHwnd_ && IsOutsideCapturedPopupPanel(screenPoint)) ||
            (!draggedInput && !IsWindowEnabled(candidate)))
            continue;
        RECT windowRect{};
        if (!GetWindowRect(candidate, &windowRect) ||
            !PtInRect(&windowRect, screenPoint))
            continue;

        const bool presentationOnly =
            IsDragPresentationOnlyWindow(candidate);
        DWORD cloaked = 0;
        const bool isCloaked =
            SUCCEEDED(DwmGetWindowAttribute(
                candidate, DWMWA_CLOAKED,
                &cloaked, sizeof(cloaked))) &&
            cloaked != 0;
        if (snowdesktop::drag_visual_rules::
                ShouldSkipPreviewFallbackCandidate(
                    true, true, isCloaked,
                    presentationOnly))
            continue;

        const POINT localPoint{
            screenPoint.x - windowRect.left,
            screenPoint.y - windowRect.top };
        RECT regionBounds{};
        const int regionType =
            GetWindowRgnBox(candidate, &regionBounds);
        if (!snowdesktop::drag_visual_rules::
                PreviewFallbackRegionContainsPoint(
                    regionType,
                    PtInRect(&regionBounds, localPoint) != FALSE))
            continue;
        if (snowdesktop::drag_visual_rules::
                PreviewFallbackNeedsExactRegionCheck(regionType))
        {
            HRGN region = CreateRectRgn(0, 0, 0, 0);
            if (!region)
                return nullptr;
            const int exactRegionType =
                GetWindowRgn(candidate, region);
            const bool pointInRegion =
                PtInRegion(region,
                    localPoint.x, localPoint.y) != FALSE;
            DeleteObject(region);
            if (!snowdesktop::drag_visual_rules::
                    PreviewFallbackRegionContainsPoint(
                        exactRegionType, pointInRegion))
                continue;
        }
        if (draggedInput && !IsWindowEnabled(candidate))
            return nullptr;
        return candidate;
    }
    return nullptr;
}

LRESULT DesktopApp::HandleDragPreviewMessage(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        BeginPaint(hwnd, &paint);
        EndPaint(hwnd, &paint);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}
