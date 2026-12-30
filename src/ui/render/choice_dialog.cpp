#include "choice_dialog.h"
#include "platform/operation_feedback.h"
#include "ui/input/private_pointer.h"
#include "ui/preview/component_preview.h"
#include "ui/render/native_form_style.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace snowdesktop::choice_dialog
{
namespace
{
struct alignas(DWORD) Form
{
    DLGTEMPLATE dialog{WS_POPUP | WS_CLIPCHILDREN | DS_NOIDLEMSG,
        WS_EX_CONTROLPARENT | WS_EX_TOOLWINDOW, 0, 0, 0, 1, 1};
    WORD menu = 0, windowClass = 0, title = 0;
};

COLORREF Blend(COLORREF base, COLORREF ink, int percent)
{
    const auto mix = [percent](int a, int b) { return (a * (100 - percent) + b * percent) / 100; };
    return RGB(mix(GetRValue(base), GetRValue(ink)), mix(GetGValue(base), GetGValue(ink)),
        mix(GetBValue(base), GetBValue(ink)));
}

struct Dialog
{
    Dialog(const PersonalizationSettings& style, Request& value, unsigned previewDpi = 0)
        : appearance(style), request(value), preview(previewDpi != 0), dpi(previewDpi)
    {
        if (request.anchor) anchor = *request.anchor;
        else if (!preview) private_pointer::CursorPosition(&anchor);
    }

    PersonalizationSettings appearance;
    Request& request;
    bool preview;
    unsigned dpi;
    POINT anchor{};
    HWND window = nullptr, title = nullptr, body = nullptr, list = nullptr, hot = nullptr;
    HFONT heading = nullptr, font = nullptr, symbol = nullptr;
    HBRUSH background = nullptr;
    native_form::Palette colors{};
    COLORREF accent = 0, footer = 0;
    RECT badge{};
    int width = 0, height = 0, divider = 0;
    int result = IDCANCEL;
    std::size_t selected = 0;
    bool placing = false;

    ~Dialog()
    {
        if (window) DestroyWindow(window);
        if (background) DeleteObject(background);
        if (heading) DeleteObject(heading);
        if (font) DeleteObject(font);
        if (symbol) DeleteObject(symbol);
    }

    int Px(int dip) const { return native_form::Scale(dip, dpi); }

    void Palette()
    {
        colors = native_form::ResolvePalette(appearance);
        const bool dark = appearance.contentTheme == 0;
        accent = colors.accent;
        footer = colors.background;
        if (!colors.highContrast)
        {
            // A muted action strip separates the decision from its explanation.
            footer = Blend(colors.background, dark ? RGB(255,255,255) : RGB(0,0,0), 4);
            accent = dark ? RGB(112,198,255) : RGB(0,97,180);
            if (request.tone == Tone::Destructive) accent = dark ? RGB(255,150,150) : RGB(183,36,50);
            if (request.tone == Tone::Warning) accent = dark ? RGB(255,200,100) : RGB(145,84,0);
        }
        if (background) DeleteObject(background);
        background = CreateSolidBrush(colors.background);
        if (!background) throw std::runtime_error("dialog brush");
    }

    HWND Child(const wchar_t* type, int id, const std::wstring& text, DWORD style)
    {
        const HWND child = CreateWindowExW(0, type, text.c_str(), WS_CHILD | WS_VISIBLE | style,
            0, 0, 1, 1, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        if (!child) throw std::runtime_error("dialog control");
        return child;
    }

    static LRESULT CALLBACK ButtonProc(HWND button, UINT message, WPARAM wp, LPARAM lp,
        UINT_PTR, DWORD_PTR data)
    {
        auto& self = *reinterpret_cast<Dialog*>(data);
        if (message == BM_SETSTYLE) wp = (wp & ~static_cast<WPARAM>(BS_TYPEMASK)) | BS_OWNERDRAW;
        if (message == WM_MOUSEMOVE && self.hot != button)
        {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
            if (private_pointer::TrackLeave(&track)) self.hot = button;
            InvalidateRect(button, nullptr, FALSE);
        }
        if (message == WM_MOUSELEAVE && self.hot == button)
        {
            self.hot = nullptr;
            InvalidateRect(button, nullptr, FALSE);
        }
        if (message == WM_GETDLGCODE && wp == VK_RETURN && lp) return DLGC_WANTMESSAGE;
        if (message == WM_KEYDOWN && wp == VK_RETURN)
        {
            SendMessageW(button, BM_CLICK, 0, 0);
            return 0;
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(button, ButtonProc, 1);
        return DefSubclassProc(button, message, wp, lp);
    }

    void Build()
    {
        Palette();
        SetWindowTextW(window, request.caption.c_str());
        title = Child(L"STATIC", 200, request.title, SS_NOPREFIX);
        if (request.options.empty())
        {
            std::wstring text;
            for (const auto ch : request.content)
            {
                if (ch == L'\n' && !text.empty() && text.back() != L'\r') text += L'\r';
                text += ch;
            }
            body = Child(L"EDIT", 201, text, ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL);
        }
        else
        {
            list = Child(L"LISTBOX", 202, L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
            for (const auto& option : request.options)
                if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option.c_str())) < 0)
                    throw std::runtime_error("dialog item");
        }
        for (const auto& action : request.actions)
        {
            const auto button = Child(L"BUTTON", action.id, action.label, WS_TABSTOP | BS_OWNERDRAW);
            if (!SetWindowSubclass(button, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(this)))
                throw std::runtime_error("dialog button");
        }
        if (list) EnableWindow(GetDlgItem(window, IDOK), FALSE);
        SendMessageW(window, DM_SETDEFID, request.defaultId, 0);
    }

    void Fonts()
    {
        const auto next = native_form::CreateFormFont(dpi, 14);
        const auto nextHeading = native_form::CreateFormFont(dpi, 20, FW_SEMIBOLD);
        if (!next || !nextHeading)
        {
            if (next) DeleteObject(next);
            if (nextHeading) DeleteObject(nextHeading);
            throw std::runtime_error("dialog font");
        }
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(child == title ? nextHeading : next), FALSE);
        if (heading) DeleteObject(heading);
        if (font) DeleteObject(font);
        if (symbol) DeleteObject(symbol);
        font = next;
        heading = nextHeading;
        symbol = CreateFontW(-Px(19), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
    }

    int Measure(const std::wstring& text, HFONT face, int available, bool singleLine = false) const
    {
        const auto dc = GetDC(window);
        if (!dc) throw std::runtime_error("dialog measurement");
        RECT bounds{0, 0, available, 0};
        const auto previous = SelectObject(dc, face);
        DrawTextW(dc, text.c_str(), -1, &bounds, DT_NOPREFIX | DT_CALCRECT |
            (singleLine ? DT_SINGLELINE : DT_WORDBREAK | DT_EDITCONTROL));
        SelectObject(dc, previous);
        ReleaseDC(window, dc);
        return singleLine ? bounds.right : bounds.bottom;
    }

    void Place(const RECT* suggested = nullptr)
    {
        if (placing) return;
        placing = true;
        MONITORINFO monitor{sizeof(monitor)};
        if (!preview && !GetMonitorInfoW(suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST) :
                MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor))
            throw std::runtime_error("dialog monitor");
        if (!preview && !suggested)
        {
            SetWindowPos(window, nullptr, anchor.x, anchor.y, 1, 1, SWP_NOACTIVATE | SWP_NOZORDER);
            dpi = GetDpiForWindow(window);
        }
        Fonts();
        const auto work = preview ? RECT{0, 0, Px(1280), Px(800)} : monitor.rcWork;
        const int workWidth = work.right - work.left, workHeight = work.bottom - work.top;
        const int inset = Px(24), gap = Px(8);
        const int count = static_cast<int>(request.actions.size());
        const int maxHeight = (std::min)(Px(680), workHeight - Px(24));
        width = (std::min)(Px(count > 2 ? 492 : 432), workWidth - Px(24));
        const int inner = width - inset * 2;
        const int buttonWidth = (inner - (count - 1) * gap) / count;
        const bool stacked = std::ranges::any_of(request.actions, [&](const Action& action) {
            return action.label.find(L'\n') != std::wstring::npos ||
                Measure(action.label, font, inner, true) + Px(28) > buttonWidth;
        });
        const int actionWidth = stacked ? inner : buttonWidth;
        const int titleWidth = inner - Px(48);
        const int titleHeight = (std::min)(Px(84), Measure(request.title, heading, titleWidth) + Px(2));
        const int rowHeight = (std::max)(Px(36), titleHeight);
        badge = {inset, inset + (rowHeight - Px(36)) / 2, inset + Px(36), inset + (rowHeight + Px(36)) / 2};
        MoveWindow(title, inset + Px(48), inset + (rowHeight - titleHeight) / 2,
            titleWidth, titleHeight, FALSE);
        const int top = inset + rowHeight + Px(14);
        std::vector<int> heights;
        int strip = Px(32);
        for (const auto& action : request.actions)
        {
            const int h = (std::max)(Px(38), Measure(action.label, font, actionWidth - Px(24)) + Px(16));
            heights.push_back(h);
            if (stacked) strip += h + gap;
        }
        strip += stacked ? -gap : heights.front();
        const int available = maxHeight - top - Px(24) - strip;
        if (available < Px(28)) throw std::runtime_error("insufficient dialog space");
        int extent = 0;
        if (body)
        {
            // Let EDIT wrap URLs, CJK and long filenames using its own metrics.
            ShowScrollBar(body, SB_VERT, FALSE);
            SendMessageW(body, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
            MoveWindow(body, inset, top, inner, available, FALSE);
            const int lines = static_cast<int>(SendMessageW(body, EM_GETLINECOUNT, 0, 0));
            const int desired = lines * Measure(L"Ag", font, inner) + Px(4);
            extent = (std::min)(available, desired);
            auto style = GetWindowLongPtrW(body, GWL_STYLE);
            SetWindowLongPtrW(body, GWL_STYLE, desired > available ? style | WS_TABSTOP : style & ~WS_TABSTOP);
            MoveWindow(body, inset, top, inner, extent, FALSE);
            ShowScrollBar(body, SB_VERT, desired > available);
        }
        else
        {
            const auto row = static_cast<int>(SendMessageW(list, LB_GETITEMHEIGHT, 0, 0));
            extent = (std::min)(available, (std::min)(10, static_cast<int>(request.options.size())) * row + Px(6));
            MoveWindow(list, inset, top, inner, extent, FALSE);
        }
        divider = top + extent + Px(22);
        height = divider + strip;
        int y = divider + Px(16);
        for (int i = 0; i < count; ++i)
        {
            const int x = inset + (stacked ? 0 : i * (buttonWidth + gap));
            MoveWindow(GetDlgItem(window, request.actions[i].id), x, y,
                !stacked && i == count - 1 ? width - inset - x : actionWidth, heights[i], FALSE);
            if (stacked) y += heights[i] + gap;
        }
        const int x = suggested ? std::clamp<int>(suggested->left, work.left, work.right - width)
                                : work.left + (workWidth - width) / 2;
        y = suggested ? std::clamp<int>(suggested->top, work.top, work.bottom - height)
                      : work.top + (workHeight - height) / 2;
        SetWindowPos(window, preview ? nullptr : HWND_TOPMOST, x, y, width, height,
            SWP_NOACTIVATE | (preview ? SWP_NOZORDER : 0));
        const int radius = native_form::detail::Radius(appearance.cornerRadius, dpi);
        const auto region = radius ? CreateRoundRectRgn(0, 0, width + 1, height + 1, 2 * radius, 2 * radius) : nullptr;
        if (!SetWindowRgn(window, region, TRUE) && region) DeleteObject(region);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        placing = false;
    }

    void Paint(HDC dc) const
    {
        using namespace native_form::detail;
        const int saved = SaveDC(dc);
        const int line = (std::max)(1, Px(1));
        const int radius = Radius(appearance.cornerRadius, dpi);
        const RECT bounds{0, 0, width, height};
        FillRect(dc, &bounds, background);
        Fill(dc, {0, divider, width, height}, footer);
        Fill(dc, {0, divider, width, divider + line}, colors.border);
        const auto border = CreatePen(PS_SOLID, line, colors.border);
        SelectObject(dc, border);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        RoundRect(dc, 0, 0, width, height, radius * 2, radius * 2);
        const auto tint = colors.highContrast ? colors.background : Blend(colors.background, accent, 13);
        Rounded(dc, badge, tint, colors.highContrast ? accent : tint, Px(10));
        auto icon = badge;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, accent);
        SelectObject(dc, symbol);
        const auto glyph = request.tone == Tone::Destructive ? L"\uE74D" :
            request.tone == Tone::Permission ? L"\uEA18" : request.tone == Tone::Warning ? L"\uE7BA" : L"\uE946";
        DrawTextW(dc, glyph, -1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RestoreDC(dc, saved);
        if (border) DeleteObject(border);
    }

    void Button(const DRAWITEMSTRUCT& item) const
    {
        using namespace native_form::detail;
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const bool primary = enabled && (request.tone == Tone::Permission ?
            static_cast<int>(item.CtlID) == request.defaultId :
            static_cast<int>(item.CtlID) == request.actions.front().id);
        const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
        const auto ink = primary && request.tone == Tone::Destructive && !colors.highContrast ?
            RGB(183,36,50) : colors.accent;
        auto fill = primary ? ink : colors.field;
        const auto text = !enabled ? colors.secondary : primary ? colors.accentText : colors.foreground;
        if (enabled && !colors.highContrast)
            fill = Blend(fill, text, item.itemState & ODS_SELECTED ? 15 : hot == item.hwndItem ? 7 : 0);
        const auto dc = item.hDC;
        const int saved = SaveDC(dc);
        Fill(dc, item.rcItem, footer);
        Rounded(dc, item.rcItem, fill, primary ? ink : focused ? colors.accent : colors.border,
            Px(7), (std::max)(1, Px(1)));
        SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, text);
        const auto label = Text(item.hwndItem);
        auto area = item.rcItem;
        InflateRect(&area, -Px(12), 0);
        RECT measured = area;
        DrawTextW(dc, label.c_str(), -1, &measured, DT_CALCRECT | DT_NOPREFIX | DT_WORDBREAK);
        area.top += (area.bottom - measured.bottom) / 2;
        DrawTextW(dc, label.c_str(), -1, &area, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        if (focused)
        {
            auto focus = item.rcItem;
            InflateRect(&focus, -Px(4), -Px(4));
            DrawFocusRect(dc, &focus);
        }
        RestoreDC(dc, saved);
    }

    void Close(int id)
    {
        result = id;
        if (preview) DestroyWindow(window);
        else EndDialog(window, id);
    }

    static INT_PTR CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
    {
        auto* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        try
        {
            if (message == WM_INITDIALOG)
            {
                self = reinterpret_cast<Dialog*>(lp);
                self->window = hwnd;
                SetWindowLongPtrW(hwnd, DWLP_USER, lp);
                self->Build();
                self->Place();
                if (!self->preview)
                {
                    ShowWindow(hwnd, SW_SHOWNORMAL);
                    private_pointer::SetInputForeground(hwnd);
                    SetFocus(GetDlgItem(hwnd, self->request.defaultId));
                    if (self->request.opened) self->request.opened(hwnd);
                }
                return FALSE;
            }
            if (!self) return FALSE;
            switch (message)
            {
            case WM_ERASEBKGND: return TRUE;
            case WM_PAINT:
            {
                PAINTSTRUCT ps{};
                const auto dc = BeginPaint(hwnd, &ps);
                self->Paint(dc);
                EndPaint(hwnd, &ps);
                return TRUE;
            }
            case WM_PRINTCLIENT:
                self->Paint(reinterpret_cast<HDC>(wp));
                return TRUE;
            case WM_DRAWITEM:
                self->Button(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX:
            {
                const auto dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, reinterpret_cast<HWND>(lp) == self->body ?
                    self->colors.secondary : self->colors.foreground);
                SetBkColor(dc, self->colors.background);
                return reinterpret_cast<INT_PTR>(self->background);
            }
            case WM_DPICHANGED:
                if (!self->placing && !self->preview)
                {
                    self->dpi = HIWORD(wp);
                    self->Place(reinterpret_cast<const RECT*>(lp));
                }
                return TRUE;
            case WM_SETTINGCHANGE:
            case WM_THEMECHANGED:
                self->Palette();
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                return TRUE;
            case WM_NCHITTEST:
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &point);
                if (point.y > self->badge.bottom + self->Px(6)) return FALSE;
                SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
                return TRUE;
            }
            case WM_COMMAND:
            {
                const int id = LOWORD(wp);
                if (self->list && reinterpret_cast<HWND>(lp) == self->list)
                {
                    if (HIWORD(wp) == LBN_SELCHANGE)
                        EnableWindow(GetDlgItem(hwnd, IDOK), SendMessageW(self->list, LB_GETCURSEL, 0, 0) >= 0);
                    return TRUE;
                }
                if (HIWORD(wp) != BN_CLICKED || !std::ranges::any_of(self->request.actions,
                        [id](const Action& action) { return action.id == id; })) return FALSE;
                if (self->list && id == IDOK)
                {
                    const auto index = SendMessageW(self->list, LB_GETCURSEL, 0, 0);
                    if (index < 0) return TRUE;
                    self->selected = static_cast<std::size_t>(index);
                }
                self->Close(id);
                return TRUE;
            }
            case WM_CLOSE:
                self->Close(IDCANCEL);
                return TRUE;
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd, DWLP_USER, 0);
                self->window = nullptr;
                break;
            }
        }
        catch (...)
        {
            if (self && self->window) self->Close(IDCANCEL);
            return TRUE;
        }
        return FALSE;
    }
};
}

