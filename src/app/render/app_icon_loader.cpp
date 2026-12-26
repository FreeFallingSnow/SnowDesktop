#include "app/widgets/native_widget_layer.h"
#include "app/app.h"
#include "app/layout/grid_geometry.h"
#include "ui/input/private_pointer.h"
#include "common/l10n.h"
#include "app/tray/desktop_icon_visibility_menu.h"
#include "app/navigation/quick_navigation_state.h"
#include "dock/dock_window_transition.h"
#include "diagnostics/diagnostic_log.h"
#include "widget/runtime/widget_engine.h"
#include "settings/general_settings.h"
#include "app/shell/icon_load_task.h"
#include "common/utils.h"
#include "icons/shell_icon_bitmap.h"
#include "icons/icon_render_rules.h"
#include "layout/category_collection_rules.h"
#include "settings/settings_controller.h"
#include "app/dock/persistent_dock_host.h"
#include "shell/shortcut_category_target.h"
#include "platform/pending_window_message.h"
#include "app/shell/shell_icon_request.h"
#include "app/shell/initial_icon_bitmap.h"
#include "shell/shell_call_diagnostics.h"
#include "icons/icon_load_diagnostics.h"
#include "diagnostics/performance_trace.h"

#include "layout/popup_icon_load_rules.h"
#include "shell/shortcut_application_rules.h"

#include <algorithm>

namespace shellCalls = snowdesktop::shell_call_diagnostics;

// Asynchronous icon-loading lifecycle.

namespace
{
void ClampAlphaToColorKey(HBITMAP bitmap, COLORREF key)
{
    if (!bitmap) return;
    BITMAP bm{};
    if (GetObjectW(bitmap, sizeof(bm), &bm) == 0 || bm.bmBitsPixel != 32 || !bm.bmBits) return;
    const int width = bm.bmWidth;
    const int height = std::abs(bm.bmHeight);
    auto* pixels = static_cast<std::uint32_t*>(bm.bmBits);
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t alpha = (pixels[i] >> 24) & 0xff;
        const uint8_t red = (pixels[i] >> 16) & 0xff;
        const uint8_t green = (pixels[i] >> 8) & 0xff;
        const uint8_t blue = pixels[i] & 0xff;
        if (alpha < 250 && (int(red) + int(green) + int(blue)) < 150)
            pixels[i] = 0;
    }
    (void)key;
}

bool DecodeDemoIconPixels(const std::filesystem::path& path,
    int targetPixels, std::vector<std::uint32_t>& pixels,
    int& width, int& height)
{
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr,
            GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)))
        return false;

    UINT sourceWidth = 0;
    UINT sourceHeight = 0;
    if (FAILED(frame->GetSize(&sourceWidth, &sourceHeight)) ||
        sourceWidth == 0 || sourceHeight == 0)
        return false;
    const double scale = std::min({ 1.0,
        static_cast<double>(targetPixels) / sourceWidth,
        static_cast<double>(targetPixels) / sourceHeight });
    const UINT scaledWidth = std::max(1U,
        static_cast<UINT>(std::lround(sourceWidth * scale)));
    const UINT scaledHeight = std::max(1U,
        static_cast<UINT>(std::lround(sourceHeight * scale)));
    IWICBitmapSource* source = frame.Get();
    if (scaledWidth != sourceWidth || scaledHeight != sourceHeight)
    {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), scaledWidth, scaledHeight,
                WICBitmapInterpolationModeFant)))
            return false;
        source = scaler.Get();
    }
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0,
            WICBitmapPaletteTypeCustom)))
        return false;

    width = static_cast<int>(scaledWidth);
    height = static_cast<int>(scaledHeight);
    pixels.resize(static_cast<std::size_t>(width) * height);
    const UINT stride = scaledWidth * sizeof(std::uint32_t);
    return SUCCEEDED(converter->CopyPixels(nullptr, stride,
        stride * scaledHeight, reinterpret_cast<BYTE*>(pixels.data())));
}
}

void DesktopApp::StartDemoIconLoader()
{
    {
        std::lock_guard lock(demoIconLoaderMutex_);
        if (demoIconLoaderRunning_ || demoIconLoaderThread_.joinable())
            return;
        demoIconLoaderRunning_ = true;
    }
    demoIconLoaderThread_ = std::thread([this]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (true)
        {
            DemoIconLoadTask task;
            {
                std::unique_lock lock(demoIconLoaderMutex_);
                demoIconLoaderCv_.wait(lock, [this] {
                    return !demoIconLoaderQueue_.empty() ||
                        !demoIconLoaderRunning_;
                });
                if (!demoIconLoaderRunning_)
                    break;
                task = std::move(demoIconLoaderQueue_.front());
                demoIconLoaderQueue_.pop_front();
            }

            auto result = std::make_unique<DemoIconDecodeResult>();
            result->generation = task.generation;
            result->visualIndex = task.visualIndex;
            constexpr int kDemoSourcePixels = 96;
            if (DecodeDemoIconPixels(task.path, kDemoSourcePixels,
                    result->pixels, result->width, result->height) &&
                task.beautify.enabled)
            {
                if (!snowdesktop::icon_beautify::PrepareCanvas(result->pixels, result->width, result->height, true))
                    result->pixels.clear();
                const auto edge = task.beautify.mode == 0
                    ? snowdesktop::icon_beautify::DetectPlateFill(
                        result->pixels, result->width, result->height)
                    : std::nullopt;
                result->needsGlassBackdrop = task.beautify.enabled && task.beautify.glassEnabled && !edge;
                result->pixels = snowdesktop::icon_beautify::Render(
                    result->pixels, result->width, result->height,
                    task.beautify, edge);
            }
            if (result->pixels.empty())
            {
                std::lock_guard lock(demoIconLoaderMutex_);
                if (task.generation == demoIconLoadGeneration_)
                {
                    demoIconLoaderPending_[task.visualIndex] = false;
                    demoIconLoaderFailed_[task.visualIndex] = true;
                }
                continue;
            }
            if (!PostMessageW(hwnd_, kDemoIconDecodedMessage, 0,
                    reinterpret_cast<LPARAM>(result.get())))
            {
                std::lock_guard lock(demoIconLoaderMutex_);
                if (task.generation == demoIconLoadGeneration_)
                    demoIconLoaderPending_[task.visualIndex] = false;
                continue;
            }
            result.release();
        }
        CoUninitialize();
    });
}

