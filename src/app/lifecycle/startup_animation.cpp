#include "ui/render/app_font.h"
#include "startup_animation.h"
#include "explorer_recovery_overlay.h"
#include "common/types.h"
#include "common/utils.h"
#include "desktop/desktop_layer_recovery.h"
#include "desktop/windows_desktop_layout.h"
#include "dock/dock_settings.h"
#include "platform/explorer_shell_launch.h"
#include "platform/shell_overlay_window.h"
#include "diagnostics/diagnostic_log.h"
#include "resources/resource.h"

#include <commctrl.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <iterator>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace snowdesktop
{
struct ExplorerRecoveryPresentation
{
    enum class Phase { Waiting, Restarting, Starting, RestartFailed, StartFailed };

    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const ULONGLONG started = GetTickCount64();
    std::atomic<bool> retryRequested{false};
    std::atomic<Phase> phase{Phase::Waiting};
    std::atomic<ULONGLONG> retryAfter{0};
    HWND exitTarget = nullptr;
    bool clearDesktopLayout = false;
    ExplorerRecoveryText text;

    ~ExplorerRecoveryPresentation() { if (stop) CloseHandle(stop); }
};

namespace
{
using Microsoft::WRL::ComPtr;
constexpr wchar_t kWindowClass[] = L"SnowDesktopStartupAnimation";
constexpr wchar_t kActionWindowClass[] = L"SnowDesktopStartupAction";
constexpr int kCancelButtonId = 1;
constexpr int kOverlayDisplayChanged = 1;

struct RenderFailure { HRESULT result; };
void Require(HRESULT result)
{
    if (FAILED(result)) throw RenderFailure{ result };
}

struct WindowOwner
{
    HWND value = nullptr;
    ~WindowOwner() { if (value && IsWindow(value)) DestroyWindow(value); }
};

LRESULT DrawOverlayButton(const NMCUSTOMDRAW& draw) noexcept
{
    // Customize the native control's paint only: Windows still supplies its
    // hover/pressed state, capture, click notification, and accessibility.
    if (draw.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    HIGHCONTRASTW contrast{ sizeof(contrast) };
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) return CDRF_DODEFAULT;

    const bool pressed = (draw.uItemState & CDIS_SELECTED) != 0;
    const bool hovered = (draw.uItemState & CDIS_HOT) != 0;
    const bool focused = (draw.uItemState & CDIS_FOCUS) != 0;
    const float scale = GetDpiForWindow(draw.hdr.hwndFrom) / 96.0f;
    const COLORREF fill = pressed ? RGB(32, 32, 32) :
        hovered ? RGB(54, 54, 54) : RGB(39, 39, 39);
    const COLORREF edge = focused ? RGB(190, 190, 190) :
        hovered ? RGB(108, 108, 108) : RGB(76, 76, 76);
    const int saved = SaveDC(draw.hdc);
    if (!saved) return CDRF_DODEFAULT;
    HBRUSH background = CreateSolidBrush(fill);
    HPEN border = CreatePen(PS_SOLID, std::max(1, static_cast<int>(std::lround(scale))), edge);
    if (!background || !border)
    {
        if (background) DeleteObject(background);
        if (border) DeleteObject(border);
        RestoreDC(draw.hdc, saved);
        return CDRF_DODEFAULT;
    }
    FillRect(draw.hdc, &draw.rc, background);
    SelectObject(draw.hdc, background);
    SelectObject(draw.hdc, border);
    const int diameter = static_cast<int>(std::lround(16 * scale));
    RoundRect(draw.hdc, draw.rc.left, draw.rc.top,
        draw.rc.right, draw.rc.bottom, diameter, diameter);
    const auto font = reinterpret_cast<HFONT>(
        SendMessageW(draw.hdr.hwndFrom, WM_GETFONT, 0, 0));
    if (font) SelectObject(draw.hdc, font);
    SetBkMode(draw.hdc, TRANSPARENT);
    SetTextColor(draw.hdc, (draw.uItemState & CDIS_DISABLED) ?
        RGB(140, 140, 140) : RGB(232, 232, 232));
    wchar_t label[256]{};
    GetWindowTextW(draw.hdr.hwndFrom, label, static_cast<int>(std::size(label)));
    RECT textBounds = draw.rc;
    DrawTextW(draw.hdc, label, -1, &textBounds,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    RestoreDC(draw.hdc, saved);
    DeleteObject(border);
    DeleteObject(background);
    return CDRF_SKIPDEFAULT;
}

LRESULT CALLBACK ActionWindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
    {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    }
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_NOTIFY && lp)
    {
        const auto* draw = reinterpret_cast<const NMCUSTOMDRAW*>(lp);
        if (draw->hdr.code == NM_CUSTOMDRAW &&
            draw->hdr.hwndFrom == GetDlgItem(window, kCancelButtonId))
            return DrawOverlayButton(*draw);
    }
    if (message == WM_COMMAND && LOWORD(wp) == kCancelButtonId &&
        HIWORD(wp) == BN_CLICKED &&
        reinterpret_cast<HWND>(lp) == GetDlgItem(window, kCancelButtonId))
    {
        auto* cancellation = reinterpret_cast<StartupCancellation*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (cancellation) (void)cancellation->TerminateStartup();
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

struct CancelButton
{
    HWND host = nullptr;
    HFONT font = nullptr;
    ~CancelButton()
    {
        if (host && IsWindow(host)) DestroyWindow(host);
        if (font) DeleteObject(font);
    }
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message)
    {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    case WM_DISPLAYCHANGE:
        // Rebuild from the new monitor bounds while startup is still active.
        PostQuitMessage(kOverlayDisplayChanged);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

struct Monitor
{
    RECT bounds{};
    float scale = 1.0f;
    bool primary = false;
};

struct Layout
{
    float left = 0;
    float top = 0;
    float scale = 1;
};

D2D1_COLOR_F SystemColor(int index)
{
    const COLORREF color = GetSysColor(index);
    return D2D1::ColorF(GetRValue(color) / 255.0f,
        GetGValue(color) / 255.0f, GetBValue(color) / 255.0f);
}

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter)
{
    auto& monitors = *reinterpret_cast<std::vector<Monitor>*>(parameter);
    MONITORINFO info{ sizeof(info) };
    if (!GetMonitorInfoW(monitor, &info)) return TRUE;
    UINT x = 96, y = 96;
    (void)GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    monitors.push_back({ info.rcWork, std::max(1.0f, x / 96.0f), (info.dwFlags & MONITORINFOF_PRIMARY) != 0 });
    return TRUE;
}

class Scene
{
public:
    void Initialize(HWND window, HINSTANCE instance, RECT desktop,
        const std::vector<Layout>& layouts, const std::wstring& startingText,
        bool animate, double durationScale, bool highContrast)
    {
        ComPtr<ID3D11Device> d3d;
        HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
        if (FAILED(result))
        {
            Require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP,
                nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                D3D11_SDK_VERSION, &d3d, nullptr, nullptr));
        }
        ComPtr<IDXGIDevice> dxgi;
        Require(d3d.As(&dxgi));
        ComPtr<ID2D1Factory1> factory;
        Require(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
            IID_PPV_ARGS(&factory)));
        ComPtr<ID2D1Device> d2d;
        Require(factory->CreateDevice(dxgi.Get(), &d2d));
        Require(DCompositionCreateDevice2(d2d.Get(),
            IID_PPV_ARGS(&device_)));
        Require(device_->CreateTargetForHwnd(window, FALSE, &target_));
        Require(device_->CreateVisual(&root_));
        Require(device_->CreateEffectGroup(&opacity_));
        Require(root_->SetEffect(opacity_.Get()));
        Require(target_->SetRoot(root_.Get()));

        // A stretched one-pixel wash covers every monitor without a full-screen
        // bitmap allocation, readback, or per-frame CPU rasterization.
        auto wash = Surface(1, 1, 1.0f, [&](ID2D1DeviceContext* context) {
            context->Clear(highContrast ? SystemColor(COLOR_WINDOW) :
                D2D1::ColorF(0x151515, 0.72f));
        });
        auto washVisual = AddVisual(wash.Get(), 0, 0);
        ComPtr<IDCompositionScaleTransform> stretch;
        Require(device_->CreateScaleTransform(&stretch));
        Require(stretch->SetScaleX(static_cast<float>(desktop.right - desktop.left)));
        Require(stretch->SetScaleY(static_cast<float>(desktop.bottom - desktop.top)));
        Require(washVisual->SetTransform(stretch.Get()));

        ComPtr<IWICImagingFactory> wic;
        Require(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
        HICON icon = static_cast<HICON>(LoadImageW(instance,
            MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 256, 256, 0));
        if (!icon) throw RenderFailure{ E_FAIL };
        ComPtr<IWICBitmap> iconBitmap;
        result = wic->CreateBitmapFromHICON(icon, &iconBitmap);
        DestroyIcon(icon);
        Require(result);
        ComPtr<IWICFormatConverter> iconPixels;
        Require(wic->CreateFormatConverter(&iconPixels));
        Require(iconPixels->Initialize(iconBitmap.Get(),
            GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
            nullptr, 0, WICBitmapPaletteTypeCustom));
        ComPtr<IDWriteFactory> write;
        Require(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(write.GetAddressOf())));
        ComPtr<IDWriteTextFormat> text;
        Require(snowdesktop::app_fonts::CreateTextFormat(write, L"Segoe UI",
            DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 24, L"", &text));
        Require(text->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
        Require(text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        ComPtr<IDWriteTextFormat> statusText;
        Require(snowdesktop::app_fonts::CreateTextFormat(write, L"Segoe UI",
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14, L"", &statusText));
        Require(statusText->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
        Require(statusText->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));

        const auto foreground = highContrast ? SystemColor(COLOR_WINDOWTEXT) :
            D2D1::ColorF(0xf0f0f0);
        for (const auto& layout : layouts)
        {
            const float scale = layout.scale;
            const float left = layout.left;
            const float top = layout.top;
            auto emblem = Surface(320, 270, scale, [&](ID2D1DeviceContext* context) {
                ComPtr<ID2D1SolidColorBrush> brush;
                Require(context->CreateSolidColorBrush(foreground, &brush));
                ComPtr<ID2D1Bitmap> bitmap;
                Require(context->CreateBitmapFromWicBitmap(iconPixels.Get(), nullptr, &bitmap));
                context->DrawBitmap(bitmap.Get(), D2D1::RectF(112, 28, 208, 124));
                context->DrawText(L"SnowDesktop", 11, text.Get(),
                    D2D1::RectF(0, 144, 320, 184), brush.Get());
                context->DrawText(startingText.c_str(),
                    static_cast<UINT32>(startingText.size()), statusText.Get(),
                    D2D1::RectF(0, 232, 320, 260), brush.Get());
            });
            AddVisual(emblem.Get(), left, top);

            // Five small dots below the title. Independent opacity curves run
            // on the compositor; busy Shell initialization cannot stall them.
            for (int dot = 0; dot < 5; ++dot)
            {
                auto pixels = Surface(8, 8, scale, [&](ID2D1DeviceContext* context) {
                    ComPtr<ID2D1SolidColorBrush> brush;
                    Require(context->CreateSolidColorBrush(foreground, &brush));
                    context->FillEllipse(D2D1::Ellipse(
                        D2D1::Point2F(4, 4), 3, 3), brush.Get());
                });
                auto visual = AddVisual(pixels.Get(),
                    left + (124 + 16 * dot) * scale, top + 204 * scale);
                if (animate)
                {
                    const double period = 1.4 * durationScale;
                    const double delay = dot * 0.12 * durationScale;
                    const double rise = 0.18 * durationScale;
                    const double fall = 0.36 * durationScale;
                    ComPtr<IDCompositionAnimation> pulse;
                    Require(device_->CreateAnimation(&pulse));
                    if (delay > 0) Require(pulse->AddCubic(0, 0.25f, 0, 0, 0));
                    Require(pulse->AddCubic(delay, 0.25f,
                        static_cast<float>(0.75 / rise), 0, 0));
                    Require(pulse->AddCubic(delay + rise, 1,
                        static_cast<float>(-0.75 / fall), 0, 0));
                    Require(pulse->AddCubic(delay + rise + fall, 0.25f, 0, 0, 0));
                    Require(pulse->AddRepeat(period, period));
                    ComPtr<IDCompositionEffectGroup> effect;
                    Require(device_->CreateEffectGroup(&effect));
                    Require(effect->SetOpacity(pulse.Get()));
                    Require(visual->SetEffect(effect.Get()));
                }
            }
        }
        Require(opacity_->SetOpacity(animate ? 0.0f : 1.0f));
        Require(device_->Commit());
    }

    void Fade(float from, float to, double duration)
    {
        ComPtr<IDCompositionAnimation> fade;
        Require(device_->CreateAnimation(&fade));
        Require(fade->AddCubic(0, from,
            static_cast<float>((to - from) / duration), 0, 0));
        Require(fade->End(duration, to));
        Require(opacity_->SetOpacity(fade.Get()));
        Require(device_->Commit());
    }

private:
    template<class Draw>
    ComPtr<IDCompositionSurface> Surface(UINT width, UINT height,
        float scale, Draw draw)
    {
        ComPtr<IDCompositionSurface> surface;
        Require(device_->CreateSurface(static_cast<UINT>(std::ceil(width * scale)),
            static_cast<UINT>(std::ceil(height * scale)),
            DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &surface));
        ComPtr<ID2D1DeviceContext> context;
        POINT offset{};
        Require(surface->BeginDraw(nullptr, IID_PPV_ARGS(&context), &offset));
        context->SetDpi(96, 96);
        context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
            D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y)));
        context->Clear(D2D1::ColorF(0, 0, 0, 0));
        try { draw(context.Get()); }
        catch (...) { context.Reset(); (void)surface->EndDraw(); throw; }
        context.Reset();
        Require(surface->EndDraw());
        return surface;
    }

    ComPtr<IDCompositionVisual2> AddVisual(IDCompositionSurface* surface, float x, float y)
    {
        ComPtr<IDCompositionVisual2> visual;
        Require(device_->CreateVisual(&visual));
        Require(visual->SetContent(surface));
        Require(visual->SetOffsetX(x));
        Require(visual->SetOffsetY(y));
        // FALSE with no reference places the new visual ABOVE all siblings.
        // The wash is added first and must stay behind the logo/text/dots.
        Require(root_->AddVisual(visual.Get(), FALSE, nullptr));
        return visual;
    }

    ComPtr<IDCompositionDesktopDevice> device_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual2> root_;
    ComPtr<IDCompositionEffectGroup> opacity_;
};

