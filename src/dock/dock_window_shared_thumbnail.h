#pragma once

#include <windows.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <utility>

namespace snowdesktop::dock_thumbnail
{
inline HRESULT UpdateWholeWindowThumbnail(
    HTHUMBNAIL thumbnail, RECT destination, SIZE sourceSize) noexcept
{
    DWM_THUMBNAIL_PROPERTIES properties{};
    properties.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE |
        DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    properties.rcDestination = destination;
    if (sourceSize.cx > 0 && sourceSize.cy > 0)
    {
        properties.dwFlags |= DWM_TNP_RECTSOURCE;
        properties.rcSource = {0, 0, sourceSize.cx, sourceSize.cy};
    }
    properties.opacity = 255;
    properties.fVisible = TRUE;
    properties.fSourceClientAreaOnly = FALSE;
    return DwmUpdateThumbnailProperties(thumbnail, &properties);
}

// Optional Windows 10/11 DWM ABI, illustrated by ADeltaX's shared-visual demo:
// https://gist.github.com/ADeltaX/aea6aac248604d0cb7d423a61b06e247
// Resolve only on the known platform family. Failure leaves the documented
// system window-operation path available; no private API is a hard dependency.
struct Api
{
    using Create = HRESULT(WINAPI*)(HWND, HWND, DWORD,
        DWM_THUMBNAIL_PROPERTIES*, void*, void**, HTHUMBNAIL*);
    using QuerySize = HRESULT(WINAPI*)(HWND, BOOL, SIZE*);
    using CreateDesktop = HRESULT(WINAPI*)(HWND, void*, void**, HTHUMBNAIL*);
    using UpdateDesktop = HRESULT(WINAPI*)(HTHUMBNAIL, HWND*, DWORD, HWND*, DWORD, RECT*, SIZE*, DWORD);
    using UpdateLegacyDesktop = HRESULT(WINAPI*)(HTHUMBNAIL, HWND*, DWORD, HWND*, DWORD, RECT*, SIZE*);
    Create create = nullptr;
    QuerySize querySize = nullptr;
    CreateDesktop createDesktop = nullptr;
    UpdateDesktop updateDesktop = nullptr;
    UpdateLegacyDesktop updateLegacyDesktop = nullptr;