void DesktopApp::StopDemoIconLoader()
{
    {
        std::lock_guard lock(demoIconLoaderMutex_);
        demoIconLoaderRunning_ = false;
        demoIconLoaderQueue_.clear();
        demoIconLoaderPending_.fill(false);
        demoIconLoaderFailed_.fill(false);
    }
    demoIconLoaderCv_.notify_all();
    if (demoIconLoaderThread_.joinable())
        demoIconLoaderThread_.join();
    if (hwnd_)
    {
        MSG message{};
        while (snowdesktop::TakePendingWindowMessage(message, hwnd_,
                kDemoIconDecodedMessage) == snowdesktop::PendingWindowMessage::Ready)
            delete reinterpret_cast<DemoIconDecodeResult*>(message.lParam);
    }
}

void DesktopApp::ResetDemoIconLoader()
{
    {
        std::lock_guard lock(demoIconLoaderMutex_);
        ++demoIconLoadGeneration_;
        demoIconLoaderQueue_.clear();
        demoIconLoaderPending_.fill(false);
        demoIconLoaderFailed_.fill(false);
    }
    for (auto& bitmap : demoIdentityIconBitmaps_)
    {
        iconGlassBackdrop_.erase(bitmap.Get());
        bitmap.Reset();
    }
}

void DesktopApp::QueueDemoIdentityBitmap(std::size_t visualIndex)
{
    if (!demoIdentityAssetsAvailable_ ||
        visualIndex >= demoIdentityIconPaths_.size() ||
        demoIdentityIconPaths_[visualIndex].empty())
        return;
    {
        std::lock_guard lock(demoIconLoaderMutex_);
        if (!demoIconLoaderRunning_)
            return;
        if (demoIconLoaderPending_[visualIndex] ||
            demoIconLoaderFailed_[visualIndex])
            return;
        demoIconLoaderPending_[visualIndex] = true;
        demoIconLoaderQueue_.push_back(DemoIconLoadTask{
            demoIconLoadGeneration_, visualIndex,
            demoIdentityIconPaths_[visualIndex], iconBeautifySettings_ });
    }
    demoIconLoaderCv_.notify_one();
}

void DesktopApp::OnDemoIconDecoded(LPARAM lParam)
{
    std::unique_ptr<DemoIconDecodeResult> result(
        reinterpret_cast<DemoIconDecodeResult*>(lParam));
    if (!result || result->visualIndex >= demoIdentityIconBitmaps_.size())
        return;
    {
        std::lock_guard lock(demoIconLoaderMutex_);
        if (result->generation != demoIconLoadGeneration_)
            return;
        demoIconLoaderPending_[result->visualIndex] = false;
    }
    if (!d2dContext_ || result->width <= 0 || result->height <= 0 ||
        result->pixels.size() != static_cast<std::size_t>(result->width) *
            result->height)
        return;

    const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
            D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(d2dContext_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(result->width),
                static_cast<UINT32>(result->height)),
            result->pixels.data(),
            static_cast<UINT32>(result->width * sizeof(std::uint32_t)),
            &properties, &bitmap)))
        return;
    iconGlassBackdrop_.erase(demoIdentityIconBitmaps_[result->visualIndex].Get());
    iconGlassBackdrop_[bitmap.Get()] = result->needsGlassBackdrop;
    demoIdentityIconBitmaps_[result->visualIndex] = std::move(bitmap);
    InvalidateDragStaticScene();
    if (hwnd_ && IsWindow(hwnd_))
        InvalidateRect(hwnd_, nullptr, FALSE);
    InvalidateFloatingDockWindow(false);
    if (quickNavigation_->open)
        InvalidateQuickNavigationWindow();
}

void DesktopApp::StartIconLoader() {}