std::unique_ptr<CancelButton> CreateCancelButton(HINSTANCE instance, HWND owner,
    RECT desktop, const Layout& layout, const std::wstring& label,
    StartupCancellation& cancellation)
{
    auto button = std::make_unique<CancelButton>();
    const float scale = layout.scale;
    button->font = CreateFontW(-static_cast<int>(std::lround(14 * scale)),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH, L"Segoe UI");
    SIZE textSize{};
    if (HDC dc = GetDC(nullptr))
    {
        const auto previous = button->font ? SelectObject(dc, button->font) : nullptr;
        GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &textSize);
        if (previous) SelectObject(dc, previous);
        ReleaseDC(nullptr, dc);
    }
    const int width = static_cast<int>(std::ceil(std::clamp(
        textSize.cx + 32 * scale, 132 * scale, 288 * scale)));
    const int height = static_cast<int>(std::ceil(36 * scale));
    const int x = desktop.left + static_cast<int>(std::lround(
        layout.left + 160 * scale - width / 2.0f));
    const int y = desktop.top + static_cast<int>(std::lround(layout.top + 282 * scale));
    // The full-screen wash stays click-through. Only this small owned popup
    // receives input, on the same independent UI thread as its native button.
    button->host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kActionWindowClass, L"SnowDesktop", WS_POPUP,
        x, y, width, height, owner, nullptr, instance, &cancellation);
    if (!button->host) throw RenderFailure{ E_FAIL };
    HWND control = CreateWindowExW(0, L"BUTTON", label.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 0, width, height, button->host,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCancelButtonId)), instance, nullptr);
    if (!control) throw RenderFailure{ E_FAIL };
    if (button->font)
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(button->font), TRUE);
    // Clip the small input popup too, so its square corners do not cover the
    // desktop around the rounded button. Native hit testing/capture and the
    // accessible BUTTON role remain supplied by the system control.
    const int diameter = static_cast<int>(std::lround(16 * scale));
    HRGN rounded = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter);
    if (rounded && !SetWindowRgn(button->host, rounded, FALSE)) DeleteObject(rounded);
    const BOOL noWindowTransition = TRUE;
    (void)DwmSetWindowAttribute(button->host, DWMWA_TRANSITIONS_FORCEDISABLED,
        &noWindowTransition, sizeof(noWindowTransition));
    return button;
}

