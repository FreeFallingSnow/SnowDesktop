#include "system_panel.h"
#include "system_panel_model.h"
#include "system/controls/system_quick_controls.h"
#include "system/calendar/system_calendar_editor.h"
#include "system_panel_placement.h"
#include "system_panel_transition.h"
#include "system_panel_backdrop_placement.h"
#include "app/popup/popup_window_pair_z_order.h"
#include "ui/menu/modern_menu_appearance_rules.h"
#include "layout/popup_round_geometry.h"
#include "theme/flat_glass_rim.h"
#include "app/render/desktop_backdrop_compositor.h"
#include "layout/popup_motion_curve.h"
#include "layout/popup_animation_rules.h"
#include "settings/animation_settings.h"
#include "common/l10n.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/window_order_log.h"
#include "diagnostics/performance_trace.h"
#include "system/tray/tray_hover_popup.h"
#include "ui/render/native_tooltip.h"
#include "ui/input/touch_input.h"
#include "ui/input/private_pointer.h"
#include "ui/render/native_tooltip_preferences.h"
#include "widget/view/widget_accessibility_provider.h"
#include <d2d1_1helper.h>
#include <wrl/client.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cwchar>
#include <iterator>
#include <type_traits>
#include <utility>
#include <powrprof.h>

namespace snowdesktop
{
using Microsoft::WRL::ComPtr;
namespace ui=native_ui;
namespace wr=widget_runtime;
namespace
{
constexpr UINT kOpenPending=WM_APP+211;
constexpr UINT kFormInputChanged=WM_APP+212;
constexpr UINT kPointerChanged=WM_APP+213;
constexpr UINT kPowerMenu=WM_APP+214;
constexpr UINT kTrayDropFinished=WM_APP+215;
constexpr UINT kCalendarChanged=WM_APP+216;
constexpr UINT_PTR kTrayMenuTimer=2;
constexpr UINT_PTR kTrayPreviewFocusTimer=3;
constexpr double kPanelResizeDurationMs = 230.0;
bool HighContrast(){HIGHCONTRASTW h{sizeof(h)};SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(h),&h,0);return(h.dwFlags&HCF_HIGHCONTRASTON)!=0;}
D2D1_COLOR_F SystemColor(int index){const auto c=GetSysColor(index);return D2D1::ColorF(GetRValue(c)/255.f,GetGValue(c)/255.f,GetBValue(c)/255.f);}
struct PanelLifetime { bool alive=true; };
struct DeleteRegion
{
    void operator()(HRGN region) const { DeleteObject(region); }
};
using OwnedRegion = std::unique_ptr<std::remove_pointer_t<HRGN>, DeleteRegion>;

bool SameCards(const std::vector<RECT>& a, const std::vector<RECT>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
        [](const RECT& left, const RECT& right) { return EqualRect(&left, &right) != FALSE; });
}

bool SameCardSizes(const std::vector<RECT>& a, const std::vector<RECT>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const RECT& left, const RECT& right) {
        return left.right - left.left == right.right - right.left &&
            left.bottom - left.top == right.bottom - right.top;
    });
}

struct PanelGeometry
{
    RECT window;
    std::vector<RECT> cards;
};

struct PanelResize
{
    PanelGeometry from, target;
    bool bottom;
    RECT viewport{};
    popup_motion_curve::Timeline timeline;
    std::optional<double> started;

    PanelResize(PanelGeometry previous, PanelGeometry next, bool fromBottom)
        : from(std::move(previous)), target(std::move(next)), bottom(fromBottom)
    {
        // Leave both HWNDs stationary until the endpoint. The cards and the
        // input region use local coordinates in this shared viewport.
        UnionRect(&viewport, &from.window, &target.window);
        const double duration = kPanelResizeDurationMs * animation::RuntimeDurationScale(animation::SpeedScene::Popup);
        timeline = popup_motion_curve::Build({}, 1.0,
            popup_motion_curve::ScaleFrequency(true, duration), duration);
    }

    bool Targets(const PanelGeometry& geometry) const
    {
        return EqualRect(&geometry.window, &target.window) && SameCards(geometry.cards, target.cards);
    }

    PanelGeometry Sample(double elapsed) const
    {
        const double amount = popup_motion_curve::Evaluate(timeline, elapsed / 1000.0).position;
        const auto interpolate = [amount](const RECT& a, const RECT& b) {
            const auto edge = [amount](LONG start, LONG end) {
                return static_cast<LONG>(std::lround(std::lerp(static_cast<double>(start), static_cast<double>(end), amount)));
            };
            return RECT{edge(a.left, b.left), edge(a.top, b.top), edge(a.right, b.right), edge(a.bottom, b.bottom)};
        };
        PanelGeometry frame{viewport, {}};
        const std::size_t count = (std::max)(from.cards.size(), target.cards.size());
        frame.cards.resize(count);
        for (std::size_t index = 0; index < count; ++index)
        {
            const std::size_t distance = bottom ? count - 1 - index : index;
            frame.cards[index] = interpolate(Card(from, distance, target), Card(target, distance, from));
        }
        return frame;
    }

    std::size_t TargetCardOffset(std::size_t count) const
    { return bottom ? count - target.cards.size() : 0; }

private:
    RECT Card(const PanelGeometry& geometry, std::size_t distance, const PanelGeometry& other) const
    {
        RECT card{};
        if (distance < geometry.cards.size())
            card = bottom ? geometry.cards[geometry.cards.size() - 1 - distance] : geometry.cards[distance];
        else
        {
            // Additional cards enter and leave at the end farthest from the bar.
            card = bottom ? other.cards[other.cards.size() - 1 - distance] : other.cards[distance];
            const LONG end = geometry.cards.empty() ? (geometry.window.bottom - geometry.window.top) / 2 :
                bottom ? geometry.cards.front().top : geometry.cards.back().bottom;
            card.bottom = card.top = end;
        }
        OffsetRect(&card, geometry.window.left - viewport.left, geometry.window.top - viewport.top);
        return card;
    }
};

RECT TrayPanelGap(const RECT& upper, const RECT& lower)
{
    return {(std::max)(upper.left, lower.left), upper.bottom,
        (std::min)(upper.right, lower.right), lower.top};
}