void DesktopApp::DrainBackgroundShellWork()
{
    layoutSaveQueue_.Drain();
    if (exitRequested_ || compositionPaintInProgress_ || floatingPopupCompositionPaintInProgress_ || reloading_ ||
        !pendingRenames_.empty() ||
        (dockWindowTransition_ && dockWindowTransition_->IsActive()))
        return; // The maintenance timer retries after the interaction fence.
    if (HasActiveContextMenuSession())
    {
        const HWND activeMenu = snowdesktop::modern_menu::ActiveRootWindow();
        if (activeMenu && activeMenu == nativeDesktopArrangeMenu_)
            shellModelWork_.Drain(std::chrono::milliseconds(4), kNativeDesktopArrangeWorkKey);
        if (snowdesktop::tray_context_menu::AllowsDesktopIconRefresh(activeMenu))
        {
            // The tray menu's refresh timer can submit a read while open.
            // Deliver that read and desktop icon pixels through the same fence.
            shellModelWork_.Drain(std::chrono::milliseconds(4), L"desktop-read");
            iconWork_.DrainImages(std::to_wstring(iconLoadSerial_) + L"\nD\n");
        }
        return;
    }
    if (renameController_.IsActive())
    {
        // Pixels can update in place while shortcut classification and folder
        // results wait to update membership and rebuild views after editing.
        iconWork_.DrainImages();
        return;
    }
    snowdesktop::performance::Scope deliveryScope("shell.refresh", "delivery");
    // Directory results can fill a newly opened drop destination while the
    // pointer is still held. The delivery mailbox defers all source/model edits.
    folderPreviewTargetReads_.Drain();
    folderReadWork_.Drain();
    networkFolderReadWork_.Drain();
    RetryFolderReads();
    const bool fileOperationActive = shellFileOperationInFlight_ > 0;
    const bool pointerInteraction = dragSession_.HasContext() || dragDropController_.IsTransportActive() || mouseDown_;
    if (fileOperationActive || pointerInteraction)
    {
        // A silent storage move can span many frames. Existing icons can
        // accept pixels while listing, shortcut and membership changes wait.
        if (dockContentMigrationInFlight_ && fileOperationActive && !pointerInteraction)
        {
            iconWork_.DrainImages();
            dockIconWork_.Drain();
        }
        // Running-Dock lookup completions update only this gesture's pin
        // capability and indicator; actual pin commits retain the idle fence.
        if (dockRunningDrag_)
            shellVisualWork_.Drain(std::chrono::milliseconds(4), L"dock-running-drag:");
        // A newly opened folder can need its shortcut target before it can
        // request the listing. Keep other model deliveries behind the fence.
        if (fileOperationActive && !pointerInteraction && dockFolderPopupOpen_ && dockFolderPopupLoading_)
            shellVisualWork_.Drain(std::chrono::milliseconds(4), L"dock-target:");
        // First pixels/refinement update only the current popup's presentation;
        // source containers and all ordinary model deliveries remain fenced.
        if (dockFolderPopupOpen_ && popupAnimation_.IsInteractive())
        {
            const auto prefix = folderPreview_ && folderPreview_->inlineBounds
                ? InlineFolderPreviewIconRequestPrefix(iconLoadSerial_, folderPreview_->hostWidgetId)
                : std::to_wstring(iconLoadSerial_) + L"\nF\n" + kDockFolderPopupWidgetId + L"\n";
            iconWork_.Drain(prefix);
        }
        return;
    }
    // Superseding a queued layout save can cancel its callback altogether.
    // Discard that plan even if the replacement write has not finished yet.
    using Outcome = DesktopContentCheckpoint::Outcome;
    if (desktopContentCheckpoint_.complete && desktopContentCheckpoint_.revision != layoutSaveRevision_)
        desktopContentCheckpoint_.outcome = Outcome::Superseded;
    if (desktopContentCheckpoint_.outcome != Outcome::Pending)
    {
        auto checkpoint = std::exchange(desktopContentCheckpoint_, {});
        checkpoint.complete(checkpoint.outcome);
        if (shellFileOperationInFlight_) return;
    }
    folderReadDelivery_.Drain(
        [this](const auto& key) { return folderReadVersions_[key]; },
        [this](auto& snapshot) { ApplyFolderRefresh(snapshot); });
    iconWork_.Drain();
    dockIconWork_.Drain();
    dockIdentityWork_.Drain();
    if (dockWindowThumbnails_.Drain())
    {
        InvalidateDragStaticScene(false);
        InvalidateDockRects();
    }
    shellVisualWork_.Drain();
    shellModelWork_.Drain();
    appIndexWork_.Drain();
    clipboardReadWork_.Drain();
    BeginNewItemRename(ApplyPendingNewItems());
}