// A true result asks the worker to rebuild after a display change.
bool RunAnimation(HINSTANCE instance, HWND desktopHost, bool animate,
    double durationScale, const std::wstring& startingText,
    const std::wstring& cancelText, StartupCancellation& cancellation,
    HANDLE stop, HANDLE finish, HANDLE handoff)
{
    // Prepare the compositor scene independently of Explorer. Handoff
    // retires the cancel button, while finish ends the presentation.
    const HANDLE shutdownEvents[]{stop, finish};
    const auto startupFinished = [&] {
        return WaitForMultipleObjects(2, shutdownEvents, FALSE, 0) != WAIT_TIMEOUT;
    };
    if (startupFinished()) return false;
    HIGHCONTRASTW contrast{ sizeof(contrast) };
    const bool highContrast =
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    animate = animate && !highContrast;
    const RECT desktop{ GetSystemMetrics(SM_XVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
    WNDCLASSEXW windowClass{ sizeof(windowClass) };
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw RenderFailure{HRESULT_FROM_WIN32(GetLastError())};
    WNDCLASSEXW actionClass{ sizeof(actionClass) };
    actionClass.hInstance = instance;
    actionClass.lpfnWndProc = ActionWindowProc;
    actionClass.lpszClassName = kActionWindowClass;
    actionClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&actionClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw RenderFailure{HRESULT_FROM_WIN32(GetLastError())};
    WindowOwner window{ snowdesktop::CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
        WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP,
        kWindowClass, L"SnowDesktop", WS_POPUP,
        desktop.left, desktop.top, desktop.right - desktop.left, desktop.bottom - desktop.top,
        nullptr, nullptr, instance, nullptr) };
    if (!window.value) throw RenderFailure{HRESULT_FROM_WIN32(GetLastError())};
    const BOOL noWindowTransition = TRUE;
    (void)DwmSetWindowAttribute(window.value, DWMWA_TRANSITIONS_FORCEDISABLED,
        &noWindowTransition, sizeof(noWindowTransition));
    std::vector<Monitor> monitors;
    EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
        reinterpret_cast<LPARAM>(&monitors));
    if (monitors.empty()) monitors.push_back({ desktop, 1.0f });
    std::vector<Layout> layouts;
    for (const auto& monitor : monitors)
    {
        layouts.push_back({ static_cast<float>(
            (monitor.bounds.left + monitor.bounds.right) / 2 - desktop.left) - 160 * monitor.scale,
            static_cast<float>(
            (monitor.bounds.top + monitor.bounds.bottom) / 2 - desktop.top) - 170 * monitor.scale,
            monitor.scale });
    }
    Scene scene;
    scene.Initialize(window.value, instance, desktop, layouts, startingText,
        animate, durationScale, highContrast);
    if (startupFinished())
    {
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
            L"Startup animation skipped: desktop handoff finished before scene preparation");
        return false;
    }
    std::vector<std::unique_ptr<CancelButton>> buttons;
    if (cancellation.IsStarting())
    {
        for (const auto& layout : layouts)
            buttons.push_back(CreateCancelButton(instance, window.value,
                desktop, layout, cancelText, cancellation));
    }

    const auto findDesktopRoot = [](HWND fallback) {
        const HWND host = FindDesktopWindows().host;
        const HWND root = GetAncestor(host ? host : fallback, GA_ROOT);
        return root && IsWindowVisible(root) ? root : nullptr;
    };
    // Keep the overlay below normal applications. If Explorer has yet to
    // create its desktop, show at the bottom and re-anchor as it arrives.
    const auto placeOverlay = [&](HWND root) {
        HWND anchor = root ? GetWindow(root, GW_HWNDPREV) : HWND_BOTTOM;
        while (root && anchor && (anchor == window.value || GetWindow(anchor, GW_OWNER) == window.value))
            anchor = GetWindow(anchor, GW_HWNDPREV);
        constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW;
        const HWND position = anchor ? anchor : HWND_TOP;
        if (!SetWindowPos(window.value, position, 0, 0, 0, 0, flags))
            return false;
        if (cancellation.IsStarting())
            for (const auto& button : buttons)
                SetWindowPos(button->host, position, 0, 0, 0, 0, flags | SWP_NOOWNERZORDER);
        return true;
    };
    HWND desktopRoot = findDesktopRoot(desktopHost);
    if (startupFinished()) return false;
    if (!placeOverlay(desktopRoot))
    {
        desktopRoot = nullptr;
        if (!placeOverlay(nullptr))
            throw RenderFailure{HRESULT_FROM_WIN32(GetLastError())};
    }
    if (animate) scene.Fade(0, 1, 0.16 * durationScale);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, desktopRoot
        ? L"Startup animation shown above Explorer desktop"
        : L"Startup animation shown while awaiting Explorer desktop");

    // A fast handoff must not cut off the entrance. The host proceeds while
    // the overlay finishes, and keeps no interactive button after handoff.
    const auto minimumVisible = static_cast<ULONGLONG>(std::ceil(360 * durationScale));
    ULONGLONG fadeNotBefore = GetTickCount64() + minimumVisible;
    ULONGLONG nextDesktopCheck = GetTickCount64() + 100;
    ULONGLONG fadeEnd = 0;
    bool finished = false;
    const HANDLE events[]{stop, finish, handoff};
    while (IsWindow(window.value))
    {
        const auto now = GetTickCount64();
        if (fadeEnd && now >= fadeEnd) break;
        if (!fadeEnd && now >= nextDesktopCheck)
        {
            nextDesktopCheck = now + (desktopRoot ? 250 : 100);
            const HWND current = findDesktopRoot(nullptr);
            const bool needsRestack = current != desktopRoot ||
                (current && !desktop_layer_recovery::IsAbove(window.value, current));
            if (needsRestack && placeOverlay(current))
            {
                if (current && current != desktopRoot)
                {
                    if (!finished) fadeNotBefore = now + minimumVisible;
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime,
                        L"Startup animation reattached above Explorer desktop");
                }
                desktopRoot = current;
            }
        }
        if (finished && !fadeEnd && now >= fadeNotBefore)
        {
            const double duration = 0.22 * durationScale;
            scene.Fade(1, 0, duration);
            fadeEnd = GetTickCount64() + static_cast<ULONGLONG>(std::ceil(duration * 1000));
        }

        const ULONGLONG wake = fadeEnd ? fadeEnd :
            finished ? std::min(fadeNotBefore, nextDesktopCheck) : nextDesktopCheck;
        const DWORD timeout = static_cast<DWORD>(wake > now ? wake - now : 0);
        const DWORD ready = MsgWaitForMultipleObjectsEx(finished ? 1 : 3,
            events, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (ready == WAIT_FAILED || ready == WAIT_OBJECT_0) break;
        if (!cancellation.IsStarting()) buttons.clear();
        if (!finished && ready == WAIT_OBJECT_0 + 2) ResetEvent(handoff);
        if (!finished && ready == WAIT_OBJECT_0 + 1)
        {
            if (!animate) break;
            finished = true;
        }
        MSG message{};
        unsigned processed = 0;
        while (processed++ < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
                return message.wParam == static_cast<WPARAM>(kOverlayDisplayChanged);
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    ShowWindow(window.value, SW_HIDE);
    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Startup animation retired");
    return false;
}

using RecoveryPresentation = ExplorerRecoveryPresentation;
using RecoveryPhase = RecoveryPresentation::Phase;
constexpr wchar_t kRecoveryPanelClass[] = L"SnowDesktopExplorerRecovery";
constexpr int kStartExplorerButtonId = 1;
constexpr int kExitApplicationButtonId = 2;
constexpr ULONGLONG kRecoveryGraceMs = 12000;
enum class RecoveryAction { Start, TaskManager, Retry };

bool IsShellOperationPending(RecoveryPhase phase)
{
    return phase == RecoveryPhase::Restarting || phase == RecoveryPhase::Starting;
}

constexpr RecoveryAction RecoveryButton(const ExplorerShellState& shell, bool compact)
{
    if (!compact || shell.CanLaunch()) return RecoveryAction::Start;
    return shell.desktopPid ? RecoveryAction::Retry : RecoveryAction::TaskManager;
}

void OpenRecoveryTaskManager(HWND owner)
{
    wchar_t path[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length >= MAX_PATH || wcscat_s(path, L"\\taskmgr.exe") != 0)
    {
        WriteDiagnosticLogEntry(L"ExplorerRecovery task manager path unavailable", DiagnosticLogLevel::Warning);
        return;
    }
    SHELLEXECUTEINFOW launch{sizeof(launch)};
    launch.hwnd = owner;
    launch.lpFile = path;
    launch.nShow = SW_SHOWNORMAL;
    launch.fMask = SEE_MASK_ASYNCOK;
    if (!ShellExecuteExW(&launch))
    {
        wchar_t message[128]{};
        swprintf_s(message, L"ExplorerRecovery task manager failed error=%lu", GetLastError());
        WriteDiagnosticLogEntry(message, DiagnosticLogLevel::Warning);
    }
}

void RunRecoveryShellOperation(std::shared_ptr<RecoveryPresentation> presentation, DWORD restartProcessId)
{
    const auto failure = restartProcessId ? RecoveryPhase::RestartFailed : RecoveryPhase::StartFailed;
    try
    {
        std::thread([presentation, restartProcessId, failure] {
            bool succeeded = false;
            try
            {
                if (restartProcessId)
                {
                    if (!presentation->clearDesktopLayout || windows_desktop_layout::ClearSavedIconLayout())
                        succeeded = RestartWindowsExplorer(restartProcessId, presentation->clearDesktopLayout);
                }
                else
                    succeeded = LaunchWindowsExplorerIfMissing();
            }
            catch (...) {}
            wchar_t message[160]{};
            swprintf_s(message, L"ExplorerRecovery shell operation restartPid=%lu success=%d elapsedMs=%llu",
                restartProcessId, succeeded, GetTickCount64() - presentation->started);
            WriteDiagnosticLogEntry(message, succeeded ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
            if (succeeded) presentation->retryAfter = GetTickCount64() + 2500;
            presentation->phase = succeeded ? RecoveryPhase::Waiting : failure;
        }).detach();
    }
    catch (...) { presentation->phase = failure; }
}

struct RecoveryPanel
{
    std::shared_ptr<RecoveryPresentation> presentation;
    HWND status = nullptr;
    HWND start = nullptr;
    bool compact = false;
    RecoveryAction action = RecoveryAction::Start;
    HBRUSH background = nullptr;
    HFONT font = nullptr;
    WindowOwner window;

    ~RecoveryPanel()
    {
        if (window.value) DestroyWindow(window.value);
        window.value = nullptr;
        if (font) DeleteObject(font);
        if (background) DeleteObject(background);
    }
};

LRESULT CALLBACK RecoveryPanelProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* panel = reinterpret_cast<RecoveryPanel*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!panel) return DefWindowProcW(window, message, wp, lp);

    auto& presentation = panel->presentation;
    switch (message)
    {
    case WM_DISPLAYCHANGE:
        // In compact mode there is no full-screen window to receive this.
        if (panel->compact || !GetWindow(window, GW_OWNER)) PostQuitMessage(kOverlayDisplayChanged);
        return 0;
    case WM_ERASEBKGND:
    {
        RECT bounds{};
        GetClientRect(window, &bounds);
        FillRect(reinterpret_cast<HDC>(wp), &bounds,
            panel->background ? panel->background : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC:
        SetTextColor(reinterpret_cast<HDC>(wp),
            panel->background ? RGB(240, 240, 240) : GetSysColor(COLOR_WINDOWTEXT));
        SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
        return reinterpret_cast<LRESULT>(
            panel->background ? panel->background : GetSysColorBrush(COLOR_WINDOW));
    case WM_NOTIFY:
        if (lp && reinterpret_cast<NMHDR*>(lp)->code == NM_CUSTOMDRAW)
            return DrawOverlayButton(*reinterpret_cast<NMCUSTOMDRAW*>(lp));
        break;
    case WM_CLOSE:
        if (WaitForSingleObject(presentation->stop, 0) == WAIT_TIMEOUT)
            PostMessageW(presentation->exitTarget, WM_CLOSE, 0, 0);
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED || !lp ||
            reinterpret_cast<HWND>(lp) != GetDlgItem(window, LOWORD(wp)) ||
            WaitForSingleObject(presentation->stop, 0) != WAIT_TIMEOUT)
            break;
        if (LOWORD(wp) == kExitApplicationButtonId)
            PostMessageW(presentation->exitTarget, WM_CLOSE, 0, 0);
        else if (LOWORD(wp) == kStartExplorerButtonId &&
            !IsShellOperationPending(presentation->phase.load()) &&
            GetTickCount64() >= presentation->retryAfter.load())
        {
            // A click queued for one action must not run a different one
            // because Explorer came back while the button was pressed.
            const auto shell = InspectExplorerShell();
            if (RecoveryButton(shell, panel->compact) != panel->action) return 0;
            switch (panel->action)
            {
            case RecoveryAction::Start:
                if (!shell.CanLaunch()) break;
                presentation->phase = RecoveryPhase::Starting;
                RunRecoveryShellOperation(presentation, 0);
                break;
            case RecoveryAction::TaskManager:
                presentation->retryAfter = GetTickCount64() + 2500;
                WriteDiagnosticLogEntry(L"ExplorerRecovery opening task manager");
                OpenRecoveryTaskManager(window);
                break;
            case RecoveryAction::Retry:
                presentation->retryAfter = GetTickCount64() + 2500;
                presentation->retryRequested = true;
                break;
            }
        }
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

std::unique_ptr<RecoveryPanel> CreateRecoveryPanel(HINSTANCE instance, HWND owner,
    const Monitor& monitor, bool highContrast, bool compact, const std::shared_ptr<RecoveryPresentation>& presentation)
{
    auto panel = std::make_unique<RecoveryPanel>();
    panel->presentation = presentation;
    panel->compact = compact;
    if (!highContrast) panel->background = CreateSolidBrush(RGB(32, 32, 32));
    const auto px = [scale = monitor.scale](int dip) {
        return static_cast<int>(std::lround(dip * scale));
    };
    const auto& bounds = monitor.bounds;
    const int width = std::min(px(compact ? 400 : 352), static_cast<int>(bounds.right - bounds.left));
    const int extra = compact ? 32 : 0;
    const int height = px(140 + extra);
    const int left = static_cast<int>(bounds.left + (bounds.right - bounds.left - width) / 2);
    const int top = std::max(static_cast<int>(bounds.top),
        std::min(static_cast<int>((bounds.top + bounds.bottom) / 2) + (compact ? -height / 2 : px(110)),
            static_cast<int>(bounds.bottom) - height));
    panel->window.value = CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW, kRecoveryPanelClass,
        presentation->text.title.c_str(), WS_POPUP, left, top, width, height,
        owner, nullptr, instance, panel.get());
    if (!panel->window.value) return nullptr;
    if (!highContrast)
    {
        const int radius = px(18);
        HRGN rounded = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius, radius);
        if (rounded && !SetWindowRgn(panel->window.value, rounded, FALSE)) DeleteObject(rounded);
    }

    panel->font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto createControl = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id,
                                   int leftInset, int y, int controlHeight) {
        HWND control = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
            px(leftInset), px(y), width - px(2 * leftInset), px(controlHeight),
            panel->window.value, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (control && panel->font) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(panel->font), FALSE);
        return control;
    };
    panel->status = createControl(L"STATIC", L"", SS_CENTER | SS_NOPREFIX, 0, 12, 10, 32 + extra);
    panel->start = createControl(L"BUTTON", presentation->text.startAction.c_str(),
        WS_TABSTOP | BS_PUSHBUTTON, kStartExplorerButtonId, 22, 47 + extra, 36);
    const HWND exit = createControl(L"BUTTON", presentation->text.exitAction.c_str(),
        WS_TABSTOP | BS_PUSHBUTTON, kExitApplicationButtonId, 22, 90 + extra, 36);
    if (!panel->status || !panel->start || !exit) return nullptr;
    return panel;
}

