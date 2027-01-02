#include "choice_dialog.h"
#include "platform/operation_feedback.h"
#include "ui/input/private_pointer.h"
#include "ui/input/text_input_window.h"
#include "ui/menu/modern_menu_appearance_rules.h"
#include "ui/preview/component_preview.h"
#include "ui/render/d2d_color_text.h"
#include "ui/render/native_form_style.h"

#include <algorithm>
#include <commctrl.h>
#include <cstring>
#include <windowsx.h>
#include <dwmapi.h>
#include <stdexcept>
#include <utility>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>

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

// The version conflict prompt can run before application DPI initialization.
struct DialogDpiScope
{
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DialogDpiScope() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

// Sample the top-left quadrant. Both contours share the same center, even at
// fractional display scales. The remaining three corners are reflections.
float CornerCoverage(int x, int y, int radius, int inset = 0)
{
    const float start = static_cast<float>(inset);
    const float end = static_cast<float>(2 * radius - inset);
    return component_preview::detail::RoundedRectangleCoverage(
        static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f,
        start, start, end, end, static_cast<float>(radius - inset));
}

// Keep straight edges on whole pixels. Only the small corner patches need
// coverage blending. DWM clips the window itself, so its backing color is
// the border all the way to the outside of the surface.
void PaintBox(HDC dc, RECT bounds, int radius, int line, COLORREF edge, COLORREF fill,
    COLORREF backdrop, int divider = 0, COLORREF footer = 0, COLORREF separator = 0)
{
    using native_form::detail::Fill;
    Fill(dc, bounds, edge);
    auto inner = bounds;
    InflateRect(&inner, -line, -line);
    if (divider)
    {
        Fill(dc, {inner.left, divider, inner.right, inner.bottom}, footer);
        Fill(dc, {inner.left, divider, inner.right, divider + line}, separator);
        inner.bottom = divider;
    }
    Fill(dc, inner, fill);
    radius = (std::min)({radius, int(bounds.right - bounds.left) / 2, int(bounds.bottom - bounds.top) / 2});
    for (int y = 0; y < radius; ++y)
        for (int x = 0; x < radius; ++x)
        {
            const float inside = CornerCoverage(x, y, radius, line);
            if (inside >= 1.f) continue;
            const int coverage = static_cast<int>(inside * 100.f + 0.5f);
            const auto border = divider ? edge : Blend(backdrop, edge,
                static_cast<int>(CornerCoverage(x, y, radius) * 100.f + 0.5f));
            const auto top = Blend(border, fill, coverage);
            const auto bottom = divider ? Blend(border, footer, coverage) : top;
            SetPixelV(dc, bounds.left + x, bounds.top + y, top);
            SetPixelV(dc, bounds.right - 1 - x, bounds.top + y, top);
            SetPixelV(dc, bounds.left + x, bounds.bottom - 1 - y, bottom);
            SetPixelV(dc, bounds.right - 1 - x, bounds.bottom - 1 - y, bottom);
        }
}

using Microsoft::WRL::ComPtr;

// Labels use the same DirectWrite shaping and font selection as the shared
// paragraph control. The DC already uses physical pixels at the window DPI.
struct DialogText
{
    ComPtr<IDWriteFactory> write;
    ComPtr<ID2D1Factory> drawing;
    ComPtr<ID2D1DCRenderTarget> target;