bool ApplyWindowFence(HWND window, OwnedRegion region, HRGN viewport)
{
    if (!region || !viewport || CombineRgn(region.get(), region.get(), viewport, RGN_AND) == ERROR ||
        !SetWindowRgn(window, region.get(), FALSE)) return false;
    (void)region.release(); // User32 now owns it.
    return true;
}
std::string PanelUtf8(std::wstring_view value)
{
    if(value.empty())return {};
    const int length=WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    std::string result(static_cast<std::size_t>((std::max)(0,length)),0);
    if(length)WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),result.data(),length,nullptr,nullptr);
    return result;
}
}
struct SystemPanel::Impl
{
    struct Request
    {
        StatusBarAction action;HWND owner;RECT anchor;PersonalizationSettings appearance;StatusBarSettings settings;
        StatusBarMonitorLayout monitorLayout;std::shared_ptr<tray::Service> tray;std::shared_ptr<wr::WidgetSystemDataProvider> data;std::string confirmPower;bool clockAtRight=false;
        SystemPanelInputMethodActions inputMethod;
        std::function<void()> keyboardFocusReturn;
        HWND trayDragCapture = nullptr;
        bool SameTarget(const Request& other) const
        {return action==other.action&&owner==other.owner&&confirmPower==other.confirmPower;}
        HMONITOR Monitor() const {return MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST);}
    };
    SettingsChanged changed;SystemCalendarActions calendar;std::function<bool(std::string_view,POINT)> dropOutside;Background background;
    std::function<void(std::string)> gpuSelectionChanged;
    TrayDragFeedback dragFeedback;std::function<void(HWND,RECT)> nativeControls;
    std::function<void(SystemPanelShortcut,HWND)> launchShortcut;
    std::function<void(HMONITOR,bool)> trayStateChanged;HMONITOR expandedTrayMonitor=nullptr;
    std::function<UINT(POINT,HWND,CalendarMenuKind)> calendarMenuHandler;
    std::function<UINT(POINT,HWND,const std::vector<std::wstring>&,std::size_t)> calendarChoiceMenuHandler;
    std::function<UINT(POINT, HWND, bool, bool)> trayPanelMenuHandler;
    UiAnimationScheduler* scheduler=nullptr;UiScheduleToken animationToken=0;popup_animation_rules::State popupMotion;
    struct ComposedSlide
    {
        popup_motion_curve::Timeline progress;
        std::uint64_t started;
        float travel;
        OwnedRegion wholePixelFence, fractionalPixelFence, viewport;
        std::optional<std::pair<int, bool>> appliedFence;

        bool TrackWindowFence(HWND window, float y)
        {
            const auto top = static_cast<int>(std::floor(y));
            const bool fractional = y != static_cast<float>(top);
            const auto next = std::pair{top, fractional};
            if (appliedFence == next) return true;
            OwnedRegion moved(CreateRectRgn(0, 0, 0, 0));
            auto base = fractional ? fractionalPixelFence.get() : wholePixelFence.get();
            if (!moved || CombineRgn(moved.get(), base, nullptr, RGN_COPY) == ERROR ||
                OffsetRgn(moved.get(), 0, top) == ERROR ||
                !ApplyWindowFence(window, std::move(moved), viewport.get())) return false;
            appliedFence = next;
            return true;
        }
    };
    std::optional<ComposedSlide> composedSlide;
    bool composedTransform = false;
    bool arrangeAfterMotion = false;
    int panelEffect = animation::BarSlide;
    std::optional<InputMethodPresentation> inputMethodScene;
    std::optional<PanelResize> resize;
    UiScheduleToken resizeToken = 0;
    SIZE surfaceSize{};
    ComPtr<ID2D1DeviceContext> resizeDrawContext;
    ComPtr<ID2D1Bitmap1> resizeContent;
    std::optional<std::size_t> inputCard;
    ComPtr<IDCompositionDesktopDevice> composition;ComPtr<IDWriteFactory> text;ComPtr<IDCompositionTarget> target;ComPtr<IDCompositionVisual2> visual;ComPtr<IDCompositionSurface> surface;
    DesktopBackdropCompositor backdrop;HWND window=nullptr;NativeTooltip tooltip;HMONITOR monitor=nullptr;std::optional<Request> current;
    SystemPanelTransition<Request> transition;
    std::optional<PersonalizationSettings> updatedAppearance;
    std::unique_ptr<WidgetAccessibilityProviderHost> accessibility;
    std::unique_ptr<SystemCalendarInputs> calendarInputs;
    bool menuOpen=false;
    std::shared_ptr<SystemPanelModel> model;ui::Input input;std::string hovered;std::function<void()> afterClose;HWND afterCloseOwner=nullptr;
    std::shared_ptr<PanelLifetime> lifetime=std::make_shared<PanelLifetime>();
    bool paintDirty=true;
    bool backdropDirty=true;
    bool appearanceDirty=false;
    std::wstring lastBackdropError;
    bool controlInputRefreshPending=false;
    bool pointerRefreshPending=false;
    bool calendarRefreshPending=false;
    bool releasingClickCapture=false;
    NativePointerHoverState pointerHover;
    tray::HoverPopup trayHoverPopup;
    HWND activatingTrayPreview = nullptr;
    bool scrollbarDragging=false;int scrollbarPointerStart=0,scrollbarOffsetStart=0;
    std::optional<tray::Identity> middleTrayPress,lastMiddleTray;
    std::string lastLeftTray;
    bool trayDoublePress = false;
    bool trayPreview=false, committingTrayDrop=false;
    std::optional<int> trayPanelPress;
    std::optional<D2D1_RECT_F> dropIndicator;
    DWORD trayLayerTraceStarted=0,trayLayerTraceLast=0;unsigned trayLayerTraceCount=0;
    std::vector<RECT> cards;float scale=1,preferredScale=1;int width=0,height=0;bool showing=false,closing=false,modal=false,destroying=false;tray::MenuRetentionSession context;WPARAM closeGeneration=0;
    touch_input::Contact touchContact;
    touch_input::TapSequence trayTaps;
    std::string touchTray;
    float touchStartScroll = 0;
    touch_input::GestureAction touchAction = touch_input::GestureAction::Pending;
    bool touchPanHorizontal = false;
    LONG touchPanLastX = 0;
    Impl(SettingsChanged c,SystemCalendarActions dates,std::function<bool(std::string_view,POINT)> drop,UiAnimationScheduler* timing,IDCompositionDesktopDevice* graphics,IDWriteFactory* fonts,Background draw)
        :changed(std::move(c)),calendar(std::move(dates)),dropOutside(std::move(drop)),background(std::move(draw)),scheduler(timing),composition(graphics),text(fonts){}
    ~Impl(){lifetime->alive=false;destroying=true;HideNow();calendarInputs.reset();tooltip.Close();if(accessibility)accessibility->DetachWindow(window);backdrop.Reset();surface.Reset();visual.Reset();target.Reset();if(window)DestroyWindow(window);}
    bool Ensure()
    {
        if(window&&target&&visual)return true;if(window){calendarInputs.reset();tooltip.Close();if(accessibility)accessibility->DetachWindow(window);DestroyWindow(window);window=nullptr;}if(!composition||!text)return false;WNDCLASSEXW cls{sizeof(cls)};cls.lpfnWndProc=Procedure;cls.hInstance=GetModuleHandleW(nullptr);cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);cls.lpszClassName=L"SnowDesktop.NativeSystemPanel";cls.style=CS_DBLCLKS;RegisterClassExW(&cls);
        window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOREDIRECTIONBITMAP,cls.lpszClassName,L"",WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,nullptr,nullptr,cls.hInstance,this);if(!window)return false;
        calendarInputs=std::make_unique<SystemCalendarInputs>(window,[this,life=lifetime](const auto& id,std::wstring value){
            struct Erase{std::wstring& value;bool secret;~Erase(){if(secret&&!value.empty())SecureZeroMemory(value.data(),value.size()*sizeof(wchar_t));}} erase{value,id.starts_with("control.password:")};
            if(life->alive&&model&&!closing&&!modal)
            {
                StopPointerHover();
                const bool controlInput=model->SetControlInput(id,value);
                const bool calendarNotes=id=="calendar.edit.notes";
                if(controlInput||calendarNotes)
                {
                    if(!controlInputRefreshPending&&PostMessageW(window,kFormInputChanged,0,0))controlInputRefreshPending=true;
                }
                if(!controlInput)model->SetCalendarInput(id,std::move(value));
                paintDirty=true;if(accessibility&&!controlInput)accessibility->RefreshEvents();
            }
        },[this,life=lifetime](const auto& id,UINT key,bool shift,bool control){if(life->alive){if(id.starts_with("control."))ControlKey(id,key,shift);else CalendarKey(id,key,shift,control);}},
        [this,life=lifetime]{if(life->alive)QueuePointerRefresh();});
        accessibility=std::make_unique<WidgetAccessibilityProviderHost>([this]{return Accessible();},[this](const auto&,const auto& id){if(!showing||closing||modal||popupMotion.IsAnimating()||resize||!model||!input.Focus(id))return false;StopPointerHover();if(model->Reveal(id)&&!Arrange())return false;if(!calendarInputs||!calendarInputs->Focus(id))SetFocus(window);Paint();if(accessibility)accessibility->RefreshEvents();return true;},[this](const auto& request){return AccessibleAction(request);});
        accessibility->AttachWindow(window);
        return SUCCEEDED(composition->CreateTargetForHwnd(window,FALSE,&target))&&SUCCEEDED(composition->CreateVisual(&visual))&&SUCCEEDED(target->SetRoot(visual.Get()));
    }
    static constexpr int kSurfacePadding = flat_glass_rim::kPanelOverdraw;
    const RECT& PresentedCard(std::size_t index) const
    {
        return cards[index + resize->TargetCardOffset(cards.size())];
    }

    POINT CardContentOffset(std::size_t index) const
    {
        const auto& targetCard = resize->target.cards[index];
        const auto& presented = PresentedCard(index);
        return {presented.left - targetCard.left, presented.top - targetCard.top};
    }

    D2D1_POINT_2F ModelPoint(LONG x,LONG y) const
    {return {static_cast<float>(x-kSurfacePadding)/scale,static_cast<float>(y-kSurfacePadding)/scale};}
    bool PanelReady(StatusBarAction action) const
    {
        return showing && !closing && !modal && !popupMotion.IsAnimating() && !resize && current &&
            current->action == action && model && window && IsWindowVisible(window);
    }
    bool InputMethodReady() const { return PanelReady(StatusBarAction::InputMethodPanel); }
    bool IsTrayIconPoint(POINT client) const
    {
        if (!PanelReady(StatusBarAction::Tray) || !ContainsClientPoint(client)) return false;
        const auto* node = model->View().Hit(ModelPoint(client.x, client.y));
        return node && node->enabled && node->id.starts_with("tray:");
    }
    bool CalendarReady() const { return PanelReady(StatusBarAction::Calendar); }
    static bool CalendarClick(std::string_view id)
    {
        return id == "calendar.previous" || id == "calendar.next" || id == "calendar.today" ||
            id.starts_with("date:") || id == "calendar.edit.back" || id == "calendar.edit.cancel";
    }
    bool IsCalendarPoint(POINT client, bool rightClick) const
    {
        if (!CalendarReady() || !ContainsClientPoint(client)) return false;
        const auto* node = model->View().Hit(ModelPoint(client.x, client.y));
        return node && node->enabled && (rightClick ? node->id.starts_with("event:") : CalendarClick(node->id));
    }
    bool IsProfilePoint(POINT client) const
    {
        if (!InputMethodReady() || !ContainsClientPoint(client)) return false;
        const auto* node = model->View().Hit(ModelPoint(client.x, client.y));
        return node && node->enabled && node->id.starts_with("input.profile:");
    }
    bool Glass()const{return current&&current->appearance.glassEnabled&&!HighContrast();}
    void ReportBackdropFailure(const wchar_t* stage)
    {
        const auto error=backdrop.LastError();
        const std::wstring detail=std::wstring(stage)+L": "+error;
        if(detail==lastBackdropError)return;
        lastBackdropError=detail;
        const auto message=L"Native system panel backdrop failed at "+detail;
        WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message.c_str(),DiagnosticLogLevel::Warning);
    }
    float HiddenSlideOffset() const
    {
        if (panelEffect != animation::BarSlide) return 0.f;
        return current && current->monitorLayout.position == DockPosition::Bottom
            ? static_cast<float>(height) : -static_cast<float>(height);
    }
    float SlideOffset() const
    {
        if (!current) return 0.f;
        if (composedSlide)
        {
            // Hit testing can run between host callbacks while the compositor
            // moves the cards. Sample only when a consumer asks for geometry.
            const double elapsed = UiAnimationScheduler::MonotonicMilliseconds() -
                static_cast<double>(composedSlide->started);
            const auto sample = popup_motion_curve::Evaluate(composedSlide->progress, elapsed / 1000.0);
            return composedSlide->travel * (1.f - static_cast<float>(sample.position));
        }
        return HiddenSlideOffset() * (1.f - popupMotion.GetVisual().scale);
    }
    bool ContainsClientPoint(POINT point, std::optional<float> presentedOffset = {}) const
    {
        if(!current)return false;
        RECT client{};GetClientRect(window,&client);if(!PtInRect(&client,point))return false;
        const D2D1_POINT_2F local{static_cast<float>(point.x),static_cast<float>(point.y)};
        const float offset = presentedOffset ? *presentedOffset : SlideOffset();
        if (current->action == StatusBarAction::Tray &&
            std::adjacent_find(cards.begin(), cards.end(), [&](const RECT& upper, const RECT& lower) {
                return !IsRectEmpty(&upper) && !IsRectEmpty(&lower) && popup_round_geometry::Contains(
                    popup_round_geometry::Resolve(TrayPanelGap(upper, lower), 0.f, offset), local);
            }) != cards.end()) return true;
        return std::any_of(cards.begin(),cards.end(),[&](const auto& card){
            return !IsRectEmpty(&card) && popup_round_geometry::Contains(popup_round_geometry::Resolve(card,current->appearance.cornerRadius*scale,offset),local);
        });
    }
    void EndDragFeedback()
    {if(std::exchange(trayPreview,false)&&dragFeedback.end)dragFeedback.end();}
    void MoveDragFeedback(POINT screen)
    {
        if(!current||!model||!input.Dragging()||!input.Pressed().starts_with("tray:"))return;
        const auto key=input.Pressed().substr(5);
        if(!trayPreview&&current->tray)
            for(const auto& icon:current->tray->Current().icons)if(icon.key==key)
            {
                trayPreview=true;
                if (dragFeedback.begin) dragFeedback.begin(window,icon,screen,static_cast<UINT>(std::lround(28*scale)));
                break;
            }
        if(trayPreview&&dragFeedback.move)dragFeedback.move(key,screen);
    }
    RECT ScreenBounds(const ui::Node& node) const
    {
        const auto b=model->View().VisibleBounds(node);
        if(b.right<=b.left||b.bottom<=b.top)return {};
        RECT bounds{kSurfacePadding+static_cast<LONG>(b.left*scale),kSurfacePadding+static_cast<LONG>(b.top*scale),
            kSurfacePadding+static_cast<LONG>(b.right*scale),kSurfacePadding+static_cast<LONG>(b.bottom*scale)};
        if (resize)
        {
            RECT visible{};
            for (std::size_t i = 0; i < resize->target.cards.size(); ++i)
            {
                RECT intersection{};
                if (!IntersectRect(&intersection, &bounds, &resize->target.cards[i])) continue;
                const auto offset = CardContentOffset(i);
                OffsetRect(&intersection, offset.x, offset.y);
                if (IntersectRect(&intersection, &intersection, &PresentedCard(i)))
                    UnionRect(&visible, &visible, &intersection);
            }
            if (IsRectEmpty(&visible)) return {};
            bounds = visible;
        }
        POINT origin{};
        ClientToScreen(window,&origin);
        OffsetRect(&bounds,origin.x,origin.y);
        return bounds;
    }
    RECT TrayRowBounds(const ui::Node& node, RECT bounds) const
    {
        for (const auto& neighbor : model->View().nodes)
        {
            if (!neighbor.id.starts_with("tray:") || neighbor.bounds.top != node.bounds.top) continue;
            const RECT neighborBounds = ScreenBounds(neighbor);
            UnionRect(&bounds, &bounds, &neighborBounds);
        }
        return bounds;
    }
    void Tip(const ui::Node* node, std::optional<RECT> presentedBounds = {})
    {
        if(!node||!current||!model||!showing||modal||context.process||!pointerHover.Enabled()||
            (node->id.starts_with("tray:") && (activatingTrayPreview || trayHoverPopup.Visible())))
        {tooltip.Hide();return;}
        tooltip.SetTarget(node->id,node->tooltip,presentedBounds ? *presentedBounds : ScreenBounds(*node),
            current->monitorLayout.position==DockPosition::Bottom?NativeTooltipPlacement::Above:NativeTooltipPlacement::Below);
    }
    void RefreshMovingTooltip(float offset)
    {
        // Follow the already visible target without dispatching new hover or
        // tray-preview events while the panel's input layout is in motion.
        if (!tooltip.Visible()) return;
        const auto* node = model && !hovered.empty() ? model->View().Find(hovered) : nullptr;
        RECT viewport{};
        POINT screen{};
        if (node && GetWindowRect(window, &viewport) && GetCursorPos(&screen))
        {
            const LONG dy = std::lround(offset);
            RECT bounds = ScreenBounds(*node);
            OffsetRect(&bounds, 0, dy);
            const HWND hit = ResolveNativeTooltipHoverWindow(WindowFromPoint(screen));
            POINT client = screen;
            if (IntersectRect(&bounds, &bounds, &viewport) && PtInRect(&bounds, screen) &&
                (hit == window || (calendarInputs && calendarInputs->Contains(hit))) &&
                ScreenToClient(window, &client) && ContainsClientPoint(client, offset) &&
                (resize || model->View().Hit(ModelPoint(client.x, client.y - dy), false) == node))
            {
                Tip(node, bounds);
                return;
            }
        }
        tooltip.Hide();
    }
    void QueuePointerRefresh()
    {
        if(window&&!pointerRefreshPending&&PostMessageW(window,kPointerChanged,0,0))pointerRefreshPending=true;
    }
    void UpdatePointerHover(const ui::Node* node, POINT screen)
    {
        // Virtual tray gestures never enter a third-party hover session.
        if (private_pointer::Active() && node && node->id.starts_with("tray:")) node = nullptr;
        auto id = node ? node->id : std::string{};
        if (hovered == id) return;
        const auto previous = std::exchange(hovered, std::move(id));
        paintDirty = true;
        trayHoverPopup.EndHover();
        if (!current || !current->tray) return;
        const auto service = current->tray;
        if (previous.starts_with("tray:"))
            service->Activate(previous.substr(5), tray::Activation::Leave, screen);
        if (node && hovered.starts_with("tray:"))
        {
            const RECT bounds = ScreenBounds(*node);
            const RECT row = TrayRowBounds(*node, bounds);
            service->BeginHover(hovered.substr(5), window, current->owner, bounds, row,
                current->monitorLayout.position == DockPosition::Bottom, trayHoverPopup);
        }
    }
    void ClearPointerHover()
    {
        tooltip.Hide();
        if (hovered.empty()) return;
        POINT screen{};
        GetCursorPos(&screen);
        UpdatePointerHover(nullptr, screen);
    }
    void StopPointerHover()
    {
        POINT point{};if(GetCursorPos(&point))pointerHover.Observe(point);
        pointerHover.Suppress();ClearPointerHover();
    }
    bool IsTrayPreviewWindow(HWND candidateWindow) const
    {
        if (!candidateWindow) return false;
        return (activatingTrayPreview && IsWindowVisible(activatingTrayPreview) &&
            GetAncestor(candidateWindow, GA_ROOT) == activatingTrayPreview) || trayHoverPopup.Covers(candidateWindow);
    }
    bool RetainTrayPreview(HWND next)
    {
        if (!IsTrayPreviewWindow(next) ||
            !SetTimer(window, kTrayPreviewFocusTimer, 50, nullptr)) return false;
        activatingTrayPreview = next;
        tooltip.Hide();
        return true;
    }
    bool RetainTrayPreviewAtPointer()
    {
        POINT pointer{};
        if (!GetCursorPos(&pointer)) return false;
        const HWND hit = WindowFromPoint(pointer);
        return hit && RetainTrayPreview(GetAncestor(hit, GA_ROOT));
    }
    void ClearTrayPreviewFocus()
    {
        activatingTrayPreview = nullptr;
        KillTimer(window, kTrayPreviewFocusTimer);
    }
    void ObserveTrayPreviewFocus()
    {
        if (!activatingTrayPreview) return;
        const HWND foreground = GetForegroundWindow();
        if (!foreground || foreground == activatingTrayPreview) return;
        if (foreground != window && RetainTrayPreview(foreground)) return;
        const bool previewClosed = !IsWindowVisible(activatingTrayPreview);
        ClearTrayPreviewFocus();
        if (foreground == window) return;
        POINT pointer{};
        // A hover preview can hide as the pointer returns to the tray. Restore
        // panel focus only for that return, after the preview has released it.
        if (previewClosed && GetCursorPos(&pointer) && WindowFromPoint(pointer) == window &&
            SetForegroundWindow(window)) return;
        Animate(false);
    }
    void RefreshPointer(bool repaint=true)
    {
        if (popupMotion.IsAnimating() || resize)
        {
            RefreshMovingTooltip(SlideOffset());
            return;
        }
        const ui::Node* node=nullptr;POINT screen{};
        bool covered = false;
        const auto pressed = input.Pressed();
        const bool privatePanel = private_pointer::Active() &&
            (InputMethodReady() || CalendarReady() || PanelReady(StatusBarAction::Tray));
        const bool located=(privatePanel ? private_pointer::CursorPosition(&screen) : GetCursorPos(&screen))!=FALSE;
        if(located)pointerHover.Observe(screen);
        if(showing&&!closing&&!modal&&!context.process&&pointerHover.Enabled()&&
            touch_input::CanHover()&&model&&!input.Dragging()&&!scrollbarDragging&&located)
        {
            const auto pointerWindow=ResolveNativeTooltipHoverWindow(privatePanel ?
                private_pointer::WindowAtPoint(screen) : WindowFromPoint(screen));
            covered = IsTrayPreviewWindow(pointerWindow);
            if (covered) node = model->View().Find(hovered);
            else if(pointerWindow==window||(calendarInputs&&calendarInputs->Contains(pointerWindow)))
            {
                POINT point=screen;
                if(ScreenToClient(window,&point)&&ContainsClientPoint(point))node=model->View().Hit(ModelPoint(point.x,point.y),false);
            }
            if (!pressed.empty() && node && (node->id != pressed || node->id != hovered)) node = nullptr;
        }
        UpdatePointerHover(node, screen);
        Tip(covered ? nullptr : node);
        if(repaint&&paintDirty&&showing)Paint();
    }
    ui::Palette Palette()const
    {
        return SystemPanelPalette(current->appearance,HighContrast());
    }
    std::vector<SystemCalendarInputField> InputFields() const
    {
        if(!model)return {};
        auto fields=model->CalendarInputFields();auto controls=model->ControlInputFields();
        for(auto& field:controls)fields.push_back(std::move(field));
        const float padding=static_cast<float>(kSurfacePadding)/scale;
        for(auto& field:fields)for(auto* rect:{&field.bounds,&field.clip})
        {rect->left+=padding;rect->right+=padding;rect->top+=padding;rect->bottom+=padding;}
        return fields;
    }
    std::vector<LuaWidgetAccessibilitySnapshot> Accessible() const
    {
        if(!showing||closing||modal||popupMotion.IsAnimating()||resize||!model)return {};
        LuaWidgetAccessibilitySnapshot snapshot;snapshot.widgetId=L"system-panel";
        snapshot.name=_L(current->action==StatusBarAction::Calendar?"statusBar.clock":current->action==StatusBarAction::Tray?"statusBar.tray":current->action==StatusBarAction::SystemMenu?"statusBar.menu":"statusBar.controlCenter");snapshot.bounds={0,0,width,height};
        const auto regions=input.AccessibilityRegions();std::string focus;
        const auto nativeFocus=calendarInputs?calendarInputs->FieldId(GetFocus()):std::string{};
        for(const auto& r:regions)if((GetFocus()==window&&input.Identity(r.key)==input.Focused())||(!nativeFocus.empty()&&input.Identity(r.key)==nativeFocus))focus=r.key;
        // The Lua collector's per-frame limit remains unchanged. A native
        // device list includes offscreen items, collected in bounded batches.
        constexpr auto batchSize=wr::WidgetInteractionRegions::kMaximumRegions;
        for(std::size_t first=0;first<regions.size();first+=batchSize)
        {
            const auto last=(std::min)(regions.size(),first+batchSize);
            std::vector<wr::InteractionRegion> batch(regions.begin()+static_cast<std::ptrdiff_t>(first),regions.begin()+static_cast<std::ptrdiff_t>(last));
            std::vector<wr::ViewAccessibilityNode> nodes;
            if(!wr::CollectInteractionAccessibilityNodes(batch,model->View().width,model->View().height,focus,nodes,snapshot.error)){snapshot.nodes.clear();return {std::move(snapshot)};}
            for(auto& node:nodes)snapshot.nodes.push_back(std::move(node));
        }
        const auto fields=InputFields();
        for(auto& node:snapshot.nodes)
        {
            node.key=input.Identity(node.key);node.bounds.x=node.bounds.x*scale+kSurfacePadding;node.bounds.y=node.bounds.y*scale+kSurfacePadding;node.bounds.width*=scale;node.bounds.height*=scale;
            if(node.clip){node.clip->x=node.clip->x*scale+kSurfacePadding;node.clip->y=node.clip->y*scale+kSurfacePadding;node.clip->width*=scale;node.clip->height*=scale;}
            if(const auto field=std::find_if(fields.begin(),fields.end(),[&](const auto& item){return item.id==node.key;});field!=fields.end())
            {
                node.role="textbox";node.controlType="Edit";node.name=PanelUtf8(field->label);node.valueText=PanelUtf8(field->text);
                node.patterns=wr::ViewAccessibilityPattern::Value;node.valueReadOnly=!field->enabled;
                node.password=field->password;
                node.textAccess=calendarInputs?calendarInputs->Accessibility(field->id):nullptr;
            }
        }
        if(model->MaximumScroll()>0)
        {
            const auto clip=model->ScrollViewport();wr::ViewAccessibilityNode scroll;scroll.semanticId=scroll.key="panel.scroll";scroll.role="group";scroll.controlType="pane";scroll.name=snapshot.name;scroll.patterns=wr::ViewAccessibilityPattern::Scroll;
            scroll.bounds={clip.left*scale+kSurfacePadding,clip.top*scale+kSurfacePadding,(clip.right-clip.left)*scale,(clip.bottom-clip.top)*scale};scroll.scrollOffset=model->ScrollOffset();scroll.scrollViewportExtent=clip.bottom-clip.top;scroll.scrollContentExtent=scroll.scrollViewportExtent+model->MaximumScroll();snapshot.nodes.push_back(std::move(scroll));
        }
        return {std::move(snapshot)};
    }
    bool AccessibleAction(const LuaWidgetAccessibilityActionRequest& request)
    {
        if(!showing||closing||modal||popupMotion.IsAnimating()||resize||!model||request.widgetId!=L"system-panel")return false;
        StopPointerHover();
        if(request.nodeKey=="panel.scroll"&&request.kind==LuaWidgetAccessibilityActionKind::SetScrollOffset)
        {if(!std::isfinite(request.numericValue))return false;model->Scroll(static_cast<float>(request.numericValue)-model->ScrollOffset());Arrange();Paint();if(accessibility)accessibility->RefreshEvents();return true;}
        const auto* node=model->View().Find(request.nodeKey);if(!node||!node->Interactive())return false;
        if(model->Reveal(request.nodeKey)){if(!Arrange())return false;node=model->View().Find(request.nodeKey);if(!node||!node->Interactive())return false;}
        if(request.kind==LuaWidgetAccessibilityActionKind::SetValue)
            return calendarInputs&&calendarInputs->SetValue(request.nodeKey,request.textValue);
        ui::InputResult result;result.id=node->id;
        switch(request.kind)
        {
        case LuaWidgetAccessibilityActionKind::SetRangeValue:
            if(node->role!=ui::Role::Slider||!std::isfinite(request.numericValue)||request.numericValue<0||request.numericValue>1)return false;
            result.kind=ui::InputResult::Kind::Value;result.value=static_cast<float>(request.numericValue);break;
        case LuaWidgetAccessibilityActionKind::Invoke:
        case LuaWidgetAccessibilityActionKind::Toggle:
        case LuaWidgetAccessibilityActionKind::Select:result.kind=ui::InputResult::Kind::Invoke;break;
        default:return false;
        }
        POINT point{static_cast<LONG>((node->bounds.left+node->bounds.right)*scale/2)+kSurfacePadding,static_cast<LONG>((node->bounds.top+node->bounds.bottom)*scale/2)+kSurfacePadding};ClientToScreen(window,&point);Result(std::move(result),point,true);return true;
    }
    void Open(Request request)
    {
        if (request.trayDragCapture && private_pointer::Capture() != request.trayDragCapture) return;
        if(modal||transition.Releasing()){transition.Defer(std::move(request));return;}
        if(updatedAppearance) request.appearance=*updatedAppearance;
        if(!Ensure())return;current=std::move(request);const auto& r=*current;monitor=r.Monitor();
        inputMethodScene.reset();
        panelEffect = animation::RuntimeBarPopupEffect();
        ConfigureMotion();
        const UINT dpi = GetDpiForWindow(r.owner);
        preferredScale = (dpi ? static_cast<float>(dpi) / 96.f : 1.f) * r.monitorLayout.scale;
        auto source=LiveSystemPanelSource(r.data);source.calendar=calendar;source.tray=[service=r.tray]{return service?service->Current():tray::Snapshot{};};
        if(launchShortcut)source.launchShortcut=[this](SystemPanelShortcut shortcut){
            if(current&&launchShortcut){const auto launch=launchShortcut;launch(shortcut,current->owner);}
        };
        source.inputMethod=r.inputMethod;
        if(r.inputMethod.settings)source.settings=r.inputMethod.settings;
        if(nativeControls)source.nativeControls=[this] {if(current&&nativeControls){const auto fn=nativeControls;fn(current->owner,current->anchor);}};
        source.powerMenu=[this]{if(window)PostMessageW(window,kPowerMenu,0,0);};
        source.trayChanged=[this](const auto& value){if(changed)changed(value);};
        source.gpuSelectionChanged=gpuSelectionChanged;
        tooltip.Configure(window,composition.Get(),text.Get(),NativeTooltipAppearance(),background);input={};pointerHover={};scrollbarDragging=false;middleTrayPress.reset();lastMiddleTray.reset();paintDirty=true;backdropDirty=true;
        auto settings = r.settings;
        settings.position = r.monitorLayout.position;
        model=std::make_shared<SystemPanelModel>(std::move(source),std::move(settings),r.action,r.clockAtRight);
        if (r.trayDragCapture) model->SetTrayDropPreview(true);
        if(!r.confirmPower.empty())model->BeginPowerConfirmation(r.confirmPower,true);showing=true;closing=false;if(!Arrange()){if(showing&&!closing)HideNow();return;}
        // HideNow clears these rectangles. Reopening the same layout need not
        // move or reshape the HWND, so Arrange alone may not publish them.
        PublishGeometry();
        Paint();
        // The captured status bar still owns the drag. Make the panel an
        // immediate drop target without changing foreground or keyboard focus.
        if (r.trayDragCapture) { popupMotion.ShowImmediately(); Pose(); }
        else Animate(true);
        backdrop.SetPopupWindowPairZOrder(window,HWND_TOPMOST,true);
        if(Glass()||composedSlide)backdrop.ShowPopupWindowPair(window);
        const bool privatePopup = private_pointer::Active() &&
            (r.action == StatusBarAction::Calendar || r.action == StatusBarAction::Tray);
        ShowWindow(window, r.trayDragCapture || privatePopup ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!r.trayDragCapture && !privatePopup)
        {
            SetForegroundWindow(window);
            SetFocus(window);
            if(!r.confirmPower.empty())FocusControlPage(false);
            else NativeTooltip::RestackHoveredAbove(window);
        }
        SetTimer(window,1,r.action == StatusBarAction::InputMethodPanel ? 32 : 500,nullptr);
        if(r.action==StatusBarAction::Tray&&r.tray)r.tray->SubscribeChanges(window);
        ReportTrayState(showing&&!closing&&current&&current->action==StatusBarAction::Tray&&IsWindowVisible(window)?monitor:nullptr);
    }
    void ReportTrayState(HMONITOR expanded)
    {
        if(expandedTrayMonitor==expanded)return;
        const auto previous=std::exchange(expandedTrayMonitor,expanded);const auto notify=trayStateChanged;
        if(notify){if(previous)notify(previous,false);if(expanded)notify(expanded,true);}
    }
    bool ApplyDismissRequest(bool keyboardDismiss = false)
    {
        if(!model||!model->TakeDismissRequest())return false;
        // A selected shortcut already owns this close and its continuation.
        // Acknowledge the model's dismissal without cancelling that command.
        if(closing&&afterClose)return true;
        if (keyboardDismiss && showing && !closing)
        {
            CloseOnEscape();
            return true;
        }
        transition.Cancel();afterClose={};++closeGeneration;
        if(showing&&!closing)Animate(false);
        return true;
    }
    bool Arrange(bool allowResize = true, const ui::Scene* beforeWheel = nullptr)
    {
        if(!model||!current||closing)return false;if(ApplyDismissRequest())return false;
        if (composedSlide || composedTransform)
        {
            arrangeAfterMotion = true;
            return true;
        }
        MONITORINFO info{sizeof(info)};if(!GetMonitorInfoW(monitor,&info))return false;
        const auto edge = current->monitorLayout.position;
        const float widthPixels = static_cast<float>(info.rcWork.right - info.rcWork.left - 2 * kSurfacePadding);
        const float depthPixels = static_cast<float>(SystemPanelAvailableDepth(current->anchor, info.rcWork, edge) - 2 * kSurfacePadding);
        if (widthPixels <= 1.f || depthPixels <= 1.f) return false;
        bool contentChanged;
        if (beforeWheel)
        {
            // Wheel handlers already refreshed the model after changing its
            // value or scroll offset. Compare against the pre-input scene.
            contentChanged = !beforeWheel->SameContent(model->View());
        }
        else
        {
            const auto previousScene = model->View();
            model->Refresh(depthPixels / preferredScale - kSystemPanelGap,
                (std::max)(1.f, widthPixels / preferredScale - 2.f * kSystemPanelSideInset));
            // A completed standalone confirmation closes over its existing surface.
            if (ApplyDismissRequest()) return false;
            contentChanged = !previousScene.SameContent(model->View());
        }
        const auto& scene = model->View();
        const float fittedScale = FitSystemPanelScale(preferredScale, widthPixels, depthPixels, scene.width, scene.height);
        if (scale != fittedScale)
        {
            scale = fittedScale;
            backdropDirty = paintDirty = true;
        }
        paintDirty |= contentChanged;
        if (!beforeWheel || contentChanged) input.Sync(scene);
        if(scrollbarDragging&&!model->ScrollbarGeometry().CanDrag())scrollbarDragging=false;
        if(input.Pressed().empty()&&!scrollbarDragging&&!trayPanelPress&&
            !committingTrayDrop&&GetCapture()==window)ReleaseCapture();
        // The surface and HWND must both include the rim's exterior pixels.
        // Merely enlarging the GDI region still clips straight edges at the
        // render target while retaining the outside half around the corners.
        const int w=static_cast<int>(std::ceil(scene.width*scale))+kSurfacePadding*2,h=static_cast<int>(std::ceil(scene.height*scale))+kSurfacePadding*2;
        PanelGeometry next{PlaceSystemPanel(current->anchor,{w,h},info.rcWork,edge,scale,SystemPanelAlignment::IconCenter), {}};
        const auto pixel = [this](float value) { return static_cast<LONG>(std::lround(value * scale)) + kSurfacePadding; };
        for (const auto& card : scene.cards)
            next.cards.push_back({pixel(card.left), pixel(card.top), pixel(card.right), pixel(card.bottom)});
        const bool geometryChanged = ArrangeGeometry(std::move(next), allowResize);
        if(geometryChanged||contentChanged)PublishGeometry();
        // A later overlay can split the pair without notifying our content.
        // The ordinary refresh repairs only the helper; intact pairs are no-ops.
        MaintainSystemPanelBackdropPlacement(backdrop,window,showing&&Glass());
        SyncInputs();
        // Layout/scrolling can put a different node under a stationary mouse.
        // Resolve it now, without painting recursively from inside Arrange.
        RefreshPointer(false);
        if(accessibility&&!resize&&(contentChanged||geometryChanged))accessibility->RefreshEvents();
        return true;
    }

    bool ArrangeGeometry(PanelGeometry next, bool allowResize)
    {
        RECT previous{};
        GetWindowRect(window, &previous);
        // Preserve fixed hit targets while an existing gesture or tray menu owns them.
        const bool animate = allowResize && scheduler && IsWindowVisible(window) && !popupMotion.IsAnimating() &&
            !current->trayDragCapture && !committingTrayDrop && !dropIndicator && !context.process &&
            !touchContact.Active() && private_pointer::Capture() != window &&
            animation::RuntimeBarPopupEffect() != animation::NoEffect;
        if (animate)
        {
            if (resize && resize->Targets(next)) return ApplyGeometry({previous, cards});
            if (resize || next.window.right - next.window.left != width || next.window.bottom - next.window.top != height ||
                (current->action != StatusBarAction::Tray && !SameCardSizes(cards, next.cards)))
            {
                // Retarget from the last presented frame, including a partially visible extra card.
                resize.emplace(PanelGeometry{previous, cards}, std::move(next),
                    current->monitorLayout.position == DockPosition::Bottom);
                resizeContent.Reset();
                if (!resizeToken)
                    resizeToken = scheduler->StartAnimation(UiAnimationSurface::Popup, [this](double now) { return AdvanceResize(now); });
                if (resizeToken)
                {
                    paintDirty = true;
                    return ApplyGeometry(resize->Sample(0.0));
                }
                next = std::move(resize->target);
            }
        }
        if (resize) paintDirty = true;
        StopResize();
        return ApplyGeometry(std::move(next));
    }

    void StopResize()
    {
        if (resizeToken) scheduler->Cancel(std::exchange(resizeToken, 0));
        resize.reset();
        resizeContent.Reset();
        resizeDrawContext.Reset();
        inputCard.reset();
    }

    void FinishResize()
    {
        if (!resize) return;
        auto endpoint = std::move(resize->target);
        StopResize();
        ApplyGeometry(std::move(endpoint));
        paintDirty = true;
        PublishGeometry();
        RefreshPointer(false);
        Paint();
        if (accessibility) accessibility->RefreshEvents();
    }

    bool AdvanceResize(double now)
    {
        if (!resize) return false;
        // Prepare the first composited frame before starting the easing clock.
        if (!resize->started) resize->started = now;
        const double elapsed = now - *resize->started;
        if (elapsed >= resize->timeline.durationMilliseconds || animation::RuntimeBarPopupEffect() == animation::NoEffect)
        {
            FinishResize();
            return false;
        }
        if (ApplyGeometry(resize->Sample(elapsed)))
        {
            PublishGeometry();
            Paint(true);
            RefreshMovingTooltip(0.f);
        }
        return true;
    }

    bool ApplyGeometry(PanelGeometry geometry)
    {
        const auto& frame = geometry.window;
        RECT previous{};
        GetWindowRect(window, &previous);
        const bool moved = !EqualRect(&previous, &frame);
        const bool shape = !SameCards(cards, geometry.cards);
        cards = std::move(geometry.cards);
        const int w = frame.right - frame.left, h = frame.bottom - frame.top;
        paintDirty |= w != width || h != height || shape;
        width = w;
        height = h;
        if (moved)
        {
            auto moving = transition.BeginPlacement();
            SetWindowPos(window, nullptr, frame.left, frame.top, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        const bool appearanceChanged=std::exchange(appearanceDirty,false);
        bool backdropUpdated = false;
        if(Glass()&&(moved||shape||backdropDirty||!backdrop.IsAvailable()))
        {
            const bool hadBackdrop = backdrop.IsAvailable();
            bool prepared=hadBackdrop||backdrop.InitializePopup(window,true,false);
            if(!prepared)ReportBackdropFailure(L"initialize");
            if(prepared)
            {
                // Pose clips the moving controls to the content HWND. Use
                // that stationary clip for glass while keeping its halo.
                RECT viewport{};
                prepared=GetWindowRect(window,&viewport)&&backdrop.SetPopupWindowPadding({},viewport);
                if(!prepared)
                {
                    ReportBackdropFailure(L"viewport");
                    backdrop.ResetBackdrop();
                }
            }
            if(prepared)
            {
                backdrop.Reattach(window);backdrop.BeginFrame(true);
                for(std::size_t i=0;i<cards.size();++i)
                    if (!IsRectEmpty(&cards[i])) prepared=backdrop.AddPanel(cards[i],current->appearance.cornerRadius*scale,current->appearance.glassBlurRadius*scale,reinterpret_cast<std::uintptr_t>(this)+i)&&prepared;
                backdrop.EndFrame(false);
                backdropUpdated = true;
                prepared=prepared&&backdrop.IsAvailable();
                if(!prepared)ReportBackdropFailure(L"update");
                else lastBackdropError.clear();
            }
            backdropDirty=!prepared;
            // A rebuilt helper starts hidden even when the content HWND is
            // already shown. Restore the pair without changing keyboard focus.
            if(showing&&(!resize||!hadBackdrop))SyncTrayMenuLayer();
            backdrop.SetVisible(showing&&prepared);
        }
        else if(!Glass()&&backdrop.PanelCount()!=0)backdrop.ResetBackdrop();
        if(moved||shape||appearanceChanged||backdropUpdated)Pose();
        return moved || shape;
    }

    void SyncInputs()
    {
        if (!calendarInputs) return;
        const bool hadInputFocus = calendarInputs->Contains(GetFocus());
        const auto fields = InputFields();
        inputCard.reset();
        if (resize && !fields.empty())
        {
            const auto& field = fields.front().clip;
            const POINT center{static_cast<LONG>(std::lround((field.left + field.right) * scale / 2)),
                static_cast<LONG>(std::lround((field.top + field.bottom) * scale / 2))};
            for (std::size_t i = 0; i < resize->target.cards.size(); ++i)
                if (PtInRect(&resize->target.cards[i], center)) { inputCard = i; break; }
        }
        calendarInputs->Sync(fields, current->appearance, static_cast<UINT>(std::lround(scale * 96)));
        PoseInputs();
        if (hadInputFocus && !GetFocus() && showing && !closing && !modal) SetFocus(window);
    }
    void PublishGeometry()
    {
        if (!current || !current->tray || !model) return;
        std::vector<tray::GeometryUpdate> updates;
        for (const auto& node : model->View().nodes)
            if (node.id.starts_with("tray:")) updates.push_back({node.id.substr(5), ScreenBounds(node)});
        if (!updates.empty()) current->tray->SetGeometries(updates);
    }
    HRESULT DrawContents(ID2D1DeviceContext* dc, POINT origin, const ui::Palette& palette)
    {
        const auto transform = D2D1::Matrix3x2F::Scale(scale, scale);
        const auto contentTransform = transform * D2D1::Matrix3x2F::Translation(
            static_cast<float>(origin.x + kSurfacePadding), static_cast<float>(origin.y + kSurfacePadding));
        dc->SetTransform(contentTransform);
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const auto result = ui::Draw(dc, text.Get(), model->View(), palette, hovered,
            GetFocus() == window ? input.VisibleFocus() : std::string_view{}, input.Pressed());
        if (calendarInputs)
        {
            dc->SetTransform(transform * D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x), static_cast<float>(origin.y)));
            calendarInputs->Draw(dc);
            dc->SetTransform(contentTransform);
        }
        return result;
    }

    void UpdateResizeContent(ID2D1DeviceContext* dc, const ui::Palette& palette)
    {
        if (!resizeDrawContext)
        {
            ComPtr<ID2D1Device> device;
            dc->GetDevice(&device);
            if (!device || FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &resizeDrawContext))) return;
            resizeDrawContext->SetDpi(96.f, 96.f);
            resizeDrawContext->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
        if (!resizeContent)
        {
            const auto& frame = resize->target.window;
            const auto size = D2D1::SizeU(static_cast<UINT32>(frame.right - frame.left),
                static_cast<UINT32>(frame.bottom - frame.top));
            const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f);
            if (FAILED(resizeDrawContext->CreateBitmap(size, nullptr, 0, properties, &resizeContent))) return;
        }
        resizeDrawContext->SetTarget(resizeContent.Get());
        resizeDrawContext->BeginDraw();
        resizeDrawContext->Clear(D2D1::ColorF(0, 0.f));
        const auto result = DrawContents(resizeDrawContext.Get(), {}, palette);
        const auto end = resizeDrawContext->EndDraw();
        resizeDrawContext->SetTarget(nullptr);
        if (FAILED(result) || FAILED(end))
        {
            resizeContent.Reset();
            resizeDrawContext.Reset();
        }
    }

    HRESULT DrawResizingContents(ID2D1DeviceContext* dc, POINT atlasOrigin, const ui::Palette& palette)
    {
        const auto rect = [](const RECT& pixels, LONG visibleWidth, LONG visibleHeight) {
            return D2D1::RectF(static_cast<float>(pixels.left), static_cast<float>(pixels.top),
                static_cast<float>(pixels.left + visibleWidth), static_cast<float>(pixels.top + visibleHeight));
        };
        for (std::size_t i = 0; i < resize->target.cards.size(); ++i)
        {
            const auto& layout = resize->target.cards[i];
            const auto& presented = PresentedCard(i);
            const LONG visibleWidth = (std::min)(layout.right - layout.left, presented.right - presented.left);
            const LONG visibleHeight = (std::min)(layout.bottom - layout.top, presented.bottom - presented.top);
            if (visibleWidth <= 0 || visibleHeight <= 0) continue;
            // Translate each card and crop unused space without scaling its controls.
            const auto destination = rect(presented, visibleWidth, visibleHeight);
            dc->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(atlasOrigin.x), static_cast<float>(atlasOrigin.y)));
            if (resizeContent)
            {
                const auto source = rect(layout, visibleWidth, visibleHeight);
                dc->DrawBitmap(resizeContent.Get(), &destination, 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &source, nullptr);
                continue;
            }
            dc->PushAxisAlignedClip(destination, D2D1_ANTIALIAS_MODE_ALIASED);
            const auto delta = CardContentOffset(i);
            const auto result = DrawContents(dc, {atlasOrigin.x + delta.x, atlasOrigin.y + delta.y}, palette);
            dc->PopAxisAlignedClip();
            if (FAILED(result)) return result;
        }
        return S_OK;
    }

    void Paint(bool geometryOnly = false, bool selectionOnly = false)
    {
        if(!model||!current||!visual||closing||width<=0||height<=0)return;
        if ((composedSlide || composedTransform) && !selectionOnly) { paintDirty = true; return; }
        performance::Scope trace("system.panel", "paint");
        const SIZE buffer{width, height};
        if (!surface || buffer.cx != surfaceSize.cx || buffer.cy != surfaceSize.cy)
        {
            surface.Reset();
            if (FAILED(composition->CreateSurface(buffer.cx, buffer.cy, DXGI_FORMAT_B8G8R8A8_UNORM,
                    DXGI_ALPHA_MODE_PREMULTIPLIED, &surface))) return;
            surfaceSize = buffer;
        }
        ComPtr<ID2D1DeviceContext> dc;POINT offset{};if(FAILED(surface->BeginDraw(nullptr,IID_PPV_ARGS(&dc),&offset)))return;
        const auto srgbKey = reinterpret_cast<std::uintptr_t>(this);
        const RECT client{0, 0, buffer.cx, buffer.cy};
        const auto palette = Palette();
        if (resize && (!geometryOnly || !resizeContent)) UpdateResizeContent(dc.Get(), palette);
        dc->SetDpi(96,96);dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);dc->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x),static_cast<float>(offset.y)));dc->Clear(D2D1::ColorF(0,0.f));
        DesktopBackdropCompositor::SrgbSceneRecording scene(dc.Get());
        for(const auto& card:cards)
        {
            if (IsRectEmpty(&card)) continue;
            if(HighContrast()){ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(SystemColor(COLOR_WINDOW),&b);const auto shape=popup_round_geometry::Resolve(card,current->appearance.cornerRadius*scale);smooth_corners::Fill(dc.Get(),shape.rect,shape.radiusX,b.Get());}
            else if(background)background(dc.Get(),card,current->appearance,scale);
        }
        const auto result = resize ? DrawResizingContents(dc.Get(), offset, palette) : DrawContents(dc.Get(), offset, palette);
        if(dropIndicator&&!resize)
        {
            ComPtr<ID2D1SolidColorBrush> line;if(SUCCEEDED(dc->CreateSolidColorBrush(palette.accent,&line)))
            {
                if(dropIndicator->right-dropIndicator->left<=3)dc->FillRectangle(*dropIndicator,line.Get());
                else dc->DrawRoundedRectangle(D2D1::RoundedRect(*dropIndicator,4,4),line.Get(),2);
            }
        }
        const auto recorded = scene.Finish();
        const bool srgbPresented = SUCCEEDED(result) && SUCCEEDED(recorded) &&
            backdrop.PublishSrgbScene(window, srgbKey, client, dc.Get(), offset, scene.Scene(),
                composedTransform ? -1.f : 1.f);
        dc.Reset();
        const auto end = surface->EndDraw();
        if (!srgbPresented || FAILED(end))
        {
            surface.Reset();
            resizeContent.Reset();
            resizeDrawContext.Reset();
            return;
        }
        // Replace only the moving scene's pixels. Reassigning opacity,
        // scale or offset here would interrupt an in-flight native track.
        if (!composedSlide && !composedTransform)
        {
            backdrop.SetSrgbRootPose(1.f, 0.f, SlideOffset());
            if (panelEffect != animation::BarSlide) SetPanelPose();
            if (FAILED(backdrop.SetDirectContentForSrgb(
                    srgbKey, srgbPresented, composition.Get(), visual.Get(), surface.Get())) ||
                FAILED(composition->Commit()))
                return;
            backdrop.OnDirectContentCommitted(composition.Get());
        }
        if (!backdrop.CommitSrgbContent()) return;
        performance::Value("system.panel", "paint.pixels", {}, static_cast<double>(buffer.cx) * buffer.cy);
        if (current && current->action == StatusBarAction::InputMethodPanel && model) RecordInputMethodScene();
        paintDirty = false;
    }
    void RecordInputMethodScene()
    {
        // The compositor can move this scene for the entire opening without
        // another paint. Preserve its first selection even for late observers.
        const auto& nodes = model->View().nodes;
        const auto selected = std::find_if(nodes.begin(), nodes.end(), [](const auto& node) {
            return node.selected && node.id.starts_with("input.profile:");
        });
        const std::string key = selected == nodes.end() ? std::string{} : selected->id;
        if (!inputMethodScene)
        {
            auto& first = inputMethodScene.emplace();
            first.firstKey = key;
            if (selected != nodes.end()) first.firstName = selected->text;
        }
        else if (inputMethodScene->selectedKey != key) ++inputMethodScene->selectionChanges;
        inputMethodScene->selectedKey = key;
        inputMethodScene->selectedName = selected == nodes.end() ? std::wstring{} : selected->text;
        inputMethodScene->hoveredKey = hovered.starts_with("input.profile:") ? hovered : std::string{};
    }
    OwnedRegion MakeWindowFence(float y) const
    {
        OwnedRegion result(CreateRectRgn(0, 0, 0, 0));
        if (!result) return {};
        for (const auto& card : cards)
        {
            if (IsRectEmpty(&card)) continue;
            OwnedRegion part(popup_round_geometry::CreateWindowFence(card,
                current->appearance.cornerRadius * scale, y, static_cast<float>(flat_glass_rim::kPanelOverdraw)));
            if (!part || CombineRgn(result.get(), result.get(), part.get(), RGN_OR) == ERROR) return {};
        }
        if (current->action == StatusBarAction::Tray)
        {
            // Windows must route the gap to this HWND before client hit-testing can consume it.
            for (std::size_t i = 1; i < cards.size(); ++i)
            {
                if (IsRectEmpty(&cards[i - 1]) || IsRectEmpty(&cards[i])) continue;
                const auto gap = TrayPanelGap(cards[i - 1], cards[i]);
                if (IsRectEmpty(&gap)) continue;
                const OwnedRegion part(CreateRectRgn(gap.left,
                    static_cast<int>(std::floor(static_cast<float>(gap.top) + y)), gap.right,
                    static_cast<int>(std::ceil(static_cast<float>(gap.bottom) + y))));
                if (!part || CombineRgn(result.get(), result.get(), part.get(), RGN_OR) == ERROR) return {};
            }
        }
        return result;
    }

    void PoseInputs()
    {
        if (!calendarInputs) return;
        POINT offset{};
        if (resize && inputCard && *inputCard < resize->target.cards.size()) offset = CardContentOffset(*inputCard);
        calendarInputs->Pose(SlideOffset() + static_cast<float>(offset.y),
            showing && !closing && !modal && !popupMotion.IsAnimating(), offset.x);
    }

    void ConfigureMotion()
    {
        popupMotion.Configure(panelEffect == animation::Fade,
            animation::RuntimeDurationScale(animation::SpeedScene::Popup), true);
    }

    POINT PanelAnchor() const
    {
        POINT anchor{current->anchor.left + (current->anchor.right - current->anchor.left) / 2,
            current->monitorLayout.position == DockPosition::Bottom ? current->anchor.top : current->anchor.bottom};
        ScreenToClient(window, &anchor);
        anchor.x = std::clamp<LONG>(anchor.x, 0, width);
        anchor.y = std::clamp<LONG>(anchor.y, 0, height);
        return anchor;
    }

    void SetPanelPose()
    {
        const auto pose = popupMotion.GetVisual();
        const float factor = panelEffect == animation::Scale ? pose.scale : 1.f;
        const float opacity = panelEffect == animation::Fade ? pose.opacity : 1.f;
        const POINT anchor = PanelAnchor();
        const auto key = reinterpret_cast<std::uintptr_t>(this);
        backdrop.SetSrgbContentPose(key, anchor, factor, opacity);
        if (Glass())
            for (std::size_t i = 0; i < cards.size(); ++i)
                if (!IsRectEmpty(&cards[i]))
                    backdrop.SetPopupPanelTransform(key + i, factor, opacity, anchor, false);
    }
    void AnimatePanelPose()
    {
        performance::Scope trace("system.panel", "animation.pose");
        SetPanelPose();
        if (Glass()) backdrop.CommitVisualChanges();
        (void)backdrop.CommitSrgbContent();
    }
    void UpdateWindowFences(float y)
    {
        // Cards scale about the bar button, so a moving card can cross a
        // resting gap or rounded corner. Let the visuals own the contours
        // inside the whole viewport until the scale animation settles.
        const bool scaling = panelEffect == animation::Scale && popupMotion.IsAnimating();
        const RECT viewport{0, 0, width, height};
        const int dyTop = static_cast<int>(std::floor(y)), dyBottom = static_cast<int>(std::ceil(y));
        if (Glass() && !resize)
        {
            for (std::size_t i = 0; i < cards.size(); ++i)
            {
                RECT projected = cards[i];
                if (IsRectEmpty(&projected)) continue;
                projected.top += dyTop;
                projected.bottom += dyBottom;
                backdrop.SetPanelTransform(reinterpret_cast<std::uintptr_t>(this) + i,
                    D2D1::Matrix4x4F::Translation(0, y, 0), scaling ? viewport : projected);
            }
        }
        if (scaling)
            SetWindowRgn(window, nullptr, FALSE);
        else
        {
            const OwnedRegion clip(CreateRectRgnIndirect(&viewport));
            ApplyWindowFence(window, MakeWindowFence(y), clip.get());
        }
    }
    void Pose()
    {
        if (composedSlide || composedTransform) return;
        if(!visual||!current||!window)return;const float y=SlideOffset();
        if (!resize) visual->SetOffsetY(y);
        UpdateWindowFences(y);
        PoseInputs();
        if (!resize) composition->Commit();
        if (panelEffect != animation::BarSlide) { AnimatePanelPose(); return; }
        if (Glass()) backdrop.CommitVisualChanges();
        if (!resize)
        {
            backdrop.SetSrgbRootPose(1.f, 0.f, y);
            (void)backdrop.CommitSrgbContent();
        }
    }
    void RestoreSlideOutput()
    {
        if (!backdrop.StopRootTranslationAnimation(0.f, 0.f))
        {
            backdrop.Reset();
            paintDirty = backdropDirty = arrangeAfterMotion = true;
            if (window) InvalidateRect(window, nullptr, FALSE);
        }
        if (visual) visual->SetContent(surface.Get());
    }
    void StopComposedSlide()
    {
        if (composedSlide)
        {
            composedSlide.reset();
            RestoreSlideOutput();
        }
    }

    bool StartComposedSlide()
    {
        if (!surface || !popupMotion.IsAnimating() ||
            !backdrop.HasSrgbContent(reinterpret_cast<std::uintptr_t>(this)))
            return false;
        ComposedSlide motion{popupMotion.RemainingTimeline(), 0, HiddenSlideOffset(),
            MakeWindowFence(0.f), MakeWindowFence(.5f), OwnedRegion(CreateRectRgn(0, 0, width, height)), {}};
        if (!motion.wholePixelFence || !motion.fractionalPixelFence || !motion.viewport) return false;
        const auto& progress = motion.progress;
        const float travel = motion.travel;
        // The same click-through popup presents the scene with glass enabled or
        // disabled. Only the original input window tracks the moving contour.
        const bool glass = Glass();
        if (!backdrop.IsAvailable() && (glass || !backdrop.InitializePopup(window, true, false)))
            return false;
        RECT viewport{};
        if (!GetWindowRect(window, &viewport) || !backdrop.SetPopupWindowPadding({}, viewport)) return false;
        if (!motion.TrackWindowFence(window, travel * (1.f - popupMotion.GetVisual().scale))) return false;
        if (glass)
        {
            for (std::size_t i = 0; i < cards.size(); ++i)
                if (!IsRectEmpty(&cards[i]) && !backdrop.SetPanelTransform(reinterpret_cast<std::uintptr_t>(this) + i,
                        D2D1::Matrix4x4F(), cards[i]))
                    return false;
        }
        // Paint clears this DirectComposition surface before recording the
        // actual scene. Detach it explicitly while its sRGB scene travels.
        if (FAILED(visual->SetContent(nullptr)) || FAILED(composition->Commit()) ||
            !backdrop.StartRootTranslationAnimation(progress, 0.f, travel, 0.f, -travel, glass, true))
        {
            RestoreSlideOutput();
            return false;
        }

        motion.started = static_cast<std::uint64_t>(UiAnimationScheduler::MonotonicMilliseconds());
        popupMotion.RebaseAnimationClock(motion.started);
        composedSlide = std::move(motion);
        animationToken = scheduler->StartAnimation(UiAnimationSurface::Popup, [this](double) {
            if (!composedSlide) return false;
            const auto now = UiAnimationScheduler::MonotonicMilliseconds();
            const double elapsed = now - static_cast<double>(composedSlide->started);
            if (elapsed < composedSlide->progress.durationMilliseconds)
            {
                const auto sample = popup_motion_curve::Evaluate(composedSlide->progress, elapsed / 1000.0);
                const float offset = composedSlide->travel * (1.f - static_cast<float>(sample.position));
                composedSlide->TrackWindowFence(window, offset);
                RefreshMovingTooltip(offset);
                return true;
            }
            FinishComposedMotion();
            return false;
        });
        if (!animationToken) return false;
        // Disabling a focused editor may dispatch a synchronous focus/paint
        // message. Publish ownership of both the visuals and the completion first.
        if (calendarInputs) calendarInputs->Pose(travel * (1.f - popupMotion.GetVisual().scale), false);
        return true;
    }
    void FinishComposedMotion()
    {
        animationToken = 0;
        composedTransform = false;
        if (closing) { FinishClose(); return; }
        if (composedSlide) composedSlide->TrackWindowFence(window, 0.f);
        popupMotion.ShowImmediately();
        StopComposedSlide();
        Pose();
        if (std::exchange(arrangeAfterMotion, false))
        {
            if (!Arrange()) return;
        }
        else RefreshPointer(false);
        if (paintDirty) Paint();
        if (accessibility) accessibility->RefreshEvents();
    }

    bool StartComposedTransform()
    {
        if (!popupMotion.IsAnimating()) return false;
        const auto track = popupMotion.RemainingTrack();
        const POINT anchor = PanelAnchor();
        const auto key = reinterpret_cast<std::uintptr_t>(this);
        const auto start = [&](std::uintptr_t glassKey, std::uintptr_t contentKey) {
            return backdrop.StartVisualTransformAnimation(track.from.scale, track.toScale,
                track.from.opacity, track.toOpacity, static_cast<float>(anchor.x), static_cast<float>(anchor.y),
                track.duration, track.startSlope, track.Spring(), nullptr, glassKey, contentKey, true);
        };
        if (!start(0, key)) return false;
        if (Glass())
            for (std::size_t i = 0; i < cards.size(); ++i)
                if (!IsRectEmpty(&cards[i]) && !start(key + i, 0)) return false;
        if (!backdrop.CommitSrgbContent()) return false;
        performance::Value("system.panel", "motion.duration_ms", {}, track.duration);
        popupMotion.RebaseAnimationClock(static_cast<std::uint64_t>(UiAnimationScheduler::MonotonicMilliseconds()));
        animationToken = scheduler->ScheduleOnce(track.duration + 2, [this](UiScheduleToken token) {
            if (composedTransform && token == animationToken) FinishComposedMotion();
        });
        if (!animationToken) return false;
        composedTransform = true;
        PoseInputs();
        return true;
    }

    void Animate(bool opening)
    {
        if(!opening&&(closing||transition.Releasing()))return;
        // Mark the close before notifications, capture release or menu
        // dismissal can dispatch another status-bar click.
        if (!opening)
        {
            const bool releasePrivate = private_pointer::Active() && private_pointer::Capture() == window;
            closing = true;
            if (releasePrivate) private_pointer::ReleasePointerCapture();
            ResetTrayClicks();
            StopResize();
            ClearTrayPreviewFocus();
            if (!tooltip.Visible()) ClearPointerHover();
            trayHoverPopup.Reset();
        }
        if(!opening)ReportTrayState(nullptr);
        if(!opening&&model){model->CancelControlInput();if(calendarInputs)calendarInputs->Sync(InputFields(),current->appearance,static_cast<UINT>(std::lround(scale*96)));}
        if(!opening){KillTimer(window,kTrayMenuTimer);EndDragFeedback();dropIndicator.reset();trayPanelPress.reset();middleTrayPress.reset();lastMiddleTray.reset();if(GetCapture()==window)ReleaseCapture();}
        if(!opening&&modal){if(model)model->Close();CancelPrompt();}
        if(scheduler)scheduler->Cancel(animationToken);animationToken=0;
        composedTransform = false;
        const auto effect = animation::RuntimeBarPopupEffect();
        if(!scheduler||effect==animation::NoEffect){if(opening){popupMotion.ShowImmediately();StopComposedSlide();Pose();}else FinishClose();return;}
        if (!popupMotion.IsAnimating()) panelEffect = effect;
        ConfigureMotion();
        const auto now = static_cast<std::uint64_t>(UiAnimationScheduler::MonotonicMilliseconds());
        if (opening) { popupMotion.ResetHidden(); popupMotion.Open(now); }
        else { input.Cancel(); popupMotion.Close(now); }
        const bool sliding = panelEffect == animation::BarSlide;
        // The previous opening can have left a translated input region even
        // when the new panel reuses exactly the same HWND dimensions.
        if (!sliding && opening) Pose();
        else if (!opening && panelEffect == animation::Scale) UpdateWindowFences(0.f);
        const bool composed = sliding ? StartComposedSlide() : StartComposedTransform();
        performance::Value("system.panel", sliding ? "slide.composed" :
            panelEffect == animation::Fade ? "fade.composed" : "scale.composed", {}, composed ? 1 : 0);
        if (composed) return;
        StopComposedSlide();
        Pose();
        animationToken = scheduler->StartAnimation(UiAnimationSurface::Popup, [this](double time) {
            popupMotion.Advance(static_cast<std::uint64_t>(time));
            if (panelEffect == animation::BarSlide ||
                (panelEffect == animation::Scale && !closing && !popupMotion.IsAnimating()))
                Pose();
            else AnimatePanelPose();
            if (popupMotion.IsAnimating())
            {
                RefreshMovingTooltip(SlideOffset());
                return true;
            }
            animationToken = 0;
            if (popupMotion.IsHidden()) FinishClose();
            else
            {
                RefreshPointer();
                if (accessibility) accessibility->RefreshEvents();
            }
            return false;
        });
        if (!animationToken)
        {
            if (opening) { popupMotion.ShowImmediately(); Pose(); }
            else FinishClose();
        }
    }
    void CloseOnEscape()
    {
        transition.Cancel();
        afterClose = current ? std::move(current->keyboardFocusReturn) : std::function<void()>{};
        afterCloseOwner = current ? current->owner : nullptr;
        Animate(false);
    }
    void CancelPrompt(){if(menuOpen)modern_menu::DismissActive();}
    void PostPendingOpen()
    {
        if(!destroying&&!showing&&!modal&&!transition.Releasing()&&(transition.Pending()||afterClose))
            PostMessageW(window,kOpenPending,++closeGeneration,0);
    }
    void FinishClose(){HideNow();PostPendingOpen();}
    void HideNow()
    {
        auto release=transition.BeginRelease();if(!release)return;
        const bool releasePrivate = private_pointer::Active() && private_pointer::Capture() == window;
        showing=false;closing=true;
        if (releasePrivate) private_pointer::ReleasePointerCapture();
        StopResize();
        ClearTrayPreviewFocus();
        ClearPointerHover();
        trayHoverPopup.Reset();
        // Detach the old model/request before callbacks. Reentrant requests
        // stay queued until this guard ends and cannot be cleared below.
        auto oldModel=std::move(model);auto oldRequest=std::move(current);current.reset();
        if(oldRequest&&oldRequest->tray&&oldRequest->action==StatusBarAction::Tray)oldRequest->tray->UnsubscribeChanges(window);
        ReportTrayState(nullptr);
        EndDragFeedback();dropIndicator.reset();
        trayPanelPress.reset();committingTrayDrop=false;
        middleTrayPress.reset();lastMiddleTray.reset();
        touchContact.Reset();
        ResetTrayClicks();
        if(scheduler)scheduler->Cancel(animationToken);animationToken=0;input.Cancel();scrollbarDragging=false;if(GetCapture()==window)ReleaseCapture();
        if(calendarInputs)calendarInputs->Clear();if(oldModel)oldModel->Close();CancelPrompt();
        if(window)
        {
            KillTimer(window,1);KillTimer(window,kTrayMenuTimer);
            const diagnostics::window_order::LayerChange layerTrace(
                L"panel-hide",window,nullptr,backdrop.PopupBackdropWindow());
            backdrop.HidePopupWindowPair(window);backdrop.SetPopupTopmost(false);ShowWindow(window,SW_HIDE);
        }
        // Retire the hidden scene before returning a translated root to its
        // resting position. The next successful publication restores opacity.
        const auto key = reinterpret_cast<std::uintptr_t>(this);
        backdrop.SetSrgbContentPose(key, {}, 1.f, 0.f);
        if (panelEffect != animation::BarSlide && oldRequest)
            for (std::size_t i = 0; i < cards.size(); ++i)
                backdrop.SetPopupPanelTransform(key + i, 1.f, 1.f, {}, false);
        composedTransform = false;
        StopComposedSlide();
        (void)backdrop.CommitSrgbContent();
        arrangeAfterMotion = false;
        if(oldRequest&&oldRequest->tray&&oldModel){oldRequest->tray->CancelFocusReturn(oldRequest->owner);for(const auto& n:oldModel->View().nodes)if(n.id.starts_with("tray:"))oldRequest->tray->SetGeometry(n.id.substr(5),{});}
        oldModel.reset();oldRequest.reset();context.Reset();popupMotion.ResetHidden();closing=false;if(accessibility)accessibility->RefreshEvents();
    }
    void Queue(Request request)
    {
        if(destroying)return;
        updatedAppearance.reset();
        afterClose={};
        const auto next=transition.Queue(std::move(request),current,showing,closing||modal);
        if(next==SystemPanelTransition<Request>::Action::Open)
        {++closeGeneration;if(auto ready=transition.Take())Open(std::move(*ready));}
        else if(next==SystemPanelTransition<Request>::Action::Close&&(showing||modal))Animate(false);
    }
    void ArmContext(const std::string& key)
    {
        ClearPointerHover();context.Reset();trayLayerTraceStarted=GetTickCount();trayLayerTraceLast=0;trayLayerTraceCount=0;
        if(current&&current->tray)for(const auto& i:current->tray->Current().icons)if(i.key==key)
        {context.Arm(reinterpret_cast<HWND>(i.identity.window),i.identity.process,window,current->owner);if(context.process)SetTimer(window,kTrayMenuTimer,50,nullptr);break;}
    }
    void SyncTrayMenuLayer()
    {
        RECT panelBounds{};GetWindowRect(window,&panelBounds);
        const auto placement=context.LayerPlacement(panelBounds);
        const HWND above=placement.above;
        const DWORD now=GetTickCount();
        const bool trace=diagnostics::IsLogEnabled(DiagnosticLogModule::System)&&context.process&&trayLayerTraceCount<12&&
            (!trayLayerTraceCount||static_cast<DWORD>(now-trayLayerTraceLast)>=1000);
        struct NativeSurvey {RECT panel{};DWORD process=0;HWND owner=nullptr,overlap=nullptr,overlapOwner=nullptr;unsigned visible=0,intersecting=0,related=0;} survey;
        GUITHREADINFO gui{sizeof(gui)};
        BOOL haveGui=FALSE;
        HWND foreground=nullptr;
        DWORD foregroundProcess=0;
        DWORD foregroundThread=0;
        bool panelTopmostBefore=false,menuAboveBefore=false;
        if(trace)
        {
            ++trayLayerTraceCount;trayLayerTraceLast=now;
            GetWindowRect(window,&survey.panel);survey.process=context.process;survey.owner=context.menuOwner;
            const DWORD thread=context.menuThread?context.menuThread:context.targetThread;
            if(thread)
            {
                haveGui=GetGUIThreadInfo(thread,&gui);
                EnumThreadWindows(thread,[](HWND candidate,LPARAM parameter)->BOOL
                {
                    auto& state=*reinterpret_cast<NativeSurvey*>(parameter);
                    DWORD process=0;GetWindowThreadProcessId(candidate,&process);
                    if(process!=state.process||!IsWindowVisible(candidate))return TRUE;
                    wchar_t name[64]{};GetClassNameW(candidate,name,static_cast<int>(std::size(name)));
                    if(wcscmp(name,L"#32768")!=0)return TRUE;
                    ++state.visible;
                    RECT bounds{},intersection{};
                    if(!GetWindowRect(candidate,&bounds)||!IntersectRect(&intersection,&bounds,&state.panel))return TRUE;
                    ++state.intersecting;
                    const HWND owner=GetWindow(candidate,GW_OWNER);
                    if(owner&&state.owner&&GetAncestor(owner,GA_ROOTOWNER)==GetAncestor(state.owner,GA_ROOTOWNER))++state.related;
                    if(!state.overlap){state.overlap=candidate;state.overlapOwner=owner;}
                    return TRUE;
                },reinterpret_cast<LPARAM>(&survey));
            }
            foreground=GetForegroundWindow();foregroundThread=GetWindowThreadProcessId(foreground,&foregroundProcess);
            panelTopmostBefore=(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;
            menuAboveBefore=popup_window_pair_z_order::IsAbove(above,window);
        }
        // Move only our own pair. A non-topmost custom menu otherwise remains
        // covered by the overflow panel even after its focus is retained. A
        // confirmed native menu can also outlive the short SHOW-event hook.
        const bool topmost=placement.preserveOrder?(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0:
            !above;
        bool positioned=false;
        if(placement.preserveOrder)backdrop.Reattach(window);
        else if(above)positioned=PlaceSystemPanelBelowTrayMenu(backdrop,window,above);
        else positioned=backdrop.SetPopupWindowPairZOrder(window,HWND_TOPMOST,true);
        if(trace)
        {
            const bool menuAboveAfter=popup_window_pair_z_order::IsAbove(above,window);
            wchar_t message[1024]{};
            swprintf_s(message,L"[TrayMenuLayer] age=%lu pid=%lu target=%p targetThread=%lu menuThread=%lu menuOwner=%p observed=%u foreground=%p/%lu/%lu gui=%u/0x%lX/%p native=%u/%u/%u sample=%p/%p anchor=%p/%u panelTop=%u/%u menuAbove=%u/%u requestedTop=%u positioned=%u preserveOrder=%u sampleEx=0x%llX",
                static_cast<DWORD>(now-trayLayerTraceStarted),context.process,context.target,context.targetThread,
                context.menuThread,context.menuOwner,context.tracker.ObservedMenu()?1u:0u,
                foreground,foregroundProcess,foregroundThread,haveGui?1u:0u,gui.flags,gui.hwndMenuOwner,
                survey.visible,survey.intersecting,survey.related,survey.overlap,survey.overlapOwner,
                above,placement.source,panelTopmostBefore?1u:0u,
                (GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST)?1u:0u,
                menuAboveBefore?1u:0u,menuAboveAfter?1u:0u,topmost?1u:0u,positioned?1u:0u,placement.preserveOrder?1u:0u,
                static_cast<unsigned long long>(survey.overlap?GetWindowLongPtrW(survey.overlap,GWL_EXSTYLE):0));
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message,DiagnosticLogLevel::Info);
        }
    }
    bool RetainTrayMenu(HWND foreground)
    {
        if(!current||!current->tray)return false;
        const bool wasObserved=context.tracker.ObservedMenu(),wasArmed=context.process!=0;
        const bool retained=context.Active(foreground,current->tray->MenuPopups(context.target));
        if(retained)SyncTrayMenuLayer();
        if(!wasObserved&&context.tracker.ObservedMenu())WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"Tray overflow retained for the gesture's observed menu",DiagnosticLogLevel::Debug);
        if(wasArmed&&!retained)
        {
            wchar_t message[192]{};
            swprintf_s(message,L"[TrayMenuLayer] retention ended age=%lu observed=%u foreground=%p",
                static_cast<DWORD>(GetTickCount()-trayLayerTraceStarted),wasObserved?1u:0u,foreground);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, message,DiagnosticLogLevel::Info);
        }
        if(!context.process||context.tracker.ObservedMenu())KillTimer(window,kTrayMenuTimer);
        return retained;
    }
    void ControlKey(const std::string& id,UINT key,bool shift)
    {
        if(!showing||closing||modal||popupMotion.IsAnimating()||!model)return;
        StopPointerHover();input.Focus(id,true);
        if(key==VK_ESCAPE)model->ControlBack();
        else if(key==VK_TAB)model->HandleKey(input,key,shift);
        else if(key==VK_RETURN&&id.starts_with("control.password:"))
        {
            const auto life=lifetime;
            Result({ui::InputResult::Kind::Invoke,"control.confirm"},POINT{},true);
            if(life->alive&&accessibility)accessibility->RefreshEvents();
            return;
        }
        else if(key==VK_RETURN){input.Focus("control.cancel",true);model->Reveal("control.cancel");}
        if(ApplyDismissRequest(key==VK_ESCAPE)||!Arrange())return;if(!calendarInputs||!calendarInputs->Focus(input.Focused(),true))SetFocus(window);
        Paint();if(accessibility)accessibility->RefreshEvents();
    }
    void FocusControlPage(bool keyboard)
    {
        if(!model)return;const auto id=model->ControlFocusTarget();if(id.empty())return;
        if(model->Reveal(id)&&!Arrange())return;input.Focus(id,keyboard);
        if(!calendarInputs||!calendarInputs->Focus(id,keyboard))SetFocus(window);
    }
    void CalendarKey(const std::string& id,UINT key,bool shift,bool control)
    {
        (void)control;
        if(!showing||closing||modal||popupMotion.IsAnimating()||!model||!model->CalendarEditing())return;
        StopPointerHover();const auto life=lifetime;auto active=model;input.Focus(id,true);
        if(key==VK_ESCAPE)active->CalendarBack();
        else if(key==VK_RETURN)active->Invoke(active->View().Find("calendar.edit.confirmDelete")?"calendar.edit.cancelDelete":"calendar.edit.save");
        else if(key==VK_TAB)active->HandleKey(input,key,shift);
        if(!life->alive||!model)return;
        if(!Arrange())return;
        const bool failed=key==VK_RETURN&&model->View().Find("calendar.edit.error")!=nullptr;
        if(failed&&model->Reveal("calendar.edit.error")&&!Arrange())return;
        if(failed||!calendarInputs||!calendarInputs->Focus(input.Focused(),true))SetFocus(window);
        Paint();if(accessibility)accessibility->RefreshEvents();
    }
    void PowerMenu()
    {
        if(!model||!current||!showing||closing||modal)return;
        FinishResize();
        const auto* node=model->View().Find("power.more");if(!node)return;
        const auto anchor = ScreenBounds(*node);
        if (IsRectEmpty(&anchor)) return;
        std::vector<modern_menu::Item> items;
        for(std::size_t index=0;index<SystemPowerActions.size();++index)
        {
            const auto& action=SystemPowerActions[index];modern_menu::Item item;
            item.command=static_cast<UINT>(index+1);item.label=_LW(action.label);item.glyph=action.glyph;
            item.enabled=std::string_view(action.id)!="hibernate"||IsPwrHibernateAllowed()!=FALSE;items.push_back(std::move(item));
        }
        modern_menu::Options options;options.owner=window;options.topmost=true;options.dpi=static_cast<UINT>(scale*96);
        options.appearance=static_cast<modern_menu::Appearance>(std::clamp(current->appearance.contextMenuStyle,0,modern_menu::kMaximumAppearance));
        options.lightTheme=modern_menu::appearance_rules::IsLightThemeForCurrentWindows(options.appearance);
        options.anchor={anchor.left,anchor.top};options.anchorRect=anchor;options.rootPlacement=modern_menu::RootPlacement::AboveAnchorRect;
        const auto life=lifetime;auto active=model;StopPointerHover();input.Cancel();modal=menuOpen=true;
        modern_menu::Result result;
        try{result=modern_menu::Show(items,options);}catch(...){if(life->alive)modal=menuOpen=false;throw;}
        if(!life->alive)return;modal=menuOpen=false;PostPendingOpen();
        if(!current||!model||model!=active||!showing||closing)return;
        if(result.reason==modern_menu::ExitReason::ExternalActivation){Animate(false);return;}
        if(result.command<1||result.command>SystemPowerActions.size())return;
        const auto& action=SystemPowerActions[result.command-1];
        if(std::string_view(action.id)=="lock")
        {system_control::Request request;request.name=action.task;if(current->data)current->data->Controls()->Start("statusBarVolume",std::move(request));}
        else if(active->BeginPowerConfirmation(action.task,true))
        {Arrange();FocusControlPage(false);Paint();}
    }
    void CalendarContext(const std::string& id,POINT anchor)
    {
        if(!model||!current||!calendarMenuHandler||model->CalendarEditing()||!model->View().Find(id))return;
        const bool subscription=model->CalendarCanRefreshSubscription(id);
        if(!subscription&&!id.starts_with("event:"))return;
        const auto life=lifetime;auto active=model;
        const auto kind=subscription?(model->CalendarSubscriptionManagementUrl(id).empty()?
            CalendarMenuKind::Subscription:CalendarMenuKind::ManagedSubscription):
            model->CalendarEventIsSeries(id)?(model->CanConvertCalendarEvent(id)?
                CalendarMenuKind::ConvertibleSeries:CalendarMenuKind::Series):
            model->CanLinkCalendarEvent(id)?CalendarMenuKind::BindableCloud:
            model->CanConvertCalendarEvent(id)?CalendarMenuKind::Convertible:CalendarMenuKind::Local;
        StopPointerHover();input.Cancel();modal=menuOpen=true;
        UINT command=0;
        try{command=calendarMenuHandler(anchor,window,kind);}
        catch(...){if(life->alive)modal=menuOpen=false;throw;}
        if(!life->alive)return;
        modal=menuOpen=false;
        PostPendingOpen();
        if(!current||!model)return;
        if(!command&&GetForegroundWindow()!=window&&GetForegroundWindow()!=current->owner)
        {transition.Cancel();afterClose={};if(showing&&!closing)Animate(false);return;}
        if(!showing||closing||model!=active)return;
        if(subscription)
        {
            if(kind==CalendarMenuKind::ManagedSubscription&&command==2)
            {
                const auto url=active->CalendarSubscriptionManagementUrl(id);
                if(!url.empty())ShellExecuteW(window,L"open",url.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
                return;
            }
            if(command!=1)return;
            active->RefreshCalendarSubscription(id);
        }
        else
        {
            if(command==5&&(kind==CalendarMenuKind::Convertible||kind==CalendarMenuKind::ConvertibleSeries))
                active->ConvertCalendarEvent(id);
            else if(command==6&&kind==CalendarMenuKind::BindableCloud)active->LinkCalendarEvent(id);
            else
            {
                if(command<1||command>4)return;
                active->CalendarEventCommand(id,command==2||command==4,command>=3);
            }
        }
        if(!life->alive||!model||model!=active)return;
        if(Arrange()){FocusCalendarPage(false);Paint();}
    }
    void CalendarChoice(const std::string& id,bool keyboard)
    {
        if(!model||!current||!calendarChoiceMenuHandler||!model->CalendarEditing())return;
        const auto* node=model->View().Find(id);
        const auto choices=model->CalendarChoices(id);
        if(!node||!node->enabled||choices.empty())return;
        const auto bounds=model->View().VisibleBounds(*node);
        POINT anchor{static_cast<LONG>(bounds.left*scale)+kSurfacePadding,static_cast<LONG>(bounds.bottom*scale)+kSurfacePadding};
        ClientToScreen(window,&anchor);
        std::vector<std::wstring> labels;labels.reserve(choices.size());
        std::size_t selected=0;
        for(std::size_t index=0;index<choices.size();++index)
        {
            labels.push_back(choices[index].label);
            if(choices[index].selected)selected=index;
        }
        const auto life=lifetime;auto active=model;
        StopPointerHover();input.Cancel();modal=menuOpen=true;
        UINT command=0;
        try{command=calendarChoiceMenuHandler(anchor,window,labels,selected);}
        catch(...){if(life->alive)modal=menuOpen=false;throw;}
        if(!life->alive)return;
        modal=menuOpen=false;
        PostPendingOpen();
        if(!current||!model)return;
        if(!command&&GetForegroundWindow()!=window&&GetForegroundWindow()!=current->owner)
        {transition.Cancel();afterClose={};if(showing&&!closing)Animate(false);return;}
        if(showing&&!closing&&model==active&&command>=1&&command<=choices.size())
        {
            active->SelectCalendarChoice(id,command-1);
            if(Arrange())
            {
                input.Focus(id,keyboard);
                if(!calendarInputs||!calendarInputs->Focus(id,keyboard))SetFocus(window);
                Paint();
                if(accessibility)accessibility->RefreshEvents();
            }
        }
    }
    void FocusCalendarPage(bool keyboard)
    {
        if(!model)return;
        auto id=model->CalendarFocusTarget();
        if(id.empty())return;
        if(!model->View().Find(id)){if(!model->CalendarEditing())return;id="picker.confirm";}
        if(model->Reveal(id)&&!Arrange())return;input.Focus(id,keyboard);
        if(private_pointer::Active())return;
        if(!calendarInputs||!calendarInputs->Focus(id,keyboard))SetFocus(window);
    }
    void TrayPanelContext(int panelId, POINT screen)
    {
        const auto horizontal = model->TrayPanelHorizontal(panelId);
        if (!horizontal || !trayPanelMenuHandler) return;
        const auto life = lifetime;
        const auto active = model;
        StopPointerHover();
        input.Cancel();
        modal = menuOpen = true;
        UINT command = 0;
        try { command = trayPanelMenuHandler(screen, window, *horizontal, panelId != 0); }
        catch (...) { if (life->alive) modal = menuOpen = false; throw; }
        if (!life->alive) return;
        modal = menuOpen = false;
        PostPendingOpen();
        if (!current || model != active || !showing || closing) return;
        if (!command && GetForegroundWindow() != window && GetForegroundWindow() != current->owner)
        {
            transition.Cancel(); afterClose = {}; Animate(false);
            return;
        }
        const bool panelUpdated = command == 3 ? active->RemoveTrayPanel(panelId) :
            (command == 1 || command == 2) && active->SetTrayPanelHorizontal(panelId, command == 2);
        if (panelUpdated && life->alive && model == active && Arrange())
            Paint();
    }
    void TrayMiddleMouse(UINT message,POINT point)
    {
        const auto life=lifetime;
        const auto activeModel=model;
        const bool release=message==WM_MBUTTONUP;
        if(!current||!current->tray||(!release&&(scrollbarDragging||!input.Pressed().empty())))return;
        std::optional<tray::Identity> pressed;
        if(release)
        {
            pressed=std::exchange(middleTrayPress,{});
            if(!pressed)return;
            if(GetCapture()==window)ReleaseCapture();
            if(!life->alive||!current||model!=activeModel||closing||modal)return;
        }
        const auto* node=model->View().Hit(ModelPoint(point.x,point.y));
        if(!node||!node->id.starts_with("tray:")){lastMiddleTray.reset();return;}
        const auto key=node->id.substr(5);
        const auto service=current->tray;
        const auto snapshot=service->Current();
        const auto found=std::find_if(snapshot.icons.begin(),snapshot.icons.end(),[&](const auto& icon){return icon.key==key;});
        if(found==snapshot.icons.end()||(release&&!tray::SameFocusIdentity(*pressed,found->identity)))
        {lastMiddleTray.reset();return;}
        const auto identity=found->identity;
        const auto action=release?tray::Activation::MiddleUp:
            message==WM_MBUTTONDBLCLK&&lastMiddleTray&&tray::SameFocusIdentity(*lastMiddleTray,identity)?
                tray::Activation::MiddleDoubleClick:tray::Activation::MiddleDown;
        if(release)lastMiddleTray=identity;
        else
        {
            middleTrayPress=identity;
            service->CancelFocusReturn();
            const bool focusChanged=input.PointerInput();
            SetCapture(window);SetFocus(window);
            if(!life->alive||!current||model!=activeModel||closing||modal||!middleTrayPress)return;
            if(focusChanged)Paint();
        }
        if(!life->alive||!current||model!=activeModel||closing||modal)return;
        const auto source=window,bar=current->owner;
        PublishGeometry();ArmContext(key);ClientToScreen(source,&point);
        const bool accepted=service->Activate(key,action,point,
            {bar,source,current->monitorLayout.position==DockPosition::Bottom},{},identity);
        if(life->alive&&!accepted)context.Reset();
    }
    void ResetTrayClicks()
    {
        lastLeftTray.clear();
        trayDoublePress = false;
        trayTaps.Reset();
    }
    void RouteTouchTap(POINT origin, POINT screen, bool held)
    {
        const auto id = std::exchange(touchTray, {});
        if (held || id.empty())
        {
            trayTaps.Reset();
            touch_input::RouteClick(window, origin, held);
            return;
        }
        POINT start = origin;
        ScreenToClient(window, &start);
        ScreenToClient(window, &screen);
        const auto* node = model->View().Hit(ModelPoint(start.x, start.y));
        if (!node || node->id != id || node != model->View().Hit(ModelPoint(screen.x, screen.y)))
        {
            trayTaps.Reset();
            return;
        }
        if (lastLeftTray != id) trayTaps.Reset();
        if (trayTaps.Complete(window)) touch_input::RouteDoubleClick(window, origin);
        else touch_input::RouteClick(window, origin, false);
    }
    void Result(ui::InputResult result,POINT screen,bool keyboard=false,bool doubleClick=false)
    {
        if(result.kind==ui::InputResult::Kind::None||!model||!current||modal||closing)return;
        if (private_pointer::IsDispatchingVirtualInput())
        {
            const bool invoke = result.kind == ui::InputResult::Kind::Invoke;
            const bool profile = InputMethodReady() && invoke && result.id.starts_with("input.profile:");
            const bool calendarAction = CalendarReady() && ((invoke && CalendarClick(result.id)) ||
                (result.kind == ui::InputResult::Kind::Context && result.id.starts_with("event:")));
            if (!profile && !calendarAction) return;
        }
        if(result.id.starts_with("tray:")&&current->tray)
        {
            const auto key=result.id.substr(5);if(result.kind==ui::InputResult::Kind::Drag){POINT local=screen;ScreenToClient(window,&local);const auto life=lifetime;auto activeModel=model;const bool dropped=activeModel->Drop(key,ModelPoint(local.x,local.y));if(!life->alive)return;if(!dropped&&model==activeModel&&dropOutside){const auto drop=dropOutside;drop(key,screen);}if(life->alive){Arrange();Paint();}return;}
            const auto life=lifetime;auto service=current->tray;const auto source=window,bar=current->owner;
            PublishGeometry();
            ArmContext(key);
            bool accepted=false;
            const tray::FocusOrigin origin{bar,source,current->monitorLayout.position==DockPosition::Bottom};
            if(keyboard)accepted=service->Activate(key,result.kind==ui::InputResult::Kind::Context?tray::Activation::ContextKeyboard:tray::Activation::Keyboard,screen,origin);
            else
            {
                // Dispatch the completed pair together: a double-click can
                // hand foreground ownership to the application immediately.
                const bool right = result.kind == ui::InputResult::Kind::Context;
                const auto press = right ? tray::Activation::RightDown :
                    doubleClick ? tray::Activation::DoubleClick : tray::Activation::LeftDown;
                const bool down = service->Activate(key, press, screen, origin);
                accepted = service->Activate(key, right ? tray::Activation::RightUp : tray::Activation::LeftUp, screen, origin) || down;
            }
            if(life->alive&&!accepted)context.Reset();return;
        }
        if(result.kind==ui::InputResult::Kind::Context){CalendarContext(result.id,screen);return;}
        if(result.kind==ui::InputResult::Kind::Invoke&&current->action==StatusBarAction::Calendar&&
            !model->CalendarChoices(result.id).empty())
        {CalendarChoice(result.id,keyboard);return;}
        if(calendarInputs&&calendarInputs->Focus(result.id,keyboard)){input.Focus(result.id,keyboard);Paint();return;}
        const auto life=lifetime;auto activeModel=model;const auto calendarFocus=activeModel->CalendarFocusTarget();const auto controlFocus=activeModel->ControlFocusTarget();
        activeModel->Invoke(result.id,result.kind==ui::InputResult::Kind::Value?std::optional(result.value):std::nullopt);
        if(!life->alive||!model||ApplyDismissRequest()||!Arrange())return;
        if(calendarFocus!=model->CalendarFocusTarget()||result.id.starts_with("picker.hour:")||result.id.starts_with("picker.minute:"))FocusCalendarPage(keyboard);
        if(!model||closing)return;
        if(controlFocus!=model->ControlFocusTarget()){if(model->ControlFocusTarget().empty())SetFocus(window);else FocusControlPage(keyboard);}
        if(!model||closing)return;
        if(model->View().Find("calendar.edit.error")&&model->Reveal("calendar.edit.error")&&!Arrange())return;
        if(model->View().Find("control.error")&&model->Reveal("control.error")&&!Arrange())return;
        Paint();
    }
    static LRESULT CALLBACK Procedure(HWND w,UINT m,WPARAM wp,LPARAM lp)
    {
        auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(w,GWLP_USERDATA));if(m==WM_NCCREATE){self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);self->window=w;SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self)return DefWindowProcW(w,m,wp,lp);
        if (!private_pointer::MessageAllowed(w, m, wp, lp)) return 0;
        const auto life=self->lifetime;
        try
        {
            if(m==WM_WINDOWPOSCHANGED&&lp)
                MaintainSystemPanelBackdropPlacement(self->backdrop,w,self->showing&&(self->Glass()||self->composedSlide));
            if(m==kPointerChanged){self->pointerRefreshPending=false;self->RefreshPointer();return 0;}
            if (m == WM_NCDESTROY) self->calendarRefreshPending = false;
            if (m == kCalendarChanged)
            {
                self->calendarRefreshPending = false;
                if (self->model && self->showing && !self->closing && !self->modal &&
                    self->current && self->current->action == StatusBarAction::Calendar &&
                    self->input.Pressed().empty() && !self->scrollbarDragging)
                {
                    self->Arrange();
                    if (self->paintDirty) self->Paint();
                }
                return 0;
            }
            if (m == tray::HoverPopupChangedMessage())
            {
                self->RefreshPointer();
                return 0;
            }
            if(m==kPowerMenu){self->PowerMenu();return 0;}
            if (m == kTrayDropFinished)
            {
                if (wp == self->closeGeneration && self->showing && !self->closing &&
                    self->current && self->current->action == StatusBarAction::Tray)
                {
                    if (!GetCapture()) SetForegroundWindow(w);
                    if (GetForegroundWindow() == w) SetFocus(w);
                    else self->Animate(false);
                }
                return 0;
            }
            if(m==kFormInputChanged)
            {
                self->controlInputRefreshPending=false;
                if(self->showing&&!self->closing&&!self->modal&&self->model){self->Arrange();self->Paint();if(self->accessibility)self->accessibility->RefreshEvents();}
                return 0;
            }
            if(m==kOpenPending)
            {
                if(wp!=self->closeGeneration||self->showing||self->modal||self->transition.Releasing())return 0;
                if(auto next=self->transition.Take())self->Open(std::move(*next));
                else if(auto fn=std::move(self->afterClose)){self->afterClose={};fn();}
                return 0;
            }
            if(m==WM_ERASEBKGND)return 1;
            if((m==WM_CTLCOLOREDIT||m==WM_CTLCOLORSTATIC)&&self->calendarInputs)
                if(const auto brush=self->calendarInputs->ControlColor(reinterpret_cast<HWND>(lp),reinterpret_cast<HDC>(wp)))return reinterpret_cast<LRESULT>(brush);
            if(m==WM_COMMAND&&self->calendarInputs&&self->calendarInputs->HandleCommand(wp,lp))return 0;
            if(m==WM_NCHITTEST&&self->current)
            {
                POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ScreenToClient(w,&point);
                return self->ContainsClientPoint(point)?HTCLIENT:HTTRANSPARENT;
            }
            if(m==WM_GETOBJECT&&self->accessibility){LRESULT result=0;if(self->accessibility->TryHandleGetObject(w,wp,lp,result))return result;}
            if(m==WM_PAINT){PAINTSTRUCT p{};BeginPaint(w,&p);self->Paint();EndPaint(w,&p);return 0;}
            if(m==WM_CLOSE){self->transition.Cancel();self->afterClose={};self->Animate(false);return 0;}
            if(m==WM_DPICHANGED&&!self->transition.ShouldDismissForDpiChange())return 0;
            if(m==WM_DPICHANGED||m==WM_DISPLAYCHANGE){self->transition.Cancel();self->afterClose={};++self->closeGeneration;self->HideNow();return 0;}
            if(m==WM_ACTIVATE&&LOWORD(wp)==WA_INACTIVE&&!self->modal&&self->closing&&self->current&&
                self->transition.ShouldCancelOnDeactivation(self->current->owner,reinterpret_cast<HWND>(lp))&&
                (!self->afterClose||self->afterCloseOwner!=reinterpret_cast<HWND>(lp)))
            {self->transition.Cancel();self->afterClose={};++self->closeGeneration;}
            if (m == WM_ACTIVATE && self->showing && !self->closing)
            {
                if (LOWORD(wp) != WA_INACTIVE)
                    self->ClearTrayPreviewFocus();
                else if (!self->modal)
                {
                    const HWND activated = reinterpret_cast<HWND>(lp);
                    const HWND next = activated ? activated : GetForegroundWindow();
                    // Cross-thread activation can arrive before the foreground HWND updates.
                    if (!self->RetainTrayMenu(activated) && !self->RetainTrayPreview(next) &&
                        ((next && next != w) || !self->RetainTrayPreviewAtPointer()))
                        self->Animate(false);
                }
            }
            if(m==tray::ChangeMessage())
            {
                if(self->current&&self->current->tray&&self->current->tray->AcknowledgeChange(w,static_cast<std::uint64_t>(wp))&&
                    self->model&&self->showing&&!self->closing&&!self->modal&&self->current->action==StatusBarAction::Tray)
                {self->Arrange();if(self->paintDirty)self->Paint();}
                return 0;
            }
            if(!self->model||self->closing||self->modal)return DefWindowProcW(w,m,wp,lp);
            if (m == WM_TIMER && wp == kTrayPreviewFocusTimer)
            {
                self->ObserveTrayPreviewFocus();
                return 0;
            }
            if(m==WM_THEMECHANGED||m==WM_SETTINGCHANGE){self->paintDirty=true;self->Arrange();self->Paint();return 0;}
            if(m==WM_TIMER&&(wp==1||wp==kTrayMenuTimer))
            {
                if(self->context.process&&!self->modal)
                {
                    const auto foreground=GetForegroundWindow();
                    if (!self->RetainTrayMenu(foreground) && !self->RetainTrayPreview(foreground))
                    {
                        self->Animate(false);
                        return 0;
                    }
                }
                else if(wp==kTrayMenuTimer)KillTimer(w,kTrayMenuTimer);
                if(wp==kTrayMenuTimer)return 0;
                if (self->current->trayDragCapture && private_pointer::Capture() != self->current->trayDragCapture)
                { self->Animate(false); return 0; }
                if (self->current->action == StatusBarAction::InputMethodPanel)
                {
                    if (self->input.Pressed().empty() && !self->scrollbarDragging && !self->resize &&
                        self->model->RefreshInputMethodSelection())
                    {
                        self->input.Sync(self->model->View());
                        self->Paint(false, true);
                        if (self->accessibility) self->accessibility->RefreshEvents();
                    }
                    return 0;
                }
                if(self->input.Pressed().empty()&&!self->scrollbarDragging&&!self->modal){self->Arrange();if(self->paintDirty)self->Paint();}
                return 0;
            }
            // Keep input and accessibility gated until the presentation settles.
            const bool touched = touch_input::Observe(m, wp);
            if (touched && (m == WM_POINTERDOWN || m == WM_LBUTTONDOWN || m == WM_LBUTTONUP ||
                m == WM_POINTERCAPTURECHANGED))
            {
                self->ClearPointerHover();
                self->Paint();
            }
            if(self->popupMotion.IsAnimating()&&((m>=WM_MOUSEFIRST&&m<=WM_MOUSELAST)||m==WM_KEYDOWN))return 0;
            // A press must begin on the committed layout. Keep keyboard input
            // available so Escape, quick navigation and native editing can retarget it.
            if (self->resize && ((m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || touch_input::IsPointerMessage(m))) return 0;
            if (touch_input::IsPointerMessage(m) && !self->popupMotion.IsAnimating())
            {
                using TouchAction = touch_input::GestureAction;
                const POINT screen = touch_input::ScreenPoint(lp);
                POINT client = screen;
                ScreenToClient(w, &client);
                const auto point = self->ModelPoint(client.x, client.y);
                auto& contact = self->touchContact;
                if (m == WM_POINTERDOWN && touched && IS_POINTER_PRIMARY_WPARAM(wp))
                {
                    const auto viewport = self->model->ScrollViewport();
                    const auto* node = self->model->View().Hit(point);
                    const bool draggable = node && node->id.starts_with("tray:");
                    const bool scrollable = self->model->MaximumScroll() > 0 ||
                        self->model->CanScrollTrayHorizontally(point);
                    const bool onScrollbar = self->model->ScrollbarGeometry().CanDrag() &&
                        point.x >= self->model->View().width - 12;
                    if ((scrollable || draggable) && !onScrollbar && point.x >= viewport.left &&
                        point.x < viewport.right && point.y >= viewport.top &&
                        point.y < viewport.bottom && (!node || node->role != ui::Role::Slider))
                    {
                        contact.Begin(wp, screen);
                        self->touchStartScroll = self->model->ScrollOffset();
                        self->touchAction = TouchAction::Pending;
                        self->touchTray = draggable ? node->id : std::string{};
                        if (!draggable) self->trayTaps.Reset();
                        self->touchPanHorizontal = false;
                        self->touchPanLastX = screen.x;
                        return 0;
                    }
                    self->trayTaps.Reset();
                }
                if (contact.Owns(wp))
                {
                    if (m == WM_POINTERCAPTURECHANGED || touch_input::IsCanceled(wp))
                    {
                        contact.Reset();
                        self->trayTaps.Reset();
                        if (self->touchAction == TouchAction::Drag) SendMessageW(w, WM_CANCELMODE, 0, 0);
                        return 0;
                    }
                    if (m == WM_POINTERUPDATE || m == WM_POINTERUP)
                    {
                        const int slop = touch_input::Dips(8, GetDpiForWindow(w));
                        const int delta = screen.y - contact.start.y;
                        if (self->touchAction == TouchAction::Pending && contact.Moved(screen, slop))
                        {
                            self->trayTaps.Reset();
                            POINT start = contact.start;
                            ScreenToClient(w, &start);
                            const bool horizontal = std::abs(screen.x - contact.start.x) > std::abs(delta);
                            const bool scroll = horizontal
                                ? self->model->CanScrollTrayHorizontally(self->ModelPoint(start.x, start.y))
                                : self->model->MaximumScroll() > 0;
                            if (!self->touchTray.empty() && (contact.Held() || !scroll))
                            {
                                self->touchAction = TouchAction::Drag;
                                touch_input::RouteMouse(w, WM_LBUTTONDOWN, contact.start, MK_LBUTTON);
                                if (!life->alive) return 0;
                            }
                            else if (scroll)
                            {
                                self->touchAction = TouchAction::Pan;
                                self->touchPanHorizontal = horizontal;
                            }
                            else self->touchAction = TouchAction::Consumed;
                        }
                        if (self->touchAction == TouchAction::Pan)
                        {
                            if (self->touchPanHorizontal)
                            {
                                POINT start = contact.start;
                                ScreenToClient(w, &start);
                                const LONG dx = self->touchPanLastX - screen.x;
                                self->touchPanLastX = screen.x;
                                self->model->ScrollTrayHorizontally(self->ModelPoint(start.x, start.y),
                                    static_cast<float>(dx) / self->scale);
                            }
                            else self->model->Scroll(self->touchStartScroll - delta / self->scale - self->model->ScrollOffset());
                            self->Arrange();
                            self->Paint();
                        }
                        if (self->touchAction == TouchAction::Drag)
                        {
                            touch_input::RouteMouse(w, WM_MOUSEMOVE, screen, MK_LBUTTON);
                            if (!life->alive) return 0;
                        }
                        if (m == WM_POINTERUP)
                        {
                            const auto action = self->touchAction;
                            const bool held = contact.Held();
                            const POINT origin = contact.start;
                            contact.Reset();
                            if (action == TouchAction::Drag) touch_input::RouteMouse(w, WM_LBUTTONUP, screen);
                            else if (action == TouchAction::Pending) self->RouteTouchTap(origin, screen, held);
                        }
                    }
                    return 0;
                }
            }
            if(self->calendarInputs&&self->calendarInputs->HandlePointer(m,wp,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}))
            {self->Paint();return 0;}
            if(m==WM_MBUTTONDOWN||m==WM_MBUTTONUP||m==WM_MBUTTONDBLCLK)
            {
                if (private_pointer::IsDispatchingVirtualInput()) return 0;
                if (m != WM_MBUTTONUP)
                {
                    self->lastLeftTray.clear();
                    self->trayTaps.Reset();
                }
                self->TrayMiddleMouse(m,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});return 0;
            }
            if(m==WM_LBUTTONDOWN||m==WM_RBUTTONDOWN||m==WM_LBUTTONDBLCLK)
            {
                if (private_pointer::IsDispatchingVirtualInput())
                {
                    const POINT client{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                    if (m == WM_LBUTTONDBLCLK || (!(m == WM_LBUTTONDOWN &&
                        (self->IsProfilePoint(client) || self->IsTrayIconPoint(client))) &&
                        !self->IsCalendarPoint(client, m == WM_RBUTTONDOWN))) return 0;
                }
                if (!touch_input::routingTouch) self->trayTaps.Reset();
                self->trayPanelPress.reset();
                if(std::exchange(self->middleTrayPress,{})&&GetCapture()==w)ReleaseCapture();
                self->lastMiddleTray.reset();
                self->trayDoublePress = false;
                const auto previousTray = std::exchange(self->lastLeftTray, {});
                self->pointerHover.Resume();
                const bool focusChanged=self->input.PointerInput();
                self->context.Reset();KillTimer(w,kTrayMenuTimer);self->SyncTrayMenuLayer();
                const auto p=self->ModelPoint(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));
                const auto* node = self->model->View().Hit(p, false);
                if (m == WM_LBUTTONDBLCLK && (!node || !node->id.starts_with("tray:")))
                {
                    if (focusChanged) self->Paint();
                    return 0;
                }
                if (!node || node->id != self->hovered) self->ClearPointerHover();
                const auto axis=self->model->ScrollbarGeometry();const auto viewport=self->model->ScrollViewport();
                if(!private_pointer::IsDispatchingVirtualInput()&&m!=WM_RBUTTONDOWN&&axis.CanDrag()&&p.x>=self->model->View().width-12&&p.x<self->model->View().width&&p.y>=viewport.top&&p.y<viewport.bottom)
                {
                    self->ClearPointerHover();self->input.Cancel();SetFocus(w);
                    if(p.y>=axis.thumbStart&&p.y<axis.thumbEnd)
                    {self->scrollbarDragging=true;self->scrollbarPointerStart=static_cast<int>(std::lround(p.y));self->scrollbarOffsetStart=static_cast<int>(std::lround(self->model->ScrollOffset()));SetCapture(w);}
                    else{self->model->Scroll((p.y<axis.thumbStart?-1.f:1.f)*(viewport.bottom-viewport.top));self->Arrange();self->Paint();}
                    if(focusChanged)self->Paint();return 0;
                }
                if(self->input.Press(self->model->View(),p,m==WM_RBUTTONDOWN))
                {
                    self->trayDoublePress = m == WM_LBUTTONDBLCLK && !previousTray.empty() &&
                        self->input.Pressed() == previousTray;
                    private_pointer::SetPointerCapture(w);
                    if (!private_pointer::Active()) SetFocus(w);
                    self->Paint();
                }
                else
                {
                    if (m == WM_RBUTTONDOWN)
                    {
                        self->trayPanelPress = self->model->TrayPanelAt(p);
                        if (self->trayPanelPress) { SetCapture(w); SetFocus(w); }
                    }
                    if (focusChanged) self->Paint();
                }
                return 0;
            }
            if(m==WM_MOUSEMOVE)
            {
                const auto p=self->ModelPoint(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));POINT screen{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ClientToScreen(w,&screen);
                if(self->scrollbarDragging){self->model->DragScrollbar(self->scrollbarOffsetStart,static_cast<int>(std::lround(p.y))-self->scrollbarPointerStart);self->Arrange();self->Paint();return 0;}
                if(!self->input.Pressed().empty())
                {
                    if (!self->input.Dragging())
                        self->Result(self->input.Move(self->model->View(),p),screen);
                    if(life->alive&&self->input.Dragging())
                    {
                        self->MoveDragFeedback(screen);
                        if(life->alive){self->Tip(nullptr);private_pointer::Cursor(LoadCursorW(nullptr,IDC_SIZEALL));}
                    }
                    else if (life->alive) self->RefreshPointer();
                    return 0;
                }
                self->RefreshPointer();TRACKMOUSEEVENT t{sizeof(t),TME_LEAVE,w,0};private_pointer::TrackLeave(&t);return 0;
            }
            if(m==WM_MOUSELEAVE){self->QueuePointerRefresh();return 0;}
            if(m==WM_LBUTTONUP||m==WM_RBUTTONUP)
            {
                if(self->scrollbarDragging){if(m==WM_LBUTTONUP){self->model->DragScrollbar(self->scrollbarOffsetStart,static_cast<int>(std::lround(self->ModelPoint(GET_X_LPARAM(lp),GET_Y_LPARAM(lp)).y))-self->scrollbarPointerStart);self->scrollbarDragging=false;ReleaseCapture();self->Arrange();self->Paint();}return 0;}
                POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const auto point = self->ModelPoint(screen.x, screen.y);
                ClientToScreen(w, &screen);
                if (const auto panelId = std::exchange(self->trayPanelPress, {}))
                {
                    if (GetCapture() == w) ReleaseCapture();
                    if (life->alive && self->model && m == WM_RBUTTONUP &&
                        self->model->TrayPanelAt(point) == panelId)
                        self->TrayPanelContext(*panelId, screen);
                    return 0;
                }
                const auto* node = self->model->View().Hit(point, false);
                if (!node || node->id != self->hovered) self->ClearPointerHover();
                const auto result = self->input.Release(self->model->View(), point, m == WM_RBUTTONUP);
                const bool clickedTray = m == WM_LBUTTONUP && result.kind == ui::InputResult::Kind::Invoke &&
                    result.id.starts_with("tray:");
                const bool doubleClick = std::exchange(self->trayDoublePress, false) && clickedTray;
                self->lastLeftTray = clickedTray && !doubleClick ? result.id : std::string{};
                const bool dragging = result.kind == ui::InputResult::Kind::Drag;
                if (dragging)
                {
                    self->committingTrayDrop = true;
                    self->Result(result, screen);
                    if (!life->alive) return 0;
                    self->committingTrayDrop = false;
                }
                self->EndDragFeedback();
                if (private_pointer::Capture() == w)
                {
                    self->releasingClickCapture = !dragging;
                    private_pointer::ReleasePointerCapture();
                    self->releasingClickCapture = false;
                }
                if (!life->alive) return 0;
                if (!dragging) self->Result(result, screen, false, doubleClick);
                if (life->alive) self->Paint();
                return 0;
            }
            if(m==WM_CAPTURECHANGED||m==WM_CANCELMODE)
            {
                if (m == WM_CAPTURECHANGED && self->releasingClickCapture) return 0;
                self->touchContact.Reset();
                self->ResetTrayClicks();
                self->ClearPointerHover();
                self->middleTrayPress.reset();self->lastMiddleTray.reset();
                self->trayPanelPress.reset();
                const bool wasPressed=!self->input.Pressed().empty();
                self->EndDragFeedback();self->input.Cancel();self->scrollbarDragging=false;
                if(m==WM_CANCELMODE&&private_pointer::Capture()==w)private_pointer::ReleasePointerCapture();
                if(life->alive&&wasPressed)self->Paint();return 0;
            }
            if (m == WM_MOUSEWHEEL || (m == WM_MOUSEHWHEEL && self->current->action == StatusBarAction::Tray))
            {
                const bool dragging = self->input.Dragging();
                if (self->scrollbarDragging || (!dragging && !self->input.Pressed().empty())) return 0;
                self->ResetTrayClicks();
                self->pointerHover.Resume();
                self->paintDirty |= self->input.PointerInput();
                const POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                POINT client = screen;
                ScreenToClient(w, &client);
                const auto point = self->ModelPoint(client.x, client.y);
                const float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
                const auto active = self->model;
                const auto beforeWheel = active->View();
                if (m == WM_MOUSEHWHEEL) active->ScrollTrayHorizontally(point, notches * 38.f);
                else if ((GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ||
                    !active->ScrollTrayHorizontally(point, -notches * 38.f))
                    active->Wheel(point, notches);
                if (life->alive && self->model == active && self->Arrange(true, &beforeWheel))
                {
                    if (dragging) self->MoveDragFeedback(screen);
                    if (life->alive && self->paintDirty) self->Paint();
                }
                return 0;
            }
            if(m==WM_SETFOCUS||m==WM_KILLFOCUS){self->Paint();if(self->accessibility)self->accessibility->RefreshEvents();}
            if(m==WM_KEYDOWN)
            {
                self->StopPointerHover();
                // Starting a connection moves focus to Cancel while it runs.
                // The Enter key held from the password field must not invoke it.
                if(wp==VK_RETURN&&(lp&(LPARAM{1}<<30))&&self->input.Focused()=="control.cancel")return 0;
                if (wp == VK_ESCAPE)
                {
                    if (lp & (LPARAM{1} << 30)) return 0;
                    if (self->model->ControlBack())
                    {
                        if (self->ApplyDismissRequest(true) || !self->Arrange()) return 0;
                        SetFocus(w);
                        self->Paint();
                    }
                    else if (self->model->CalendarBack())
                    {
                        if (!self->Arrange()) return 0;
                        self->FocusCalendarPage(true);
                        self->Paint();
                    }
                    else self->CloseOnEscape();
                    return 0;
                }
                self->input.Cancel();self->scrollbarDragging=false;if(GetCapture()==w)ReleaseCapture();
                const auto previousFocus=self->input.Focused();
                const auto result=self->model->HandleKey(self->input,static_cast<unsigned>(wp),(GetKeyState(VK_SHIFT)&0x8000)!=0);if(!self->Arrange())return 0;POINT p{};
                if (const auto* node = self->model->View().Find(result.id))
                {
                    const auto bounds = self->ScreenBounds(*node);
                    p = {bounds.left, bounds.bottom};
                }
                self->Result(result,p,true);if(life->alive){if((wp==VK_TAB||previousFocus!=self->input.Focused())&&self->calendarInputs)self->calendarInputs->Focus(self->input.Focused(),true);self->Paint();if(self->accessibility)self->accessibility->RefreshEvents();}return 0;
            }
        }
        catch(...){WriteModuleDiagnosticLogEntry(DiagnosticLogModule::System, L"Native system panel failed; dismissing its surface", DiagnosticLogLevel::Warning);if(life->alive){self->transition.Cancel();self->afterClose={};++self->closeGeneration;self->HideNow();}}
        return DefWindowProcW(w,m,wp,lp);
    }
};
SystemPanel::SystemPanel(SettingsChanged c,SystemCalendarActions d,std::function<bool(std::string_view,POINT)> drop,UiAnimationScheduler* timer,IDCompositionDesktopDevice* graphics,IDWriteFactory* text,Background background)
    :impl_(std::make_unique<Impl>(std::move(c),std::move(d),std::move(drop),timer,graphics,text,std::move(background))){}