bool RunRecoveryOverlay(HINSTANCE instance, const std::shared_ptr<RecoveryPresentation>& presentation)
{
    const bool compact = GetTickCount64() - presentation->started >= kRecoveryGraceMs;
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool highContrast =
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const RECT desktop{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    WNDCLASSEXW cls{sizeof(cls)};
    cls.hInstance = instance;
    cls.lpfnWndProc = WindowProc;
    cls.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    cls.lpfnWndProc = RecoveryPanelProc;
    cls.lpszClassName = kRecoveryPanelClass;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    std::vector<Monitor> monitors;
    EnumDisplayMonitors(nullptr, nullptr, CollectMonitor, reinterpret_cast<LPARAM>(&monitors));
    if (monitors.empty()) monitors.push_back({desktop, 1.0f});
    if (compact)
    {
        // rcWork need not contain (0,0) when a top/left strip reserves space.
        const auto primary = std::find_if(monitors.begin(), monitors.end(),
            [](const Monitor& monitor) { return monitor.primary; });
        if (primary != monitors.end()) monitors.front() = *primary;
        monitors.resize(1);
    }
    WindowOwner veil{compact ? nullptr : CreateShellOverlayWindowEx(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
        WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP, kWindowClass,
        presentation->text.title.c_str(), WS_POPUP, desktop.left, desktop.top,
        desktop.right - desktop.left, desktop.bottom - desktop.top, nullptr, nullptr, instance, nullptr)};
    std::unique_ptr<Scene> scene;
    if (veil.value)
    {
        try
        {
            std::vector<Layout> layouts;
            for (const auto& monitor : monitors)
                layouts.push_back({static_cast<float>((monitor.bounds.left + monitor.bounds.right) / 2 - desktop.left) -
                    160 * monitor.scale, static_cast<float>((monitor.bounds.top + monitor.bounds.bottom) / 2 - desktop.top) -
                    170 * monitor.scale, monitor.scale});
            scene = std::make_unique<Scene>();
            scene->Initialize(veil.value, instance, desktop, layouts, presentation->text.title,
                !highContrast, 1.0, highContrast);
            if (!highContrast) scene->Fade(0, 1, 0.16);
        }
        catch (...) { scene.reset(); }
    }
    std::vector<std::unique_ptr<RecoveryPanel>> panels;
    for (const auto& monitor : monitors)
    {
        if (auto panel = CreateRecoveryPanel(instance, scene ? veil.value : nullptr, monitor, highContrast, compact, presentation))
            panels.push_back(std::move(panel));
    }
    if (panels.empty()) return false;

    HWND lastDesktop = nullptr;
    bool shown = false;
    const std::wstring* lastStatus = nullptr;
    while (WaitForSingleObject(presentation->stop, 0) == WAIT_TIMEOUT)
    {
        if (!compact && GetTickCount64() - presentation->started >= kRecoveryGraceMs)
        {
            WriteDiagnosticLogEntry(L"ExplorerRecovery timeout, switching to compact panel", DiagnosticLogLevel::Warning);
            return true;
        }
        const auto shell = InspectExplorerShell();
        const auto action = RecoveryButton(shell, compact);
        const auto phase = presentation->phase.load();
        const auto& labels = presentation->text;
        const auto& button = action == RecoveryAction::TaskManager ? labels.taskManager :
            action == RecoveryAction::Retry ? labels.retry : labels.startAction;
        const auto& status = phase == RecoveryPhase::Restarting ? labels.restarting :
            phase == RecoveryPhase::Starting ? labels.starting :
            phase == RecoveryPhase::StartFailed && shell.CanLaunch() ? labels.startFailed :
            phase == RecoveryPhase::RestartFailed && !compact ? labels.restartFailed :
            !compact ? labels.waiting :
            action == RecoveryAction::TaskManager ? labels.partial :
            action == RecoveryAction::Retry ? labels.reattach : labels.missing;
        const HWND host = !compact && shell.desktop ? FindDesktopWindows().host : nullptr;
        const HWND desktopRoot = host ? GetAncestor(host, GA_ROOT) : nullptr;
        if (!shown || lastDesktop != desktopRoot)
        {
            HWND insertAfter = compact ? HWND_TOP : desktopRoot ? GetWindow(desktopRoot, GW_HWNDPREV) : HWND_BOTTOM;
            while (desktopRoot && insertAfter && (insertAfter == veil.value ||
                std::any_of(panels.begin(), panels.end(), [insertAfter](const auto& panel) {
                    return insertAfter == panel->window.value;
                })))
                insertAfter = GetWindow(insertAfter, GW_HWNDPREV);
            const auto show = [&](HWND window) {
                SetWindowPos(window, insertAfter ? insertAfter : HWND_TOP, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            };
            if (scene) show(veil.value);
            for (const auto& panel : panels) show(panel->window.value);
            lastDesktop = desktopRoot;
        }
        const bool enabled = !IsShellOperationPending(phase) &&
            GetTickCount64() >= presentation->retryAfter.load() && (compact || shell.CanLaunch());
        for (const auto& panel : panels)
        {
            if (&status != lastStatus) SetWindowTextW(panel->status, status.c_str());
            if (panel->action != action && GetCapture() != panel->start)
            {
                panel->action = action;
                SetWindowTextW(panel->start, button.c_str());
            }
            if ((IsWindowEnabled(panel->start) != FALSE) != enabled)
                EnableWindow(panel->start, enabled);
        }
        shown = true;
        lastStatus = &status;

        HANDLE stop = presentation->stop;
        const DWORD ready = MsgWaitForMultipleObjectsEx(1, &stop, 250, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (ready == WAIT_OBJECT_0 || ready == WAIT_FAILED) return false;
        MSG message{};
        unsigned processed = 0;
        while (processed++ < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT) return true;
            bool dialogMessage = false;
            for (const auto& panel : panels)
                if (GetActiveWindow() == panel->window.value && IsDialogMessageW(panel->window.value, &message))
                {
                    dialogMessage = true;
                    break;
                }
            if (dialogMessage) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return false;
}
}

StartupAnimation::~StartupAnimation()
{
    (void)cancellation_.BeginDesktopHandoff();
    if (stopEvent_) SetEvent(stopEvent_);
    if (thread_.joinable()) thread_.join();
    if (finishEvent_) CloseHandle(finishEvent_);
    if (handoffEvent_) CloseHandle(handoffEvent_);
    if (stopEvent_) CloseHandle(stopEvent_);
}

bool StartupAnimation::Start(HINSTANCE instance, HWND desktopHost,
    bool animate, double durationScale,
    std::wstring startingText, std::wstring cancelText)
{
    if (thread_.joinable() || stopEvent_ || finishEvent_ || handoffEvent_) return false;
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    finishEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    handoffEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_ || !finishEvent_ || !handoffEvent_) return false;
    durationScale = std::isfinite(durationScale) ? std::clamp(durationScale, 0.5, 2.0) : 1.0;
    try
    {
        thread_ = std::thread([=, this] {
            const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            if (FAILED(apartment)) return;
            // Locale owns mutable caches on the main thread. Only frozen,
            // translated strings cross into the presentation worker.
            try
            {
                HWND initialHost = desktopHost;
                while (RunAnimation(instance, initialHost, animate, durationScale,
                    startingText, cancelText, cancellation_, stopEvent_, finishEvent_, handoffEvent_))
                    initialHost = nullptr;
            }
            catch (const RenderFailure& failure)
            {
                wchar_t message[112]{};
                swprintf_s(message, L"Startup animation unavailable; rendering or placement failed (0x%08lX)",
                    static_cast<unsigned long>(failure.result));
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, message, DiagnosticLogLevel::Warning);
            }
            catch (...)
            {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Startup animation unavailable; continuing without overlay",
                    DiagnosticLogLevel::Warning);
            }
            CoUninitialize();
        });
    }
    catch (...) { return false; }
    return true;
}