int Show(HWND owner, const PersonalizationSettings& appearance, Request request, std::size_t* selected)
{
    if (request.actions.empty()) return IDCANCEL;
    // Nested dispatch (including a quit or a destroyed owner) must never be
    // interpreted as an affirmative button press.
    Dialog state(appearance, request);
    Form form;
    const auto result = operation_feedback::ShowDialog(GetModuleHandleW(nullptr),
        &form.dialog, owner, Dialog::Procedure, reinterpret_cast<LPARAM>(&state));
    if (result != state.result) return IDCANCEL;
    if (selected && result == IDOK && !request.options.empty()) *selected = state.selected;
    return state.result;
}

bool Confirm(HWND owner, const PersonalizationSettings& appearance, std::wstring title,
    std::wstring content, std::wstring accept, std::wstring cancel, Tone tone, std::optional<POINT> anchor)
{
    return Show(owner, appearance, {std::move(title), std::move(content),
        {{IDYES, std::move(accept)}, {IDCANCEL, std::move(cancel)}}, tone, IDCANCEL, anchor}) == IDYES;
}

component_preview::Bitmap Preview(const PersonalizationSettings& appearance, Request request, unsigned dpi)
{
    if (!dpi || request.actions.empty()) return {};
    Dialog state(appearance, request, dpi);
    Form form;
    const auto window = CreateDialogIndirectParamW(GetModuleHandleW(nullptr),
        &form.dialog, nullptr, Dialog::Procedure, reinterpret_cast<LPARAM>(&state));
    if (!window || !state.window) return {};
    component_preview::Bitmap image{state.width, state.height};
    image.pixels.resize(static_cast<std::size_t>(image.width) * image.height);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width;
    info.bmiHeader.biHeight = -image.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const auto dc = CreateCompatibleDC(nullptr);
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dc && bitmap && bits)
    {
        const auto old = SelectObject(dc, bitmap);
        state.Paint(dc);
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        {
            RECT rect{};
            GetWindowRect(child, &rect);
            MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&rect), 2);
            const int saved = SaveDC(dc);
            SetViewportOrgEx(dc, rect.left, rect.top, nullptr);
            IntersectClipRect(dc, 0, 0, rect.right - rect.left, rect.bottom - rect.top);
            SendMessageW(child, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND);
            RestoreDC(dc, saved);
        }
        GdiFlush();
        std::memcpy(image.pixels.data(), bits, image.pixels.size() * sizeof(std::uint32_t));
        SelectObject(dc, old);
        const auto shape = CreateRectRgn(0, 0, 0, 0);
        const bool rounded = shape && GetWindowRgn(window, shape) != ERROR;
        for (int y = 0; y < image.height; ++y)
            for (int x = 0; x < image.width; ++x)
            {
                auto& pixel = image.pixels[static_cast<std::size_t>(y) * image.width + x];
                pixel = rounded && !PtInRegion(shape, x, y) ? 0 : pixel | 0xff000000u;
            }
        if (shape) DeleteObject(shape);
    }
    else image = {};
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return image;
}
}