    static Api Load() noexcept
    {
        using Version = LONG(WINAPI*)(OSVERSIONINFOW*);
        const auto version = reinterpret_cast<Version>(GetProcAddress(
            GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        OSVERSIONINFOW info{sizeof(info)};
        if (!version || version(&info) < 0 || info.dwMajorVersion != 10 ||
            info.dwBuildNumber < 17763) return {};
        HMODULE module = GetModuleHandleW(L"dwmapi.dll");
        // The API is cached for the process lifetime, so retain the module if
        // the first warmup check happens before a delay-loaded DWM call.
        if (!module) module = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return {};
        Api api;
        api.create = reinterpret_cast<Create>(GetProcAddress(module, MAKEINTRESOURCEA(147)));
        api.querySize = reinterpret_cast<QuerySize>(GetProcAddress(module, MAKEINTRESOURCEA(162)));
        api.createDesktop = reinterpret_cast<CreateDesktop>(GetProcAddress(module, MAKEINTRESOURCEA(163)));
        const auto updateDesktop = GetProcAddress(module, MAKEINTRESOURCEA(164));
        // The multi-window visual adds a flags argument to the original ABI.
        if (info.dwBuildNumber >= 22000)
            api.updateDesktop = reinterpret_cast<UpdateDesktop>(updateDesktop);
        else
            api.updateLegacyDesktop = reinterpret_cast<UpdateLegacyDesktop>(updateDesktop);
        return api;
    }
};

inline const Api& WindowImageApi() noexcept
{
    static const Api api = Api::Load();
    return api;
}

inline HRESULT SourceSize(HWND source, SIZE& size) noexcept
{
    size = {};
    if (!source || !IsWindow(source)) return E_INVALIDARG;
    const auto query = WindowImageApi().querySize;
    const HRESULT hr = query ? query(source, FALSE, &size) : E_NOTIMPL;
    return SUCCEEDED(hr) && (size.cx <= 1 || size.cy <= 1) ? E_UNEXPECTED : hr;
}

inline RECT SourceRegion(HWND source, SIZE size) noexcept
{
    RECT region{0, 0, size.cx, size.cy};
    RECT window{}, frame{};
    // QuerySize describes the visible frame, but rcSource is relative to the
    // legacy HWND rectangle, including its invisible resize border. Using a
    // zero origin shifts the pixels inside an otherwise correctly placed mesh.
    // An iconic HWND has only its minimized-bar rectangle; resolve its crop
    // again after restoring it underneath the invisible presentation.
    if (!IsIconic(source) && GetWindowRect(source, &window) &&
        SUCCEEDED(DwmGetWindowAttribute(source, DWMWA_EXTENDED_FRAME_BOUNDS,
            &frame, sizeof(frame))) &&
        frame.right - frame.left == size.cx && frame.bottom - frame.top == size.cy &&
        frame.left >= window.left && frame.top >= window.top &&
        frame.right <= window.right && frame.bottom <= window.bottom)
    {
        region = {frame.left - window.left, frame.top - window.top,
            frame.right - window.left, frame.bottom - window.top};
    }
    return region;
}

class SharedVisual final
{
public:
    SharedVisual() = default;
    ~SharedVisual() { Reset(); }
    SharedVisual(const SharedVisual&) = delete;
    SharedVisual& operator=(const SharedVisual&) = delete;
    SharedVisual(SharedVisual&& other) noexcept
        : visual(std::move(other.visual)), image_(std::move(other.image_)),
          thumbnail_(std::exchange(other.thumbnail_, nullptr)) {}
    SharedVisual& operator=(SharedVisual&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            visual = std::move(other.visual);
            image_ = std::move(other.image_);
            thumbnail_ = std::exchange(other.thumbnail_, nullptr);
        }
        return *this;
    }

    HRESULT Create(HWND destination, HWND source, IUnknown* device, SIZE size,
        const RECT* sourceRegion = nullptr, bool freeze = false) noexcept
    {
        Reset();
        if (!destination || !source || !IsWindow(destination) || !IsWindow(source))
            return E_INVALIDARG;
        const auto create = WindowImageApi().create;
        if (!create || !device || size.cx <= 1 || size.cy <= 1) return E_NOTIMPL;
        constexpr DWORD enable3D = 0x04000000;
        DWM_THUMBNAIL_PROPERTIES properties{};
        properties.dwFlags = DWM_TNP_SOURCECLIENTAREAONLY | DWM_TNP_VISIBLE |
            DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_OPACITY | enable3D;
        if (freeze) properties.dwFlags |= kFreezeThumbnail;
        properties.fVisible = TRUE;
        properties.fSourceClientAreaOnly = FALSE;
        properties.opacity = 255;
        properties.rcSource = sourceRegion ? *sourceRegion : SourceRegion(source, size);
        properties.rcDestination = {0, 0, size.cx, size.cy};
        void* raw = nullptr;
        HRESULT hr = create(destination, source, 2, &properties, device, &raw, &thumbnail_);
        Microsoft::WRL::ComPtr<IUnknown> returned;
        returned.Attach(static_cast<IUnknown*>(raw));
        if (SUCCEEDED(hr)) hr = Wrap(device, returned.Get());
        if (FAILED(hr)) Reset();
        return hr;
    }

    HRESULT Freeze() noexcept
    {
        if (!thumbnail_) return E_UNEXPECTED;
        DWM_THUMBNAIL_PROPERTIES properties{};
        properties.dwFlags = kFreezeThumbnail;
        return DwmUpdateThumbnailProperties(thumbnail_, &properties);
    }

    HRESULT CreateDesktopRegion(HWND destination, IUnknown* device) noexcept
    {
        Reset();
        const auto& api = WindowImageApi();
        if (!destination || !device || !api.createDesktop || (!api.updateDesktop && !api.updateLegacyDesktop))
            return E_NOTIMPL;
        void* raw = nullptr;
        HRESULT hr = api.createDesktop(destination, device, &raw, &thumbnail_);
        Microsoft::WRL::ComPtr<IUnknown> returned;
        returned.Attach(static_cast<IUnknown*>(raw));
        if (SUCCEEDED(hr)) hr = Wrap(device, returned.Get());
        if (FAILED(hr)) Reset();
        return hr;
    }

    HRESULT UpdateDesktopRegion(HWND excluded, RECT bounds) noexcept
    {
        if (!thumbnail_ || !excluded || IsRectEmpty(&bounds)) return E_INVALIDARG;
        const auto& api = WindowImageApi();
        RECT source = bounds;
        const SIZE expectedSize{bounds.right - bounds.left, bounds.bottom - bounds.top};
        SIZE size = expectedSize;
        const HRESULT result = api.updateDesktop ?
            api.updateDesktop(thumbnail_, nullptr, 0, &excluded, 1, &source, &size, 1) :
            api.updateLegacyDesktop(thumbnail_, nullptr, 0, &excluded, 1, &source, &size);
        if (FAILED(result)) return result;
        return size.cx == expectedSize.cx && size.cy == expectedSize.cy &&
            EqualRect(&source, &bounds) ? S_OK : E_UNEXPECTED;
    }

    void Reset() noexcept
    {
        if (visual) visual->RemoveAllVisuals();
        visual.Reset();
        image_.Reset();
        if (thumbnail_) DwmUnregisterThumbnail(std::exchange(thumbnail_, nullptr));
    }

    Microsoft::WRL::ComPtr<IDCompositionVisual3> visual;

private:
    // Freeze this registered image, never the source window's representation.
    static constexpr DWORD kFreezeThumbnail = 0x00100000;
    HRESULT Wrap(IUnknown* device, IUnknown* raw) noexcept
    {
        if (!raw) return E_UNEXPECTED;
        // Transform and clip an owned wrapper. The shared visual can be read-only.
        HRESULT hr = raw->QueryInterface(IID_PPV_ARGS(&image_));
        Microsoft::WRL::ComPtr<IDCompositionDesktopDevice> composition;
        Microsoft::WRL::ComPtr<IDCompositionVisual2> wrapper;
        if (SUCCEEDED(hr)) hr = device->QueryInterface(IID_PPV_ARGS(&composition));
        if (SUCCEEDED(hr)) hr = composition->CreateVisual(&wrapper);
        if (SUCCEEDED(hr)) hr = wrapper.As(&visual);
        if (SUCCEEDED(hr)) hr = visual->AddVisual(image_.Get(), TRUE, nullptr);
        return hr;
    }

    Microsoft::WRL::ComPtr<IDCompositionVisual2> image_;
    HTHUMBNAIL thumbnail_ = nullptr;
};
}