bool StartupAnimation::BeginDesktopHandoff() noexcept
{
    if (!cancellation_.BeginDesktopHandoff()) return false;
    if (handoffEvent_) SetEvent(handoffEvent_);
    return true;
}

void StartupAnimation::Finish() noexcept
{
    (void)BeginDesktopHandoff();
    if (finishEvent_) SetEvent(finishEvent_);
}

ExplorerRecoveryOverlay::~ExplorerRecoveryOverlay() { Finish(); }

bool ExplorerRecoveryOverlay::Start(HINSTANCE instance, HWND exitTarget, ExplorerRecoveryText text,
    DWORD restartProcessId, bool clearDesktopLayout)
{
    if (presentation_) return true;
    try
    {
        auto presentation = std::make_shared<RecoveryPresentation>();
        if (!presentation->stop) return false;
        presentation->exitTarget = exitTarget;
        presentation->text = std::move(text);
        presentation->clearDesktopLayout = clearDesktopLayout;
        if (restartProcessId) presentation->phase = RecoveryPhase::Restarting;
        std::thread([instance, presentation] {
            const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            try
            {
                // A display change retires the wash and rebuilds its bounds.
                while (WaitForSingleObject(presentation->stop, 0) == WAIT_TIMEOUT &&
                    RunRecoveryOverlay(instance, presentation)) {}
                if (WaitForSingleObject(presentation->stop, 0) == WAIT_TIMEOUT)
                    WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Explorer recovery overlay retired before handoff",
                        DiagnosticLogLevel::Warning);
            }
            catch (...)
            {
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Runtime, L"Explorer recovery overlay unavailable",
                    DiagnosticLogLevel::Warning);
            }
            if (SUCCEEDED(apartment)) CoUninitialize();
        }).detach();
        presentation_ = std::move(presentation);
        if (restartProcessId) RunRecoveryShellOperation(presentation_, restartProcessId);
        return true;
    }
    catch (...) { return false; }
}

