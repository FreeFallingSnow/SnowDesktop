#pragma once

#include <windows.h>
#include <algorithm>
#include <string>

namespace snowdesktop
{
// A desktop-band mask owns its pixels, never a screenshot of the desktop.
// The guard uses one frame. A migration keeps the same dimmed surface and
// submits only the central card on subsequent progress notifications.
class DesktopMaskCard final
{
public:
    static constexpr int Height = 208;
    DesktopMaskCard() = default;
    DesktopMaskCard(const DesktopMaskCard&) = delete;
    DesktopMaskCard& operator=(const DesktopMaskCard&) = delete;
    ~DesktopMaskCard()
    {
        if (dc_) DeleteDC(dc_);
        if (bitmap_) DeleteObject(bitmap_);
        if (region_) DeleteObject(region_);
    }

    template<class Draw>
    bool Present(HWND window, int width, int height, UINT dpi, bool light, Draw draw)
    {
        const bool first = !dc_;
        if (first && !Prepare(width, height, dpi, light)) return false;
        const int w = card_.right - card_.left, h = card_.bottom - card_.top;
        const RECT bounds{0, 0, w, h};
        const auto paper = contrast_ ? GetSysColor(COLOR_WINDOW) : light ? RGB(245, 245, 245) : RGB(36, 36, 36);
        const auto ink = contrast_ ? GetSysColor(COLOR_WINDOWTEXT) : light ? RGB(32, 32, 32) : RGB(242, 242, 242);
        SetDCBrushColor(dc_, paper);
        FillRect(dc_, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetBkMode(dc_, TRANSPARENT);
        SetTextColor(dc_, ink);
        draw(dc_, w, h, contrast_);
        GdiFlush();
        // GDI leaves alpha unset. Only test the four corner patches against
        // the clip region. The rest of each row is entirely inside the card.
        for (LONG y = card_.top; y < card_.bottom; ++y)
        {
            auto* row = pixels_ + static_cast<size_t>(y) * width;
            LONG left = card_.left, right = card_.right;
            if (region_ && (y < card_.top + corner_ || y >= card_.bottom - corner_))
            {
                while (left < right && !PtInRegion(region_, left, y)) ++left;
                while (left < right && !PtInRegion(region_, right - 1, y)) --right;
            }
            for (LONG x = left; x < right; ++x) row[x] |= 0xff000000;
        }
        POINT source{};
        SIZE size{width, height};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UPDATELAYEREDWINDOWINFO update{sizeof(update)};
        update.psize = &size;
        update.hdcSrc = dc_;
        update.pptSrc = &source;
        update.pblend = &blend;
        update.dwFlags = ULW_ALPHA;
        update.prcDirty = first ? nullptr : &card_;
        SetViewportOrgEx(dc_, 0, 0, nullptr);
        const bool updated = UpdateLayeredWindowIndirect(window, &update) != FALSE;
        SetViewportOrgEx(dc_, card_.left, card_.top, nullptr);
        return updated;
    }

    static void Line(HDC dc, int width, int height, const std::wstring& text,
        int top, int bottom, int fontSize, int weight)
    {
        const auto y = [height](int value) { return MulDiv(value, height, Height); };
        RECT area{8, y(top), width - 8, y(bottom)};
        const HFONT font = CreateFontW(-y(fontSize), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Segoe UI");
        const auto old = font ? SelectObject(dc, font) : nullptr;
        DrawTextW(dc, text.c_str(), -1, &area,
            DT_VCENTER | DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (old) SelectObject(dc, old);
        if (font) DeleteObject(font);
    }

private:
    bool Prepare(int width, int height, UINT dpi, bool light)
    {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return false;
        BITMAPINFO info{};
        auto& header = info.bmiHeader;
        header.biSize = sizeof(header);
        header.biWidth = width;
        header.biHeight = -height;
        header.biPlanes = 1;
        header.biBitCount = 32;
        header.biCompression = BI_RGB;
        void* address = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &address, nullptr, 0);
        if (!bitmap_) return false;
        const auto old = SelectObject(dc_, bitmap_);
        if (!old || old == HGDI_ERROR) return false;
        pixels_ = static_cast<DWORD*>(address);
        HIGHCONTRASTW settings{sizeof(settings)};
        contrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
            (settings.dwFlags & HCF_HIGHCONTRASTON) != 0;
        const DWORD dim = contrast_ ? 0x80000000 : light ? 0x3d3a3a3a : 0x3d000000;
        std::fill_n(pixels_, static_cast<size_t>(width) * height, dim);
        const int w = std::min(width, MulDiv(500, dpi, USER_DEFAULT_SCREEN_DPI));
        const int h = std::min(height, MulDiv(Height, dpi, USER_DEFAULT_SCREEN_DPI));
        const int left = (width - w) / 2, top = (height - h) / 2;
        card_ = {left, top, left + w, top + h};
        corner_ = MulDiv(20, dpi, USER_DEFAULT_SCREEN_DPI);
        region_ = CreateRoundRectRgn(left, top, card_.right + 1, card_.bottom + 1, corner_, corner_);
        if (region_) SelectClipRgn(dc_, region_);
        SetViewportOrgEx(dc_, left, top, nullptr);
        return true;
    }

    HDC dc_{};
    HBITMAP bitmap_{};
    DWORD* pixels_{};
    RECT card_{};
    HRGN region_{};
    int corner_{};
    bool contrast_{};
};
}