void DesktopApp::QueueIconTask(IconLoadTask value)
{
    auto input = std::make_shared<IconLoadTask>(std::move(value));
    const auto& identity = input->isDesktopItem ? input->layoutKey : input->folderPath;
    // Resolve UI-owned appearance/preview state before entering the worker.
    // Thumbnail classification is only known after extraction.
    const std::array styles{
        snowdesktop::icon_beautify::Normalize(ResolveIconAppearance(identity, false)),
        snowdesktop::icon_beautify::Normalize(ResolveIconAppearance(identity, true))};
    const auto preparePixels = [styles, subject = iconShadows_.subject, preparation = preparedIconPixels_.Preparation()](const std::shared_ptr<IconLoadResult>& result) {
        if (!result->bitmap) return;
        try
        {
            preparation->Run([&] {
                auto prepared = std::make_shared<snowdesktop::icon_styled_pixels::Prepared>();
                if (snowdesktop::icon_styled_pixels::Prepare(result->bitmap,
                        styles[result->iconIsMediaThumbnail ? 1 : 0], false, false, *prepared, subject))
                    result->preparedPixels = std::move(prepared);
            });
        }
        catch (...)
        {
            // Prewarming is optional: retain the successfully extracted image
            // and its normal delivery/fallback even if CPU preparation fails.
        }
    };
    const auto key = input->requestKey;
    const auto queuedAt = GetTickCount64();
    // Share first pixels across desktop/mapping/popup consumers, independent of
    // their delivery generation. Version and requested size stay in the key.
    static const auto shortcutCache = std::make_shared<snowdesktop::initial_icon_bitmap::ShortcutCache>();
    const auto cache = shortcutCache; // Outstanding workers retain their own lifetime.
    const auto& source = input->parsingName.empty() ? input->folderPath : input->parsingName;
    const bool shortcut = snowdesktop::shortcut_application_rules::HasExtension(source, L".lnk") ||
        snowdesktop::shortcut_application_rules::HasExtension(source, L".url");
    const auto cacheKey = shortcut && !input->sourceStamp.empty() &&
            input->sourceStamp.find(L"unknown") == std::wstring::npos
        ? ToUpperInvariant(source) + L"\n" + std::to_wstring(input->requestedSize) + input->sourceStamp
        : std::wstring{};
    const auto makeResult = [input] {
        auto result = std::shared_ptr<IconLoadResult>(new IconLoadResult,
            [](IconLoadResult* value) {
                if (value->bitmap) DeleteObject(value->bitmap);
                delete value;
            });
        result->serial = input->serial;
        result->popupGeneration = input->popupGeneration;
        result->requestKey = input->requestKey;
        result->layoutKey = input->layoutKey;
        result->widgetId = input->widgetId;
        result->inlinePreviewHostId = input->inlinePreviewHostId;
        result->phase = input->phase;
        result->refinement.requestedSize = static_cast<std::uint16_t>(
            snowdesktop::icon_render_rules::SourcePixelsForTarget(input->requestedSize));
        result->isDesktopItem = input->isDesktopItem;
        result->folderPath = input->folderPath;
        return result;
    };
    auto image = [input, queuedAt, makeResult, cache, cacheKey, preparePixels] {
        auto& task = *input;
        const auto& tracePath = task.parsingName.empty() ? task.folderPath : task.parsingName;
        shellCalls::Context trace(
            task.phase == IconLoadPhase::Phase1 ? L"icon.phase1" : L"icon.phase2", tracePath);
        const auto started = GetTickCount64();
        auto result = makeResult();
        // First pixels must not wait for the system image list or shortcut
        // classification. Those providers have independent queues.
        if (task.sysIconIndex < 0 && task.phase == IconLoadPhase::Phase2)
        {
            SHFILEINFOW info{};
            const auto& path = task.parsingName.empty() ? task.folderPath : task.parsingName;
            if (shellCalls::Call(L"Metadata.SHGetFileInfo", [&] {
                    return SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info),
                                          SHGFI_SYSICONINDEX | SHGFI_TYPENAME);
                }))
            {
                task.sysIconIndex = info.iIcon;
                result->typeName = info.szTypeName;
            }
        }
        const auto metadataDone = GetTickCount64();
        result->sysIconIndex = task.sysIconIndex;
        if (!task.absolutePidl.get())
        {
            PIDLIST_ABSOLUTE pidl = nullptr;
            const auto& path = task.parsingName.empty() ? task.folderPath : task.parsingName;
            if (SUCCEEDED(shellCalls::Call(L"Pidl.SHParseDisplayName", [&] {
                    return SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr);
                })))
                task.absolutePidl.reset(pidl);
        }
        const auto pidlDone = GetTickCount64();
        const std::wstring_view representationName = task.parsingName.empty()
            ? std::wstring_view(task.folderPath) : std::wstring_view(task.parsingName);
        namespace shortcutRules = snowdesktop::shortcut_application_rules;
        const bool nameLooksApplicationLike = shortcutRules::ShouldUseShellIconOnly(representationName);
        bool shellFolder = false;
        if (task.phase == IconLoadPhase::Phase2)
        {
            ComPtr<IShellItem> shellItem;
            if (SUCCEEDED(shellCalls::Call(L"Attributes.SHCreateItemFromIDList",
                                           [&] {
                                               return SHCreateItemFromIDList(
                                                   task.absolutePidl.get(),
                                                   IID_PPV_ARGS(&shellItem));
                                           })) &&
                shellItem)
            {
                SFGAOF attributes = 0;
                if (SUCCEEDED(shellCalls::Call(L"Attributes.GetAttributes", [&] {
                        return shellItem->GetAttributes(SFGAO_FOLDER, &attributes);
                    })))
                    shellFolder = (attributes & SFGAO_FOLDER) != 0;
            }
        }
        const bool allowThumbnail = snowdesktop::icon_render_rules::ShouldRequestShellThumbnail(
            task.phase == IconLoadPhase::Phase2, nameLooksApplicationLike, shellFolder);
        const bool forShortcut = shortcutRules::HasExtension(representationName, L".lnk") ||
            shortcutRules::HasExtension(representationName, L".url");
        bool iconIsThumbnail = false;
        result->bitmap =
            task.absolutePidl.get()
                ? shellCalls::Call(L"Bitmap.GetHighResolution",
                                   [&] {
                                       return GetHighResolutionShellIconBitmap(
                                           task.absolutePidl.get(), task.sysIconIndex,
                                           result->bitmapSize, allowThumbnail, task.requestedSize,
                                           nameLooksApplicationLike && !shellFolder, forShortcut,
                                           representationName, &iconIsThumbnail);
                                   })
                : nullptr;
        if (task.phase == IconLoadPhase::Phase1 && result->bitmap)
            shellCalls::Call(L"Bitmap.ClampAlphaToColorKey", [&] {
                return ClampAlphaToColorKey(result->bitmap, kTransparentKey);
            });
        result->refinement.thumbnail = iconIsThumbnail;
        result->iconIsMediaThumbnail = snowdesktop::icon_render_rules::IsMediaThumbnail(
            iconIsThumbnail, shellFolder);
        if (!result->iconIsMediaThumbnail)
            cache->Put(cacheKey, result->bitmap, result->bitmapSize, task.phase == IconLoadPhase::Phase2);
        preparePixels(result);
        const auto finished = GetTickCount64();
        snowdesktop::icon_diagnostics::LogShellIconLoadTiming({
            task.phase == IconLoadPhase::Phase1 ? 1u : 2u, started - queuedAt,
            metadataDone - started, pidlDone - metadataDone, finished - pidlDone,
            finished - queuedAt, result->bitmap != nullptr, trace.Id(), representationName});
        return result;
    };
    auto apply = [this, key, queuedAt](std::shared_ptr<IconLoadResult> result) {
        if (!result) { iconLoaderPendingKeys_.erase(key); return false; }
        auto delivered = new IconLoadResult(*result);
        result->bitmap = nullptr;
        const auto beforeApply = GetTickCount64();
        const bool accepted = OnIconLoaded(0, reinterpret_cast<LPARAM>(delivered));
        if (!result->isDesktopItem && result->phase == IconLoadPhase::Phase1 &&
            (beforeApply - queuedAt >= 250 || !accepted))
        {
            const auto message = L"Folder first icon delivery: totalMs=" +
                std::to_wstring(beforeApply - queuedAt) + L" applyMs=" +
                std::to_wstring(GetTickCount64() - beforeApply) + L" accepted=" +
                std::to_wstring(accepted ? 1 : 0) + L" widget=" + result->widgetId +
                L" path=" + result->folderPath;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Icons, message.c_str());
        }
        return accepted;
    };
    bool submitted = false;
    if (input->phase == IconLoadPhase::Phase1)
    {
        auto localImage = [input, queuedAt, makeResult, cache, cacheKey, preparePixels] {
            const auto& path = input->parsingName.empty() ? input->folderPath : input->parsingName;
            shellCalls::Context trace(L"icon.local", path);
            const auto started = GetTickCount64();
            auto result = makeResult();
            result->sysIconIndex = input->sysIconIndex;
            const auto cached = cache->Get(cacheKey);
            if (cached)
            {
                result->bitmap = std::exchange(cached->bitmap, nullptr);
                result->bitmapSize = cached->size;
            }
            else result->bitmap = GetLocalIconResourceBitmap(path, result->bitmapSize, input->requestedSize);
            if (result->bitmap) ClampAlphaToColorKey(result->bitmap, kTransparentKey);
            preparePixels(result);
            if (snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Icons))
            {
                wchar_t timing[256]{};
                swprintf_s(timing, L"Local icon: queueMs=%llu readMs=%llu bitmap=%d cached=%d trace=%llu path=",
                    started - queuedAt, GetTickCount64() - started, result->bitmap ? 1 : 0,
                    cached ? 1 : 0, trace.Id());
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Icons, (std::wstring(timing) + path).c_str());
            }
            return result;
        };
        auto classify = [input, makeResult] {
            const auto& tracePath =
                input->parsingName.empty() ? input->folderPath : input->parsingName;
            shellCalls::Context trace(L"icon.shortcut", tracePath);
            const auto started = GetTickCount64();
            auto result = makeResult();
            result->phase = IconLoadPhase::Shortcut;
            const auto& path = input->parsingName.empty() ? input->folderPath : input->parsingName;
            namespace shortcutRules = snowdesktop::shortcut_application_rules;
            const bool isLnk = shortcutRules::HasExtension(path, L".lnk");
            const bool isUrl = shortcutRules::HasExtension(path, L".url");
            result->shortcutTarget.classified = isLnk || isUrl;
            result->isShortcut = isLnk || isUrl;
            ULONGLONG loadMs = 0, classifyMs = 0, targetMs = 0;
            if (isLnk)
            {
                ComPtr<IShellLinkW> shellLink;
                if (SUCCEEDED(shellCalls::Call(L"Classify.CoCreateInstance", [&] {
                        return CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                                IID_PPV_ARGS(&shellLink));
                    })))
                {
                    ComPtr<IPersistFile> persistFile;
                    const bool loaded =
                        SUCCEEDED(shellCalls::Call(L"Classify.QueryPersistFile",
                                                   [&] {
                                                       return shellLink.As(&persistFile);
                                                   })) &&
                        SUCCEEDED(shellCalls::Call(L"Classify.Load", [&] {
                            return persistFile->Load(path.c_str(), STGM_READ);
                        }));
                    const auto loadedAt = GetTickCount64();
                    loadMs = loadedAt - started;
                    if (loaded)
                    {
                        result->shortcutTarget = snowdesktop::category_collection_rules::ReadShellLinkTarget(shellLink.Get());
                        result->isApplicationShortcut =
                            result->shortcutTarget.application ||
                            shellCalls::Call(L"Classify.ApplicationTarget", [&] {
                                return IsApplicationsShellLinkTarget(shellLink.Get(), path);
                            });
                        const auto classifiedAt = GetTickCount64();
                        classifyMs = classifiedAt - loadedAt;
                        if (!result->isApplicationShortcut)
                        {
                            wchar_t target[32768]{};
                            if (SUCCEEDED(shellCalls::Call(L"Classify.GetPath.ExeFallback", [&] {
                                    return shellLink->GetPath(
                                        target, static_cast<int>(std::size(target)), nullptr, 0);
                                })))
                                result->isApplicationShortcut = shortcutRules::HasExtension(target, L".exe");
                        }
                        targetMs = GetTickCount64() - classifiedAt;
                    }
                }
            }
            else if (isUrl)
            {
                using namespace snowdesktop::category_collection_rules;
                const auto url = shellCalls::Call(L"Classify.ReadUrl", [&] { return ReadInternetShortcutUrl(path); });
                result->shortcutTarget = ClassifyInternetShortcut(url);
                result->isApplicationShortcut = result->shortcutTarget.application;
            }
            result->isApplicationShortcut = result->isApplicationShortcut ||
                snowdesktop::category_collection_rules::IsProgramItem(
                    ToUpperInvariant(PathFindExtensionW(path.c_str())), false, {}, result->shortcutTarget);
            result->shortcutTarget.application = result->isApplicationShortcut;
            const auto elapsed = GetTickCount64() - started;
            if (elapsed >= 250 && snowdesktop::diagnostics::IsLogEnabled(DiagnosticLogModule::Icons))
            {
                wchar_t timing[256]{};
                swprintf_s(timing,
                           L"Shell shortcut slow: loadMs=%llu classifyMs=%llu targetMs=%llu "
                           L"totalMs=%llu trace=%llu path=",
                           loadMs, classifyMs, targetMs, elapsed, trace.Id());
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Icons, (std::wstring(timing) + path).c_str());
            }
            return result;
        };
        submitted = iconWork_.SubmitFirstWithFallback(key, std::move(localImage), std::move(image),
            [](const std::shared_ptr<IconLoadResult>& result) { return result && result->bitmap; },
            std::move(classify), apply, apply, hwnd_, kBackgroundShellReadyMessage);
    }
    else
    {
        submitted = iconWork_.Submit(true, key, std::move(image), std::move(apply),
            hwnd_, kBackgroundShellReadyMessage);
    }
    if (!submitted) iconLoaderPendingKeys_.erase(key);
}

