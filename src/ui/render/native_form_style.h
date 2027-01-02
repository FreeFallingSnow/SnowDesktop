#pragma once

// Shared palette, fonts and owner-drawn buttons for Win32 dialogs.
#include "app_font.h"
#include "theme/personalization.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace snowdesktop::native_form
{
struct Palette
{
    COLORREF background=0,field=0,foreground=0,secondary=0,border=0,accent=0,accentText=0;
    bool highContrast=false;
};
inline int Scale(int dip,UINT dpi) {return MulDiv(dip,static_cast<int>(dpi?dpi:96),96);}
inline Palette ResolvePalette(const PersonalizationSettings& appearance)
{
    const auto color=[](float r,float g,float b){return RGB(static_cast<BYTE>(std::clamp(r,0.f,1.f)*255),
        static_cast<BYTE>(std::clamp(g,0.f,1.f)*255),static_cast<BYTE>(std::clamp(b,0.f,1.f)*255));};
    HIGHCONTRASTW hc{sizeof(hc)};
    const bool high=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0)&&(hc.dwFlags&HCF_HIGHCONTRASTON);
    const bool dark=appearance.contentTheme==0;
    return {high?GetSysColor(COLOR_WINDOW):color(appearance.widgetBgR,appearance.widgetBgG,appearance.widgetBgB),
        high?GetSysColor(COLOR_WINDOW):(dark?RGB(43,45,49):RGB(255,255,255)),
        high?GetSysColor(COLOR_WINDOWTEXT):(dark?RGB(245,245,245):RGB(28,28,30)),
        high?GetSysColor(COLOR_WINDOWTEXT):(dark?RGB(188,190,196):RGB(92,95,101)),
        high?GetSysColor(COLOR_WINDOWTEXT):(dark?RGB(77,80,87):RGB(210,213,220)),
        high?GetSysColor(COLOR_HIGHLIGHT):RGB(0,103,192),
        high?GetSysColor(COLOR_HIGHLIGHTTEXT):RGB(255,255,255),high};
}
// The caller owns this font and must release it after its child controls.
inline HFONT CreateFormFont(UINT dpi,int dip=13,int weight=FW_NORMAL,DWORD quality=CLEARTYPE_QUALITY)
{
    return CreateFontW(-Scale(dip,dpi),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,quality,DEFAULT_PITCH,snowdesktop::app_fonts::GdiFamily().c_str());
}

namespace detail
{
inline void Fill(HDC dc,const RECT& rect,COLORREF color)
{const auto brush=CreateSolidBrush(color);if(brush){FillRect(dc,&rect,brush);DeleteObject(brush);}}
inline void Rounded(HDC dc,const RECT& rect,COLORREF fill,COLORREF edge,int radius,int stroke=1)
{
    const auto brush=CreateSolidBrush(fill);const auto pen=CreatePen(PS_SOLID,stroke,edge);
    const auto oldBrush=SelectObject(dc,brush),oldPen=SelectObject(dc,pen);
    RoundRect(dc,rect.left,rect.top,rect.right,rect.bottom,2*radius,2*radius);
    SelectObject(dc,oldPen);SelectObject(dc,oldBrush);if(pen)DeleteObject(pen);if(brush)DeleteObject(brush);
}
inline bool Enabled(HWND window)
{
    for(auto current=window;current;)
    {
        if(!IsWindowEnabled(current))return false;
        // GetParent(top-level popup) returns its owner. DialogBox disables
        // that owner, not the dialog's controls.
        if(!(GetWindowLongPtrW(current,GWL_STYLE)&WS_CHILD))break;
        current=GetParent(current);
    }
    return true;
}
inline int Radius(float dip,UINT dpi)
{return (std::max)(0,static_cast<int>(std::lround(std::clamp(dip,0.f,32.f)*static_cast<float>(dpi?dpi:96)/96.f)));}
inline std::wstring Text(HWND window)
{
    std::wstring text(static_cast<std::size_t>((std::max)(0,GetWindowTextLengthW(window)))+1,L'\0');
    const int copied=GetWindowTextW(window,text.data(),static_cast<int>(text.size()));
    text.resize(static_cast<std::size_t>((std::max)(0,copied)));return text;
}
}
inline void DrawButton(const DRAWITEMSTRUCT& item,const Palette& palette,HFONT font,UINT dpi,
    bool primary=false,float radiusDip=6.f)
{
    const auto text=detail::Text(item.hwndItem);const int saved=SaveDC(item.hDC);
    const bool enabled=detail::Enabled(item.hwndItem)&&(item.itemState&ODS_DISABLED)==0;
    const bool focused=(item.itemState&ODS_FOCUS)!=0&&(item.itemState&ODS_NOFOCUSRECT)==0,pressed=(item.itemState&ODS_SELECTED)!=0;
    const bool accented=enabled&&(primary||pressed);
    detail::Fill(item.hDC,item.rcItem,palette.background);
    detail::Rounded(item.hDC,item.rcItem,accented?palette.accent:palette.field,
        enabled&&(focused||primary)?palette.accent:palette.border,detail::Radius(radiusDip,dpi),(std::max)(1,Scale(1,dpi)));
    SelectObject(item.hDC,font);SetBkMode(item.hDC,TRANSPARENT);
    SetTextColor(item.hDC,!enabled?palette.secondary:accented?palette.accentText:palette.foreground);
    RECT rect=item.rcItem;InflateRect(&rect,-Scale(8,dpi),0);
    DrawTextW(item.hDC,text.c_str(),-1,&rect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
    if(focused&&!(item.itemState&ODS_NOFOCUSRECT)){rect=item.rcItem;InflateRect(&rect,-Scale(3,dpi),-Scale(3,dpi));DrawFocusRect(item.hDC,&rect);}
    RestoreDC(item.hDC,saved);
}
}
