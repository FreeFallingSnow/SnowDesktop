#include "ui/render/app_font.h"
#include "app/app.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_minimize_protocol.h"
#include "dock/dock_window_transition.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "common/utils.h"
#include "system/panel/system_panel.h"
#include "app/dock/persistent_dock_host.h"
#include "app/dock/dock_taskbar_diagnostics.h"
#include "platform/window_support/window_support_runtime.h"
#include <d3d11_4.h>

// Graphics-device and composition-surface lifecycle.

namespace
{
void LogGraphicsAdapter(IDXGIDevice* device, DiagnosticLogLevel level)
{
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device->GetAdapter(&adapter)) || !adapter || FAILED(adapter->GetDesc(&desc)))
        return;
    wchar_t message[256]{};
    swprintf_s(message, L"D3D adapter=%s vendor=0x%04X device=0x%04X",
        desc.Description, desc.VendorId, desc.DeviceId);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message, level);
}
}

HRESULT DesktopApp::InitGraphicsDevices()
{
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dImmediateContext;
    ComPtr<ID2D1Factory1> d2dFactory = d2dFactory_;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dContext;
    ComPtr<IDCompositionDesktopDevice> dcompDevice;
    // D3D11
    D3D_FEATURE_LEVEL fl{};
    // Hardware creation can succeed even when rendering the first scene
    // hangs that device. Keep the fallback local to this startup recovery.
    bool usingWarp = desktopStartupPresentationPending_ && graphicsDeviceRecovery_.Pending();
    const auto createDevice = [&](D3D_DRIVER_TYPE driver) {
        return D3D11CreateDevice(nullptr, driver, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &d3dDevice, &fl, nullptr);
    };
    HRESULT hr = createDevice(usingWarp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    if (FAILED(hr) && !usingWarp)
    {
        usingWarp = true;
        hr = createDevice(D3D_DRIVER_TYPE_WARP);
    }
    {
        wchar_t buf[128];
        wsprintfW(buf, L"D3D11 driver=%s hr=0x%08X feature=0x%04X",
            usingWarp ? L"WARP" : L"HARDWARE",
            static_cast<unsigned>(hr), static_cast<unsigned>(fl));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, buf, FAILED(hr) ? DiagnosticLogLevel::Error : DiagnosticLogLevel::Info);
    }
    if (FAILED(hr)) return hr;
    d3dDevice->GetImmediateContext(&d3dImmediateContext);
    if (!d3dImmediateContext) return E_FAIL;
    ComPtr<ID3D11Multithread> multithread;
    hr = d3dImmediateContext.As(&multithread);
    if (FAILED(hr)) return hr;
    multithread->SetMultithreadProtected(TRUE);

    // The factory and its geometries are device-independent. Keep their
    // identity across GPU loss; only the D2D device/context must be replaced.
    if (!d2dFactory)
    {
        D2D1_FACTORY_OPTIONS factoryOptions{};
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED,
            __uuidof(ID2D1Factory1), &factoryOptions,
            reinterpret_cast<void**>(d2dFactory.GetAddressOf()));
        if (FAILED(hr)) return hr;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    hr = d3dDevice.As(&dxgiDevice);
    if (FAILED(hr)) return hr;
    LogGraphicsAdapter(dxgiDevice.Get(), DiagnosticLogLevel::Info);
    hr = d2dFactory->CreateDevice(dxgiDevice.Get(), &d2dDevice);
    if (FAILED(hr)) return hr;
    hr = d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dContext);
    if (FAILED(hr)) return hr;

    // DComp — create from the D2D device for interop
    hr = DCompositionCreateDevice3(d2dDevice.Get(), __uuidof(IDCompositionDesktopDevice),
        reinterpret_cast<void**>(dcompDevice.GetAddressOf()));
    if (FAILED(hr)) return hr;

    d3dDevice_ = std::move(d3dDevice);
    d3dImmediateContext_ = std::move(d3dImmediateContext);
    d2dFactory_ = std::move(d2dFactory);
    d2dDevice_ = std::move(d2dDevice);
    d2dContext_ = std::move(d2dContext);
    dcompDevice_ = std::move(dcompDevice);
    uiAnimationScheduler_.SetSoftwareRendering(usingWarp);
    return S_OK;
}

