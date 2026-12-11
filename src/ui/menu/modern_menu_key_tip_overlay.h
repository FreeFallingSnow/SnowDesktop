#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace snowdesktop::modern_menu
{
struct KeyTipAnchor
{
    RECT row{};
    std::wstring_view keys;
    bool aboveMenu = false;
};

struct KeyTipBadge
{
    RECT bounds{};
    std::wstring keys;
};

inline std::vector<KeyTipBadge> PlaceKeyTipBadges(std::span<const KeyTipAnchor> anchors,
    const RECT& panel, const RECT& workArea, std::span<const RECT> otherPanels, UINT dpi)
{
    const auto scale = [dpi](int dip) { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); };
    const LONG height = scale(23);
    const LONG gap = scale(3);
    const auto badgeWidth = [&](const KeyTipAnchor& anchor) {
        return static_cast<LONG>(scale(14 + 7 * static_cast<int>(anchor.keys.size())));
    };
    const auto rowCenter = [](const KeyTipAnchor& anchor) {
        return anchor.row.top + (anchor.row.bottom - anchor.row.top) / 2;
    };
    const auto fits = [&](const RECT& bounds) {
        if (bounds.left < workArea.left || bounds.right > workArea.right ||
            bounds.top < workArea.top || bounds.bottom > workArea.bottom)
            return false;
        return std::ranges::none_of(otherPanels, [&](const RECT& other) {
            RECT overlap{};
            return IntersectRect(&overlap, &bounds, &other) != FALSE;
        });
    };

    const auto appendSideBadges = [&](std::span<const KeyTipAnchor> row, LONG top,
        std::vector<KeyTipBadge>& rightBadges, std::vector<KeyTipBadge>& leftBadges) {
        LONG rowWidth = 0;
        for (const auto& anchor : row) rowWidth += badgeWidth(anchor) + gap;
        // Both placements run from screen left to right, even when the group
        // switches to the left side of the panel.
        LONG rightX = panel.right + gap;
        LONG leftX = panel.left - rowWidth;
        for (const auto& anchor : row)
        {
            const LONG width = badgeWidth(anchor);
            const RECT right{rightX, top, rightX + width, top + height};
            const RECT left{leftX, top, leftX + width, top + height};
            if (fits(right)) rightBadges.push_back({right, std::wstring(anchor.keys)});
            if (fits(left)) leftBadges.push_back({left, std::wstring(anchor.keys)});
            rightX += width + gap;
            leftX += width + gap;
        }
    };
    const auto centeredBadges = [&](std::span<const KeyTipAnchor> row, LONG top) {
        std::vector<KeyTipBadge> badges;
        for (const auto& anchor : row)
        {
            const LONG width = badgeWidth(anchor);
            const LONG center = anchor.row.left + (anchor.row.right - anchor.row.left) / 2;
            const LONG left = center - width / 2;
            const RECT bounds{left, top, left + width, top + height};
            if (fits(bounds)) badges.push_back({bounds, std::wstring(anchor.keys)});
        }
        return badges;
    };

    std::vector<KeyTipBadge> badges;
    const auto append = [&](std::vector<KeyTipBadge>& row) {
        for (auto& badge : row) badges.push_back(std::move(badge));
    };
    std::vector<KeyTipBadge> rightBadges;
    std::vector<KeyTipBadge> leftBadges;
    std::vector<KeyTipAnchor> ordered(anchors.begin(), anchors.end());
    std::ranges::sort(ordered, {}, [&](const KeyTipAnchor& anchor) {
        return std::pair{rowCenter(anchor), anchor.row.left};
    });
    for (auto first = ordered.cbegin(); first != ordered.cend();)
    {
        const bool quickActions = first->aboveMenu;
        const LONG center = rowCenter(*first);
        const auto end = std::find_if(first + 1, ordered.cend(), [&](const KeyTipAnchor& anchor) {
            return anchor.aboveMenu != quickActions || rowCenter(anchor) != center;
        });
        const std::span<const KeyTipAnchor> row{first, end};
        first = end;
        const LONG top = center - height / 2;
        if (!quickActions)
        {
            appendSideBadges(row, top, rightBadges, leftBadges);
            continue;
        }

        auto above = centeredBadges(row, panel.top - gap - height);
        if (above.size() == row.size())
        {
            append(above);
            continue;
        }
        auto below = centeredBadges(row, panel.bottom + gap);
        if (below.size() == row.size())
        {
            append(below);
            continue;
        }

        std::vector<KeyTipBadge> quickRight;
        std::vector<KeyTipBadge> quickLeft;
        appendSideBadges(row, top, quickRight, quickLeft);
        auto* best = &above;
        for (auto* candidate : {&below, &quickRight, &quickLeft})
            if (candidate->size() > best->size()) best = candidate;
        append(*best);
    }

    append(rightBadges.size() >= leftBadges.size() ? rightBadges : leftBadges);
    return badges;
}