    ComPtr<IDWriteTextLayout> Layout(const std::wstring& value, HFONT font, int width, bool single)
    {
        if (!write && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(write.GetAddressOf())))) return {};
        LOGFONTW info{};
        if (!GetObjectW(font, sizeof(info), &info)) return {};
        const auto weight = info.lfWeight >= FW_SEMIBOLD ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(app_fonts::CreateTextFormat(write, L"Segoe UI", weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(std::abs(info.lfHeight)), L"", &format))) return {};
        if (single) format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteTextLayout> layout;
        write->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), format.Get(),
            static_cast<float>((std::max)(1, width)), 100000.f, &layout);
        return layout;
    }

    bool Paint(HDC dc, RECT rect, IDWriteTextLayout* layout, COLORREF ink, COLORREF paper, bool center)
    {
        if (!layout || IsRectEmpty(&rect)) return false;
        if (!drawing && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, drawing.GetAddressOf())))
            return false;
        if (!target)
        {
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            if (FAILED(drawing->CreateDCRenderTarget(&props, &target))) return false;
        }
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target->BindDC(dc, &rect)) || FAILED(target->CreateSolidColorBrush(ToD2DColor(ink), &brush)))
        {
            target.Reset();
            return false;
        }
        layout->SetMaxHeight(static_cast<float>(rect.bottom - rect.top));
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (center) layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        target->BeginDraw();
        target->Clear(ToD2DColor(paper));
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        DrawColorTextLayout(target.Get(), D2D1::Point2F(), layout, brush.Get());
        if (SUCCEEDED(target->EndDraw())) return true;
        target.Reset();
        return false;
    }

    void Label(HDC dc, RECT rect, const std::wstring& value, HFONT font, COLORREF ink,
        COLORREF paper, bool center = false, bool single = false)
    {
        const auto layout = Layout(value, font, rect.right - rect.left, single);
        if (Paint(dc, rect, layout.Get(), ink, paper, center)) return;
        const int saved = SaveDC(dc);
        native_form::detail::Fill(dc, rect, paper);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        SelectObject(dc, font);
        DrawTextW(dc, value.c_str(), -1, &rect, DT_NOPREFIX | (center ? DT_CENTER : DT_LEFT) |
            (single ? DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS : DT_WORDBREAK));
        RestoreDC(dc, saved);
    }
};

struct Dialog;
// DialogBox dispatches desktop commands while its top-level control owner is
// disabled. Keep the guard across setup and teardown, even without an HWND.
thread_local Dialog* active = nullptr;
thread_local unsigned long long nextId = 0;

struct Dialog
{
    Dialog(const PersonalizationSettings& style, Request& value, unsigned previewDpi = 0)
        : appearance(style), request(value), preview(previewDpi != 0), dpi(previewDpi)
    {
        if (request.anchor) anchor = *request.anchor;
        else if (!preview) private_pointer::CursorPosition(&anchor);
    }

    DialogText typography;
    PersonalizationSettings appearance;
    Request& request;
    bool preview;
    unsigned dpi;
    POINT anchor{};
    HWND window = nullptr, title = nullptr, body = nullptr, list = nullptr, hot = nullptr;
    HWND detailsToggle = nullptr, detailsText = nullptr;
    bool expanded = false;
    HFONT heading = nullptr, font = nullptr, strong = nullptr, caption = nullptr, symbol = nullptr;
    HBRUSH background = nullptr;
    native_form::Palette colors{};
    COLORREF critical = 0, footer = 0, separator = 0;
    int titleBottom = 0;
    bool links = false;
    int width = 0, height = 0, divider = 0, frameRadius = 0;
    int result = IDCANCEL;
    std::size_t selected = 0;
    bool placing = false;
    std::string dialogId;
    bool privateInput = false;
    bool closing = false;
    unsigned repeatCount = 0;

    ~Dialog()
    {
        if (window) DestroyWindow(window);
        if (active == this) active = nullptr;
        if (background) DeleteObject(background);
        if (heading) DeleteObject(heading);
        if (font) DeleteObject(font);
        if (symbol) DeleteObject(symbol);
        if (strong) DeleteObject(strong);
        if (caption) DeleteObject(caption);
    }

    int Px(int dip) const { return native_form::Scale(dip, dpi); }