void ExplorerRecoveryOverlay::Finish() noexcept
{
    if (presentation_) SetEvent(presentation_->stop);
    presentation_.reset();
}

bool ExplorerRecoveryOverlay::ShellOperationPending() const noexcept
{
    return presentation_ && IsShellOperationPending(presentation_->phase.load());
}

bool ExplorerRecoveryOverlay::LayoutResetFailed() const noexcept
{
    return presentation_ && presentation_->clearDesktopLayout &&
        presentation_->phase.load() == RecoveryPhase::RestartFailed;
}

ULONGLONG ExplorerRecoveryOverlay::Elapsed() const noexcept
{
    return presentation_ ? GetTickCount64() - presentation_->started : 0;
}

bool ExplorerRecoveryOverlay::TakeRetryRequest() noexcept
{
    if (!presentation_) return false;
    const bool manual = presentation_->retryRequested.exchange(false);
    if (!manual && (retried_ || Elapsed() < kRecoveryGraceMs)) return false;
    retried_ = true;
    WriteDiagnosticLogEntry(manual ? L"ExplorerRecovery retry requested" : L"ExplorerRecovery automatic retry");
    return true;
}

bool ExplorerRecoveryOverlay::ShouldLogWait(const wchar_t* reason, DWORD explorer, DWORD taskbar) noexcept
{
    const auto elapsed = Elapsed();
    const bool changed = !lastReason_ || lastExplorer_ != explorer || lastTaskbar_ != taskbar ||
        wcscmp(lastReason_, reason) != 0;
    const bool firstWarning = lastLog_ < 10000 && elapsed >= 10000;
    if (lastReason_ && !firstWarning && elapsed - lastLog_ < (changed ? 1000u : 30000u)) return false;
    lastReason_ = reason;
    lastLog_ = elapsed;
    lastExplorer_ = explorer;
    lastTaskbar_ = taskbar;
    return true;
}
}