SystemPanel::~SystemPanel()=default;
void SystemPanel::Show(StatusBarAction a,HWND owner,RECT anchor,const PersonalizationSettings& appearance,const StatusBarSettings& settings,StatusBarMonitorLayout layout,std::shared_ptr<tray::Service> tray,std::shared_ptr<wr::WidgetSystemDataProvider> data,bool clockAtRight,std::function<void()> keyboardFocusReturn,HWND trayDragCapture)
{impl_->Queue({a,owner,anchor,appearance,settings,layout,std::move(tray),std::move(data),{},clockAtRight,{},std::move(keyboardFocusReturn),trayDragCapture});}
void SystemPanel::ShowInputMethod(SystemPanelInputMethodActions actions,HWND owner,RECT anchor,const PersonalizationSettings& appearance,const StatusBarSettings& settings,StatusBarMonitorLayout layout,std::shared_ptr<wr::WidgetSystemDataProvider> data,std::function<void()> keyboardFocusReturn)
{impl_->Queue({StatusBarAction::InputMethodPanel,owner,anchor,appearance,settings,layout,{},std::move(data),{},false,std::move(actions),std::move(keyboardFocusReturn)});}
void SystemPanel::ShowPowerConfirmation(std::string task,HWND owner,RECT anchor,const PersonalizationSettings& appearance,const StatusBarSettings& settings,StatusBarMonitorLayout layout,std::shared_ptr<wr::WidgetSystemDataProvider> data)
{
    if(task!="system.power.sleep"&&task!="host.power.hibernate"&&task!="system.power.restart"&&task!="system.power.shutdown")return;
    impl_->Queue({StatusBarAction::ControlCenter,owner,anchor,appearance,settings,layout,{},std::move(data),std::move(task)});
}
void SystemPanel::HideTray()
{
    if (impl_->current && impl_->current->action == StatusBarAction::Tray) Hide();
}
void SystemPanel::HideForDrag(bool keepTray)
{
    if (impl_->modal) return;
    const auto& pending = impl_->transition.Pending();
    if (keepTray && pending && pending->action == StatusBarAction::Tray) return;
    if (keepTray && impl_->current && impl_->current->action == StatusBarAction::Tray)
    {
        if (pending) impl_->transition.Cancel();
        return;
    }
    if (IsOpen()) Hide();
}
void SystemPanel::Hide(){impl_->transition.Cancel();impl_->afterClose={};++impl_->closeGeneration;if(impl_->showing)impl_->Animate(false);}
void SystemPanel::CloseThen(std::function<void()> next, HWND destinationOwner)
{
    impl_->transition.Cancel();impl_->afterClose=std::move(next);
    impl_->afterCloseOwner=destinationOwner?destinationOwner:impl_->current?impl_->current->owner:nullptr;
    if(impl_->closing||impl_->transition.Releasing())return;
    if(impl_->showing||impl_->modal)impl_->Animate(false);
    else if(auto fn=std::move(impl_->afterClose)){impl_->afterClose={};fn();}
}
bool SystemPanel::IsOpen()const{return impl_->showing||impl_->modal||impl_->transition.Releasing()||impl_->transition.Pending()||impl_->afterClose;}
bool SystemPanel::IsInputMethodOpen()const
{return impl_->showing&&impl_->current&&impl_->current->action==StatusBarAction::InputMethodPanel;}
std::optional<SystemPanel::InputMethodPresentation> SystemPanel::InputMethodScene() const
{
    if (!IsInputMethodOpen() || impl_->closing || !IsWindowVisible(impl_->window)) return {};
    auto scene = impl_->inputMethodScene;
    if (scene) scene->opening = impl_->popupMotion.IsAnimating();
    return scene;
}
HWND SystemPanel::InputMethodWindow() const
{
    return impl_->InputMethodReady() ? impl_->window : nullptr;
}
HWND SystemPanel::TrayWindow() const
{
    return impl_->PanelReady(StatusBarAction::Tray) ? impl_->window : nullptr;
}
HWND SystemPanel::TrayIconAt(POINT screen) const
{
    const auto window = TrayWindow();
    return window && ScreenToClient(window, &screen) && impl_->IsTrayIconPoint(screen) ? window : nullptr;
}
std::vector<RECT> SystemPanel::TrayIconBounds() const
{
    std::vector<RECT> bounds;
    if (!TrayWindow()) return bounds;
    for (const auto& node : impl_->model->View().nodes)
    {
        if (!node.enabled || !node.id.starts_with("tray:")) continue;
        const auto rect = impl_->ScreenBounds(node);
        if (!IsRectEmpty(&rect)) bounds.push_back(rect);
    }
    return bounds;
}
HWND SystemPanel::InputMethodRowAt(POINT screen) const
{
    const auto window = InputMethodWindow();
    return window && ScreenToClient(window, &screen) && impl_->IsProfilePoint(screen) ? window : nullptr;
}
std::vector<SystemPanel::InputMethodRow> SystemPanel::InputMethodRows() const
{
    std::vector<InputMethodRow> rows;
    if (!InputMethodWindow()) return rows;
    for (const auto& node : impl_->model->View().nodes)
    {
        if (!node.id.starts_with("input.profile:")) continue;
        const auto bounds = impl_->ScreenBounds(node);
        if (!IsRectEmpty(&bounds))
            rows.push_back({node.id, node.text, node.detail, bounds, node.selected, node.enabled});
    }
    return rows;
}
HWND SystemPanel::CalendarWindow() const
{
    return impl_->CalendarReady() ? impl_->window : nullptr;
}
bool SystemPanel::CanDismissCalendar() const
{
    return CalendarWindow() && !impl_->model->CalendarEditing();
}
HWND SystemPanel::CalendarRowAt(POINT screen) const
{
    const auto window = CalendarWindow();
    return window && ScreenToClient(window, &screen) &&
        (impl_->IsCalendarPoint(screen, false) || impl_->IsCalendarPoint(screen, true)) ? window : nullptr;
}
std::vector<SystemPanel::CalendarRow> SystemPanel::CalendarRows() const
{
    std::vector<CalendarRow> rows;
    if (!CalendarWindow()) return rows;
    for (const auto& node : impl_->model->View().nodes)
    {
        const bool click = Impl::CalendarClick(node.id);
        const bool context = node.id.starts_with("event:");
        if (!click && !context && node.id != "calendar.month" && node.id != "calendar.edit.heading" &&
            node.id != "calendar.edit.destination" && node.id != "calendar.edit.mode" &&
            node.id != "calendar.edit.date" && node.id != "calendar.edit.monthDay" &&
            node.id != "calendar.edit.scope" && node.id != "calendar.edit.save" &&
            node.id != "calendar.edit.error") continue;
        const auto bounds = impl_->ScreenBounds(node);
        if (!IsRectEmpty(&bounds))
            rows.push_back({node.id, node.text, bounds, node.id.starts_with("date:") ? node.outlined : node.selected,
                node.enabled, click, context});
    }
    return rows;
}
bool SystemPanel::RetainsExternalTouch(HWND target, POINT screen) const
{
    return impl_->modal || impl_->context.ContainsPoint(screen) || impl_->IsTrayPreviewWindow(target);
}
bool SystemPanel::IsOpenForMonitor(HMONITOR monitor)const
{
    if(!monitor)return false;
    if((impl_->showing||impl_->modal||impl_->transition.Releasing())&&impl_->monitor==monitor)return true;
    if(impl_->afterClose&&MonitorFromWindow(impl_->afterCloseOwner,MONITOR_DEFAULTTONULL)==monitor)return true;
    // A queued replacement owns the same interaction hold between the close
    // endpoint and kOpenPending; that message gap must not hide the merged bar.
    const auto& pending=impl_->transition.Pending();
    return pending&&MonitorFromRect(&pending->anchor,MONITOR_DEFAULTTONEAREST)==monitor;
}
bool SystemPanel::ContainsPoint(POINT screen)const
{
    if(!IsOpen())return false;
    const HWND menu=modern_menu::ActiveRootWindow();
    if(impl_->menuOpen&&menu&&GetWindow(menu,GW_OWNER)==impl_->window)
    {
        HWND target=GetAncestor(WindowFromPoint(screen),GA_ROOT);
        for(unsigned depth=0;target&&depth<16;++depth,target=GetWindow(target,GW_OWNER))
            if(target==menu)return true;
    }
    if(impl_->context.ContainsPoint(screen))return true;
    if(!impl_->window||!IsWindowVisible(impl_->window))return false;
    POINT client=screen;if(!ScreenToClient(impl_->window,&client))return false;
    return impl_->ContainsClientPoint(client);
}
std::optional<SystemPanel::TrayMenuAnchor> SystemPanel::TrayRowAtPoint(POINT screen) const
{
    const auto& panel = *impl_;
    if (!panel.showing || panel.closing || panel.modal || panel.popupMotion.IsAnimating() || panel.resize ||
        !panel.current || panel.current->action != StatusBarAction::Tray ||
        !panel.model || !panel.window ||
        GetAncestor(WindowFromPoint(screen), GA_ROOT) != panel.window)
        return std::nullopt;

    if (!ScreenToClient(panel.window, &screen)) return std::nullopt;
    const auto* node = panel.model->View().Hit(panel.ModelPoint(screen.x, screen.y));
    if (!node || !node->id.starts_with("tray:")) return std::nullopt;

    const RECT row = panel.TrayRowBounds(*node, panel.ScreenBounds(*node));
    if (IsRectEmpty(&row)) return std::nullopt;
    return TrayMenuAnchor{panel.window, row};
}
void SystemPanel::UpdateSettings(const StatusBarSettings& settings)
{
    if (!impl_->current || !impl_->model) return;
    auto effective = settings;
    // The edge belongs to the current anchor, including during a settings write from the panel.
    effective.position = impl_->current->monitorLayout.position;
    impl_->model->UpdateSettings(effective);
    impl_->paintDirty = true;
}
void SystemPanel::RequestCalendarRefresh()
{
    if (impl_->window && impl_->showing && !impl_->closing && !impl_->calendarRefreshPending &&
        impl_->current && impl_->current->action == StatusBarAction::Calendar)
        impl_->calendarRefreshPending = !!PostMessageW(impl_->window, kCalendarChanged, 0, 0);
}

