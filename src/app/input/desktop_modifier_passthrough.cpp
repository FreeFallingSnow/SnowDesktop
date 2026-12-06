#include "desktop_modifier_passthrough.h"

#include "app/app.h"
#include "ui/input/private_pointer.h"

#include <memory>
#include <type_traits>

namespace
{
struct RegionDeleter
{
    void operator()(HRGN region) const { DeleteObject(region); }
};
using OwnedRegion = std::unique_ptr<std::remove_pointer_t<HRGN>, RegionDeleter>;

bool IsPhysicalKeyDown(int key)
{
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}
}

namespace snowdesktop
{
DesktopModifierPassthrough::~DesktopModifierPassthrough()
{
    Restore();
    if (originalRegion_) DeleteObject(originalRegion_);
}

void DesktopModifierPassthrough::ExposePoint(HWND window, POINT screenPoint)
{
    RECT bounds{};
    if (!GetWindowRect(window, &bounds) || !PtInRect(&bounds, screenPoint))
    {
        Restore();
        return;
    }
    if (window_ && (window_ != window || !EqualRect(&windowBounds_, &bounds)))
    {
        Restore();
        if (window_) return;
    }
    if (window_ && screenPoint.x == exposedPoint_.x && screenPoint.y == exposedPoint_.y)
        return;
    if (WindowFromPoint(screenPoint) != window)
    {
        Restore();
        return;
    }

    const int x = static_cast<int>(screenPoint.x - bounds.left);
    const int y = static_cast<int>(screenPoint.y - bounds.top);
    OwnedRegion original;
    if (!window_)
    {
        original.reset(CreateRectRgn(0, 0, 0, 0));
        if (!original) return;
        if (GetWindowRgn(window, original.get()) == ERROR)
            original.reset();
    }
    const HRGN base = window_ ? originalRegion_ : original.get();
    OwnedRegion region(CreateRectRgn(0, 0, static_cast<int>(bounds.right - bounds.left),
        static_cast<int>(bounds.bottom - bounds.top)));
    OwnedRegion point(CreateRectRgn(x, y, x + 1, y + 1));
    if (!region || !point || (base && CombineRgn(region.get(), base, nullptr, RGN_COPY) == ERROR) ||
        CombineRgn(region.get(), region.get(), point.get(), RGN_DIFF) == ERROR)
    {
        Restore();
        return;
    }

    // Keep the rest of the desktop hit-testable, even if the pointer moves
    // from the wallpaper to an item before the next input poll.
    if (!SetWindowRgn(window, region.get(), FALSE))
    {
        Restore();
        return;
    }
    (void)region.release();
    if (!window_) originalRegion_ = original.release();
    window_ = window;
    windowBounds_ = bounds;
    exposedPoint_ = screenPoint;
}

void DesktopModifierPassthrough::Restore()
{
    if (!window_) return;
    if (IsWindow(window_))
    {
        if (!SetWindowRgn(window_, originalRegion_, FALSE)) return;
    }
    else if (originalRegion_)
    {
        DeleteObject(originalRegion_);
    }
    window_ = nullptr;
    originalRegion_ = nullptr;
}
} // namespace snowdesktop

void DesktopApp::ObserveDesktopModifierPassthrough()
{
    const bool enabled = generalSettings_.desktopPassthroughHoldAltEnabled;
    if (!enabled && !desktopModifierPassthrough_.IsOpen()) return;

    if (!hwnd_ || exitRequested_ || reloading_ || desktopPassthroughActive_ ||
        snowdesktop::private_pointer::Active() || snowdesktop::private_pointer::Capture() ||
        mouseDown_ || marqueeActive_ || IsDesktopPlacementDragActive())
    {
        desktopModifierPassthrough_.Restore();
        return;
    }

    // Leave an exposed point in place through the native button-up, including
    // when Left Alt is released first. Never open one in the middle of a press.
    if (IsPhysicalKeyDown(VK_LBUTTON) || IsPhysicalKeyDown(VK_RBUTTON) ||
        IsPhysicalKeyDown(VK_MBUTTON) || IsPhysicalKeyDown(VK_XBUTTON1) || IsPhysicalKeyDown(VK_XBUTTON2))
        return;

    POINT screenPoint{};
    if (!enabled || !IsPhysicalKeyDown(VK_LMENU) || IsPhysicalKeyDown(VK_RMENU) ||
        IsPhysicalKeyDown(VK_CONTROL) || IsPhysicalKeyDown(VK_SHIFT) ||
        IsPhysicalKeyDown(VK_LWIN) || IsPhysicalKeyDown(VK_RWIN) ||
        !GetCursorPos(&screenPoint))
    {
        desktopModifierPassthrough_.Restore();
        return;
    }
    POINT clientPoint = screenPoint;
    if (ScreenToClient(hwnd_, &clientPoint) && IsDesktopWallpaperPoint(clientPoint, 0, true))
        desktopModifierPassthrough_.ExposePoint(hwnd_, screenPoint);
    else
        desktopModifierPassthrough_.Restore();
}