int DesktopApp::GetShellIconBitmapSizeForPage(
    const std::wstring& pageId) const
{
    const GridPage* selected = nullptr;
    for (const auto& page : gridPages_)
    {
        if (page.id == pageId)
        {
            selected = &page;
            break;
        }
    }
    if (!selected && !gridPages_.empty())
        selected = &gridPages_.front();

    const int targetSize = selected
        ? GetGridPageItemIconSize(*selected)
        : kIconSize;
    return snowdesktop::icon_render_rules::
        SourcePixelsForTarget(targetSize);
}

int DesktopApp::GetMaximumShellIconBitmapSize() const
{
    int targetSize = kIconSize;
    for (const auto& page : gridPages_)
        targetSize = std::max(targetSize,
            GetGridPageItemIconSize(page));
    return snowdesktop::icon_render_rules::
        SourcePixelsForTarget(targetSize);
}

void DesktopApp::RefreshIconBitmapResolution()
{
    const int desktopRequired = GetMaximumShellIconBitmapSize();
    for (auto& item : items_)
    {
        if (snowdesktop::shell_icon_request::CoversRequest(item, desktopRequired))
            continue;

        IconLoadTask task;
        task.sourceStamp = snowdesktop::shell_icon_request::Stamp(item);
        task.serial = iconLoadSerial_;
        task.layoutKey = item.layoutKey;
        task.absolutePidl.reset(ILClone(item.absolutePidl.get()));
        task.sysIconIndex = item.sysIconIndex;
        task.parsingName = item.parsingName;
        task.isDesktopItem = true;
        task.phase = item.iconState == IconState::Loading ? IconLoadPhase::Phase1 : IconLoadPhase::Phase2;
        task.requestedSize = desktopRequired;
        EnqueueIconLoad(std::move(task));
    }

    const auto refreshFolderEntries =
        [&](DesktopWidget& widget, const std::wstring& pageId)
    {
        if (widget.folderEntries.empty())
            return;
        const int required = GetShellIconBitmapSizeForPage(pageId);
        for (auto& entry : widget.folderEntries)
        {
            if (snowdesktop::shell_icon_request::CoversRequest(entry, required))
                continue;

            IconLoadTask task;
            task.sourceStamp = snowdesktop::shell_icon_request::Stamp(entry);
            task.serial = iconLoadSerial_;
            task.widgetId = widget.id;
            task.folderPath = entry.fullPath;
            task.sysIconIndex = entry.sysIconIndex;
            task.isDesktopItem = false;
            task.phase = entry.iconState == IconState::Loading ? IconLoadPhase::Phase1 : IconLoadPhase::Phase2;
            task.parsingName = entry.fullPath;
            task.requestedSize = required;
            EnqueueIconLoad(std::move(task));
        }
    };

    for (auto& widget : widgets_)
    {
        refreshFolderEntries(widget, widget.gridCell.pageId);
    }
    if (dockFolderPopupOpen_)
        refreshFolderEntries(dockFolderPopupWidget_, popupPageId_);
}