void SystemPanel::SetAppearance(const PersonalizationSettings& appearance)
{
    impl_->updatedAppearance = appearance;
    if (!impl_->current || impl_->closing || impl_->current->appearance == appearance) return;
    impl_->current->appearance = appearance;
    impl_->paintDirty = impl_->backdropDirty = impl_->appearanceDirty = true;
}
void SystemPanel::HideForMonitor(HMONITOR m, bool animate)
{
    const bool canceled=impl_->transition.CancelForMonitor(m);
    const bool continuation=impl_->afterClose&&MonitorFromWindow(impl_->afterCloseOwner,MONITOR_DEFAULTTONULL)==m;
    if(continuation)impl_->afterClose={};
    if(canceled||continuation)++impl_->closeGeneration;
    // Hiding the old bar closes only its current surface. A replacement (or
    // external continuation) on another monitor retains its request and hold.
    if(impl_->monitor==m&&(impl_->showing||impl_->modal||impl_->transition.Releasing()))
    {
        if(animate)impl_->Animate(false);
        else {++impl_->closeGeneration;impl_->FinishClose();}
    }
}
bool SystemPanel::PreTranslateMessage(MSG* message)
{
    // A key queued on the desktop input proxy before activation must reach the
    // active panel rather than dispatching a desktop command after it opens.
    if(!message||!impl_->showing||impl_->closing||impl_->modal||!impl_->window)return false;
    if(message->message!=WM_KEYDOWN&&message->message!=WM_KEYUP&&message->message!=WM_CHAR)return false;
    const HWND foreground=GetForegroundWindow();
    if(foreground!=impl_->window&&!IsChild(impl_->window,foreground))return false;
    if(message->hwnd==impl_->window||IsChild(impl_->window,message->hwnd))return false;
    const HWND focus=GetFocus();
    const HWND target=focus&&IsChild(impl_->window,focus)?focus:impl_->window;
    message->hwnd=target;
    // Let the normal TranslateMessage/DispatchMessage path preserve text input.
    return false;
}
bool SystemPanel::DropTrayIcon(std::string_view key, POINT p)
{
    auto& panel = *impl_;
    if (!panel.showing || panel.closing || panel.modal || panel.popupMotion.IsAnimating() || !panel.model) return false;
    const auto life = panel.lifetime;
    const auto model = panel.model;
    if (panel.current && panel.current->action == StatusBarAction::Tray) panel.FinishResize();
    if (!life->alive || panel.model != model || panel.closing || !ScreenToClient(panel.window, &p)) return false;
    if (!model->Drop(key, panel.ModelPoint(p.x, p.y))) return false;
    if (!life->alive || panel.model != model || !panel.current) return true;
    if (std::exchange(panel.current->trayDragCapture, nullptr))
        PostMessageW(panel.window, kTrayDropFinished, panel.closeGeneration, 0);
    if (panel.Arrange()) panel.Paint();
    return true;
}
bool SystemPanel::PreviewTrayDrop(std::string_view key,POINT p)
{
    auto& panel = *impl_;
    if (!panel.showing || panel.closing || panel.modal || panel.destroying ||
        panel.popupMotion.IsAnimating() || !panel.model || !panel.current) return false;
    if (key.empty() && panel.current->trayDragCapture)
    {
        panel.Animate(false);
        return false;
    }
    const auto life = panel.lifetime;
    const auto model = panel.model;
    if (!key.empty() && panel.current->action == StatusBarAction::Tray) panel.FinishResize();
    if (!life->alive || panel.model != model || panel.closing) return false;
    const bool shapeChanged = model->SetTrayDropPreview(!key.empty());
    if (shapeChanged && (!panel.Arrange(false) || !life->alive || panel.model != model)) return false;
    std::optional<D2D1_RECT_F> next;
    if (!key.empty() && ScreenToClient(panel.window, &p))
        next = model->TrayDropIndicator(key, panel.ModelPoint(p.x, p.y));
    const auto& old = panel.dropIndicator;
    if (shapeChanged || next.has_value() != old.has_value() ||
        (next && (next->left != old->left || next->top != old->top || next->right != old->right || next->bottom != old->bottom)))
    {
        panel.dropIndicator = next;
        panel.paintDirty = true;
        panel.Paint();
    }
    return next.has_value();
}
void SystemPanel::SetTrayDragFeedback(TrayDragFeedback feedback){impl_->dragFeedback=std::move(feedback);}
void SystemPanel::SetTrayPanelMenuHandler(std::function<UINT(POINT, HWND, bool, bool)> callback)
{impl_->trayPanelMenuHandler=std::move(callback);}
void SystemPanel::SetTrayStateChanged(std::function<void(HMONITOR,bool)> callback){impl_->trayStateChanged=std::move(callback);}
void SystemPanel::SetGpuSelectionChanged(std::function<void(std::string)> callback){impl_->gpuSelectionChanged=std::move(callback);}
void SystemPanel::SetNativeControlsHandler(std::function<void(HWND,RECT)> callback){impl_->nativeControls=std::move(callback);}
void SystemPanel::SetShortcutHandler(std::function<void(SystemPanelShortcut,HWND)> callback){impl_->launchShortcut=std::move(callback);}
void SystemPanel::SetCalendarMenuHandler(std::function<UINT(POINT,HWND,CalendarMenuKind)> callback)
{impl_->calendarMenuHandler=std::move(callback);}
void SystemPanel::SetCalendarChoiceMenuHandler(std::function<UINT(POINT,HWND,const std::vector<std::wstring>&,std::size_t)> callback)
{impl_->calendarChoiceMenuHandler=std::move(callback);}
}
