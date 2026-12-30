#pragma once
#include "ui/render/native_tooltip.h"
#include <dcomp.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <windows.h>
#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace snowdesktop
{
namespace desktop_passthrough_rules
{
// Four narrow windows leave the wallpaper's entire interior available for
// input, including monitors with negative coordinates and different DPIs.
inline std::array<RECT, 4> EdgeBounds(const RECT& monitor, UINT dpi)
{
    const int width = monitor.right - monitor.left;
    const int height = monitor.bottom - monitor.top;
    if (width <= 0 || height <= 0)
        return {};
    const int band = std::min({std::max(1, MulDiv(2, dpi ? dpi : 96, 96)),
        width / 2, height / 2});
    return {{
        {monitor.left, monitor.top, monitor.right, monitor.top + band},
        {monitor.left, monitor.bottom - band, monitor.right, monitor.bottom},
        {monitor.left, monitor.top + band, monitor.left + band, monitor.bottom - band},
        {monitor.right - band, monitor.top + band, monitor.right, monitor.bottom - band}
    }};
}
}

// Shared monitor edges. Passthrough mode accepts a complete click to exit.
// The private input indicator is visual only, including over other apps.
class DesktopPassthroughIndicator final
{
public:
    DesktopPassthroughIndicator() = default;
    ~DesktopPassthroughIndicator() { Hide(); }
    DesktopPassthroughIndicator(const DesktopPassthroughIndicator&) = delete;
    DesktopPassthroughIndicator& operator=(const DesktopPassthroughIndicator&) = delete;

    bool Show(HINSTANCE instance, HWND owner, UINT dismissMessage,
        std::wstring hint, IDCompositionDesktopDevice* composition, IDWriteFactory* text);
    bool ShowForPrivateInput(HINSTANCE instance);
    void Hide();
    bool OwnsWindow(HWND window) const;

private:
    static LRESULT CALLBACK WindowProc(HWND window, UINT message,
        WPARAM wParam, LPARAM lParam);
    HWND owner_ = nullptr;
    NativeTooltip tooltip_;
    Microsoft::WRL::ComPtr<IDCompositionDesktopDevice> composition_;
    Microsoft::WRL::ComPtr<IDWriteFactory> text_;
    UINT dismissMessage_ = 0;
    std::wstring hint_;
    std::vector<HWND> edges_;
};
}