    void Palette()
    {
        // Use Windows app mode just like the settings XAML root. The caller's
        // surface supplies geometry. Only offline previews pin a color scheme.
        if (!preview)
            appearance.contentTheme = modern_menu::appearance_rules::IsLightThemeForCurrentWindows(
                modern_menu::Appearance::FollowSystem) ? 1 : 0;
        colors = native_form::ResolvePalette(appearance);
        const bool dark = appearance.contentTheme == 0;
        footer = colors.background;
        separator = colors.border;
        critical = colors.foreground;
        if (!colors.highContrast)
        {
            // ContentDialog uses the base surface for actions, and a lighter
            // layer for the content. Keep the system accent for the default.
            footer = dark ? RGB(32,32,32) : RGB(243,243,243);
            colors.background = dark ? RGB(43,43,43) : RGB(255,255,255);
            colors.foreground = dark ? RGB(255,255,255) : RGB(27,27,27);
            colors.secondary = dark ? RGB(207,207,207) : RGB(96,96,96);
            colors.field = dark ? RGB(46,46,46) : RGB(252,252,252);
            colors.border = dark ? RGB(65,65,65) : RGB(218,218,218);
            separator = dark ? RGB(28,28,28) : RGB(229,229,229);
            critical = dark ? RGB(255,153,164) : RGB(196,43,28);
            colors.accent = dark ? RGB(96,205,255) : RGB(0,103,192);
            colors.accentText = dark ? RGB(0,0,0) : RGB(255,255,255);
            try
            {
                using namespace winrt::Windows::UI::ViewManagement;
                const auto color = UISettings{}.GetColorValue(dark ? UIColorType::AccentLight2 : UIColorType::AccentDark1);
                colors.accent = RGB(color.R, color.G, color.B);
            }
            catch (const winrt::hresult_error&) {} // Also usable before WinRT is initialized.
        }
        if (background) DeleteObject(background);
        background = CreateSolidBrush(colors.background);
        if (!background) throw std::runtime_error("dialog brush");
        StyleParagraph(body);
        StyleParagraph(detailsText);
    }