void DesktopApp::StopIconLoader()
{
    preparedIconPixels_.Preparation()->Close();
    iconWork_.Stop();
    dockIconWork_.Stop();
    dockIdentityWork_.Stop();
    shellVisualWork_.Stop();
    shellModelWork_.Stop();
    folderPreviewTargetReads_.Stop();
    folderReadWork_.Stop();
    networkFolderReadWork_.Stop();
    folderReadRetries_.Clear();
    folderReadDelivery_.Clear();
    clipboardReadWork_.Stop();
    iconLoaderPendingKeys_.clear();
}

void DesktopApp::BeginIconLoadGeneration()
{
    ++iconLoadSerial_;
    iconWork_.Cancel();
    iconLoaderPendingKeys_.clear();
    for (const auto& [host, preview] : inactiveInlineFolderPreviews_)
    {
        const auto& model = preview.model;
        if (model.loading || std::any_of(model.data.folderEntries.begin(), model.data.folderEntries.end(),
                [](const FolderEntry& entry) { return entry.iconState != IconState::FullQuality; }))
            QueueFolderRead(model.data.sourceFolderPath);
    }
}

void DesktopApp::CancelDockFolderPopupIconLoads()
{
    dockFolderPopupIconGeneration_ =
        snowdesktop::popup_icon_load_rules::NextGeneration(dockFolderPopupIconGeneration_);
    const auto prefix = std::to_wstring(iconLoadSerial_) + L"\nF\n" + kDockFolderPopupWidgetId + L"\n";
    iconWork_.Cancel(prefix);
    std::erase_if(iconLoaderPendingKeys_, [&](const auto& key) { return key.starts_with(prefix); });
}

