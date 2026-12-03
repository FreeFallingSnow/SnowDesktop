#pragma once

#include <windows.h>

namespace snowdesktop
{
class DesktopModifierPassthrough
{
public:
    DesktopModifierPassthrough() = default;
    ~DesktopModifierPassthrough();
    DesktopModifierPassthrough(const DesktopModifierPassthrough&) = delete;
    DesktopModifierPassthrough& operator=(const DesktopModifierPassthrough&) = delete;

    bool IsOpen() const { return window_ != nullptr; }
    void ExposePoint(HWND window, POINT screenPoint);
    void Restore();

private:
    HWND window_ = nullptr;
    HRGN originalRegion_ = nullptr;
    RECT windowBounds_{};
    POINT exposedPoint_{};
};
} // namespace snowdesktop