bool DesktopApp::InitGraphics()
{
    HRESULT hr = InitGraphicsDevices();
    if (FAILED(hr)) return false;

    // DWrite
    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;
    RecreateItemTextFormat();
    RecreateComponentListTextFormat();
    RecreateFanTitleTextFormat();

    snowdesktop::app_fonts::CreateTextFormat(dwriteFactory_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &listItemTextFormat_);
    if (listItemTextFormat_)
    {
        listItemTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        listItemTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        listItemTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    snowdesktop::app_fonts::CreateTextFormat(dwriteFactory_, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &navTabTextFormat_);
    if (navTabTextFormat_)
    {
        navTabTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        navTabTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        navTabTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    snowdesktop::app_fonts::CreateTextFormat(dwriteFactory_, L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"",
        &fileCategoryTabTextFormat_);
    if (fileCategoryTabTextFormat_)
    {
        fileCategoryTabTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fileCategoryTabTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fileCategoryTabTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    faFontHandle_ = LoadFontAwesome();
    if (faFontHandle_)
    {
        faTextFormat_ = ComPtr<IDWriteTextFormat>(CreateFaTextFormat(dwriteFactory_.Get(), 14.0f));
        if (faTextFormat_)
        {
            faTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            faTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            faTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }

        // 菜单字体依赖弹出点所在显示器的 DPI，由
        // 自绘菜单在显示时按 DPI 创建临时 GDI 字体。
    }

    fluentIconFontHandle_ = LoadFluentSystemIconsRegular();
    if (fluentIconFontHandle_)
    {
        fluentIconTextFormat_.Attach(
            CreateFluentTextFormat(dwriteFactory_.Get(), 14.0f));
        if (fluentIconTextFormat_)
        {
            fluentIconTextFormat_->SetTextAlignment(
                DWRITE_TEXT_ALIGNMENT_CENTER);
            fluentIconTextFormat_->SetParagraphAlignment(
                DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            fluentIconTextFormat_->SetWordWrapping(
                DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }

    return true;
}

void DesktopApp::RecreateItemTextFormat()
{
    itemTitleRenderer_.RecreateGridFormat(dwriteFactory_.Get(), itemFontSizeCu_, itemFontWeight_);
}

void DesktopApp::RecreateComponentListTextFormat()
{
    itemTitleRenderer_.RecreateListFormat(
        dwriteFactory_.Get(), listItemFontSizeCu_, itemFontWeight_);
}

void DesktopApp::RecreateFanTitleTextFormat()
{
    if (!dwriteFactory_) return;
    fanTitleTextFormat_.Reset();
    snowdesktop::app_fonts::CreateTextFormat(dwriteFactory_, L"Segoe UI", itemFontWeight_,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        fanTitleFontSizeCu_, L"", &fanTitleTextFormat_);
    if (!fanTitleTextFormat_) return;
    fanTitleTextFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fanTitleTextFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fanTitleTextFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fanTitleTextFormat_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM,
        fanTitleFontSizeCu_ * 7.0f / 6.0f, fanTitleFontSizeCu_ * 5.0f / 6.0f);
}

void DesktopApp::ResetCompositionRenderCaches()
{
    ResetDesktopWidgetComposition();
    ResetDesktopOutputComposition();
    ResetDragPreviewCompositionResources();
    dragRenderCache_.Reset();
    ResetCollectionPopupAnimationCache();
    popupAnimationRenderCache_.Reset();
    popupAnimationOverlay_.surface.Reset();
    popupAnimationOverlay_.surfaceWidth = popupAnimationOverlay_.surfaceHeight = 0;
    ResetLuaWidgetPanelAnimationCache();
    luaWidgetPanelAnimationRenderCache_.Reset();
    luaWidgetPanelAnimationOverlay_.surface.Reset();
    luaWidgetPanelAnimationOverlay_.surfaceWidth = luaWidgetPanelAnimationOverlay_.surfaceHeight = 0;
    popupFanIconDrawings_.clear();
    bitmapIconShadows_.Clear();
    iconShadowRecorder_.Reset();
    popupFanTextLayouts_.clear();
    popupFanCachedTextFormat_.Reset();
    ResetPageNotify();
    drawing_.Reset();
    acrylicNoiseBrushCache_.clear();
    privacyFileIconBitmap_.Reset();
    privacyFolderIconBitmap_.Reset();
    ClearStyledIconCache();
    d2dIconCache_.clear();
    iconGlassBackdrop_.clear();
    iconBitmapStyles_.clear();
    iconReflectionCache_.Clear();
    ResetDemoIconLoader();
    placeholderIconCache_.clear();
    dockFolderBitmapCache_.Retain([](const auto&) { return false; });
    dockIconWork_.Cancel(L"dock-folder:");
    quickNavigation_->sysIconCache.clear();
    quickNavigation_->appIconCache.clear();
    for (auto& icon : quickNavigation_->actionIconCache) icon.Reset();
    quickNavigation_->actionIconContext = nullptr;
    shortcutArrowBitmap_.Reset();
    shortcutArrowBitmapSize_ = {};
    itemTitleRenderer_.ReleaseDeviceResources();
}

void DesktopApp::RecoverCompositionRenderFailure(
    const wchar_t* stage, HRESULT hr, CompositionRecoveryScope scope)
{
    if (RequestGraphicsDeviceRecovery(stage, hr))
        return;
    wchar_t buf[192];
    wsprintfW(buf, L"%s FAILED hr=0x%08X; resetting composition surface",
        stage ? stage : L"Render", static_cast<unsigned>(hr));
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, buf, DiagnosticLogLevel::Warning);

    if (scope == CompositionRecoveryScope::DesktopOutputs)
        ResetDesktopOutputComposition();
    else
        ResetCompositionRenderCaches();

    if (!compositionRenderRecoveryPending_ && hwnd_ && IsWindow(hwnd_))
    {
        compositionRenderRecoveryPending_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

HRESULT DesktopApp::EnsureDesktopOutputComposition()
{
    RECT client{};
    POINT screenOrigin{};
    if (!dcompDevice_ || !dcompVisual_ || !hwnd_ ||
        !GetClientRect(hwnd_, &client) || IsRectEmpty(&client) ||
        !ClientToScreen(hwnd_, &screenOrigin))
        return E_UNEXPECTED;
    if (!desktopOutputCompositions_.empty() &&
        EqualRect(&client, &desktopOutputClientBounds_) &&
        screenOrigin.x == desktopOutputScreenOrigin_.x &&
        screenOrigin.y == desktopOutputScreenOrigin_.y)
        return S_OK;

    struct MonitorSample
    {
        RECT client;
        POINT screenOrigin;
        std::vector<DesktopOutputComposition> outputs;
    } sample{client, screenOrigin, {}};
    const auto collectOutput = [](HMONITOR, HDC, LPRECT screen, LPARAM param) -> BOOL {
        auto& geometry = *reinterpret_cast<MonitorSample*>(param);
        RECT local = *screen;
        OffsetRect(&local, -geometry.screenOrigin.x, -geometry.screenOrigin.y);
        RECT bounds{};
        if (IntersectRect(&bounds, &local, &geometry.client) &&
            std::none_of(geometry.outputs.begin(), geometry.outputs.end(),
                [&](const auto& existing) { return EqualRect(&existing.bounds, &bounds) != FALSE; }))
        {
            auto& output = geometry.outputs.emplace_back();
            output.bounds = bounds;
        }
        return TRUE;
    };
    if (!EnumDisplayMonitors(nullptr, nullptr, collectOutput,
            reinterpret_cast<LPARAM>(&sample)) || sample.outputs.empty())
        return HRESULT_FROM_WIN32(ERROR_NOT_READY);

    ComPtr<IDCompositionVisual2> background, foreground;
    HRESULT hr = dcompDevice_->CreateVisual(&background);
    if (SUCCEEDED(hr)) hr = dcompDevice_->CreateVisual(&foreground);
    if (FAILED(hr)) return hr;
    // Preserve the native layer order. The sRGB tiles own the desktop pixels
    // and are clipped to the physical output bounds when replayed.
    ResetDesktopOutputComposition();
    hr = dcompVisual_->AddVisual(background.Get(), TRUE, nullptr);
    if (FAILED(hr)) return hr;
    desktopBackgroundCompositionVisual_ = std::move(background);
    hr = dcompVisual_->AddVisual(foreground.Get(), TRUE, nullptr);
    if (SUCCEEDED(hr))
    {
        desktopForegroundCompositionVisual_ = std::move(foreground);
        hr = SyncDesktopCompositionRootZOrder();
    }
    if (FAILED(hr))
    {
        ResetDesktopOutputComposition();
        return hr;
    }
    desktopOutputClientBounds_ = client;
    desktopOutputScreenOrigin_ = screenOrigin;
    desktopOutputCompositions_ = std::move(sample.outputs);
    return S_FALSE;
}

void DesktopApp::ResetDesktopOutputComposition()
{
    ++desktopOutputGeneration_;
    const auto backgroundTiles = std::exchange(desktopSrgbTiles_, {});
    const auto foregroundTiles = std::exchange(foregroundSrgbTiles_, {});
    const auto root = dcompVisual_;
    const auto background = std::move(desktopBackgroundCompositionVisual_);
    const auto foreground = std::move(desktopForegroundCompositionVisual_);
    desktopOutputCompositions_.clear();
    desktopBackdropFullCollectionPending_ = true;
    ResetPointerInteractionDamage();
    desktopSceneRecorder_.Reset();

    // Compositor calls can reenter the window procedure. Release only the
    // previous layout's tiles and visuals after clearing the live state.
    for (const auto* tiles : {&backgroundTiles, &foregroundTiles})
        for (const auto& tile : *tiles) desktopBackdropCompositor_.RemoveSrgbContent(tile.key);
    if (root && background) (void)root->RemoveVisual(background.Get());
    if (root && foreground) (void)root->RemoveVisual(foreground.Get());
}

void DesktopApp::InitializeDockWindowTransition()
{
    dockWindowTransition_ =
        std::make_unique<DockWindowTransition>();
    if (!dockWindowTransition_->Initialize(
            instance_, &uiAnimationScheduler_,
            d2dDevice_.Get(), dcompDevice_.Get()))
        dockWindowTransition_.reset();
    snowdesktop::window_support::WindowSupport().SetNativeCapability(
        snowdesktop::window_support::Capability::MinimizeAnimation,
        dockWindowTransition_ && dockWindowTransition_->ReadyForAnimation());
    if (dockWindowTransition_)
    {
        dockWindowTransition_->EnableHelperRouting();
        dockWindowTransition_->SetAnimationPreferencesProvider([this](const RECT& anchor) {
            const auto monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
            return DockWindowTransition::AnimationPreferences{
                DockWindowEffectForMonitor(monitor), static_cast<int>(DockLayoutForMonitor(monitor).position)};
        });
        dockWindowTransition_->SetMinimizeCompletionCallbacks(
            [this](HWND window, std::optional<RECT> requestedAnchor)
                -> std::optional<DockWindowTransition::MinimizeTarget> {
                if (!generalSettings_.dockEnabled || reloading_) return std::nullopt;
                RECT anchor = requestedAnchor.value_or(RECT{});
                if (const auto card = ResolveDockThumbnailTransitionAnchor(window, requestedAnchor, false))
                    anchor = *card;
                else if (!requestedAnchor)
                {
                    const HMONITOR sourceMonitor = MonitorFromWindow(
                        DockWindowTransition::ResolveImageWindow(window), MONITOR_DEFAULTTONEAREST);
                    bool foundOnMonitor = false;
                    const auto tracks = [window](const auto& state) {
                        return state.window == window || std::find(state.trackedWindows.begin(),
                            state.trackedWindows.end(), window) != state.trackedWindows.end();
                    };
                    for (const auto& container : containers_)
                    {
                        auto* dock = dynamic_cast<DockContainer*>(container.get());
                        if (!dock) continue;
                        const auto* host = FindPersistentDockHost(dock);
                        if ((!host || !host->active) && (!customDesktopVisible_ || desktopIconsHidden_)) continue;
                        for (const auto& slot : dock->GetSlots())
                        {
                            if (!slot || !slot->GetItem()) continue;
                            const Item* item = slot->GetItem();
                            bool matches = false;
                            DockContainer::WindowTitleGroup titleGroup;
                            if (const auto* running = dynamic_cast<const DockRunningItem*>(item))
                            {
                                const size_t index = running->GetRunningIndex();
                                if (index < dockUnpinnedRunningApps_.size())
                                {
                                    const auto& state = dockUnpinnedRunningApps_[index];
                                    matches = state.presence.Interactive() && tracks(state);
                                    titleGroup = dock->RunningTitleGroup(index);
                                }
                            }
                            else
                            {
                                size_t index = items_.size();
                                if (const auto* entry = dynamic_cast<const DockEntryItem*>(item))
                                {
                                    if (entry->GetEntryType() == DockEntryType::DesktopItem)
                                    {
                                        index = FindItemIndexByKey(entry->GetReference());
                                        titleGroup = dock->EntryTitleGroup(entry->GetEntryIndex());
                                    }
                                }
                                else if (const auto* frequent = dynamic_cast<const DockFrequentItem*>(item))
                                    index = frequent->GetItemIndex();
                                if (index < items_.size())
                                {
                                    const auto state = dockRunningWindows_.find(DockItemWindowKey(items_[index]));
                                    matches = state != dockRunningWindows_.end() && state->second.running && tracks(state->second);
                                }
                            }
                            if (!matches) continue;
                            const RECT base = item->GetBounds();
                            RECT candidate = dock->WindowTitleIconRect(
                                base, dock->GetElementVisualRect(base, lastMousePoint_), titleGroup);
                            RECT intersection{};
                            const RECT viewport = dock->GetInteractiveBounds();
                            if (!IntersectRect(&intersection, &candidate, &viewport)) continue;
                            MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&candidate), 2);
                            const bool sameMonitor = MonitorFromRect(&candidate, MONITOR_DEFAULTTONEAREST) == sourceMonitor;
                            if (sameMonitor || IsRectEmpty(&anchor)) anchor = candidate;
                            if (sameMonitor)
                            {
                                foundOnMonitor = true;
                                break;
                            }
                        }
                        if (foundOnMonitor) break;
                    }
                }
                if (IsRectEmpty(&anchor)) return std::nullopt;
                const HMONITOR monitor = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
                HWND dockWindow = nullptr;
                for (const auto& host : persistentDockHosts_)
                    if (host && host->active && host->container && host->monitor == monitor)
                    { dockWindow = host->hwnd; break; }
                return DockWindowTransition::MinimizeTarget{dockWindow, monitor, anchor};
            },
            [this](const DockWindowTransition::MinimizeTarget& target) {
                // The observer retains the Dock selected by the original
                // action, including a click on a different monitor. Reuse it
                // for native animations instead of resolving from the source.
                const HWND receiver = controlHwnd_ ? controlHwnd_ : hwnd_;
                if (generalSettings_.dockEnabled && !reloading_ &&
                    dockSettings_.summonOnAppMinimize &&
                    !snowdesktop::dock_minimize::CurrentShowDesktopAction(receiver) &&
                    !RecheckFullscreenSource(target.monitor).has_value())
                {
                    for (const auto& host : persistentDockHosts_)
                        if (host && host->active && host->hwnd == target.dock &&
                            host->monitor == target.monitor && IsWindow(host->hwnd))
                        {
                            KeepDockTopmostForAction(target.anchor);
                            break;
                        }
                }
                PersistentDockHost* matching = nullptr;
                snowdesktop::dock_minimize_completion::DismissForFullscreen(target,
                    [this, &matching](const auto& candidate) {
                        for (const auto& host : persistentDockHosts_)
                            if (host && host->active && host->container && host->hwnd == candidate.dock &&
                                host->monitor == candidate.monitor && IsWindow(host->hwnd))
                            { matching = host.get(); return true; }
                        return false;
                    },
                    [this](HMONITOR monitor) { return RecheckFullscreenSource(monitor).has_value(); },
                    [this, &matching](const auto&) {
                        auto& host = *matching;
                        if (host.promoted)
                            CloseFloatingDock(host, FloatingDockCloseFocusPolicy::PreserveCurrent);
                        else if (host.passivelyRevealed)
                        {
                            host.passivelyRevealed = false;
                            host.passiveRevealTick = host.passiveLeaveStartTick = 0;
                            host.windowRegionPending = true;
                            RefreshFloatingDockVisibilityState();
                            if (statusBar_) statusBar_->RefreshDockState(host.monitor);
                            UpdatePersistentDockHostVisibility(host);
                            InvalidateFloatingDockWindow(host, true);
                        }
                    });
            });
        dockWindowTransition_->SetOcclusionRectsProvider([this](const RECT& dockAnchor) {
            return GetDockWindowTransitionOcclusionRects(dockAnchor, false);
        });
        dockWindowTransition_->SetPresentationCallback([this](HWND presentation) {
            if (!presentation) ReleaseTemporaryDockActionPromotion();
            ApplyFloatingDockLayerPolicy();
            if (presentation && !dockSettings_.minimizeWindowsIntoApplicationIcon)
                EnsureUiAnimationFrame();
        });
        dockWindowTransition_->SetDiagnosticCallback([this](const wchar_t* message) {
            snowdesktop::dock_taskbar_diagnostics::Record(message,
                dockWindowTransition_->GetPresentationWindow());
            if (std::wcsncmp(message, L"Dock taskbar phase:", 19) == 0)
                return; // Buffered until the bounded observation ends.
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Dock, message, DiagnosticLogLevel::Debug);
        });
    }

}

bool DesktopApp::RequestGraphicsDeviceRecovery(const wchar_t* stage, HRESULT hr)
{
    if (graphicsDeviceRecovery_.Pending()) return true;
    const HRESULT reason = d3dDevice_
        ? d3dDevice_->GetDeviceRemovedReason() : S_OK;
    if (!snowdesktop::GraphicsDeviceRecovery::IsDeviceFailure(hr, reason))
        return false;
    if (graphicsDeviceRecovery_.Request())
    {
        wchar_t message[256]{};
        swprintf_s(message,
            L"%s FAILED hr=0x%08X removedReason=0x%08X; queued graphics device recovery",
            stage ? stage : L"Graphics", static_cast<unsigned>(hr),
            static_cast<unsigned>(reason));
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message, DiagnosticLogLevel::Warning);
        // A failed startup cannot reach the detailed-log switches. Identify
        // the failing adapter while the original device is still available.
        if (desktopStartupPresentationPending_ && d3dDevice_ &&
            !snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Rendering))
        {
            ComPtr<IDXGIDevice> device;
            if (SUCCEEDED(d3dDevice_.As(&device)))
                LogGraphicsAdapter(device.Get(), DiagnosticLogLevel::Warning);
        }
    }
    return true;
}

void DesktopApp::ReleaseGraphicsDeviceResources()
{
    ResetWindowEdgeReveal();
    snowdesktop::window_support::WindowSupport().SetNativeCapability(
        snowdesktop::window_support::Capability::MinimizeAnimation, false);
    // Run only between frames, after every BeginDraw has unwound. Keep Lua
    // instances, layout and user state intact.
    CancelStatusBarActivation();
    DestroyDragHintWindow();
    EndDesktopPassthrough(false);
    systemPanel_.reset();
    if (statusBar_) statusBar_->ReleaseGraphicsResources();
    if (dockWindowTransition_)
    {
        dockWindowTransition_->SetPresentationCallback({});
        dockWindowTransition_->SetOcclusionRectsProvider({});
        dockWindowTransition_->SetDiagnosticCallback({});
    }
    dockWindowTransition_.reset();
    ResetCompositionRenderCaches();
    popupAnimationOverlay_ = {};
    luaWidgetPanelAnimationOverlay_ = {};
    pageNotifyTooltip_.Close();
    navHotEdgeTooltip_.Close();
    dockTitleTooltip_.Close();
    luaWidgetTooltip_.Close();
    operationHint_.Close();
    operationHintKind_ = OperationHint::None;
    const auto releaseRoot = [](auto& target, auto& visual) {
        if (target) (void)target->SetRoot(nullptr);
        visual.Reset();
        target.Reset();
    };
    releaseRoot(dcompTarget_, dcompVisual_);
    compositionCommitPending_ = false;
    compositionRenderRecoveryPending_ = false;
    for (const auto& host : persistentDockHosts_)
    {
        if (!host) continue;
        ResetFloatingDockCompositionResources(*host);
        releaseRoot(host->dcompTarget, host->dcompVisual);
        host->compositionRenderRecoveryPending = false;
    }
    ResetFloatingPopupCompositionResources();
    floatingPopupDcompLiveVisual_.Reset();
    releaseRoot(floatingPopupDcompTarget_, floatingPopupDcompVisual_);
    floatingPopupSurfaces_.EndLocalRecovery();
    releaseRoot(dragPreviewDcompTarget_, dragPreviewDcompVisual_);
    ResetQuickNavCompositionResources();
    releaseRoot(quickNavigation_->dcompTarget, quickNavigation_->dcompVisual);
    quickNavigation_->dcompEffect.Reset();
    quickNavigation_->dcompScaleTransform.Reset();
    quickNavigation_->dcompDevice.Reset();
    quickNavigation_->compositionRenderRecoveryPending = false;
    if (widgetEngine_) widgetEngine_->ResetGraphicsResources(nullptr);
    if (d3dImmediateContext_) d3dImmediateContext_->ClearState();
}

void DesktopApp::ProcessGraphicsDeviceRecovery()
{
    if (!startupInitializationComplete_ || exitRequested_)
        return;
    if (!graphicsDeviceRecovery_.Pending())
    {
        // Also detect loss when all surfaces are idle or an inner renderer
        // returned a generic E_FAIL instead of propagating the DXGI HRESULT.
        (void)RequestGraphicsDeviceRecovery(L"Device health", S_OK);
        ComPtr<IDCompositionDevice> device;
        if (!graphicsDeviceRecovery_.Pending() && dcompDevice_ &&
            SUCCEEDED(dcompDevice_.As(&device)))
        {
            BOOL valid = TRUE;
            const HRESULT hr = device->CheckDeviceState(&valid);
            if (FAILED(hr)) (void)RequestGraphicsDeviceRecovery(L"CheckDeviceState", hr);
            else if (!valid)
                (void)RequestGraphicsDeviceRecovery(L"CheckDeviceState", DXGI_ERROR_DEVICE_REMOVED);
        }
    }
    const bool drawing = compositionPaintInProgress_ ||
        desktopWidgetCompositionDrawInProgress_ ||
        dragPreviewCompositionPaintInProgress_ ||
        floatingPopupCompositionPaintInProgress_ ||
        quickNavigation_->compositionPaintInProgress || IsAnyPersistentDockHostPainting();
    if (!graphicsDeviceRecovery_.Ready(GetTickCount64(), drawing)) return;

    const bool duringStartup = desktopStartupPresentationPending_;
    if (duringStartup)
        WriteDiagnosticLogEntry(L"Startup graphics device lost; retrying once with WARP",
            DiagnosticLogLevel::Warning);
    ReleaseGraphicsDeviceResources();
    if (duringStartup)
    {
        // The hidden desktop and input windows still belong to the startup
        // handoff. Drop their old WinRT surfaces without changing ownership.
        desktopBackdropCompositor_.Reset();
        for (const auto& host : persistentDockHosts_)
        {
            if (!host) continue;
            host->backdrop.Reset();
            // SyncPersistentDockHosts initializes the hidden pair on resize.
            host->backdropRecoveryPending = false;
        }
    }
    // Rebinding a target to the surviving layered desktop HWND did not restore
    // input after TDR: native Shell menus still received clicks. Retire that
    // HWND through its normal cleanup and rebuild its input/presentation pair.
    // Hidden native-desktop mode keeps its independent Dock window lifecycle.
    const bool rebuildDesktopWindow = !duringStartup && customDesktopVisible_;
    if (rebuildDesktopWindow && hwnd_ && IsWindow(hwnd_))
        DestroyWindow(hwnd_);
    HRESULT hr = InitGraphicsDevices();
    // Explorer recovery may temporarily remove the desktop HWND. Rebuild the
    // device even then: CreateDesktopOverlayWindow otherwise keeps retrying
    // target creation on the lost device and can never restore that HWND.
    if (SUCCEEDED(hr) && duringStartup && !IsWindow(hwnd_))
        hr = HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    if (SUCCEEDED(hr) && hwnd_ && IsWindow(hwnd_))
    {
        hr = dcompDevice_->CreateTargetForHwnd(hwnd_, FALSE, &dcompTarget_);
        if (SUCCEEDED(hr)) hr = dcompDevice_->CreateVisual(&dcompVisual_);
        if (SUCCEEDED(hr)) hr = dcompTarget_->SetRoot(dcompVisual_.Get());
        if (SUCCEEDED(hr)) hr = EnsureDesktopOutputComposition();
    }
    graphicsDeviceRecovery_.Complete(GetTickCount64(), SUCCEEDED(hr));
    if (FAILED(hr))
    {
        wchar_t message[192]{};
        swprintf_s(message, L"Graphics device recovery FAILED hr=0x%08X; %s",
            static_cast<unsigned>(hr), duringStartup ? L"startup WARP retry exhausted" : L"retry in 2000 ms");
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, message, DiagnosticLogLevel::Warning);
        return;
    }
    if (widgetEngine_) widgetEngine_->ResetGraphicsResources(d2dContext_.Get());
    InitializeDockWindowTransition();
    desktopBackdropFullCollectionPending_ = true;
    if (duringStartup)
    {
        // Keep presentation disabled. Run submits the replacement frame
        // before exposing the tray, the bars or the desktop input window.
        SyncStatusBarWhenDesktopReady();
        (void)SyncPersistentDockHosts();
        return;
    }
    AddTrayIcon(true);
    if (rebuildDesktopWindow)
    {
        // This restores OLE registration, Shell notifications, widget timers,
        // backdrop and Dock windows without restarting Lua or resetting data.
        // If Explorer is unavailable, the existing host watcher retries later.
        RecoverDesktopHostAfterExplorerRestart();
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, hwnd_ && IsWindow(hwnd_)
            ? L"Graphics recovery desktop HWND recreated"
            : L"Graphics recovery waiting for desktop host recreation");
    }
    SyncStatusBarWhenDesktopReady();
    // Desktop teardown also removes the Dock HWNDs. Rebuild them against the
    // restored status-bar layout so the first frame can present the merged strip.
    const bool dockHostsRebuilt = rebuildDesktopWindow && hwnd_ && IsWindow(hwnd_) &&
        !ExplorerRecoveryActive() && SyncPersistentDockHosts();
    const auto repaint = [](HWND window) {
        if (window && IsWindow(window)) InvalidateRect(window, nullptr, FALSE);
    };
    repaint(hwnd_);
    if (!dockHostsRebuilt)
        for (const auto& host : persistentDockHosts_)
            if (host) repaint(host->hwnd);
    // A failed popup frame now hides its native input surface. Hidden windows
    // cannot recover through WM_PAINT alone after the bounded retry expires.
    if (ShouldShowFloatingPopupWindow()) UpdateFloatingPopupWindowBounds(true);
    repaint(quickNavigation_->hwnd);
    repaint(dragPreviewHwnd_);
    EnsureUiAnimationFrame();
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Rendering, L"Graphics devices recreated; surface repaints requested");
}