void DesktopApp::CancelInlineFolderPreviewIconLoads(const std::wstring& hostId)
{
    const auto prefix = InlineFolderPreviewIconRequestPrefix(iconLoadSerial_, hostId);
    iconWork_.Cancel(prefix);
    std::erase_if(iconLoaderPendingKeys_, [&](const auto& key) { return key.starts_with(prefix); });
}

void DesktopApp::SetSoftwareDesktopEnabled(bool enabled, bool persist)
{
    const bool wasEnabled = customDesktopVisible_;
    dockDragDesktopRevealed_ = false; // An explicit setting supersedes a temporary reveal.
    restoreDesktopIconsHiddenAfterDrag_.reset();
    generalSettings_.softwareDesktopEnabled = enabled;
    if (persist)
        SaveGeneralSettings(GetGeneralSettingsPath().c_str(), generalSettings_);
    if (settingsController_)
        (void)settingsController_->SynchronizeGeneral(generalSettings_);

    if (!enabled && wasEnabled) SaveLayoutSlots();
    SetSoftwareDesktopPresentation(enabled);
    if (!enabled && wasEnabled && generalSettings_.dockEnabled && hwnd_)
    {
        POINT cursor{};
        (void)GetCursorPos(&cursor);
        if (SetTimer(hwnd_, kHiddenHintTimerId, kHiddenHintVisibleMs, nullptr))
            ShowOperationHint(OperationHint::DesktopHidden, _LW(generalSettings_.UsesContentStorage()
                ? "settings.desktopContentStorage.nativeEnabled" : "settings.desktopContentStorage.nativeDisabled"), cursor);
    }
    if (enabled && !wasEnabled) ClearHiddenHint();
    if (enabled && !wasEnabled && !explorerDesktopRecreatePending_ && hwnd_ && IsWindow(hwnd_))
    {
        // The Shell model stays live for the Dock and native widgets. Reconcile
        // it without throwing away ready icons or cancelling pending refinements.
        if (desktopItemsReady_ && !initialShellReadPending_) RequestShellRefresh();
        else ReloadItems();
    }
}

void DesktopApp::RetireDesktopSurfaceInput(bool includeStorage)
{
    if (includeStorage)
    {
        pendingCollectionPopupOpen_.reset();
        if (GetOpenPopupWidget()) CloseCollectionPopup(false, false);
        if (renameController_.IsActive()) CommitRename(true);
        if (CanCancelPointerPressAfterCaptureLoss()) CancelPointerPressWithoutCaptureRelease();
        if (IsOwnedPointerCaptureWindow(snowdesktop::private_pointer::Capture()))
            ReleaseCapturePreservingPointerState();
        // The next placement may reuse the same widget ID with a different
        // fold state. It must not inherit a live expansion or suppression.
        if (widgetHoverExpansionFrameToken_) uiAnimationScheduler_.Cancel(widgetHoverExpansionFrameToken_);
        widgetHoverExpansionFrameToken_ = 0;
        widgetHoverExpansion_.clear();
        hoverExpansionSuppressedWidgetId_.clear();
        ClearListTitleHover();
    }
    // An outgoing Lua surface can still own capture, focus, or a queued
    // popup replacement during either animation. Retire it before reload.
    if (renameController_.IsWidget() && !customDesktopVisible_) CommitRename(true);
    if (nativeWidgets_) nativeWidgets_->CancelInput();
    SetNativeWidgetDropPreview();
    HideLuaStackIndicator();
    luaPanelOutsidePressGeneration_ = 0;
    luaWidgetTooltip_.Hide();
    pendingLuaWidgetPanelOpen_.reset();
    pendingNativeBarPanelOpen_ = {};
    if (!luaWidgetPanelRequest_.widgetId.empty()) FinalizeCloseLuaWidgetPanel(false);
    if (widgetEngine_)
    {
        widgetEngine_->CancelInteractionPointerPress("desktop");
        widgetEngine_->BlurHostInput(false);
    }
}