class MenuKeyTipOverlay
{
public:
    MenuKeyTipOverlay() = default;
    MenuKeyTipOverlay(const MenuKeyTipOverlay&) = delete;
    MenuKeyTipOverlay& operator=(const MenuKeyTipOverlay&) = delete;

    ~MenuKeyTipOverlay() { Close(); }

    void Hide()
    {
        if (window_ && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
    }

    void Close()
    {
        if (const HWND window = std::exchange(window_, nullptr)) DestroyWindow(window);
    }

    void Show(HWND owner, std::vector<KeyTipBadge> badges, HFONT font, UINT dpi, bool lightTheme)
    {
        if (badges.empty())
        {
            Hide();
            return;
        }
        if (window_ && IsWindowVisible(window_) && std::ranges::equal(badges_, badges,
                [](const KeyTipBadge& left, const KeyTipBadge& right) {
                    return EqualRect(&left.bounds, &right.bounds) && left.keys == right.keys;
                }))
            return;

        if (!window_)
            window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window_) return;

        RECT bounds = badges.front().bounds;
        for (const auto& badge : badges) UnionRect(&bounds, &bounds, &badge.bounds);
        SIZE size{bounds.right - bounds.left, bounds.bottom - bounds.top};
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = size.cx;
        info.bmiHeader.biHeight = -size.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* data = nullptr;
        const HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        const HDC dc = CreateCompatibleDC(nullptr);
        const HBRUSH background = CreateSolidBrush(lightTheme ? RGB(104, 107, 114) : RGB(77, 81, 90));
        const HPEN frame = CreatePen(PS_SOLID, 1, lightTheme ? RGB(115, 118, 125) : RGB(118, 123, 133));

        bool presented = false;
        if (bitmap && dc && data && background && frame)
        {
            auto* pixels = static_cast<std::uint32_t*>(data);
            const auto pixelCount = static_cast<size_t>(size.cx) * size.cy;
            std::fill_n(pixels, pixelCount, 0u);
            const auto oldBitmap = SelectObject(dc, bitmap);
            SelectObject(dc, background);
            SelectObject(dc, frame);
            if (font) SelectObject(dc, font);
            SetTextColor(dc, RGB(250, 251, 253));
            SetBkMode(dc, TRANSPARENT);
            const int corners = MulDiv(4, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
            for (const auto& badge : badges)
            {
                auto rect = badge.bounds;
                OffsetRect(&rect, -bounds.left, -bounds.top);
                RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, corners, corners);
                DrawTextW(dc, badge.keys.c_str(), static_cast<int>(badge.keys.size()), &rect,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            GdiFlush();
            // The neutral badge colors are all non-black. Pixels between
            // badges stay clear, while painted pixels are opaque.
            for (size_t i = 0; i < pixelCount; ++i)
                if (pixels[i] & 0x00ffffffu) pixels[i] |= 0xff000000u;
            POINT destination{bounds.left, bounds.top};
            POINT source{};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            presented = UpdateLayeredWindow(window_, nullptr, &destination, &size, dc, &source,
                0, &blend, ULW_ALPHA) != FALSE;
            SelectObject(dc, oldBitmap);
        }
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        if (background) DeleteObject(background);
        if (frame) DeleteObject(frame);
        if (presented)
        {
            badges_ = std::move(badges);
            if (!IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNOACTIVATE);
        }
        else
            Hide();
    }

private:
    HWND window_ = nullptr;
    std::vector<KeyTipBadge> badges_;
};
} // namespace snowdesktop::modern_menu