    void StyleParagraph(HWND paragraph) const
    {
        if (!paragraph) return;
        const auto ink = paragraph == detailsText ? colors.secondary : colors.foreground;
        text_input::SetColors(paragraph, {colors.background, ink, colors.background, colors.accent,
            colors.accentText, colors.secondary}, 0.f);
        text_input::SetPadding(paragraph, 0.f, 0.f);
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

    static void SetParagraph(HWND edit, const std::wstring& value)
    {
        std::wstring text;
        for (const auto ch : value)
        {
            if (ch == L'\n' && !text.empty() && text.back() != L'\r') text += L'\r';
            text += ch;
        }
        if (!SetWindowTextW(edit, text.c_str())) throw std::runtime_error("dialog content");
    }

    HWND AddButton(int id, const std::wstring& label)
    {
        const auto button = Child(L"BUTTON", id, label, WS_TABSTOP | BS_OWNERDRAW);
        if (!SetWindowSubclass(button, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("dialog button");
        return button;
    }

    void Build()
    {
        Palette();
        SetWindowTextW(window, request.caption.c_str());
        title = Child(L"STATIC", 200, request.title, SS_OWNERDRAW);
        if (request.options.empty())
        {
            constexpr DWORD style = ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL;
            body = Child(text_input::WindowClass(), 201, L"", style);
            StyleParagraph(body);
            if (request.details)
            {
                detailsToggle = AddButton(203, request.details->label);
                detailsText = Child(text_input::WindowClass(), 204, L"", style);
                StyleParagraph(detailsText);
                SetParagraph(detailsText, request.details->text);
                ShowWindow(detailsText, SW_HIDE);
            }
        }
        else
        {
            list = Child(L"LISTBOX", 202, L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
            for (const auto& option : request.options)
                if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option.c_str())) < 0)
                    throw std::runtime_error("dialog item");
        }
        for (const auto& action : request.actions) AddButton(action.id, action.label);
        if (list) EnableWindow(GetDlgItem(window, IDOK), FALSE);
        SendMessageW(window, DM_SETDEFID, request.defaultId, 0);
    }

    void Fonts()
    {
        // Grayscale smoothing keeps glyph edges independent of LCD subpixel order.
        const auto makeFont = [this](int dip, int weight = FW_NORMAL) {
            return native_form::CreateFormFont(dpi, dip, weight, ANTIALIASED_QUALITY);
        };
        const auto next = makeFont(14);
        const auto nextHeading = makeFont(20, FW_SEMIBOLD);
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
        if (strong) DeleteObject(strong);
        if (caption) DeleteObject(caption);
        font = next;
        heading = nextHeading;
        strong = makeFont(14, FW_SEMIBOLD);
        caption = makeFont(12);
        if (!strong || !caption) throw std::runtime_error("dialog command font");
        symbol = CreateFontW(-Px(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
    }

    int Measure(const std::wstring& text, HFONT face, int available, bool singleLine = false)
    {
        const auto layout = typography.Layout(text, face, available, singleLine);
        DWRITE_TEXT_METRICS metrics{};
        if (layout && SUCCEEDED(layout->GetMetrics(&metrics)))
            return static_cast<int>(std::ceil(singleLine ? metrics.widthIncludingTrailingWhitespace : metrics.height));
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

    // Both measurement and painting use the same wrapping width and fonts.
    int CommandText(const std::wstring& label, int available, HDC dc = nullptr, COLORREF paper = 0)
    {
        const int left = Px(16);
        int y = Px(10);
        const auto line = [&](const std::wstring& text, HFONT face, COLORREF color) {
            const int h = Measure(text, face, available);
            if (dc)
            {
                typography.Label(dc, {left, y, left + available, y + h}, text, face, color, paper);
            }
            y += h;
        };
        const auto split = label.find(L'\n');
        line(label.substr(0, split), strong, colors.foreground);
        if (split != std::wstring::npos)
        {
            y += Px(2);
            line(label.substr(split + 1), caption, colors.secondary);
        }
        return y + Px(10);
    }

    int PlaceParagraph(HWND paragraph, int left, int top, int inner, int available) const
    {
        ShowScrollBar(paragraph, SB_VERT, FALSE);
        MoveWindow(paragraph, left, top, inner, available, FALSE);
        const int desired = text_input::DesiredHeight(paragraph) + Px(4);
        const int extent = (std::min)(available, desired);
        const bool scrolling = desired > available;
        const auto style = GetWindowLongPtrW(paragraph, GWL_STYLE);
        const bool tabStop = scrolling || paragraph == detailsText;
        SetWindowLongPtrW(paragraph, GWL_STYLE, tabStop ? style | WS_TABSTOP : style & ~WS_TABSTOP);
        MoveWindow(paragraph, left, top, inner, extent, FALSE);
        if (scrolling)
        {
            // The scrollbar consumes client width. Measure again with the final wrap.
            ShowScrollBar(paragraph, SB_VERT, TRUE);
            SCROLLINFO scroll{sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS};
            scroll.nMax = text_input::DesiredHeight(paragraph) - 1;
            scroll.nPage = static_cast<UINT>(extent);
            scroll.nPos = GetScrollPos(paragraph, SB_VERT);
            SetScrollInfo(paragraph, SB_VERT, &scroll, TRUE);
        }
        return extent;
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
        const int count = static_cast<int>(request.actions.size());
        const int maxHeight = (std::min)(Px(756), workHeight - Px(24));
        const bool compact = maxHeight < Px(480);
        const int inset = Px(compact ? 16 : 24), gap = Px(8);
        width = (std::min)(Px(count > 2 ? 520 : 408), workWidth - Px(24));
        const int inner = width - inset * 2;
        if (inner < Px(100)) throw std::runtime_error("insufficient dialog width");
        auto headingText = request.title;
        // A component name is unbounded. Keep the full identity available in
        // the scrollable text if its heading outgrows the two-line title area.
        if (body)
        {
            const bool overflow = Measure(headingText, heading, inner) > Px(56) ||
                Measure(request.title, heading, inner, true) > 2 * inner;
            if (overflow) headingText = request.caption;
            SetParagraph(body, overflow ? request.title + L"\n\n" + request.content : request.content);
        }
        SetWindowTextW(title, headingText.c_str());
        const int titleHeight = (std::max)(Px(28), Measure(headingText, heading, inner) + Px(2));
        MoveWindow(title, inset, inset, inner, titleHeight, FALSE);
        titleBottom = inset + titleHeight;
        const int top = titleBottom + Px(12);

        // With command links only cancellation belongs in the action strip.
        links = request.tone == Tone::CommandLinks && request.actions.back().id == IDCANCEL;
        const int buttonWidth = (inner - (count - 1) * gap) / count;
        const bool stacked = links || std::ranges::any_of(request.actions, [&](const Action& action) {
            return action.label.find(L'\n') != std::wstring::npos ||
                Measure(action.label, font, inner, true) + Px(24) > buttonWidth;
        });
        const int actionWidth = stacked ? inner : buttonWidth;
        std::vector<int> heights;
        int strip = 2 * inset, choices = 0;
        for (const auto& action : request.actions)
        {
            const bool link = links && action.id != IDCANCEL;
            const int h = link ? CommandText(action.label, actionWidth - Px(52)) :
                (std::max)(Px(32), Measure(action.label, font, actionWidth - Px(20)) + Px(10));
            heights.push_back(h);
            if (link) choices += h + Px(4);
            else if (stacked) strip += h + gap;
        }
        strip += stacked ? -gap : heights.front();
        if (links) choices += Px(12);
        const int available = maxHeight - top - inset - strip - choices;
        if (available < Px(28)) throw std::runtime_error("insufficient dialog space");
        int extent = 0;
        if (body)
        {
            const int toggleHeight = detailsToggle ? Px(32) : 0;
            const int extra = detailsToggle ? gap + toggleHeight : 0;
            const int textRoom = available - extra;
            if (textRoom < Px(24)) throw std::runtime_error("insufficient text space");
            // A tiny work area may fit only one scrollable paragraph.
            const bool separateDetails = expanded && textRoom >= Px(64);
            if (expanded && !separateDetails)
            {
                const auto summary = native_form::detail::Text(body);
                SetParagraph(body, summary + L"\n\n" + request.details->text);
            }
            extent = PlaceParagraph(body, inset, top, inner, separateDetails ? textRoom / 2 : textRoom);
            if (detailsToggle)
            {
                const int toggleWidth = (std::min)(inner, Measure(request.details->label, font, inner, true) + Px(28));
                MoveWindow(detailsToggle, inset, top + extent + gap, toggleWidth, toggleHeight, FALSE);
                extent += extra;
                if (separateDetails)
                {
                    extent += gap;
                    extent += PlaceParagraph(detailsText, inset, top + extent, inner, available - extent);
                }
                ShowWindow(detailsText, separateDetails ? SW_SHOWNOACTIVATE : SW_HIDE);
            }
        }
        else
        {
            const auto row = static_cast<int>(SendMessageW(list, LB_GETITEMHEIGHT, 0, 0));
            extent = (std::min)(available, (std::min)(10, static_cast<int>(request.options.size())) * row + Px(6));
            MoveWindow(list, inset, top, inner, extent, FALSE);
        }
        divider = top + extent + choices + inset;
        height = divider + strip;
        int y = links ? top + extent + Px(16) : divider + inset;
        for (int i = 0; i < count; ++i)
        {
            const int x = inset + (stacked ? 0 : i * (buttonWidth + gap));
            if (links && request.actions[i].id == IDCANCEL) y = divider + inset;
            MoveWindow(GetDlgItem(window, request.actions[i].id), x, y,
                !stacked && i == count - 1 ? width - inset - x : actionWidth, heights[i], FALSE);
            if (stacked) y += heights[i] + (links ? Px(4) : gap);
        }
        const int x = suggested ? std::clamp<int>(suggested->left, work.left, work.right - width)
                                : work.left + (workWidth - width) / 2;
        y = suggested ? std::clamp<int>(suggested->top, work.top, work.bottom - height)
                      : work.top + (workHeight - height) / 2;
        SetWindowPos(window, preview ? nullptr : HWND_TOPMOST, x, y, width, height,
            SWP_NOACTIVATE | (preview ? SWP_NOZORDER : 0));
        // A binary window region disables compositor antialiasing and can
        // cut through the client border. Use the system's two corner sizes.
        const int dip = appearance.cornerRadius <= 0 ? 0 : appearance.cornerRadius <= 4 ? 4 : 8;
        frameRadius = Px(dip);
        if (!preview)
        {
            const auto corners = !dip ? DWMWCP_DONOTROUND : dip == 4 ? DWMWCP_ROUNDSMALL : DWMWCP_ROUND;
            if (FAILED(DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners))))
                frameRadius = 0;
            const COLORREF none = DWMWA_COLOR_NONE;
            DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &none, sizeof(none));
        }
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        placing = false;
    }

    void Paint(HDC dc) const
    {
        PaintBox(dc, {0, 0, width, height}, frameRadius, (std::max)(1, Px(1)), colors.border,
            colors.background, colors.border, divider, footer, separator);
    }

    void DrawItem(const DRAWITEMSTRUCT& item)
    {
        using namespace native_form::detail;
        if (item.hwndItem == title)
        {
            typography.Label(item.hDC, item.rcItem, Text(title), heading, colors.foreground, colors.background);
            return;
        }
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const int id = static_cast<int>(item.CtlID);
        const bool link = links && id != IDCANCEL;
        const bool primary = enabled && !links && id == request.primaryId.value_or(request.defaultId);
        const bool destructive = request.tone == Tone::Destructive && id == request.actions.front().id;
        const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
        auto fill = primary ? colors.accent : colors.field;
        const auto text = !enabled ? colors.secondary : primary ? colors.accentText :
            destructive ? critical : colors.foreground;
        if (enabled && !colors.highContrast)
            fill = Blend(fill, text, item.itemState & ODS_SELECTED ? 10 : hot == item.hwndItem ? 5 : 0);
        const auto dc = item.hDC;
        const int saved = SaveDC(dc);
        const auto& bounds = item.rcItem;
        if (item.hwndItem == detailsToggle)
        {
            const auto ink = colors.highContrast ? colors.foreground : colors.accent;
            const bool hover = hot == detailsToggle || (item.itemState & ODS_SELECTED);
            const auto paper = hover && !colors.highContrast ? Blend(colors.background, ink, 7) : colors.background;
            Fill(dc, bounds, paper);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, ink);
            auto area = bounds;
            area.right -= Px(22);
            typography.Label(dc, area, request.details->label, font, ink, paper, false, true);
            area = bounds;
            area.left = area.right - Px(22);
            SelectObject(dc, symbol);
            DrawTextW(dc, expanded ? L"\uE70E" : L"\uE70D", 1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (focused) DrawFocusRect(dc, &bounds);
            RestoreDC(dc, saved);
            return;
        }
        const auto stroke = focused || primary ? colors.accent :
            link && !colors.highContrast ? Blend(colors.background, colors.foreground, 10) : colors.border;
        PaintBox(dc, bounds, Px(link ? 6 : 4), (std::max)(1, Px(1)), stroke, fill,
            link ? colors.background : footer);
        SetBkMode(dc, TRANSPARENT);
        const auto label = Text(item.hwndItem);
        auto area = bounds;
        if (link)
        {
            if ((item.itemState & ODS_FOCUS) && !colors.highContrast)
            {
                const int middle = bounds.bottom / 2;
                PaintBox(dc, {Px(1), middle - Px(8), Px(4), middle + Px(8)}, Px(2), 1,
                    colors.accent, colors.accent, fill);
            }
            CommandText(label, bounds.right - Px(52), dc, fill);
            area.left = area.right - Px(36);
            SetTextColor(dc, hot == item.hwndItem ? colors.accent : colors.secondary);
            SelectObject(dc, symbol);
            DrawTextW(dc, L"\uE76C", -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        else
        {
            InflateRect(&area, -Px(10), -Px(2));
            typography.Label(dc, area, label, font, text, fill, true);
        }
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
        if (closing) return;
        closing = true;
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
                self->DrawItem(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLORLISTBOX:
            {
                const auto dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, self->colors.foreground);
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
            case WM_SYSCOLORCHANGE:
            case WM_THEMECHANGED:
                self->Palette();
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                return TRUE;
            case WM_NCHITTEST:
            {
                POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &point);
                if (point.y > self->titleBottom + self->Px(6)) return FALSE;
                SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
                return TRUE;
            }
            case WM_COMMAND:
            {
                const int id = LOWORD(wp);
                if (self->detailsToggle && reinterpret_cast<HWND>(lp) == self->detailsToggle &&
                    HIWORD(wp) == BN_CLICKED)
                {
                    RECT position{};
                    GetWindowRect(hwnd, &position);
                    self->expanded = !self->expanded;
                    self->Place(&position);
                    return TRUE;
                }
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

std::optional<ActiveDialog> Inspect()
{
    RECT bounds{};
    if (!active || active->closing || !active->window || !IsWindowVisible(active->window) ||
        !GetWindowRect(active->window, &bounds)) return {};
    ActiveDialog dialog{active->dialogId, active->request.title, bounds,
        active->appearance.contentTheme == 1, active->colors.highContrast,
        active->privateInput && private_pointer::Active(), active->repeatCount};
    const auto& request = active->request;
    if (dialog.canDismiss && request.desktopStyleScope && request.actions.size() == 3 &&
        request.actions[0].id == IDYES && request.actions[1].id == IDNO && request.actions[2].id == IDCANCEL)
    {
        dialog.layout = request.content;
        dialog.applyHere = request.actions[0].label;
        dialog.applyAll = request.actions[1].label;
    }
    return dialog;
}

bool SelectDesktopStyleScope(const std::string& id, bool allMonitors)
{
    const auto current = Inspect();
    if (!current || current->id != id || current->layout.empty()) return false;
    const int action = allMonitors ? IDNO : IDYES;
    const auto button = GetDlgItem(active->window, action);
    if (!button || !IsWindowEnabled(button) || !IsWindowVisible(button)) return false;
    SendMessageW(button, BM_CLICK, 0, 0);
    return active && active->closing && active->result == action;
}

bool Dismiss(const std::string& id)
{
    const auto current = Inspect();
    if (!current || !current->canDismiss || current->id != id) return false;
    SendMessageW(active->window, WM_CLOSE, 0, 0);
    return true;
}

int Show(HWND owner, const PersonalizationSettings& appearance, Request request, std::size_t* selected)
{
    if (request.actions.empty()) return IDCANCEL;
    if (active)
    {
        ++active->repeatCount;
        if (!active->closing && active->window && IsWindowVisible(active->window))
            private_pointer::SetInputForeground(active->window);
        return IDCANCEL;
    }
    // Nested dispatch (including a quit or a destroyed owner) must never be
    // interpreted as an affirmative button press.
    const DialogDpiScope dpiScope;
    Dialog state(appearance, request);
    state.dialogId = std::to_string(GetCurrentProcessId()) + "/" + std::to_string(++nextId);
    state.privateInput = private_pointer::Active();
    active = &state;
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

component_preview::Bitmap Preview(const PersonalizationSettings& appearance, Request request,
    unsigned dpi, bool expandDetails)
{
    if (!dpi || request.actions.empty()) return {};
    Dialog state(appearance, request, dpi);
    Form form;
    const auto window = CreateDialogIndirectParamW(GetModuleHandleW(nullptr),
        &form.dialog, nullptr, Dialog::Procedure, reinterpret_cast<LPARAM>(&state));
    if (!window || !state.window) return {};
    if (expandDetails)
    {
        if (!state.detailsToggle) return {};
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(state.detailsToggle), BN_CLICKED),
            reinterpret_cast<LPARAM>(state.detailsToggle));
        if (!state.window || !state.expanded) return {};
    }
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
            if (!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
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
        // WM_PRINT has no compositor. Reproduce its outer clip with fractional
        // alpha while keeping the same client border and buttons as WM_PAINT.
        for (auto& pixel : image.pixels) pixel |= 0xff000000u;
        const int radius = state.frameRadius;
        for (int y = 0; y < radius; ++y)
            for (int x = 0; x < radius; ++x)
            {
                const float coverage = CornerCoverage(x, y, radius);
                for (int row : {y, image.height - 1 - y})
                    for (int col : {x, image.width - 1 - x})
                    {
                        auto& pixel = image.pixels[static_cast<std::size_t>(row) * image.width + col];
                        pixel = component_preview::detail::ComposeSurfacePixel(pixel, 0, 0.f, 255, 255, coverage);
                    }
            }
    }
    else image = {};
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return image;
}
}