// Presentation-only transitions must not reload containers held by a drag or
// publish a temporary reveal to settings. The ordinary toggle owns those steps.
void DesktopApp::SetSoftwareDesktopPresentation(bool enabled)
{
    const bool retiringStorage = !NativeStorageActive() && std::ranges::any_of(widgets_,
        [](const auto& widget) { return widget.IsProjectedStorage(); });
    if (enabled != customDesktopVisible_ || retiringStorage)
        RetireDesktopSurfaceInput(generalSettings_.nativeStorageWidgetsEnabled || retiringStorage);
    if (!enabled) EndDesktopPassthrough(false);
    const bool returning = enabled && !customDesktopVisible_ && generalSettings_.softwareDesktopEnabled;
    customDesktopVisible_ = enabled;
    if (NativeStorageActive()) desktopIconsHidden_ = false;
    if (returning && desktopItemsReady_ && !dragSession_.HasContext() && !dragDropController_.IsTransportActive())
    {
        // Restore the entire software layout (including folded, off-screen and
        // unprojected widgets), slot caches and scale before showing the host.
        desktopIconsHidden_ = false;
        LayoutItems();
        UpdateDesktopWidgetCoverage({});
    }
    else RefreshNativeWidgets();

    if (!enabled)
    {
        if (widgetEngine_)
            widgetEngine_->SetAllWidgetDesktopVisible(false);
        HideDragHintWindow();
        ResetPageNotify();
        ClearOperationHint(operationHintKind_);
        desktopBackdropCompositor_.SetVisible(false);
        if (hwnd_ && IsWindow(hwnd_))
        {
            const HWND render = hwnd_;
            ShowWindow(render, SW_HIDE);
            // The renderer and its glass sibling must both leave Explorer's
            // input queue. Keep their child windows and composition resources
            // on our hidden control window until the next software reveal.
            if (!customDesktopVisible_ && hwnd_ == render && IsWindow(controlHwnd_) &&
                (GetWindowLongPtrW(render, GWL_STYLE) & WS_CHILD) &&
                GetAncestor(render, GA_PARENT) != controlHwnd_)
            {
                SetParent(render, controlHwnd_);
                if (!customDesktopVisible_ && hwnd_ == render)
                {
                    if (GetAncestor(render, GA_PARENT) == controlHwnd_)
                        desktopBackdropCompositor_.Reattach(render);
                    else
                        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Input,
                            L"Native desktop could not detach the hidden renderer", DiagnosticLogLevel::Warning);
                }
            }
        }
        if (inputHwnd_ && IsWindow(inputHwnd_))
            ShowWindow(inputHwnd_, SW_HIDE);
        RestoreExplorerIcons(true);
        UpdatePersistentDockHostVisibility();
        ApplyDesktopPassthroughHotkey();
        return;
    }

    if (!hwnd_ || !IsWindow(hwnd_))
    {
        ApplyDesktopPassthroughHotkey();
        return;
    }

    desktopIconsHidden_ = false;
    if (explorerDesktopRecreatePending_)
    {
        RecoverDesktopHostAfterExplorerRestart();
        return;
    }

    if (!ExplorerRecoveryActive())
    {
        if (!ShowAttachedDesktop(SW_SHOWNA))
        {
            ApplyDesktopPassthroughHotkey();
            return;
        }
        HideExplorerIcons();
    }
    if (!desktopBackdropCompositor_.IsAvailable())
    {
        if (desktopBackdropCompositor_.Initialize(hwnd_, !ExplorerRecoveryActive()))
        {
            nativeGlassPanelReadyLogged_ = false;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Icons,
                L"Native desktop CompositionBackdropBrush initialized");
        }
        else
        {
            std::wstring message =
                L"Native desktop CompositionBackdropBrush unavailable: ";
            message += desktopBackdropCompositor_.LastError();
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Icons, message.c_str(), DiagnosticLogLevel::Warning);
        }
    }
    if (ExplorerRecoveryActive())
    {
        ApplyDesktopPassthroughHotkey();
        return;
    }
    desktopBackdropCompositor_.SetVisible(true);
    ReconcileDesktopHoverState(
        snowdesktop::desktop_hover_rules::
            ReconcileMode::AllowImmediateActivation);
    if (inputHwnd_ && IsWindow(inputHwnd_))
        ShowWindow(inputHwnd_, SW_SHOWNA);
    if (controlHwnd_ && IsWindow(controlHwnd_))
        SetTimer(controlHwnd_, kDesktopHostWatchTimerId,
            kDesktopHostWatchIntervalMs, nullptr);
    InvalidateRect(hwnd_, nullptr, TRUE);
    if (returning && !compositionPaintInProgress_) UpdateWindow(hwnd_);
    UpdatePersistentDockHostVisibility();
    ApplyDesktopPassthroughHotkey();
}

void DesktopApp::RevealSoftwareDesktopForDockDrag(POINT clientPoint)
{
    if (customDesktopVisible_ || desktopPassthroughActive_ ||
        explorerDesktopRecreatePending_) return;
    bool fromDockBarWidget = false;
    if (CanMoveBarWidgetToDesktopPage())
    {
        const auto owner = FindWidgetIndexById(barWidgetPointer_.id);
        fromDockBarWidget = owner < widgets_.size() &&
            snowdesktop::IsDockWidgetPosition(widgets_[owner].barPlacement.position);
    }
    auto* source = dragSession_.IsActive() ? dragSession_.Source() : nullptr;
    auto* widgetSource = dynamic_cast<WidgetContainer*>(source);
    const bool fromDock = fromDockBarWidget || dynamic_cast<DockContainer*>(source) ||
        (source && source == dockFolderPopupContainer_.get()) ||
        (source && source == dockFolderPopupDragSourceContainer_.get()) ||
        (widgetSource && collectionPopupDockHost_ && popupWidgetIndex_ < widgets_.size() &&
            widgetSource->GetWidgetData() == &widgets_[popupWidgetIndex_]);
    if (!fromDock || !hwnd_ || !IsWindow(hwnd_) || generalSettings_.UsesContentStorage()) return;
    POINT screenPoint = clientPoint;
    if (!ClientToScreen(hwnd_, &screenPoint) ||
        !IsBaseDesktopHoverSurfaceWindow(ResolveWindowBelowDragPreviewAt(screenPoint))) return;

    dockDragPreviousIconsHidden_ = desktopIconsHidden_;
    dockDragDesktopRevealed_ = true;
    SetSoftwareDesktopPresentation(true);
    InvalidateDragStaticScene();
    PresentDesktopPointerUpdate();
}

void DesktopApp::RestoreDesktopAfterDockDrag()
{
    if (!std::exchange(dockDragDesktopRevealed_, false)) return;
    SetSoftwareDesktopPresentation(false);
    desktopIconsHidden_ = dockDragPreviousIconsHidden_;
}
