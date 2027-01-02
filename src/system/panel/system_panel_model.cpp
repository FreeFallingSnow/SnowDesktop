#include "system_panel_model.h"
#include "common/json_value.h"
#include "system/controls/system_quick_controls.h"
#include "system/status_bar/status_bar_battery.h"
#include "system/controls/system_control_wifi_presentation.h"
#include "system/controls/system_control_audio_presentation.h"
#include "widget/data/widget_gpu_presentation.h"
#include "system/status_bar/status_bar_presentation.h"
#include "system/calendar/system_calendar_editor.h"
#include "common/l10n.h"
#include "ui/render/app_font.h"
#include <shellapi.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <limits>
#include <utility>

namespace snowdesktop
{
namespace j = system_control::json;
namespace ui = native_ui;
namespace wr = widget_runtime;
namespace
{
constexpr wchar_t CloudCalendarGlyph[] = L"\uF2E4"; // cloud_20_regular
constexpr wchar_t LinkedCalendarGlyph[] = L"\uF4E4"; // link_20_regular

std::wstring CloudCalendarLabel(calendar::FeishuRegion region, const std::wstring& name = {})
{
    std::wstring label = region == calendar::FeishuRegion::Lark ? L"Lark" : _LW("settings.calendar.feishuBrand");
    if (!name.empty()) label += L" · " + name;
    return label;
}

constexpr float kResourceHeadingDetailSize = 12.f;

float ResourceHeadingDetailWidth(std::wstring_view text)
{
    using Microsoft::WRL::ComPtr;
    static const auto factory = [] {
        ComPtr<IDWriteFactory> result;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(result.GetAddressOf()))))
            result.Reset();
        return result;
    }();
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    if (!factory || FAILED(app_fonts::CreateTextFormat(factory, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, kResourceHeadingDetailSize, L"", &format)) ||
        FAILED(factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), 4096.f, 64.f, &layout)) ||
        FAILED(layout->GetMetrics(&metrics)))
        return std::ceil(static_cast<float>(text.size()) * kResourceHeadingDetailSize);
    return std::ceil(metrics.widthIncludingTrailingWhitespace);
}

std::wstring Wide(std::string_view s)
{
    if(s.empty()) return {};
    const auto size=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    std::wstring result(size,L'\0'); MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),result.data(),size); return result;
}
const std::vector<JsonValue>& Items(const JsonValue& v,const char* field)
{ static const std::vector<JsonValue> empty;const auto* p=v.Find(field);return p&&p->IsArray()?p->array:empty; }
std::wstring Percent(double v) { return std::isfinite(v)&&v>=0&&v<=100?std::to_wstring(static_cast<int>(std::lround(v)))+L"%":L"—"; }
double Number(const JsonValue& value, std::string_view field)
{ return j::Numeric(value,field,std::numeric_limits<double>::quiet_NaN()); }
bool InRange(double value,double maximum=1)
{ return std::isfinite(value)&&value>=0&&value<=maximum; }
std::wstring Bytes(std::uint64_t v)
{ constexpr const wchar_t* units[]{L"B",L"KiB",L"MiB",L"GiB",L"TiB"}; double d=static_cast<double>(v);int i=0;while(d>=1024&&i<4){d/=1024;++i;}wchar_t s[80]{};swprintf_s(s,L"%.1f %s",d,units[i]);return s; }
const char* Topic(StatusBarAction a)
{
    switch (a)
    {
    case StatusBarAction::Cpu: return "system.cpu";
    case StatusBarAction::Memory: return "system.memory";
    case StatusBarAction::Gpu: return "system.gpu";
    case StatusBarAction::ProcessorPower: return "system.cpu.telemetry";
    case StatusBarAction::DiskIo: return "system.storage.io";
    default: return "system.network.traffic";
    }
}
D2D1_RECT_F Rect(float x,float y,float w,float h) { return {x,y,x+w,y+h}; }
std::string Date(int year,int month,int day)
{ char s[16]{};sprintf_s(s,"%04d-%02d-%02d",year,month,day);return s; }
std::wstring CalendarButtonLabel(std::string_view calendarId,std::string_view language)
{
    if(calendarId=="chinese")return _LW("statusBar.calendarChineseShort");
    if(calendarId=="roc")return _LW("statusBar.calendarRocShort");
    for(const auto& option:calendar::CalendarOptions(language))
        if(option.id==calendarId)return option.label;
    return _LW("settings.calendar.type");
}
}
bool IsSystemResourceAction(StatusBarAction a)
{ return a==StatusBarAction::Cpu||a==StatusBarAction::Memory||a==StatusBarAction::Gpu||a==StatusBarAction::Traffic||
    a==StatusBarAction::ProcessorPower||a==StatusBarAction::DiskIo; }
ui::Palette SystemPanelPalette(const PersonalizationSettings& appearance, bool highContrast)
{
    if(highContrast)
    {
        const auto color=[](int index){const auto c=GetSysColor(index);return D2D1::ColorF(GetRValue(c)/255.f,GetGValue(c)/255.f,GetBValue(c)/255.f);};
        return {color(COLOR_WINDOWTEXT),color(COLOR_WINDOWTEXT),color(COLOR_HIGHLIGHT),color(COLOR_HIGHLIGHTTEXT),color(COLOR_BTNFACE),color(COLOR_WINDOW),color(COLOR_WINDOWTEXT),appearance.cornerRadius,true};
    }
    const bool light=appearance.contentTheme==1;
    return {D2D1::ColorF(light?0x202020:0xffffff),D2D1::ColorF(light?0x626262:0xceced2),D2D1::ColorF(0x4cc2ff),D2D1::ColorF(0x001c2b),D2D1::ColorF(light?0:0xffffff,light?.10f:.13f),D2D1::ColorF(0xffffff,light?.46f:.065f),D2D1::ColorF(light?0:0xffffff,.20f),appearance.cornerRadius};
}
SystemPanelSource LiveSystemPanelSource(std::shared_ptr<wr::WidgetSystemDataProvider> data)
{
    SystemPanelSource s;auto service=data->Controls();
    s.current=[service](auto topic){return service->Current(topic);};
    s.start=[service](auto request){return service->Start("nativeSystemPanel",std::move(request));};
    s.cancel=[service](auto id){return service->Cancel(id);};
    s.completions=[service]{return service->DrainCompletions("nativeSystemPanel");};
    s.subscribe=[data](auto topic,auto period){data->StartTopic("nativeSystemPanel",topic,period);};
    s.unsubscribe=[data](auto topic){data->StopTopic("nativeSystemPanel",topic);};
    s.close=[data,service]{data->RemoveConsumer("nativeSystemPanel");service->RemoveConsumer("nativeSystemPanel");};
    s.settings=[](const wchar_t* uri){ShellExecuteW(nullptr,L"open",uri,nullptr,nullptr,SW_SHOWNORMAL);};
    s.media=[data]{return data->MediaSessions();};s.artwork=[data]{return data->MediaArtwork();};
    s.cpu=[data]{return data->Cpu();};s.memory=[data]{return data->Memory();};s.gpu=[data]{return data->Gpu(true);};s.traffic=[data]{return data->NetworkTraffic();};
    s.diskIo=[data]{return data->StorageIo();};
    s.cpuTelemetry=[data]{return data->CpuTelemetry();};
    s.gpuTelemetry=[data]{return data->GpuTelemetry();};
    s.history=[data](auto topic,auto id){return data->ResourceHistory(topic,id);};
    s.now=[]{return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();};return s;
}
SystemPanelModel::SystemPanelModel(SystemPanelSource source,StatusBarSettings settings,StatusBarAction action,bool calendarStacked)
    :source_(std::move(source)),settings_(std::move(settings)),action_(action),calendarStacked_(calendarStacked)
{
    NormalizeStatusBarSettings(settings_);
    date_=source_.calendar.today?source_.calendar.today():calendar::CalendarService::CurrentLocalNow().date;
    if(!calendar::CalendarService::GetDateInfo(date_))date_=calendar::CalendarService::CurrentLocalNow().date;
    month_=date_.substr(0,7)+"-01";
    Refresh();
}
SystemPanelModel::~SystemPanelModel(){Close();}
void SystemPanelModel::Close()
{
    if(closed_)return;
    CancelControlInput();
    closed_=true;dismissRequested_=false;actions_.clear();feedback_.Clear();pendingValues_.clear();sliderTargets_.clear();valueControls_.clear();actionBindings_.clear();pendingActions_.clear();ClearError();invokingControl_.clear();mediaState_.reset();subscriptions_.clear();calendarAnnotations_.clear();calendarDetails_.clear();calendarDisplaySecondary_=false;calendarAnnotationKey_.clear();calendarDetailsRevision_.clear();lastStarted_=0;
    // A close callback may pump messages. Detach all effects before calling it,
    // and keep its callable alive even if the callback re-enters Close().
    auto close=std::move(source_.close);source_={};if(close)close();
}
void SystemPanelModel::SyncSubscriptions()
{
    std::set<std::string> needed;
    if(IsSystemResourceAction(action_))
    {
        needed.insert(Topic(action_));
        if (action_ == StatusBarAction::Cpu) needed.insert("system.cpu.telemetry");
        if (action_ == StatusBarAction::Gpu || action_ == StatusBarAction::ProcessorPower)
            needed.insert("system.gpu.telemetry");
        if (action_ == StatusBarAction::Memory || action_ == StatusBarAction::ProcessorPower)
            needed.insert("system.gpu");
    }
    else if(action_==StatusBarAction::SystemMenu)needed.insert("host.power.actions");
    else if(action_!=StatusBarAction::Tray&&action_!=StatusBarAction::Calendar&&action_!=StatusBarAction::InputMethodPanel)
    {
        if(settings_.mediaControls){needed.insert("media.sessions");needed.insert("media.artwork");}
        if(settings_.wifiControls&&(page_.empty()||page_.starts_with("wifi")))needed.insert("network.wifi");
        if(settings_.bluetoothControls&&(page_.empty()||page_=="bluetooth"))needed.insert("bluetooth.devices");
        if(settings_.audioControls&&(page_.empty()||page_=="audio"))needed.insert("audio.output.volume");
        if(settings_.audioControls&&page_=="audio"){needed.insert("audio.devices");needed.insert("audio.input.volume");}
        if(settings_.brightnessControls&&(page_.empty()||page_=="brightness"))needed.insert("system.display.brightness");
        if(settings_.powerControls&&(page_.empty()||page_=="power"))needed.insert("system.power.plans");
        for(const auto& control:SystemQuickControls)
            if((page_.empty()&&QuickControlVisible(control.id))||page_==control.id)
                needed.insert(control.topic);
        if(page_=="power-actions")needed.insert("host.power.actions");
    }
    for(const auto& topic:subscriptions_)if(!needed.contains(topic)&&source_.unsubscribe)source_.unsubscribe(topic);
    for(const auto& topic:needed)if(!subscriptions_.contains(topic)&&source_.subscribe)
        source_.subscribe(topic,std::chrono::milliseconds(topic.ends_with(".telemetry") ? 2000 : 1000));
    subscriptions_=std::move(needed);
}
JsonValue SystemPanelModel::Current(const char* topic)const
{ if(source_.current)if(auto s=source_.current(topic);s&&s->available)return s->value;return j::Object(); }
JsonValue SystemPanelModel::Wifi()const
{ const auto v=Current("network.wifi");for(const auto& a:Items(v,"interfaces"))if(j::String(a,"id")==interface_)return a;return j::Object(); }
void SystemPanelModel::Start(std::string task,system_control::Arguments args,std::string_view control)
{
    if(closed_||!source_.start)return;
    const std::string controlId=control.empty()?invokingControl_:std::string(control);
    const auto found=actionBindings_.find(controlId);
    const auto binding=found==actionBindings_.end()?std::optional<ActionBinding>{}:std::optional<ActionBinding>(found->second);
    if(binding&&(pendingActions_.contains(binding->group)||RadioTransitionPending(*binding)))return;
    system_control::Request request;request.name=std::move(task);request.arguments=std::move(args);
    const bool connect=request.name=="network.wifi.connect"&&!request.arguments.contains("profileName");
    const bool hiddenNetwork=connect&&request.arguments.contains("hidden");
    if(connect&&!hiddenNetwork)
    {
        const auto networks=system_control::WifiPresentationNetworks(Wifi());
        const auto network=std::find_if(networks.begin(),networks.end(),[&](const auto& n){return j::String(n,"id")==request.arguments["networkId"];});
        if(network==networks.end())return;
        request.arguments["security"]=j::String(*network,"security");
        if(request.arguments["security"]!="open"&&request.arguments["security"]!="wpa2"&&request.arguments["security"]!="wpa3")return;
    }
    if(hiddenNetwork||system_control::RequiresConfirmation(request.name)||(connect&&request.arguments["security"]!="open"))
    {
        CancelControlInput();
        ControlDraft draft;draft.request=std::move(request);draft.control=controlId;draft.binding=binding;draft.hidden=hiddenNetwork;
        draft.passwordId="control.password:"+std::to_string(++controlSerial_);
        if(hiddenNetwork){page_="wifi-hidden";scroll_=0;draft.request.arguments["security"]="wpa2";}
        controlDraft_=std::move(draft);ClearError();return;
    }
    CancelControlInput();SubmitControl(std::move(request),controlId);
}
void SystemPanelModel::SubmitControl(system_control::Request request,const std::string& controlId)
{
    if(closed_||!source_.start)return;
    const auto generation=navigation_;
    const auto found=actionBindings_.find(controlId);
    const auto binding=found==actionBindings_.end()?std::optional<ActionBinding>{}:std::optional<ActionBinding>(found->second);
    if(binding&&(pendingActions_.contains(binding->group)||RadioTransitionPending(*binding)))return;
    if(binding)
    {
        const auto current=actionBindings_.find(controlId);
        if(current==actionBindings_.end()||current->second.group!=binding->group||current->second.target!=binding->target||pendingActions_.contains(binding->group)||RadioTransitionPending(current->second))return;
        if(binding->group==binding->radioGroup&&source_.cancel)
        {
            // Service serializes execution/readback for each source. Cancel a
            // predecessor before queuing its radio transition, so it cannot
            // execute afterwards or report an obsolete connection failure.
            // Unknown Bluetooth ownership is deliberately not guessed here.
            std::vector<std::uint64_t> canceled;
            std::erase_if(pendingActions_,[&](const auto& entry) {
                if(entry.second.radioGroup!=binding->radioGroup)return false;
                canceled.push_back(entry.second.task);feedback_.Take(entry.second.task);return true;
            });
            const auto cancel=source_.cancel;
            for(const auto id:canceled){cancel(id);if(closed_||generation!=navigation_)return;}
        }
    }
    const auto start=source_.start;
    PendingAction pending;pending.control=controlId;pending.navigation=generation;
    if(binding)
    {
        pending.target=binding->target;pending.radioGroup=binding->radioGroup;
        const auto argument=[&](const char* field){const auto at=request.arguments.find(field);return at==request.arguments.end()?std::string{}:at->second;};
        if(request.name.starts_with("network.wifi.")){pending.topic="network.wifi";pending.collection="interfaces";pending.device=argument("interfaceId");}
        else if(request.name.starts_with("bluetooth.")){pending.topic="bluetooth.devices";pending.collection=request.name=="bluetooth.setRadio"?"radios":"devices";pending.device=argument(request.name=="bluetooth.setRadio"?"radioId":"deviceId");}
        else if(request.name.starts_with("host.vpn.")){pending.topic="host.vpn";pending.collection="entries";pending.device=argument("entryName");}
        else if(request.name.starts_with("audio.")){pending.topic="audio.devices";pending.collection="devices";pending.device=binding->target;}
        else if(request.name.starts_with("media.")){pending.topic="media.sessions";pending.device=argument("sessionId");}
        else if(request.name=="system.power.setPlan"){pending.topic="system.power.plans";pending.collection="plans";pending.device=argument("planId");}
    }
    const auto key=system_control::ControlFeedback::Key(request);const auto id=start(std::move(request));
    if(closed_||generation!=navigation_)return;
    feedback_.Track(key,id);lastStarted_=id;
    if(id&&binding){pending.task=id;pendingActions_[binding->group]=std::move(pending);}
    ClearError();
}
void SystemPanelModel::BindAction(std::string control,std::string group,std::string target,std::string indicator,std::string radioGroup)
{actionBindings_[std::move(control)]={std::move(group),std::move(target),std::move(indicator),std::move(radioGroup)};}
bool SystemPanelModel::RadioTransitionPending(const ActionBinding& binding) const
{
    if(binding.radioGroup.empty())return false;
    if(binding.radioGroup=="bluetooth.unknown")
        return std::any_of(pendingActions_.begin(),pendingActions_.end(),[](const auto& entry){return entry.first.starts_with("bluetooth.radio:");});
    return binding.group!=binding.radioGroup&&pendingActions_.contains(binding.radioGroup);
}
void SystemPanelModel::ClearError()
{error_.clear();errorControl_.clear();errorGroup_.clear();errorTarget_.clear();}
void SystemPanelModel::ApplyError(float& bodyEnd)
{
    if(error_.empty())return;
    if(!errorControl_.empty())
    {
        const auto binding=actionBindings_.find(errorControl_);
        if(binding==actionBindings_.end()||binding->second.group!=errorGroup_||binding->second.target!=errorTarget_){ClearError();return;}
        const auto& row=binding->second.indicator.empty()?errorControl_:binding->second.indicator;
        for(auto& node:scene_.nodes)if(node.id==row&&node.role==ui::Role::ListItem)
        {
            node.detailGlyph.clear();
            node.detail=error_;node.tooltip=node.text+L"\n"+error_;node.accessibilityLabel=node.text+L" · "+error_;return;
        }
    }
    // Header/slider errors have no device row. Reserve a fixed, visible line
    // above the scroll viewport; moving it with the list hides real failures.
    const float top=bodyStart_,height=44;
    for(auto& node:scene_.nodes)if(node.bounds.top>=top)
    {node.bounds.top+=height;node.bounds.bottom+=height;}
    bodyStart_+=height;bodyEnd+=height;
    auto& node=Add("status",ui::Role::Text,Rect(16,top,scene_.width-32,40),error_);node.fontSize=12;node.wrap=true;
}
void SystemPanelModel::PrunePendingActions()
{
    std::erase_if(pendingActions_,[this](const auto& entry) {
        const auto& pending=entry.second;bool removed=false;
        if(pending.topic=="media.sessions")
            removed=mediaState_&&mediaState_->available&&std::none_of(mediaState_->sessions.begin(),mediaState_->sessions.end(),[&](const auto& session){return session.id==pending.device;});
        else if(!pending.topic.empty()&&!pending.device.empty()&&source_.current)
        {
            const auto snapshot=source_.current(pending.topic);
            // An unreadable or unsubscribed source does not prove removal. The
            // backend's bounded completion still owns the task's final outcome.
            if(snapshot&&snapshot->available&&snapshot->error.empty())
            {
                const auto* items=snapshot->value.Find(pending.collection);
                if(items&&items->IsArray())removed=std::none_of(items->array.begin(),items->array.end(),[&](const auto& item){return j::String(item,"id")==pending.device&&
                    (pending.topic!="audio.devices"||(j::Flag(item,"available")&&j::String(item,"state")=="active"));});
            }
        }
        if(removed)feedback_.Take(pending.task);return removed;
    });
}
void SystemPanelModel::ApplyPendingActions()
{
    const std::wstring working=_LW("controlCenter.working");
    for(auto& node:scene_.nodes)
        if(const auto binding=actionBindings_.find(node.id);binding!=actionBindings_.end()&&RadioTransitionPending(binding->second))node.enabled=false;
    for(const auto& [group,pending]:pendingActions_)
    {
        const auto origin=actionBindings_.find(pending.control);
        const bool sameTarget=origin!=actionBindings_.end()&&origin->second.group==group&&origin->second.target==pending.target;
        const auto indicator=sameTarget?origin->second.indicator:std::string{};
        const auto* control=scene_.Find(pending.control);
        const bool visibleButton=control&&control->role==ui::Role::Button;
        for(auto& node:scene_.nodes)
        {
            const auto binding=actionBindings_.find(node.id);
            if(binding!=actionBindings_.end()&&binding->second.group==group)node.enabled=false;
            // Transport controls acknowledge presses with their existing icon
            // state. Keep the task guard, without replacing song/action text.
            if(pending.topic=="media.sessions")continue;
            if(!sameTarget||(node.id!=pending.control&&node.id!=indicator))continue;
            if(node.id==indicator&&visibleButton)continue;
            const auto label=!node.accessibilityLabel.empty()?node.accessibilityLabel:!node.text.empty()?node.text:node.tooltip;
            node.tooltip=label.empty()?working:label+L" · "+working;
            if(node.id==pending.control){node.accessibilityLabel=node.tooltip;node.busy=true;}
            if(node.role==ui::Role::Button)node.text=working;
            else if(node.role==ui::Role::Text&&node.id.ends_with(".label"))node.text=node.tooltip;
            else if(!node.switchStyle&&!node.text.empty())
            {
                node.detail=working;
                node.detailGlyph.clear();
            }
        }
    }
}
void SystemPanelModel::OpenSettings(const wchar_t* uri)
{if(closed_)return;const auto open=source_.settings;if(open)open(uri);}
ui::Node& SystemPanelModel::Add(std::string id,ui::Role role,D2D1_RECT_F rect,std::wstring text,std::wstring glyph)
{ ui::Node node;node.id=std::move(id);node.role=role;node.bounds=rect;node.text=std::move(text);node.glyph=std::move(glyph);node.tooltip=node.text;
  if(action_!=StatusBarAction::Calendar&&action_!=StatusBarAction::Tray&&!IsSystemResourceAction(action_))node.fontSize=13;
  scene_.nodes.push_back(std::move(node));return scene_.nodes.back(); }
void SystemPanelModel::Command(std::string id,std::function<void()> fn)
{ actions_[std::move(id)]=[fn=std::move(fn)](auto){fn();}; }
bool SystemPanelModel::Invoke(std::string_view id,std::optional<float> value)
{
    if(closed_||dismissRequested_)return false;
    const std::string key(id);const auto* node=scene_.Find(key);
    if(!node||!node->Interactive()||(value&&(node->role!=ui::Role::Slider||!std::isfinite(*value))))return false;
    if(value)*value=std::clamp(*value,0.f,1.f);
    const auto it=actions_.find(key);if(it==actions_.end())return false;
    const auto target=sliderTargets_.contains(key)?sliderTargets_.at(key):std::string{};
    // Navigation/close rebuilds or clears actions_ during the call.
    const auto fn=it->second;const auto previous=std::exchange(invokingControl_,key);lastStarted_=0;fn(value);
    if(closed_)return false;
    invokingControl_=previous;
    if(value){if(lastStarted_)pendingValues_[key]={lastStarted_,*value,target};else pendingValues_.erase(key);}
    Refresh(available_);return true;
}
void SystemPanelModel::Select(std::string page)
{ if(closed_)return;CancelControlInput();if(CalendarEditing())LeaveCalendarEditor(false);dismissRequested_=false;++navigation_;page_=std::move(page);scroll_=0;scan_=page_=="wifi";ClearError();Refresh(available_); }
void SystemPanelModel::CancelControlInput()
{
    if(!controlDraft_)return;
    const auto task=controlDraft_->task;controlDraft_.reset();
    if(task)
    {
        feedback_.Take(task);
        std::erase_if(pendingActions_,[&](const auto& item){return item.second.task==task;});
        const auto cancel=source_.cancel;if(cancel)cancel(task);
    }
}
bool SystemPanelModel::BeginPowerConfirmation(std::string_view task,bool dismissOnCancel)
{
    if(closed_||(task!="system.power.sleep"&&task!="host.power.hibernate"&&task!="system.power.restart"&&task!="system.power.shutdown"))return false;
    CancelControlInput();dismissRequested_=false;page_="power-actions";scroll_=0;
    Start(std::string(task),{},"power.confirmation");
    if(controlDraft_)controlDraft_->returnRoute=dismissOnCancel?ControlDraft::ReturnRoute::ClosePanel:ControlDraft::ReturnRoute::PreviousPage;
    Refresh(available_);return controlDraft_.has_value();
}
bool SystemPanelModel::TakeDismissRequest(){return std::exchange(dismissRequested_,false);}
bool SystemPanelModel::ControlBack()
{
    if(!controlDraft_&&page_!="wifi-hidden")return false;
    const bool dismiss=controlDraft_&&controlDraft_->returnRoute==ControlDraft::ReturnRoute::ClosePanel;
    const bool hidden=page_=="wifi-hidden";CancelControlInput();
    if(dismiss){dismissRequested_=true;return true;}
    if(hidden){page_="wifi";scroll_=0;}
    ClearError();Refresh(available_);return true;
}
std::string SystemPanelModel::ControlFocusTarget() const
{
    if(!controlDraft_)return {};
    if(controlDraft_->task)return "control.cancel";
    if(controlDraft_->hidden)return "control.ssid";
    return controlDraft_->request.name=="network.wifi.connect"?controlDraft_->passwordId:"control.cancel";
}
std::vector<SystemCalendarInputField> SystemPanelModel::ControlInputFields() const
{
    std::vector<SystemCalendarInputField> fields;if(!controlDraft_)return fields;
    for(const auto& id:{std::string("control.ssid"),controlDraft_->passwordId})
    {
        const auto* node=scene_.Find(id);if(!node)continue;
        SystemCalendarInputField field;field.id=id;field.label=node->accessibilityLabel;
        field.bounds=node->bounds;field.clip=node->clip;field.enabled=node->enabled;
        field.password=id==controlDraft_->passwordId;field.limit=field.password?63:32;
        if(!field.password)field.text=controlDraft_->ssid;
        fields.push_back(std::move(field));
    }
    return fields;
}
bool SystemPanelModel::SetControlInput(std::string_view id,std::wstring& text)
{
    if(!id.starts_with("control."))return false;
    if(controlDraft_&&!controlDraft_->task&&!closed_)
    {
        if(id==controlDraft_->passwordId)controlDraft_->request.password=system_control::Secret(text);
        else if(id=="control.ssid")controlDraft_->ssid=text;
        controlDraft_->error.clear();
    }
    // No password enters scene strings, the EDIT descriptor, UIA or settings.
    if(id.starts_with("control.password:")&&!text.empty())SecureZeroMemory(text.data(),text.size()*sizeof(wchar_t));
    return true;
}
void SystemPanelModel::ConfirmControl()
{
    if(!controlDraft_||controlDraft_->task||closed_)return;
    auto& draft=*controlDraft_;const bool connect=draft.request.name=="network.wifi.connect";
    if(connect)
    {
        const auto adapter=Wifi();
        if(draft.request.arguments["interfaceId"]!=interface_||!j::Flag(adapter,"available")||!j::Flag(adapter,"enabled"))
        {draft.error=_LW("controlCenter.unavailable");return;}
        if(draft.hidden)
        {
            const int count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,draft.ssid.data(),static_cast<int>(draft.ssid.size()),nullptr,0,nullptr,nullptr);
            if(count<=0||count>32)return;
            std::string ssid(static_cast<std::size_t>(count),' ');
            WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,draft.ssid.data(),static_cast<int>(draft.ssid.size()),ssid.data(),count,nullptr,nullptr);
            draft.request.arguments["ssid"]=std::move(ssid);
        }
        else
        {
            const auto networks=system_control::WifiPresentationNetworks(adapter);
            const auto found=std::find_if(networks.begin(),networks.end(),[&](const auto& n){return j::String(n,"id")==draft.request.arguments["networkId"]&&j::String(n,"security")==draft.request.arguments["security"]&&j::Flag(n,"connectable");});
            if(found==networks.end()){draft.error=_LW("controlCenter.unavailable");return;}
        }
        const auto password=draft.request.password.View();
        if(draft.request.arguments["security"]!="open"&&(password.size()<8||password.size()>63||std::any_of(password.begin(),password.end(),[](wchar_t ch){return ch<32||ch>126;})))
        {draft.error=_LW("controlCenter.invalidPassword");return;}
    }
    system_control::Request request;request.name=draft.request.name;request.arguments=draft.request.arguments;
    request.password=std::move(draft.request.password);request.hostConfirmed=true;
    const auto control=draft.control;
    if(draft.binding)actionBindings_[control]=*draft.binding;
    lastStarted_=0;SubmitControl(std::move(request),control);
    if(closed_||!controlDraft_)return;
    controlDraft_->task=lastStarted_;
    // Recreate the protected child after submission to erase its old contents.
    controlDraft_->passwordId="control.password:"+std::to_string(++controlSerial_);
    if(!lastStarted_)controlDraft_->error.clear();
}
void SystemPanelModel::ControlForm(float& y,bool inCard)
{
    if(!controlDraft_)return;auto& draft=*controlDraft_;const float left=inCard?24.f:16.f,width=scene_.width-2*left;
    const bool connect=draft.request.name=="network.wifi.connect",busy=draft.task!=0;
    if(draft.binding)actionBindings_[draft.control]=*draft.binding;
    const auto field=[&](const std::string& id,const wchar_t* label)
    {
        Add(id+".label",ui::Role::Text,Rect(left,y,width,22),label).fontSize=12;y+=26;
        auto& node=Add(id,ui::Role::Button,Rect(left,y,width,36));node.accessibilityLabel=label;node.enabled=!busy;
        y+=44;
    };
    if(draft.hidden)
    {
        field("control.ssid",_LW("controlCenter.ssid"));
        Add("control.security.label",ui::Role::Text,Rect(left,y,width,22),_LW("controlCenter.security")).fontSize=12;y+=26;
        for(const auto* security:{"open","wpa2","wpa3"})
        {
            const std::string id="control.security:"+std::string(security);
            auto& node=Add(id,ui::Role::ListItem,Rect(left,y,width,36),std::string_view(security)=="open"?_LW("controlCenter.openNetwork"):std::string_view(security)=="wpa2"?L"WPA2-Personal":L"WPA3-Personal");
            node.selected=draft.request.arguments["security"]==security;node.enabled=!busy;
            Command(id,[this,value=std::string(security)]{if(controlDraft_&&!controlDraft_->task){controlDraft_->request.arguments["security"]=value;controlDraft_->request.password.Clear();controlDraft_->passwordId="control.password:"+std::to_string(++controlSerial_);controlDraft_->error.clear();}});y+=38;
        }
        y+=8;
    }
    if(connect&&draft.request.arguments["security"]!="open")field(draft.passwordId,_LW("controlCenter.password"));
    if(!connect)
    {
        if(draft.request.name=="network.wifi.forget"){Add("control.target",ui::Role::Text,Rect(left,y,width,28),Wide(draft.request.arguments["profileName"]));y+=32;}
        const auto* key=draft.request.name=="network.wifi.forget"?"controlCenter.confirmForget":draft.request.name=="system.power.sleep"?"controlCenter.confirmSleep":draft.request.name=="host.power.hibernate"?"controlCenter.confirmHibernate":draft.request.name=="system.power.restart"?"controlCenter.confirmRestart":"controlCenter.confirmShutdown";
        auto& text=Add("control.confirmation",ui::Role::Text,Rect(left,y,width,68),_LW(key));text.wrap=true;y+=76;
    }
    if(!draft.error.empty()){auto& error=Add("control.error",ui::Role::Text,Rect(left,y,width,52),draft.error);error.wrap=true;error.fontSize=12;y+=60;}
    constexpr float buttonGap=8.f;
    const float buttonWidth=(width-buttonGap)/2;
    Add("control.cancel",ui::Role::Button,Rect(left,y,buttonWidth,36),_LW("settings.dialog.cancel")).centered=true;Command("control.cancel",[this]{ControlBack();});
    auto& confirm=Add("control.confirm",ui::Role::Button,Rect(left+buttonWidth+buttonGap,y,buttonWidth,36),_LW(connect?"controlCenter.connect":"settings.dialog.confirm"));confirm.enabled=!busy;confirm.busy=busy;confirm.centered=confirm.accent=true;
    if(draft.hidden){const int count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,draft.ssid.data(),static_cast<int>(draft.ssid.size()),nullptr,0,nullptr,nullptr);confirm.enabled=confirm.enabled&&count>0&&count<=32;}
    Command("control.confirm",[this]{ConfirmControl();});y+=44;
}
void SystemPanelModel::Scroll(float delta)
{
    if(closed_||!std::isfinite(delta))return;
    const float next=std::clamp(scroll_+delta,0.f,maxScroll_);
    if(next==scroll_)return;
    scroll_=next;Refresh(available_);
}
bool SystemPanelModel::Reveal(std::string_view id)
{
    const auto* node=scene_.Find(id);
    if (!closed_ && node && action_ == StatusBarAction::Tray && id.starts_with("tray:"))
        return RevealTrayIcon(*node);
    if(closed_||!node||node->clip.bottom<=node->clip.top||maxScroll_<=0)return false;
    const auto& clip=node->clip;
    const float delta=node->bounds.top<clip.top?node->bounds.top-clip.top:
        node->bounds.bottom>clip.bottom?(std::min)(node->bounds.top-clip.top,node->bounds.bottom-clip.bottom):0.f;
    const auto previous=scroll_;Scroll(delta);return previous!=scroll_;
}
ui::InputResult SystemPanelModel::HandleKey(ui::Input& input,unsigned key,bool shift)
{
    if(closed_)return {};
    if(calendarPicker_&&calendarPicker_->Type()==ui::DateTimePicker::Kind::Time)
    {
        if(key==VK_TAB&&input.Focused().starts_with("picker."))
        {
            const auto target=calendarPicker_->TimeTabTarget(input.Focused(),shift);
            input.Sync(scene_);input.Focus(target,true);Reveal(target);input.Sync(scene_);return {};
        }
        if(calendarPicker_->TimeKey(input.Focused(),key))
        {
            Refresh(available_);input.Sync(scene_);input.Focus(calendarPicker_->FocusTarget(),true);
            Reveal(input.Focused());input.Sync(scene_);return {};
        }
    }
    const auto previousFocus=input.Focused();
    auto result=input.Key(scene_,key,shift);
    const bool focusMoved=previousFocus!=input.Focused();
    // A slider owns its direction and range keys, including at either limit.
    // Otherwise a list can scroll without triggering a device control.
    const auto* focused=scene_.Find(input.Focused());
    const bool fixedCalendar=action_==StatusBarAction::Calendar&&focused&&
        ((bodyLeft_>0&&(focused->bounds.right<=bodyLeft_||focused->bounds.bottom<=bodyStart_))||
            (calendarStacked_&&scene_.cards.size()>1&&focused->clip.bottom<=focused->clip.top&&
                (settings_.position==DockPosition::Bottom?focused->bounds.top>=scene_.cards.back().top:
                    focused->bounds.bottom<=scene_.cards.front().bottom)));
    if(result.kind==ui::InputResult::Kind::None&&!fixedCalendar&&!focusMoved)
    {
        const float page=(std::max)(42.f,scrollViewport_.bottom-scrollViewport_.top-32);
        if(key==VK_UP||key==VK_DOWN)Scroll(key==VK_UP?-42.f:42.f);
        else if(key==VK_PRIOR||key==VK_NEXT)Scroll(key==VK_PRIOR?-page:page);
        else if(key==VK_HOME||key==VK_END)Scroll(key==VK_HOME?-scroll_:maxScroll_-scroll_);
    }
    if(key==VK_TAB||focusMoved||result.kind!=ui::InputResult::Kind::None)Reveal(input.Focused());
    input.Sync(scene_);return result;
}
void SystemPanelModel::Wheel(D2D1_POINT_2F point,float notches)
{
    if(closed_||!std::isfinite(notches)||notches==0)return;
    if(calendarPicker_)
        if(const auto* target=scene_.Hit(point,false);target&&calendarPicker_->TimeWheel(target->id,notches))
        {Refresh(available_);return;}
    const auto* node=scene_.Hit(point);
    if(node&&node->role==ui::Role::Slider)
    {
        const auto next=std::clamp(node->value+notches*.02f,0.f,1.f);
        if(next!=node->value)Invoke(node->id,next);
    }
    else if(action_!=StatusBarAction::Calendar||
        (calendarStacked_&&scene_.cards.size()>1?
            point.y>=scrollViewport_.top&&point.y<scrollViewport_.bottom:
            bodyLeft_<=0||(point.x>=scrollViewport_.left&&point.x<scrollViewport_.right&&
                point.y>=scrollViewport_.top&&point.y<scrollViewport_.bottom)))Scroll(-notches*42.f);
}
widget_scroll_rules::ScrollbarAxisGeometry SystemPanelModel::ScrollbarGeometry() const
{
    const auto extent=static_cast<int>(std::lround(scrollViewport_.bottom-scrollViewport_.top));
    return widget_scroll_rules::ResolveScrollbarAxisGeometry(
        static_cast<int>(std::lround(scrollViewport_.top)),static_cast<int>(std::lround(scrollViewport_.bottom)),
        extent+static_cast<int>(std::lround(maxScroll_)),extent,static_cast<int>(std::lround(scroll_)));
}
void SystemPanelModel::DragScrollbar(int startOffset,int pointerDelta)
{
    Scroll(static_cast<float>(widget_scroll_rules::ApplyScrollbarThumbDrag(startOffset,pointerDelta,ScrollbarGeometry()))-scroll_);
}
void SystemPanelModel::UpdateSettings(const StatusBarSettings& settings)
{
    const bool gpuChanged = (action_ == StatusBarAction::Gpu || action_ == StatusBarAction::Memory ||
        action_ == StatusBarAction::ProcessorPower) &&
        (settings_.gpuAdapterId != settings.gpuAdapterId || settings_.ShowsGpuDetails() != settings.ShowsGpuDetails());
    if(closed_||(settings_.position==settings.position&&settings_.trayOrder==settings.trayOrder&&settings_.pinnedTrayItems==settings.pinnedTrayItems&&
        settings_.trayHorizontalScroll==settings.trayHorizontalScroll&&settings_.trayPanels==settings.trayPanels&&
        settings_.quickControlOrder==settings.quickControlOrder&&settings_.hiddenQuickControls==settings.hiddenQuickControls&&!gpuChanged))return;
    settings_.position=settings.position;
    settings_.trayOrder=settings.trayOrder;settings_.pinnedTrayItems=settings.pinnedTrayItems;
    settings_.trayHorizontalScroll=settings.trayHorizontalScroll;settings_.trayPanels=settings.trayPanels;
    settings_.quickControlOrder=settings.quickControlOrder;settings_.hiddenQuickControls=settings.hiddenQuickControls;
    settings_.gpuAdapterId = settings.gpuAdapterId;
    settings_.gpu = settings.gpu;
    settings_.memory = settings.memory;
    settings_.processorPower = settings.processorPower;
    settings_.gpuTemperature = settings.gpuTemperature;
    settings_.gpuPower = settings.gpuPower;
    settings_.gpuFrequency = settings.gpuFrequency;
    NormalizeStatusBarSettings(settings_);
    Refresh(available_);
}
void SystemPanelModel::Header(std::wstring title)
{
    Add("back",ui::Role::Icon,Rect(12,10,36,36),L"",L"\uE76B").tooltip=_LW("controlCenter.overview");Command("back",[this]{if(!ControlBack())Select(page_=="wifi-adapters"?"wifi":"");});
    const auto* quick=FindSystemQuickControl(page_);
    const wchar_t* uri=quick?quick->settings:page_=="audio"?L"ms-settings:sound":page_=="brightness"?L"ms-settings:display":page_.starts_with("wifi")?L"ms-settings:network-wifi":page_=="bluetooth"?L"ms-settings:bluetooth":page_=="power"?L"ms-settings:powersleep":nullptr;
    const float settingsLeft=scene_.width-(page_=="wifi"||page_=="bluetooth"?112.f:52.f);
    auto& node=Add("title",ui::Role::Text,Rect(58,10,uri?settingsLeft-(page_=="wifi"?110.f:70.f):scene_.width-126,36),std::move(title));node.bold=true;node.fontSize=16;
    if(uri)
    {
        auto& settings=Add("header.settings",ui::Role::Icon,Rect(settingsLeft,10,36,36),L"",L"\uE713");
        settings.tooltip=settings.accessibilityLabel=_LW("controlCenter.moreSettings");
        const std::wstring target=uri;Command("header.settings",[this,target]{OpenSettings(target.c_str());});
    }
    bodyStart_=56;
}
void SystemPanelModel::Radio(std::string_view key,D2D1_RECT_F rect,bool compact)
{
    const bool wifi=key=="wifi";const auto snapshot=source_.current?source_.current(wifi?"network.wifi":"bluetooth.devices"):std::nullopt;
    const auto v=snapshot&&snapshot->available?snapshot->value:j::Object();
    const auto& radios=Items(v,wifi?"interfaces":"radios");const JsonValue* radio=nullptr;
    for(const auto& r:radios)if(!wifi||interface_.empty()||j::String(r,"id")==interface_)
    {if(!radio)radio=&r;if(j::Flag(r,"available")){radio=&r;break;}}
    const auto* enabled=radio?radio->Find("enabled"):nullptr;
    const bool available=radio&&j::Flag(*radio,"available")&&enabled&&enabled->IsBoolean(),on=available&&enabled->boolean;
    const auto status=_LW(available?(on?"controlCenter.on":"controlCenter.off"):
        snapshot&&snapshot->available&&snapshot->error.empty()&&radios.empty()?"controlCenter.noHardware":"controlCenter.unavailable");
    std::wstring label=_LW(wifi?"statusBar.wifiControls":"statusBar.bluetoothControls");
    if(wifi&&radio)for(const auto& n:Items(*radio,"networks"))if(j::Flag(n,"connected")){label=Wide(j::String(n,"ssid"));break;}
    if(!wifi)for(const auto& d:Items(v,"devices"))if(j::Flag(d,"connected")){label=Wide(j::String(d,"name"));break;}
    const auto id="radio:"+std::string(key);auto& button=Add(id,ui::Role::Toggle,rect,compact?L"":label,wifi?L"\uE701":L"\uE702");
    button.enabled=available;button.selected=on;button.switchStyle=compact;button.tooltip=label+L" · "+status;
    button.accessibilityLabel=_LW(wifi?"statusBar.wifiControls":"statusBar.bluetoothControls");
    if(!compact)button.detail=status;
    const auto radioId=radio?j::String(*radio,"id"):std::string{};
    if(!radioId.empty())
    {const auto group=(wifi?"wifi.radio:":"bluetooth.radio:")+radioId;BindAction(id,group,radioId,{},group);}
    Command(id,[this,wifi,radioId,on]{Start(wifi?"network.wifi.setRadio":"bluetooth.setRadio",{{wifi?"interfaceId":"radioId",radioId},{"enabled",on?"0":"1"}});});
}
void SystemPanelModel::UnavailableControl(std::string_view key,std::wstring label,std::wstring glyph,std::wstring reason,float& y)
{
    const auto prefix=std::string(key);
    Add(prefix+".icon",ui::Role::Text,Rect(16,y,32,44),L"",std::move(glyph));
    Add(prefix+".label",ui::Role::Text,Rect(56,y,scene_.width-72,22),std::move(label)).fontSize=12;
    auto& detail=Add(prefix+".unavailable",ui::Role::Text,Rect(56,y+22,scene_.width-72,22),std::move(reason));
    detail.fontSize=12;detail.secondary=true;y+=52;
}
void SystemPanelModel::Volume(std::string_view direction,float& y)
{
    const auto prefix="audio."+std::string(direction);const auto state=source_.current?source_.current(prefix+".volume"):std::nullopt;
    const auto endpoint=state?j::String(state->value,"endpointId"):std::string{};
    const bool valid=state&&state->available&&!endpoint.empty()&&InRange(Number(state->value,"volume")),muted=valid&&j::Flag(state->value,"muted");
    const float volume=valid?static_cast<float>(Number(state->value,"volume")):0;
    const auto label=std::wstring(_LW(direction=="input"?"controlCenter.input":"statusBar.volume"));
    const bool loading=page_.empty()&&!state;
    if(!valid&&!loading)
    {
        UnavailableControl(prefix,label,direction=="input"?L"\uE720":L"\uE992",_LW("controlCenter.unavailable"),y);
        return;
    }
    const float sliderRight=scene_.width-(page_.empty()?50.f:16.f),valueRight=scene_.width-16;
    Add(prefix+".label",ui::Role::Text,Rect(16,y,valueRight-76,22),label).fontSize=12;
    if(valid)
    {
        auto& number=Add(prefix+".value",ui::Role::Text,Rect(valueRight-52,y,52,22),Percent(volume*100));
        number.fontSize=12;number.trailing=true;
    }
    y+=22;
    if(loading)
    {
        Add(prefix+".icon",ui::Role::Text,Rect(8,y,40,40),L"",L"\uE995").secondary=true;
        Add(prefix+".loading",ui::Role::Separator,Rect(66,y+20,sliderRight-76,1));
        y+=46;
        return;
    }
    const wchar_t* speaker=muted?L"\uE74F":volume<=0?L"\uE992":volume<.34f?L"\uE993":volume<.67f?L"\uE994":L"\uE995";
    auto& mute=Add(prefix+".mute",ui::Role::Icon,Rect(8,y,40,40),L"",direction=="input"?(muted?L"\uF781":L"\uE720"):speaker);
    mute.enabled=valid;mute.tooltip=label+L" · "+_LW(muted?"controlCenter.unmute":"controlCenter.mute");
    if(valid)BindAction(prefix+".mute",prefix+".mute:"+endpoint,endpoint,prefix+".label");
    Command(prefix+".mute",[this,prefix,endpoint]{const auto s=source_.current?source_.current(prefix+".volume"):std::nullopt;if(s&&s->available&&j::String(s->value,"endpointId")==endpoint&&InRange(Number(s->value,"volume")))Start(prefix+".setMute",{{"muted",j::Flag(s->value,"muted")?"0":"1"}});});
    const auto sliderId=prefix+".volume:"+endpoint;
    auto& slider=Add(sliderId,ui::Role::Slider,Rect(56,y,sliderRight-56,40));slider.enabled=valid;slider.value=volume;slider.tooltip=slider.accessibilityLabel=label;
    sliderTargets_[sliderId]=valid?endpoint:std::string{};valueControls_[prefix+".value"]=sliderId;
    actions_[sliderId]=[this,prefix,endpoint](auto value){const auto s=source_.current?source_.current(prefix+".volume"):std::nullopt;if(value&&s&&s->available&&j::String(s->value,"endpointId")==endpoint&&InRange(Number(s->value,"volume")))Start(prefix+".setVolume",{{"volume",std::to_string(*value)}});};
    if(page_.empty()){Add("audio.more",ui::Role::Icon,Rect(scene_.width-44,y,36,40),L"",L"\uE76C").tooltip=_LW("statusBar.audioControls");Command("audio.more",[this]{Select("audio");});}y+=46;
}
void SystemPanelModel::Overview(float& y)
{
    std::vector<std::string> radios;
    if(settings_.wifiControls)radios.push_back("wifi");if(settings_.bluetoothControls)radios.push_back("bluetooth");
    const float radioWidth=radios.size()==2?(scene_.width-40)/2:scene_.width-32;
    for(std::size_t i=0;i<radios.size();++i)
    {
        const auto& key=radios[i];const float left=16+static_cast<float>(i)*(radioWidth+8);
        Radio(key,Rect(left,y,radioWidth-32,56),false);
        auto& radio=scene_.nodes.back();
        if(!radio.enabled)
        {
            const auto snapshot=source_.current?source_.current(key=="wifi"?"network.wifi":"bluetooth.devices"):std::nullopt;
            const auto value=snapshot&&snapshot->available?snapshot->value:j::Object();
            const auto& devices=Items(value,key=="wifi"?"interfaces":"radios");
            const bool denied=(snapshot&&snapshot->error=="accessDenied")||std::any_of(devices.begin(),devices.end(),[](const auto& device){return j::String(device,"error")=="accessDenied";});
            if(!denied)
            {
                // Missing hardware is an informational card, not a faded switch
                // with a chevron that suggests another working control.
                radio.bounds.right=left+radioWidth;radio.role=ui::Role::Card;radio.enabled=true;
                actions_.erase(radio.id);continue;
            }
        }
        radio.joinRight=true;
        auto& more=Add(key+".more",ui::Role::Button,Rect(left+radioWidth-32,y,32,56),L"",L"\uE76C");
        more.accent=scene_.Find("radio:"+key)->selected;more.joinLeft=true;more.tooltip=_LW(key=="bluetooth"?"statusBar.bluetoothControls":"statusBar.wifiControls");
        Command(key+".more",[this,key]{Select(key);});
    }
    if(!radios.empty())y+=68;
    if(settings_.audioControls)Volume("output",y);
    if(settings_.brightnessControls)
    {
        const auto state=source_.current?source_.current("system.display.brightness"):std::nullopt;
        const JsonValue empty;
        const auto& monitors=Items(state&&state->available?state->value:empty,"monitors");
        const auto monitor=std::find_if(monitors.begin(),monitors.end(),[](const auto& v){return j::Flag(v,"available")&&!j::String(v,"id").empty()&&InRange(Number(v,"brightness"),100);});
        const bool valid=monitor!=monitors.end();
        if(valid||!state)
        {
            Add("brightness.label",ui::Role::Text,Rect(16,y,scene_.width-144,22),_LW("statusBar.brightnessControls")).fontSize=12;
            const float level=valid?static_cast<float>(j::Numeric(*monitor,"brightness")):0;
            if(valid)
            {
                auto& number=Add("brightness.value",ui::Role::Text,Rect(scene_.width-68,y,52,22),Percent(level));
                number.fontSize=12;number.trailing=true;
            }
            y+=22;
            Add("brightness.icon",ui::Role::Text,Rect(8,y,40,40),L"",L"\uE706").secondary=!valid;
            const auto sliderBounds=Rect(56,y,scene_.width-106,40);
            if(valid)
            {
                const auto id=j::String(*monitor,"id"),sliderId="brightness.level:"+id;
                auto& slider=Add(sliderId,ui::Role::Slider,sliderBounds);
                slider.value=level/100;slider.tooltip=slider.accessibilityLabel=_LW("statusBar.brightnessControls");
                sliderTargets_[sliderId]=id;valueControls_["brightness.value"]=sliderId;
                actions_[sliderId]=[this,id](auto v){const auto current=Current("system.display.brightness");const auto& displays=Items(current,"monitors");if(v&&std::any_of(displays.begin(),displays.end(),[&](const auto& d){return j::String(d,"id")==id&&j::Flag(d,"available");}))Start("system.display.setBrightness",{{"monitorId",id},{"brightness",std::to_string(*v*100)}});};
                Add("brightness.more",ui::Role::Icon,Rect(scene_.width-44,y,36,40),L"",L"\uE76C").tooltip=_LW("statusBar.brightnessControls");
                Command("brightness.more",[this]{Select("brightness");});
            }
            else
            {
                Add("brightness.loading",ui::Role::Separator,Rect(66,y+20,scene_.width-126,1));
            }
            y+=48;
        }
    }
    QuickControls(y);
    if(settings_.powerControls||source_.nativeControls)
    {Add("divider",ui::Role::Separator,Rect(16,y,scene_.width-32,1));y+=8;}
    if(settings_.powerControls)
    {
    const auto power=Current("system.power.plans");const auto* battery=power.Find("batteryPercent");
    const bool valid=j::Flag(power,"batteryPresent")&&battery&&battery->IsNumber()&&InRange(battery->number,100);
    if(valid)
    {
    const auto visual=ResolveStatusBarBatteryVisual(valid?battery->number:-1,j::Flag(power,"charging"),j::Flag(power,"onAC"));
    const wchar_t glyph=valid?(battery->number==100?L'\uE83F':static_cast<wchar_t>(0xE850+std::clamp(static_cast<int>(battery->number/10),0,9))):L'\uE996';
    auto& batteryNode=Add("battery",ui::Role::Text,Rect(16,y,scene_.width-128,36),valid?Percent(battery->number):L"—",std::wstring(1,glyph));
    batteryNode.batteryStyle=true;batteryNode.value=valid?static_cast<float>(battery->number/100):-1;
    batteryNode.charging=visual.tone==StatusBarBatteryTone::Charging;
    batteryNode.pluggedIn=visual.pluggedIn;
    batteryNode.positiveGlyph=visual.tone==StatusBarBatteryTone::FullyCharged;
    batteryNode.tooltip=batteryNode.accessibilityLabel=std::wstring(_LW(visual.label))+L" · "+batteryNode.text;
    }
    Add("power.more",ui::Role::Icon,Rect(scene_.width-(source_.nativeControls?100.f:52.f),y,36,36),L"",L"\uE7E8").tooltip=_LW("statusBar.powerControls");
    Command("power.more",[this]{const auto menu=source_.powerMenu;if(menu)menu();else Select("power-actions");});
    }
    if(source_.nativeControls)
    {
        Add("system.settings",ui::Role::Icon,Rect(scene_.width-52,y,36,36),L"",L"\uE713").tooltip=_LW("statusBar.nativeControls");
        Command("system.settings",[this]{const auto open=source_.nativeControls;if(open)open();});
    }
    if(settings_.powerControls||source_.nativeControls)y+=40;
}
bool SystemPanelModel::QuickControlVisible(std::string_view id) const
{
    // Visibility is opt-in: the control must be in the saved order and not
    // explicitly hidden. Controls outside the order (for example the system VPN)
    // stay out of the grid until the management page adds them.
    if(!FindSystemQuickControl(id))return false;
    if(std::find(settings_.quickControlOrder.begin(),settings_.quickControlOrder.end(),id)==settings_.quickControlOrder.end())return false;
    return std::find(settings_.hiddenQuickControls.begin(),settings_.hiddenQuickControls.end(),id)==settings_.hiddenQuickControls.end();
}
void SystemPanelModel::SaveQuickControls()
{
    NormalizeStatusBarSettings(settings_);
    // The callback merges only the popup-owned preferences into the current
    // settings snapshot; it never replaces a settings-page edit wholesale.
    const auto save=source_.trayChanged;if(save)save(settings_);
}
void SystemPanelModel::QuickControls(float& y)
{
    Add("quick.heading",ui::Role::Text,Rect(16,y,scene_.width-60,28),_LW("controlCenter.quickControls")).fontSize=12;
    auto& manage=Add("quick.manage",ui::Role::Icon,Rect(scene_.width-44,y,32,32),L"",L"\uE70F");
    manage.paintInset={4,2,4,6};
    manage.glyphSize=13;
    manage.tooltip=manage.accessibilityLabel=_LW("controlCenter.manageButtons");Command(manage.id,[this]{Select("quick-manage");});y+=32;
    constexpr int columns=4;const float slot=(scene_.width-16)/columns;int index=0;
    for(const auto& id:settings_.quickControlOrder)
    {
        if(!QuickControlVisible(id))continue;
        const auto& control=*FindSystemQuickControl(id);
        const auto snapshot=source_.current?source_.current(control.topic):std::nullopt;
        const auto state=snapshot&&snapshot->available?snapshot->value:j::Object();
        const bool available=snapshot&&snapshot->available;
        const bool microphone=id=="microphone";
        const auto* checked=state.Find(microphone?"muted":"enabled");
        const bool usable=available&&(control.menu||(checked&&checked->IsBoolean()))&&(!microphone||(!j::String(state,"endpointId").empty()&&InRange(Number(state,"volume"))));
        const bool enabled=usable&&j::Flag(state,microphone?"muted":"enabled");
        const bool busy=j::Flag(state,"busy");
        const float top=y+(index/columns)*76.f;
        const auto name=std::wstring(_LW(control.label));
        std::wstring status=_LW(!snapshot?"controlCenter.loading":!usable?"controlCenter.unavailable":busy?"controlCenter.working":enabled?"controlCenter.on":"controlCenter.off");
        if(id=="projection"&&available)status=_LW(("controlCenter.projection."+j::String(state,"mode")).c_str());
        if(id=="vpn"&&available)status=_LW(enabled?"controlCenter.connected":"controlCenter.disconnected");
        if(id=="power"&&available)status=_LW("controlCenter.openMenu");
        if(id=="awake"&&available)status=_LW(j::String(state,"mode")=="timed"?"controlCenter.awake.timed":enabled?"controlCenter.awake.indefinite":"controlCenter.awake.plan");
        const auto nodeId="quick:"+id;
        // Unsupported switches remain navigable to an explanatory settings
        // route; they never acquire a fake checked/off state or submit writes.
        const bool direct=!control.menu&&usable;
        auto& button=Add(nodeId,direct?ui::Role::Toggle:ui::Role::Button,Rect(8+(index%columns)*slot+(slot-58)/2,top,58,44),L"",control.glyph);
        button.selected=enabled;button.accent=enabled;button.busy=busy;button.enabled=!busy;
        button.tooltip=button.accessibilityLabel=name+L" · "+status;
        if(control.menu||!usable)button.tooltip+=L" · "+std::wstring(_LW("controlCenter.openMenu"));
        if(direct)
        {
            const auto target=microphone?j::String(state,"endpointId"):id;
            BindAction(nodeId,"quick."+id,target);
            Command(nodeId,[this,id,target]{
                const auto& currentControl=*FindSystemQuickControl(id);
                const auto actual=source_.current?source_.current(currentControl.topic):std::nullopt;
                if(!actual||!actual->available||j::Flag(actual->value,"busy"))return;
                const auto* checked=actual->value.Find(id=="microphone"?"muted":"enabled");if(!checked||!checked->IsBoolean())return;
                if(id=="microphone")
                {
                    if(j::String(actual->value,"endpointId")!=target||!InRange(Number(actual->value,"volume")))return;
                    Start(currentControl.task,{{"muted",j::Flag(actual->value,"muted")?"0":"1"}});
                }
                else
                {
                    system_control::Arguments arguments{{"enabled",j::Flag(actual->value,"enabled")?"0":"1"}};
                    Start(currentControl.task,std::move(arguments));
                }
            });
        }
        else Command(nodeId,[this,id]{Select(id);});
        auto& caption=Add("quick.label:"+id,ui::Role::Text,Rect(8+(index%columns)*slot,top+46,slot,22),name);
        caption.fontSize=11;caption.centered=true;caption.tooltip=name+L" · "+status;
        ++index;
    }
    if(!index){Add("quick.empty",ui::Role::Text,Rect(16,y,scene_.width-32,30),_LW("controlCenter.allButtonsHidden")).fontSize=12;y+=36;}
    else y+=static_cast<float>((index+columns-1)/columns)*76;
}
void SystemPanelModel::QuickControlMenu(float& y)
{
    const auto* control=FindSystemQuickControl(page_);if(!control)return;
    const auto snapshot=source_.current?source_.current(control->topic):std::nullopt;
    const auto state=snapshot&&snapshot->available?snapshot->value:j::Object();
    const bool available=snapshot&&snapshot->available;
    if(page_=="projection"&&available)
    {
        for(const auto& mode:Items(state,"modes"))
        {
            const auto id=j::String(mode,"id");if(id!="internal"&&id!="clone"&&id!="extend"&&id!="external")continue;
            const auto nodeId="projection:"+id;
            auto& item=Add(nodeId,ui::Role::ListItem,Rect(16,y,scene_.width-32,44),_LW(("controlCenter.projection."+id).c_str()),L"\uE7F4");
            item.selected=j::String(state,"mode")==id;item.enabled=j::Flag(mode,"available");
            BindAction(nodeId,"quick.projection",id);
            Command(nodeId,[this,id]{const auto current=Current("host.projection");for(const auto& mode:Items(current,"modes"))if(j::String(mode,"id")==id&&j::Flag(mode,"available")){Start("host.projection.set",{{"mode",id}});break;}});
            y+=50;
        }
    }
    else if(page_=="hotspot"&&available)
    {
        const bool on=j::Flag(state,"enabled");
        auto& toggle=Add("hotspot.toggle",ui::Role::Toggle,Rect(16,y,scene_.width-32,44),_LW(control->label));
        toggle.selected=on;toggle.switchStyle=true;toggle.enabled=j::Flag(state,"canToggle")&&!j::Flag(state,"busy");toggle.busy=j::Flag(state,"busy");
        BindAction(toggle.id,"quick.hotspot","hotspot");
        Command(toggle.id,[this]{const auto actual=source_.current?source_.current("host.hotspot"):std::nullopt;if(actual&&actual->available&&j::Flag(actual->value,"canToggle")&&!j::Flag(actual->value,"busy"))Start("host.hotspot.set",{{"enabled",j::Flag(actual->value,"enabled")?"0":"1"}});});y+=54;
        const auto ssid=j::String(state,"ssid");
        if(!ssid.empty()){Add("hotspot.ssid",ui::Role::Text,Rect(16,y,scene_.width-32,32),Wide(ssid),L"\uE701");y+=38;}
        const auto clients=std::to_wstring(static_cast<unsigned>(j::Numeric(state,"clients")));
        Add("hotspot.clients",ui::Role::Text,Rect(16,y,scene_.width-32,30),std::wstring(_LW("controlCenter.connectedDevices"))+L": "+clients).fontSize=12;y+=36;
    }
    else if(page_=="awake"&&available)
    {
        const auto currentMode=j::String(state,"mode");
        const auto choice=[&](std::string id,const char* label,const char* mode,unsigned seconds) {
            auto& item=Add("awake:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,44),_LW(label),L"\uE708");
            item.selected=currentMode==mode&&(std::string_view(mode)!="timed"||j::Numeric(state,"durationSeconds")==seconds);
            BindAction(item.id,"quick.awake",id);
            Command(item.id,[this,mode,seconds]{const auto actual=source_.current?source_.current("host.awake"):std::nullopt;if(!actual||!actual->available)return;
                system_control::Arguments arguments{{"mode",mode},{"keepScreenOn",j::Flag(actual->value,"keepScreenOn")?"1":"0"},{"reason",_L("controlCenter.keepAwake")}};
                if(seconds)arguments["durationSeconds"]=std::to_string(seconds);Start("host.awake.set",std::move(arguments));});y+=48;
        };
        choice("plan","controlCenter.awake.plan","plan",0);
        choice("indefinite","controlCenter.awake.indefinite","indefinite",0);
        choice("30","controlCenter.awake.30","timed",1800);
        choice("60","controlCenter.awake.60","timed",3600);
        choice("120","controlCenter.awake.120","timed",7200);
        y+=8;auto& screen=Add("awake.screen",ui::Role::Toggle,Rect(16,y,scene_.width-32,44),_LW("controlCenter.awake.screen"));
        screen.switchStyle=true;screen.selected=j::Flag(state,"keepScreenOn");screen.enabled=j::Flag(state,"enabled");
        BindAction(screen.id,"quick.awake","screen");Command(screen.id,[this]{const auto actual=source_.current?source_.current("host.awake"):std::nullopt;
            if(actual&&actual->available&&j::Flag(actual->value,"enabled"))Start("host.awake.setScreen",{{"enabled",j::Flag(actual->value,"keepScreenOn")?"0":"1"}});});y+=52;
        if(currentMode=="timed")
        {
            const unsigned remaining=static_cast<unsigned>(std::clamp(j::Numeric(state,"remainingSeconds"),0.,86400.));
            const auto two=[](unsigned n){return (n<10?L"0":L"")+std::to_wstring(n);};
            Add("awake.remaining",ui::Role::Text,Rect(16,y,scene_.width-32,30),std::wstring(_LW("controlCenter.awake.remaining"))+L": "+two(remaining/3600)+L":"+two(remaining/60%60)+L":"+two(remaining%60)).fontSize=12;y+=36;
        }
    }
    else if(page_=="vpn")VpnPage(y);
    else
    {
        auto& reason=Add("quick.unavailable",ui::Role::Text,Rect(16,y,scene_.width-32,64),_LW("controlCenter.systemControlUnavailable"));
        reason.wrap=true;reason.fontSize=12;y+=72;
        if(snapshot&&snapshot->error=="accessDenied"){auto& denied=Add("quick.denied",ui::Role::Text,Rect(16,y,scene_.width-32,54),_LW("controlCenter.accessDenied"));denied.wrap=true;denied.fontSize=12;y+=62;}
    }
    Add("quick.settings",ui::Role::Button,Rect(16,y,scene_.width-32,40),_LW("settings.taskbar.systemSettings.open"),L"\uE713");
    const std::wstring uri=control->settings;Command("quick.settings",[this,uri]{OpenSettings(uri.c_str());});y+=48;
}
void SystemPanelModel::ManageQuickControls(float& y)
{
    // Configured buttons keep their order; every other supported control is
    // listed after them so it can be shown without a separate settings switch.
    std::vector<std::string> ids=settings_.quickControlOrder;
    for(const auto& control:SystemQuickControls)
        if(std::find(ids.begin(),ids.end(),control.id)==ids.end())ids.emplace_back(control.id);
    for(const auto& id:ids)
    {
        const auto* control=FindSystemQuickControl(id);if(!control)continue;
        const auto found=std::find(settings_.quickControlOrder.begin(),settings_.quickControlOrder.end(),id);
        const bool configured=found!=settings_.quickControlOrder.end();
        const auto position=configured?static_cast<std::size_t>(found-settings_.quickControlOrder.begin()):0;
        const bool visible=QuickControlVisible(id);
        const auto name=std::wstring(_LW(control->label));const auto prefix="quick.manage:"+id;
        const float right=scene_.width-16;
        auto& label=Add(prefix+".label",ui::Role::Text,Rect(16,y,scene_.width-136,40),name,control->glyph);label.fontSize=12;
        for(const int delta:{-1,1})
        {
            const auto nodeId=prefix+(delta<0?".up":".down");
            auto& move=Add(nodeId,ui::Role::Icon,Rect(right-(delta<0?102.f:70.f),y,32,40),L"",delta<0?L"\uE70E":L"\uE70D");
            move.paintInset={2,4,2,4};
            // A control outside the order has no slot to reorder yet.
            move.enabled=configured&&(delta<0?position>0:position+1<settings_.quickControlOrder.size());
            move.tooltip=move.accessibilityLabel=name+L" · "+_LW(delta<0?"controlCenter.moveUp":"controlCenter.moveDown");
            Command(nodeId,[this,id,delta]{auto& order=settings_.quickControlOrder;const auto at=std::find(order.begin(),order.end(),id);if(at==order.end())return;const auto next=at-order.begin()+delta;if(next<0||next>=static_cast<std::ptrdiff_t>(order.size()))return;std::swap(order[static_cast<std::size_t>(at-order.begin())],order[static_cast<std::size_t>(next)]);SaveQuickControls();});
        }
        auto& show=Add(prefix+".visible",ui::Role::CheckBox,Rect(right-38,y,38,40));
        show.paintInset={2,4,0,4};
        show.selected=visible;show.tooltip=show.accessibilityLabel=name+L" · "+_LW(visible?"controlCenter.hideButton":"controlCenter.showButton");
        Command(show.id,[this,id]{
            if(QuickControlVisible(id))
            {
                auto& hidden=settings_.hiddenQuickControls;
                if(std::find(hidden.begin(),hidden.end(),id)==hidden.end())hidden.push_back(id);
            }
            else
            {
                auto& order=settings_.quickControlOrder;
                if(std::find(order.begin(),order.end(),id)==order.end())order.push_back(id);
                std::erase(settings_.hiddenQuickControls,id);
            }
            SaveQuickControls();
        });y+=48;
    }
    y+=8;Add("quick.restore",ui::Role::Button,Rect(16,y,scene_.width-32,38),_LW("controlCenter.restoreButtons"));
    Command("quick.restore",[this]{const StatusBarSettings defaults;settings_.quickControlOrder=defaults.quickControlOrder;settings_.hiddenQuickControls.clear();SaveQuickControls();});y+=46;
}
void SystemPanelModel::Audio(float& y)
{
    const auto value=Current("audio.devices");
    // Keep both everyday adjustments ahead of arbitrarily long endpoint lists.
    // Device selection remains complete in the same accessible scroll flow.
    Volume("output",y);Volume("input",y);
    Add("audio.divider",ui::Role::Separator,Rect(16,y,scene_.width-32,1));y+=12;
    for(const auto* direction:{"output","input"})
    {
        Add(std::string(direction)+".heading",ui::Role::Text,Rect(16,y,scene_.width-32,24),_LW(std::string_view(direction)=="input"?"controlCenter.input":"controlCenter.output")).bold=true;y+=30;
        const auto prefix="audio."+std::string(direction);const auto active=j::String(Current((prefix+".volume").c_str()),"endpointId");
        bool found=false;for(const auto& d:system_control::AudioPresentationDevices(value,direction))
        {
            found=true;const auto endpoint=j::String(d,"id"),id=prefix+".device:"+endpoint;
            auto& node=Add(id,ui::Role::ListItem,Rect(16,y,scene_.width-32,44),Wide(j::String(d,"name")),std::string_view(direction)=="input"?L"\uE720":L"\uE767");node.selected=endpoint==active;
            BindAction(id,prefix+".selectDevice",endpoint);
            Command(id,[this,prefix,endpoint]{Start(prefix+".selectDevice",{{"endpointId",endpoint}});});y+=48;
        }
        if(!found){Add(prefix+".empty",ui::Role::Text,Rect(16,y,scene_.width-32,32),_LW("controlCenter.unavailable"));y+=36;}
        y+=8;
    }
}
void SystemPanelModel::Brightness(float& y)
{
    const auto value=Current("system.display.brightness");const auto& monitors=Items(value,"monitors");
    for(const auto& m:monitors)
    {
        const auto id=j::String(m,"id");const bool valid=!id.empty()&&j::Flag(m,"available")&&InRange(Number(m,"brightness"),100);
        if(!valid)
        {
            UnavailableControl("display:"+id,Wide(j::String(m,"name")),L"\uE7F4",_LW("controlCenter.brightnessUnavailable"),y);
            continue;
        }
        Add("display:"+id,ui::Role::Text,Rect(16,y,scene_.width-102,30),Wide(j::String(m,"name")),L"\uE7F4");
        Add("display.value:"+id,ui::Role::Text,Rect(scene_.width-68,y,52,30),valid?Percent(Number(m,"brightness")):L"—").trailing=true;y+=32;
        const auto sliderId="display.level:"+id;
        auto& slider=Add(sliderId,ui::Role::Slider,Rect(16,y,scene_.width-32,40));slider.enabled=valid;slider.value=valid?static_cast<float>(Number(m,"brightness")/100):0;slider.tooltip=slider.accessibilityLabel=Wide(j::String(m,"name"))+L" · "+_LW("statusBar.brightnessControls");
        sliderTargets_[sliderId]=valid?id:std::string{};valueControls_["display.value:"+id]=sliderId;
        actions_[sliderId]=[this,id](auto v){const auto current=Current("system.display.brightness");const auto& displays=Items(current,"monitors");if(v&&std::any_of(displays.begin(),displays.end(),[&](const auto& d){return j::String(d,"id")==id&&j::Flag(d,"available");}))Start("system.display.setBrightness",{{"monitorId",id},{"brightness",std::to_string(*v*100)}});};y+=48;
    }
    if(monitors.empty()){Add("empty",ui::Role::Text,Rect(16,y,scene_.width-32,56),_LW("controlCenter.unsupportedHint"));y+=64;}
}
void SystemPanelModel::WifiPage(float& y)
{
    const auto snapshot=source_.current?source_.current("network.wifi"):std::nullopt;
    const auto value=snapshot&&snapshot->available?snapshot->value:j::Object();const auto& adapters=Items(value,"interfaces");
    if(page_=="wifi-hidden"){ControlForm(y);return;}
    if(page_=="wifi-adapters")
    {
        for(const auto& a:adapters){const auto id=j::String(a,"id");auto& n=Add("adapter:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,48),Wide(j::String(a,"name")));n.selected=id==interface_;Command(n.id,[this,id]{interface_=id;network_.clear();Select("wifi");});y+=50;}return;
    }
    if(adapters.size()>1){Add("wifi.adapter",ui::Role::Button,Rect(16,y,scene_.width-32,38),Wide(j::String(Wifi(),"name")),L"\uE701");Command("wifi.adapter",[this]{Select("wifi-adapters");});y+=46;}
    Radio("wifi",Rect(scene_.width-64,10,48,36),true);
    const auto current=Wifi();const auto networks=system_control::WifiPresentationNetworks(current);
    const auto* enabled=current.Find("enabled");
    const bool available=snapshot&&snapshot->available&&j::Flag(current,"available")&&enabled&&enabled->IsBoolean();
    const bool powered=available&&enabled->boolean;
    const bool denied=(snapshot&&snapshot->error=="accessDenied")||j::String(current,"error")=="accessDenied";
    const auto radioGroup="wifi.radio:"+interface_;
    auto& scan=Add("wifi.scan",ui::Role::Icon,Rect(scene_.width-152,10,40,36),L"",L"\uE72C");scan.enabled=powered;
    scan.paintInset.right=4;
    scan.tooltip=scan.accessibilityLabel=_LW("controlCenter.scan");
    if(!interface_.empty())BindAction("wifi.scan","wifi.scan:"+interface_,interface_,{},radioGroup);
    Command("wifi.scan",[this]{Start("network.wifi.scan",{{"interfaceId",interface_}});});
    if(denied)
    {Add("wifi.denied",ui::Role::Text,Rect(16,y,scene_.width-32,44),_LW("controlCenter.locationDenied")).fontSize=12;y+=48;Add("wifi.location",ui::Role::Button,Rect(16,y,scene_.width-32,36),_LW("controlCenter.locationSettings"));Command("wifi.location",[this]{OpenSettings(L"ms-settings:privacy-location");});y+=44;}
    for(const auto& n:networks)
    {
        const auto id=j::String(n,"id"),profile=j::String(n,"profileName");const bool connected=j::Flag(n,"connected"),open=id==network_;
        const auto card="wifi.card:"+id;const float cardTop=y;
        Add(card,ui::Role::Card,Rect(16,y,scene_.width-32,open?96.f:52.f)).hoverGroup=card;
        auto& row=Add("wifi.network:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,52),Wide(j::String(n,"ssid")),L"\uE701");
        const auto signal = Number(n, "signal");
        row.detail = Percent(signal);
        if (InRange(signal, 100)) row.detailGlyph = status_bar_glyphs::kWifi;
        if (connected) row.detail += L" · " + std::wstring(_LW("controlCenter.connected"));
        row.hoverGroup=card;
        BindAction("wifi.connect:"+id,"wifi.connection:"+interface_,id,row.id,radioGroup);
        if(!profile.empty())BindAction("wifi.forget:"+id,"wifi.forget:"+interface_,profile,row.id,radioGroup);
        Command(row.id,[this,id]{CancelControlInput();network_=network_==id?std::string{}:id;});y+=52;
        if(open)
        {
            const bool editing=controlDraft_&&controlDraft_->request.name=="network.wifi.connect"&&!controlDraft_->hidden&&controlDraft_->request.arguments["networkId"]==id;
            if(editing)
            {
                ControlForm(y,true);
                for(auto& node:scene_.nodes)if(node.id==card)node.bounds.bottom=y;
                for(auto& node:scene_.nodes)if(node.bounds.top>=cardTop&&node.bounds.bottom<=y)node.hoverGroup=card;
                y+=8;continue;
            }
            auto& button=Add("wifi.connect:"+id,ui::Role::Button,Rect(scene_.width-158,y,134,36),_LW(connected?"controlCenter.disconnect":"controlCenter.connect"));button.enabled=powered&&(connected||j::Flag(n,"connectable"));
            button.hoverGroup=card;
            const auto security=j::String(n,"security");Command(button.id,[this,id,profile,connected,security]{if(connected)Start("network.wifi.disconnect",{{"interfaceId",interface_}});else if(!profile.empty())Start("network.wifi.connect",{{"interfaceId",interface_},{"profileName",profile}});else if(security=="system")OpenSettings(L"ms-settings:network-wifi");else Start("network.wifi.connect",{{"interfaceId",interface_},{"networkId",id}});});
            if(!profile.empty()){auto& forget=Add("wifi.forget:"+id,ui::Role::Icon,Rect(24,y,36,36),L"",L"\uE74D");forget.hoverGroup=card;forget.tooltip=_LW("controlCenter.forget");Command(forget.id,[this,profile]{Start("network.wifi.forget",{{"interfaceId",interface_},{"profileName",profile}});});}y+=44;
        }
        y+=8;
    }
    if(networks.empty()&&!denied)
    {
        const char* label=!snapshot||!snapshot->available||!snapshot->error.empty()?"controlCenter.unavailable":adapters.empty()?"controlCenter.noHardware":
            !available||!j::String(current,"error").empty()?"controlCenter.unavailable":powered?"controlCenter.noDevices":"controlCenter.off";
        Add("wifi.empty",ui::Role::Text,Rect(16,y,scene_.width-32,48),_LW(label));y+=56;
    }
    Add("wifi.hidden",ui::Role::Button,Rect(16,y,scene_.width-32,36),_LW("controlCenter.hiddenNetwork"),L"\uE72E").enabled=powered;
    if(!interface_.empty())BindAction("wifi.hidden","wifi.connection:"+interface_,interface_,{},radioGroup);
    Command("wifi.hidden",[this]{Start("network.wifi.connect",{{"interfaceId",interface_},{"hidden","1"}});});
    y+=44;
}
void SystemPanelModel::Bluetooth(float& y)
{
    const auto value=Current("bluetooth.devices");const auto& radios=Items(value,"radios");Radio("bluetooth",Rect(scene_.width-64,10,48,36),true);
    const bool available=std::any_of(radios.begin(),radios.end(),[](const auto& r){return j::Flag(r,"available");});
    const bool powered=std::any_of(radios.begin(),radios.end(),[](const auto& r){return j::Flag(r,"available")&&j::Flag(r,"enabled");});
    if(radios.size()>1)for(const auto& r:radios){const auto id=j::String(r,"id"),group="bluetooth.radio:"+id;auto& n=Add(group,ui::Role::Toggle,Rect(16,y,scene_.width-32,42),Wide(j::String(r,"name")));n.switchStyle=true;n.selected=j::Flag(r,"enabled");n.enabled=j::Flag(r,"available");if(n.enabled)BindAction(n.id,group,id,{},group);const bool on=n.selected;Command(n.id,[this,id,on]{Start("bluetooth.setRadio",{{"radioId",id},{"enabled",on?"0":"1"}});});y+=50;}
    const auto& devices=Items(value,"devices");
    for(const auto& d:devices)
    {
        const auto id=j::String(d,"id");const bool connected=j::Flag(d,"connected"),supported=j::Flag(d,"canConnect"),open=id==bluetooth_;
        // The public snapshot does not promise adapter ownership. A single
        // radio is unambiguous; otherwise only an explicit identity is used.
        auto radioId=j::String(d,"radioId");if(radioId.empty()&&radios.size()==1)radioId=j::String(radios.front(),"id");
        const auto radioGroup=radioId.empty()?std::string("bluetooth.unknown"):"bluetooth.radio:"+radioId;
        const bool devicePowered=radioId.empty()?powered:std::any_of(radios.begin(),radios.end(),[&](const auto& r){return j::String(r,"id")==radioId&&j::Flag(r,"available")&&j::Flag(r,"enabled");});
        const auto card="bluetooth.card:"+id;
        Add(card,ui::Role::Card,Rect(16,y,scene_.width-32,open?98.f:54.f)).hoverGroup=card;
        auto& row=Add("bluetooth.device:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,54),Wide(j::String(d,"name")),L"\uE702");
        row.hoverGroup=card;
        row.enabled=devicePowered;
        if(supported)BindAction("bluetooth.connect:"+id,"bluetooth.connection:"+id,id,row.id,radioGroup);
        if (connected)
        {
            row.detail = _LW("controlCenter.connected");
            const auto battery = Number(d, "batteryPercent");
            if (InRange(battery, 100))
            {
                row.detailGlyph = ResolveStatusBarBatteryVisual(battery, false, false).glyph;
                row.detail = Percent(battery) + L" · " + row.detail;
            }
        }
        Command(row.id,[this,id]{bluetooth_=bluetooth_==id?std::string{}:id;});y+=54;
        if(open)
        {
            const float buttonWidth=(std::min)(supported?134.f:196.f,scene_.width-48);
            auto& button=Add("bluetooth.connect:"+id,ui::Role::Button,Rect(scene_.width-24-buttonWidth,y,buttonWidth,36),_LW(!supported?"settings.taskbar.systemSettings.open":connected?"controlCenter.disconnect":"controlCenter.connect"));button.enabled=devicePowered;
            button.hoverGroup=card;
            Command(button.id,[this,id,connected,supported]{if(supported)Start(connected?"bluetooth.disconnect":"bluetooth.connect",{{"deviceId",id}});else OpenSettings(L"ms-settings:bluetooth");});y+=44;
        }
        y+=8;
    }
    if(devices.empty()){Add("bluetooth.empty",ui::Role::Text,Rect(16,y,scene_.width-32,52),_LW(!available?"controlCenter.unavailable":!powered?"controlCenter.off":"controlCenter.noDevices"));y+=60;}
}
void SystemPanelModel::VpnPage(float& y)
{
    const auto snapshot=source_.current?source_.current("host.vpn"):std::nullopt;
    const auto value=snapshot&&snapshot->available?snapshot->value:j::Object();
    const auto& entries=Items(value,"entries");
    if(!snapshot||!snapshot->available)
    {
        auto& unavailable=Add("vpn.unavailable",ui::Role::Text,Rect(16,y,scene_.width-32,56),
            _LW(snapshot&&snapshot->error=="accessDenied"?"controlCenter.accessDenied":"controlCenter.unavailable"));
        unavailable.wrap=true;y+=64;return;
    }
    for(const auto& entry:entries)
    {
        const auto id=j::String(entry,"id");if(id.empty())continue;
        const auto name=j::String(entry,"name");
        const bool connected=j::Flag(entry,"connected"),busy=j::Flag(entry,"busy"),open=id==vpn_;
        const auto card="vpn.card:"+id;
        Add(card,ui::Role::Card,Rect(16,y,scene_.width-32,open?98.f:54.f)).hoverGroup=card;
        auto& row=Add("vpn.entry:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,54),Wide(name.empty()?id:name),L"\uE705");
        row.hoverGroup=card;row.enabled=!busy;
        row.detail=connected?std::wstring(_LW("controlCenter.connected")):
            busy?std::wstring(_LW("controlCenter.working")):std::wstring(_LW("controlCenter.disconnected"));
        Command(row.id,[this,id]{vpn_=vpn_==id?std::string{}:id;});y+=54;
        if(open)
        {
            const bool canConnect=j::Flag(entry,"canConnect"),canDisconnect=j::Flag(entry,"canDisconnect");
            auto& button=Add("vpn.connect:"+id,ui::Role::Button,Rect(scene_.width-158,y,134,36),
                _LW(connected?"controlCenter.disconnect":"controlCenter.connect"));
            button.hoverGroup=card;button.enabled=connected?canDisconnect:canConnect;
            BindAction(button.id,"vpn.connection:"+id,id);
            Command(button.id,[this,id,connected]{
                Start(connected?"host.vpn.disconnect":"host.vpn.connect",{{"entryName",id}});
            });
            y+=44;
        }
        y+=8;
    }
    if(entries.empty())
    {
        auto& empty=Add("vpn.empty",ui::Role::Text,Rect(16,y,scene_.width-32,64),_LW("controlCenter.noVpnProfiles"));
        empty.wrap=true;empty.fontSize=12;y+=72;
    }
}
void SystemPanelModel::Power(float& y)
{
    const auto value=Current("system.power.plans");
    const auto& plans=Items(value,"plans");
    if(!plans.empty()&&(plans.size()>1||!j::Flag(value,"modeSupported")))
    {
        Add("power.plans.heading",ui::Role::Text,Rect(16,y,scene_.width-32,28),_LW("controlCenter.powerPlan")).bold=true;y+=34;
        for(const auto& p:plans){const auto id=j::String(p,"id");auto& n=Add("power.plan:"+id,ui::Role::ListItem,Rect(16,y,scene_.width-32,44),Wide(j::String(p,"name")),L"\uE945");n.selected=j::Flag(p,"active");BindAction(n.id,"power.plan",id);Command(n.id,[this,id]{Start("system.power.setPlan",{{"planId",id}});});y+=48;}
        y+=8;
    }
    if(j::Flag(value,"modeSupported"))
    {
        Add("power.modes.heading",ui::Role::Text,Rect(16,y,scene_.width-32,28),_LW("controlCenter.powerMode")).bold=true;y+=34;
        const auto addMode = [&](const char* mode, const wchar_t* label) {
            auto& node = Add(std::string("power.mode:") + mode, ui::Role::ListItem,
                Rect(16, y, scene_.width - 32, 42), label);
            node.selected = j::String(value, j::Flag(value, "onAC") ? "acMode" : "dcMode") == mode;
            BindAction(node.id, "power.mode", mode);
            Command(node.id, [this, mode] { Start("system.power.setMode", {{"mode", mode}}); });
            y += 46;
        };
        addMode("efficiency", _LW("controlCenter.efficiency"));
        addMode("balanced", _LW("controlCenter.balanced"));
        addMode("performance", _LW("controlCenter.performance"));
    }
    else if(plans.empty())
    {Add("power.unavailable",ui::Role::Text,Rect(16,y,scene_.width-32,32),_LW("controlCenter.unavailable"));y+=40;}
}
void SystemPanelModel::PowerActions(float& y)
{
    const auto capabilities=Current("host.power.actions");
    const bool compact=action_==StatusBarAction::SystemMenu;
    for(std::size_t index=0;index<SystemPowerActions.size();++index)
    {
        const auto& action=SystemPowerActions[index];
        const std::string id="power."+std::string(action.id);
        const float inset=compact?4.f:16.f;
        auto& item=Add(id,ui::Role::ListItem,Rect(inset,y,scene_.width-2*inset,compact?32.f:44.f),_LW(action.label),
            compact?action.glyph:L"");
        if(compact){item.glyphSize=16;item.fluentGlyph=true;}
        item.enabled=std::string_view(action.id)!="hibernate"||j::Flag(capabilities,"hibernateSupported");
        BindAction(id,"power.action",action.id);const std::string task=action.task;
        Command(id,[this,task]{
            if(action_==StatusBarAction::SystemMenu&&system_control::RequiresConfirmation(task))
                BeginPowerConfirmation(task,true);
            else Start(task);
        });y+=compact?32.f:48.f;
    }
}
void SystemPanelModel::SystemMenu(float& y)
{
    struct Shortcut { const char* id; const char* label; const wchar_t* glyph; SystemPanelShortcut target; };
    const Shortcut shortcuts[]{
        {"system.taskManager","statusBar.taskManager",system_menu_icon::taskManager,SystemPanelShortcut::TaskManager},
        {"system.terminal","statusBar.terminal",system_menu_icon::terminal,SystemPanelShortcut::Terminal},
        {"system.terminalAdmin","winx.terminalAdmin",system_menu_icon::terminalAdmin,SystemPanelShortcut::TerminalAdmin},
        {"system.settings","statusBar.systemSettings",system_menu_icon::settings,SystemPanelShortcut::Settings}};
    for(const auto& shortcut:shortcuts)
    {
        auto& item=Add(shortcut.id,ui::Role::ListItem,Rect(4,y,scene_.width-8,32),_LW(shortcut.label),shortcut.glyph);
        item.glyphSize=16;item.fluentGlyph=true;
        item.enabled=static_cast<bool>(source_.launchShortcut);
        Command(item.id,[this,target=shortcut.target]{
            const auto launch=source_.launchShortcut;
            if(launch){dismissRequested_=true;launch(target);}
        });y+=32;
    }
    Add("system.power.separator",ui::Role::Separator,Rect(8,y+4,scene_.width-16,1));
    y+=8;PowerActions(y);
}
void SystemPanelModel::PrepareMedia()
{
    mediaState_=settings_.mediaControls&&source_.media?source_.media():std::nullopt;
    if(!mediaState_||!mediaState_->available||mediaState_->sessions.empty()){media_.clear();return;}
    auto selected=std::find_if(mediaState_->sessions.begin(),mediaState_->sessions.end(),[&](const auto& session){return session.id==mediaState_->currentSessionId;});
    if(selected==mediaState_->sessions.end())selected=mediaState_->sessions.begin();media_=selected->id;
    for(const auto* command:{"previous","toggle","next"})
    {const auto id=std::string("media.")+command;BindAction(id,id+":"+media_,media_);}
}
void SystemPanelModel::Media(float& y)
{
    if(!mediaState_||!mediaState_->available||mediaState_->sessions.empty())return;
    const auto selected=std::find_if(mediaState_->sessions.begin(),mediaState_->sessions.end(),[&](const auto& session){return session.id==media_;});
    if(selected==mediaState_->sessions.end())return;
    auto& art=Add("media.artwork",ui::Role::Image,Rect(16,y,32,32),L"",L"\uE8D6");
    if(const auto a=source_.artwork?source_.artwork():std::nullopt;a&&a->available&&a->sessionId==media_&&a->pixels&&wr::IsValidWidgetRuntimeImage(*a->pixels))
    {auto image=std::make_shared<ui::Image>();image->width=a->pixels->width;image->height=a->pixels->height;image->stride=a->pixels->stride;image->pixels.resize(a->pixels->bgraPremultiplied.size()/4);std::memcpy(image->pixels.data(),a->pixels->bgraPremultiplied.data(),a->pixels->bgraPremultiplied.size());art.image=std::move(image);}
    const float controlsLeft=scene_.width-120;
    auto& title=Add("media.title",ui::Role::Text,Rect(60,y,controlsLeft-68,32),Wide(selected->title.empty()?selected->sourceName:selected->title));
    title.tooltip=title.text+(selected->artist.empty()?L"":L" · "+Wide(selected->artist));
    int index=0;
    for(const auto* command:{"previous","toggle","next"})
    {
        const std::string id=std::string("media.")+command;
        auto& node=Add(id,ui::Role::Icon,Rect(controlsLeft-2+index*36,y-2,36,36),L"",
            index==0?L"\uE892":index==2?L"\uE893":selected->playbackStatus=="playing"?L"\uE769":L"\uE768");
        node.tooltip=_LW((std::string("controlCenter.")+command).c_str());
        node.enabled=index==0?selected->controls.canPrevious:index==2?selected->controls.canNext:selected->controls.canPlayPause;
        Command(id,[this,id]{Start(id,{{"sessionId",media_}});});++index;
    }
    y+=32;
}
void SystemPanelModel::Finish(float bodyEnd,bool withMedia,float minimumBodyHeight,float maximumBodyHeight)
{
    float mediaHeight=0;if(withMedia&&mediaState_&&mediaState_->available&&!mediaState_->sessions.empty())mediaHeight=48;
    float maxBody=(std::max)(32.f,available_-mediaHeight-(mediaHeight?8:0));
    if(maximumBodyHeight>0)maxBody=(std::min)(maxBody,maximumBodyHeight);
    const float end=(std::min)((std::max)(bodyEnd+8,minimumBodyHeight),maxBody);maxScroll_=(std::max)(0.f,bodyEnd+8-end);scroll_=std::clamp(scroll_,0.f,maxScroll_);
    if(end<bodyStart_+48)bodyStart_=0;
    const auto clip=Rect(bodyLeft_,bodyStart_,scene_.width-bodyLeft_,(std::max)(0.f,end-bodyStart_-8));scrollViewport_=clip;
    for(auto& n:scene_.nodes)if(n.bounds.top>=bodyStart_&&n.bounds.left>=bodyLeft_){n.clip=clip;n.bounds.top-=scroll_;n.bounds.bottom-=scroll_;for(auto& path:n.paths)for(auto& p:path)p.y-=scroll_;}
    scene_.cards.push_back(Rect(0,0,scene_.width,end));scene_.height=end;
    if(maxScroll_>0){const auto axis=ScrollbarGeometry();Add("scrollbar",ui::Role::Scrollbar,Rect(scene_.width-4,static_cast<float>(axis.thumbStart),2,static_cast<float>(axis.ThumbExtent())));}
    if(mediaHeight)
    {
        const bool mediaAbove=settings_.position==DockPosition::Bottom;
        if(mediaAbove)
        {
            const float shift=mediaHeight+8;
            for(auto& node:scene_.nodes)
            {
                node.bounds.top+=shift;node.bounds.bottom+=shift;
                if(node.clip.bottom>node.clip.top){node.clip.top+=shift;node.clip.bottom+=shift;}
                for(auto& path:node.paths)for(auto& point:path)point.y+=shift;
            }
            scrollViewport_.top+=shift;scrollViewport_.bottom+=shift;bodyStart_+=shift;
            scene_.cards.front().top+=shift;scene_.cards.front().bottom+=shift;
        }
        float y=mediaAbove?8:end+16;Media(y);
        const auto card=Rect(0,mediaAbove?0:end+8,scene_.width,mediaHeight);
        if(mediaAbove)scene_.cards.insert(scene_.cards.begin(),card);else scene_.cards.push_back(card);
        scene_.height=end+8+mediaHeight;
    }
}
void SystemPanelModel::Refresh(float availableHeight,float availableWidth)
{
    if(closed_||dismissRequested_)return;available_=std::isfinite(availableHeight)?(std::max)(96.f,availableHeight):800;scene_={};actions_.clear();sliderTargets_.clear();valueControls_.clear();actionBindings_.clear();bodyStart_=16;bodyLeft_=0;scrollViewport_={};
    if(action_==StatusBarAction::Calendar)RefreshFeishuCalendar();
    if(std::isfinite(availableWidth)&&availableWidth>0)availableWidth_=(std::max)(200.f,availableWidth);
    const auto completions=source_.completions?source_.completions():std::vector<system_control::Completion>{};
    for(const auto& completion:completions)std::erase_if(pendingValues_,[&](const auto& item){return item.second.task==completion.id;});
    if(page_=="media"||(page_=="audio"&&!settings_.audioControls)||(page_=="brightness"&&!settings_.brightnessControls)||
        (page_.starts_with("wifi")&&!settings_.wifiControls)||(page_=="bluetooth"&&!settings_.bluetoothControls)||(page_=="power"&&!settings_.powerControls&&!QuickControlVisible("power")&&!controlDraft_)){CancelControlInput();++navigation_;page_.clear();ClearError();}
    SyncSubscriptions();
    if(subscriptions_.contains("network.wifi"))
    {
        const auto wifi=Current("network.wifi");const auto& adapters=Items(wifi,"interfaces");
        if(std::none_of(adapters.begin(),adapters.end(),[this](const auto& a){return j::String(a,"id")==interface_;}))
        {CancelControlInput();if(page_=="wifi-hidden")page_="wifi";interface_=adapters.empty()?std::string{}:j::String(adapters.front(),"id");network_.clear();}
        if(controlDraft_&&controlDraft_->request.name=="network.wifi.connect")
        {
            const auto adapter=Wifi();const auto networks=system_control::WifiPresentationNetworks(adapter);
            const auto& args=controlDraft_->request.arguments;
            const bool targetPresent=controlDraft_->hidden||std::any_of(networks.begin(),networks.end(),[&](const auto& n){return j::String(n,"id")==args.at("networkId")&&j::String(n,"security")==args.at("security");});
            if(!j::Flag(adapter,"available")||!j::Flag(adapter,"enabled")||!targetPresent)
            {CancelControlInput();if(page_=="wifi-hidden"){page_="wifi";scroll_=0;}}
        }
        if(scan_&&page_=="wifi"&&!interface_.empty()&&j::Flag(Wifi(),"enabled"))
        {
            scan_=false;
            // Returning to Wi-Fi must not queue another automatic scan behind
            // an operation already using this adapter.
            const bool busy=std::any_of(pendingActions_.begin(),pendingActions_.end(),[this](const auto& entry){return entry.second.topic=="network.wifi"&&entry.second.device==interface_;});
            if(!busy){BindAction("wifi.scan","wifi.scan:"+interface_,interface_,{},"wifi.radio:"+interface_);Start("network.wifi.scan",{{"interfaceId",interface_}},"wifi.scan");}
        }
    }
    if(action_==StatusBarAction::InputMethodPanel){InputMethod();return;}
    if(action_==StatusBarAction::Tray){Tray();return;}if(action_==StatusBarAction::Calendar){Calendar();return;}if(IsSystemResourceAction(action_)){Resources();return;}
    scene_.width=336;
    // The old offline "media" preset still selects the overview; media has no detail page.
    if(page_=="media")page_.clear();
    const bool systemMenu=action_==StatusBarAction::SystemMenu;
    if(!systemMenu)PrepareMedia();
    const auto* quick=FindSystemQuickControl(page_);
    const char* title=page_=="quick-manage"?"controlCenter.manageButtons":quick?quick->label:page_=="audio"?"statusBar.audioControls":page_=="brightness"?"statusBar.brightnessControls":page_.starts_with("wifi")?"statusBar.wifiControls":page_=="bluetooth"?"statusBar.bluetoothControls":"statusBar.powerControls";
    std::uint64_t inlineCompletion=0;
    for(const auto& completion:completions)if(controlDraft_&&controlDraft_->task&&completion.id==controlDraft_->task)
    {
        inlineCompletion=completion.id;
        controlDraft_->task=0;
        if((completion.ok||completion.error=="canceled")&&controlDraft_->returnRoute==ControlDraft::ReturnRoute::ClosePanel)
        {controlDraft_.reset();dismissRequested_=true;return;}
        if(completion.ok){const bool hidden=controlDraft_->hidden;controlDraft_.reset();if(hidden){page_="wifi";scroll_=0;}}
        else if(completion.error=="canceled"){controlDraft_.reset();if(page_=="wifi-hidden")page_="wifi";}
        else if(completion.error=="passwordRequired")controlDraft_->error=_LW("controlCenter.invalidPassword");
        else if(completion.error=="accessDenied")controlDraft_->error=_LW("controlCenter.accessDenied");
        else if(completion.error=="timeout")controlDraft_->error=_LW("controlCenter.timeout");
        else controlDraft_->error.clear();
    }
    const bool standalone=controlDraft_&&controlDraft_->returnRoute==ControlDraft::ReturnRoute::ClosePanel;
    if(standalone)
    {
        auto& heading=Add("title",ui::Role::Text,Rect(16,10,scene_.width-32,36),_LW(title));heading.bold=true;heading.fontSize=16;bodyStart_=56;
    }
    else if(systemMenu){scene_.width=192;bodyStart_=4;}
    else if(!page_.empty())Header(_LW(page_=="wifi-hidden"?"controlCenter.hiddenNetwork":title));float y=bodyStart_;
    if(controlDraft_&&controlDraft_->request.name!="network.wifi.connect")ControlForm(y);
    else if(systemMenu)SystemMenu(y);
    else if(page_.empty())Overview(y);else if(page_=="quick-manage")ManageQuickControls(y);else if(quick&&page_!="power")QuickControlMenu(y);else if(page_=="audio")Audio(y);else if(page_=="brightness")Brightness(y);else if(page_.starts_with("wifi"))WifiPage(y);else if(page_=="bluetooth")Bluetooth(y);else if(page_=="power")Power(y);else if(page_=="power-actions")PowerActions(y);
    PrunePendingActions();
    for(const auto& completion:completions)
    {
        bool relevant=true;
        std::optional<PendingAction> origin;
        const auto pending=std::find_if(pendingActions_.begin(),pendingActions_.end(),[&](const auto& item){return item.second.task==completion.id;});
        if(pending!=pendingActions_.end())
        {
            const auto binding=actionBindings_.find(pending->second.control);
            // Returning to a page restores its guard, but a completion from an
            // earlier visit must not display an error against a new selection.
            relevant=pending->second.navigation==navigation_&&binding!=actionBindings_.end()&&binding->second.group==pending->first&&binding->second.target==pending->second.target;
            if(relevant)origin=pending->second;
            pendingActions_.erase(pending);
        }
        if(feedback_.Take(completion.id)&&completion.id!=inlineCompletion&&relevant&&!completion.ok&&completion.error!="canceled")
        {
            ClearError();
            // Generic failures provide no useful next step. Restore the real
            // device state without adding a banner or replacing its details.
            if(completion.error=="accessDenied")error_=_LW("controlCenter.accessDenied");
            else if(completion.error=="timeout")error_=_LW("controlCenter.timeout");
            else if(origin&&origin->topic=="host.vpn")error_=_LW(completion.error=="credentialsRequired"?"controlCenter.vpnCredentials":"controlCenter.vpnFailed");
            if(!error_.empty()&&origin){errorControl_=origin->control;errorTarget_=origin->target;errorGroup_=actionBindings_.at(errorControl_).group;}
        }
    }
    ApplyError(y);
    Finish(y,settings_.mediaControls&&!standalone&&!systemMenu);
    ApplyPendingActions();
    std::erase_if(pendingValues_,[&](const auto& entry){const auto* node=scene_.Find(entry.first);if(!node)return false;const auto target=sliderTargets_.find(entry.first);return !node->enabled||target==sliderTargets_.end()||target->second!=entry.second.target;});
    for(auto& node:scene_.nodes)
    {
        if(const auto found=pendingValues_.find(node.id);found!=pendingValues_.end())
        {node.value=found->second.value;node.tooltip=node.accessibilityLabel+L" · "+Percent(node.value*100);}
        if(const auto control=valueControls_.find(node.id);control!=valueControls_.end())
            if(const auto found=pendingValues_.find(control->second);found!=pendingValues_.end())node.text=Percent(found->second.value*100);
    }
}
bool SystemPanelModel::RefreshInputMethodSelection()
{
    auto& picker = source_.inputMethod;
    if (action_ != StatusBarAction::InputMethodPanel || !picker.refreshSelection) return false;
    picker.refreshSelection(picker.choices, picker.menuAvailable);
    // The profile list is fixed for this opening. Only the highlight and
    // menu availability follow Windows. Keep the geometry and commands intact.
    bool changed = false;
    std::size_t index = 0;
    for (auto& node : scene_.nodes)
    {
        if (node.id.starts_with("input.profile:") && index < picker.choices.size())
        {
            const bool selected = picker.choices[index++].selected;
            if (node.selected != selected) { node.selected = selected; changed = true; }
        }
        else if (node.id == "input.menu")
        {
            const bool enabled = picker.menuAvailable && picker.menu;
            if (node.enabled != enabled) { node.enabled = enabled; changed = true; }
        }
    }
    return changed;
}
void SystemPanelModel::InputMethod()
{
    // Keep row identities stable while Windows changes the active input profile.
    auto& picker = source_.inputMethod;
    if (picker.refreshSelection) picker.refreshSelection(picker.choices, picker.menuAvailable);
    scene_.width=(std::min)(360.f,availableWidth_);
    auto& title=Add("input.title",ui::Role::Text,Rect(16,10,scene_.width-32,32),_LW("statusBar.inputMethod"));
    title.bold=true;title.fontSize=16;bodyStart_=48;
    float y=bodyStart_;
    for(std::size_t index=0;index<source_.inputMethod.choices.size();++index)
    {
        const auto choice=source_.inputMethod.choices[index];
        auto& row=Add("input.profile:"+std::to_string(index),ui::Role::ListItem,Rect(12,y,scene_.width-24,52),choice.name,L"\uE765");
        row.selected=choice.selected;row.detail=choice.language;row.enabled=static_cast<bool>(source_.inputMethod.select);
        row.tooltip=row.accessibilityLabel=choice.name+L" · "+choice.language;
        Command(row.id, [this, index] {
            const auto select = source_.inputMethod.select;
            if (!select || index >= source_.inputMethod.choices.size()) return;
            const auto currentChoice = source_.inputMethod.choices[index];
            select(currentChoice);
        });
        y+=56;
    }
    if(source_.inputMethod.choices.empty())
    {auto& empty=Add("input.empty",ui::Role::Text,Rect(16,y,scene_.width-32,44),_LW("statusBar.inputMethodEmpty"));empty.wrap=true;y+=48;}
    // Keep actions visible while only the input-program list scrolls.
    Finish(y,false,0,(std::min)(380.f,(std::max)(32.f,available_-144)));
    y=scene_.height+4;
    const auto button=[&](const char* id,const char* label,const wchar_t* glyph,std::function<void()> action,bool enabled=true)
    {
        auto& node=Add(id,ui::Role::Button,Rect(12,y,scene_.width-24,36),_LW(label),glyph);node.enabled=enabled;
        Command(id,std::move(action));y+=44;
    };
    button("input.menu","statusBar.inputMethodMenu",L"\uE712",[this]{const auto menu=source_.inputMethod.menu;if(menu)menu();},
        source_.inputMethod.menuAvailable&&static_cast<bool>(source_.inputMethod.menu));
    button("input.languageSettings","statusBar.inputLanguageSettings",L"\uE774",[this]{OpenSettings(L"ms-settings:regionlanguage");});
    button("input.keyboardSettings","statusBar.inputKeyboardSettings",L"\uE765",[this]{OpenSettings(L"ms-settings:typing");});
    scene_.height=y+4;scene_.cards.front().bottom=scene_.height;
}
void SystemPanelModel::Calendar()
{
    calendarEvents_.clear();
    calendarSubscriptionTargets_.clear();
    scene_.width=(std::min)(calendarStacked_?384.f:720.f,availableWidth_);
    auto today=source_.calendar.today?source_.calendar.today():calendar::CalendarService::CurrentLocalNow().date;
    if(!calendar::CalendarService::GetDateInfo(today))today=calendar::CalendarService::CurrentLocalNow().date;
    if(!calendar::CalendarService::GetDateInfo(date_))date_=today;
    if(!calendar::CalendarService::GetDateInfo(month_))month_=date_.substr(0,7)+"-01";
    const auto language=Locale::Instance().GetEffectiveLanguage();const auto locale=Wide(language);
    const auto revision=language+":"+(source_.calendar.secondaryRevision?source_.calendar.secondaryRevision():std::string{});
    if(revision!=calendarDetailsRevision_)
    {
        calendarDetails_.clear();calendarAnnotations_.clear();calendarAnnotationKey_.clear();
        calendarDetailsRevision_=revision;
    }
    std::string monthStart=month_;
    if(calendarDisplaySecondary_)
    {
        if(!calendarDetails_.contains(month_)&&source_.calendar.secondaryAnnotations)
            for(auto& annotation:source_.calendar.secondaryAnnotations(month_,month_))
                if(annotation.calendarAvailable)calendarDetails_.emplace(annotation.date,std::move(annotation));
        if(closed_)return;
        const auto anchor=calendarDetails_.find(month_);
        const auto start=anchor!=calendarDetails_.end()&&anchor->second.day>=1&&anchor->second.day<=31?
            calendar::CalendarService::AddDays(month_,1-anchor->second.day):std::nullopt;
        if(start)monthStart=*start;
        else
        {
            calendarDisplaySecondary_=false;
            month_=date_.substr(0,7)+"-01";monthStart=month_;
        }
    }
    const auto month=calendar::CalendarService::GetDateInfo(monthStart);
    if(!month)return;
    const bool two=scene_.width>=560;
    if(CalendarEditing()&&!two&&!calendarStacked_)
    {
        bodyLeft_=0;bodyStart_=56;
        const float end=CalendarEditor(scene_.width);Finish(end,false);return;
    }
    const float monthLeft=16,monthTop=16;
    const float monthWidth=two?(scene_.width-48)/2:scene_.width-32,toolbar=monthWidth<280?72.f:36.f;
    const float buttonsTop=monthTop+(toolbar>36?36.f:0.f),gridTop=monthTop+toolbar+12;
    const auto dates=ui::DateTimePicker::MonthDates(monthStart);
    const auto first=**std::find_if(dates.begin(),dates.end(),[](const auto& date){return date.has_value();});
    const auto last=**std::find_if(dates.rbegin(),dates.rend(),[](const auto& date){return date.has_value();});
    const bool hasFeishu = calendarFeishu_.connected && source_.calendar.feishuCommand;
    if (hasFeishu)
    {
        calendar::FeishuCommand command;
        command.action = calendar::FeishuAction::LoadMonth;
        command.date = monthStart;
        source_.calendar.feishuCommand(std::move(command));
    }
    std::set<std::string> requestedDates;
    for(const auto& date:dates)if(date)requestedDates.insert(*date);
    std::string agendaFirst, agendaLast;
    for (int offset = 0; offset < 3; ++offset)
    {
        const auto date = calendar::CalendarService::AddDays(date_, offset);
        if (!date) break;
        requestedDates.insert(*date);
        if (*date >= first && *date <= last) continue;
        if (agendaFirst.empty()) agendaFirst = *date;
        agendaLast = *date;
    }
    std::map<std::string,std::vector<calendar::CalendarEvent>> eventsByDate;
    if (source_.calendar.eventsInRange)
    {
        const auto readRange = [&](const std::string& from, const std::string& to) {
            for (auto& event : source_.calendar.eventsInRange(from, to))
                if (requestedDates.contains(event.date))
                    eventsByDate[event.date].push_back(std::move(event));
        };
        // A selected day outside the grid must not pull in the intervening months.
        readRange(first, last);
        if (!closed_ && !agendaFirst.empty()) readRange(agendaFirst, agendaLast);
        if (closed_) return;
    }
    else if(source_.calendar.events)
        for(const auto& date:requestedDates)eventsByDate[date]=source_.calendar.events(date);
    const auto annotationKey=first+":"+last+":"+revision;
    if(annotationKey!=calendarAnnotationKey_)
    {
        calendarAnnotations_.clear();
        calendarDetails_.clear();
        if(source_.calendar.secondaryAnnotations)
        {
            for(auto& annotation:source_.calendar.secondaryAnnotations(first,last))
                if(annotation.calendarAvailable&&!annotation.fullDate.empty())
                {
                    calendarAnnotations_[annotation.date]=annotation.fullDate;
                    calendarDetails_.emplace(annotation.date,std::move(annotation));
                }
        }
        else if(source_.calendar.secondaryDates)calendarAnnotations_=source_.calendar.secondaryDates(first,last);
        else if(source_.calendar.secondaryDate)
            for(const auto& date:dates)if(date)calendarAnnotations_[*date]=source_.calendar.secondaryDate(*date);
        calendarAnnotationKey_=annotationKey;
    }
    if((date_<first||date_>last)&&!calendarAnnotations_.contains(date_)&&source_.calendar.secondaryDate)
        calendarAnnotations_[date_]=source_.calendar.secondaryDate(date_);
    if((date_<first||date_>last)&&!calendarDetails_.contains(date_)&&source_.calendar.secondaryAnnotations)
        for(auto& annotation:source_.calendar.secondaryAnnotations(date_,date_))
            if(annotation.calendarAvailable&&!annotation.fullDate.empty())
                calendarDetails_.emplace(annotation.date,std::move(annotation));
    if(calendarDisplaySecondary_&&!calendarDetails_.contains(monthStart))
    {
        calendarDisplaySecondary_=false;month_=date_.substr(0,7)+"-01";
        Calendar();return;
    }
    std::optional<std::string> nextSecondaryMonth;
    if(calendarDisplaySecondary_)
        for(const auto& date:dates)
            if(date&&*date>monthStart)
                if(const auto day=calendarDetails_.find(*date);day!=calendarDetails_.end()&&day->second.day==1)
                {nextSecondaryMonth=*date;break;}
    const bool hasToggle=calendarDetails_.contains(monthStart);
    const bool toggleInHeading=hasToggle && monthWidth<222.f;
    const auto monthText=calendarDisplaySecondary_&&!calendarDetails_.at(monthStart).monthHeading.empty()?Wide(calendarDetails_.at(monthStart).monthHeading):
        std::to_wstring(month->year)+L" / "+std::to_wstring(month->month);
    const float headingSpace=toggleInHeading?80.f:toolbar>36?0.f:hasToggle?224.f:150.f;
    auto& monthLabel=Add("calendar.month",ui::Role::Text,Rect(monthLeft,monthTop,monthWidth-headingSpace,32),monthText);
    monthLabel.bold=true;monthLabel.fontSize=16;monthLabel.tooltip.clear();
    if(hasToggle)
    {
        const auto target=calendarDisplaySecondary_?_LW("statusBar.calendarGregorianShort"):
            CalendarButtonLabel(source_.calendar.secondaryCalendarId?source_.calendar.secondaryCalendarId():std::string{},language);
        const auto toggleBounds=toggleInHeading?Rect(monthLeft+monthWidth-76,monthTop,76,36):
            Rect(monthLeft+monthWidth-222,buttonsTop,76,36);
        auto& toggle=Add("calendar.toggleCalendar",ui::Role::Button,toggleBounds,target);
        toggle.paintInset={2,0,2,4};
        toggle.centered=true;toggle.fontSize=12;
        toggle.tooltip=_LW(calendarDisplaySecondary_?"statusBar.calendarShowGregorian":"statusBar.calendarShowSecondary");
        toggle.accessibilityLabel=toggle.tooltip;
        Command(toggle.id,[this]{
            calendarDisplaySecondary_=!calendarDisplaySecondary_;
            month_=calendarDisplaySecondary_?date_:date_.substr(0,7)+"-01";
            scroll_=0;
        });
    }
    auto& todayButton=Add("calendar.today",ui::Role::Button,Rect(monthLeft+monthWidth-146,buttonsTop,74,36),_LW("app.widget.date_picker.today"));todayButton.centered=true;todayButton.fontSize=12;
    todayButton.paintInset={2,0,4,4};
    Command("calendar.today",[this,today]{date_=today;month_=calendarDisplaySecondary_?today:date_.substr(0,7)+"-01";if(!CalendarEditing())scroll_=0;calendarNotice_.clear();});
    for(int i=0;i<2;++i)
    {
        const auto id=i?"calendar.next":"calendar.previous";
        auto& n=Add(id,ui::Role::Icon,Rect(monthLeft+monthWidth-72+i*36.f,buttonsTop,36,36),L"",i?L"\uE76C":L"\uE76B");
        n.paintInset={2,0,2,4};
        n.tooltip=_LW(i?"app.widget.date_picker.next":"app.widget.date_picker.previous");
        n.enabled=calendarDisplaySecondary_?
            (i?nextSecondaryMonth.has_value():calendar::CalendarService::AddDays(monthStart,-1).has_value()):
            (i?month->year<9999||month->month<12:month->year>1||month->month>1);
        Command(id,[this,i,monthStart,nextSecondaryMonth]{
            if(calendarDisplaySecondary_)
            {
                if(i){if(nextSecondaryMonth)month_=*nextSecondaryMonth;}
                else if(const auto anchor=calendar::CalendarService::AddDays(monthStart,-1))month_=*anchor;
            }
            else if(const auto d=calendar::CalendarService::GetDateInfo(month_))
            {
                int m=d->month+(i?1:-1),year=d->year;
                if(m<1){m=12;--year;}if(m>12){m=1;++year;}
                if(year>=1&&year<=9999)month_=Date(year,m,1);
            }
            if(!CalendarEditing())scroll_=0;calendarNotice_.clear();
        });
    }
    const float cell=monthWidth/7;
    for(int i=0;i<7;++i)
    {
        const auto key="app.widget.date_picker.weekday"+std::to_string((i+1)%7+1);
        auto& n=Add("calendar.column:"+std::to_string(i),ui::Role::Text,Rect(monthLeft+i*cell,gridTop,cell-4,22),_LW(key.c_str()));
        n.centered=n.secondary=true;n.fontSize=12;
    }
    for(int i=0;i<42;++i)
    {
        const auto& date=dates[i];if(!date)continue;
        const auto d=calendar::CalendarService::GetDateInfo(*date);if(!d)continue;
        const auto displayed=calendarDisplaySecondary_&&calendarDetails_.contains(*date)?calendarDetails_.at(*date).day:d->day;
        auto& n=Add("date:"+*date,ui::Role::ListItem,ui::DateTimePicker::DayBounds(monthLeft,gridTop+26,cell,34.f,i),std::to_wstring(displayed));
        n.paintInset={2,2,2,2};
        n.centered=true;n.outlined=*date==date_;n.selected=n.accent=*date==today;n.fontSize=13;
        if(calendarDisplaySecondary_)
        {
            const auto current=calendarDetails_.find(monthStart),day=calendarDetails_.find(*date);
            n.secondary=day==calendarDetails_.end()||current==calendarDetails_.end()||
                day->second.year!=current->second.year||day->second.era!=current->second.era||
                day->second.month!=current->second.month||day->second.leapMonth!=current->second.leapMonth;
        }
        else n.secondary=d->month!=month->month;
        n.marked=eventsByDate.contains(*date)&&!eventsByDate.at(*date).empty();
        SYSTEMTIME time{};time.wYear=static_cast<WORD>(d->year);time.wMonth=static_cast<WORD>(d->month);time.wDay=static_cast<WORD>(d->day);wchar_t weekday[96]{};
        GetDateFormatEx(locale.c_str(),0,&time,L"dddd",weekday,96,nullptr);
        n.tooltip=Wide(*date);if(weekday[0])n.tooltip+=L" · "+std::wstring(weekday);
        if(const auto secondary=calendarAnnotations_.find(*date);secondary!=calendarAnnotations_.end()&&!secondary->second.empty())n.tooltip+=L"\n"+Wide(secondary->second);
        n.accessibilityLabel=n.tooltip;
        Command(n.id,[this,date=*date]{date_=date;month_=calendarDisplaySecondary_?date:date.substr(0,7)+"-01";calendarNotice_.clear();});
    }
    const float monthEnd=gridTop+28+6*34,agendaLeft=two?monthLeft+monthWidth+16:16,agendaWidth=scene_.width-agendaLeft-16;
    const float agendaTop=two?monthTop:monthEnd+16;
    const bool fixedMonth=two&&available_>=monthEnd+4.f;
    const float panelHeight=monthEnd+8.f;
    if(CalendarEditing())
    {
        // Secondary content owns the agenda column or lower area. Keep the
        // original month nodes and actions while the form/picker builds in its
        // own local coordinates; live EDIT descriptors use the final geometry.
        auto monthScene=std::move(scene_);scene_={};
        const float end=CalendarEditor(agendaWidth+32),offsetX=agendaLeft-16,offsetY=agendaTop-10;
        auto editorNodes=std::move(scene_.nodes);scene_=std::move(monthScene);
        for(auto& node:editorNodes)
        {
            node.bounds.left+=offsetX;node.bounds.right+=offsetX;node.bounds.top+=offsetY;node.bounds.bottom+=offsetY;
            // Finish supplies the column viewport rather than keeping a
            // picker's old local per-node clip after translation.
            node.clip={};
            for(auto& path:node.paths)for(auto& point:path){point.x+=offsetX;point.y+=offsetY;}
            scene_.nodes.push_back(std::move(node));
        }
        bodyLeft_=fixedMonth?agendaLeft:0;bodyStart_=fixedMonth?agendaTop:0;
        if(calendarStacked_)FinishStackedCalendar(monthEnd,agendaTop,agendaTop,end+offsetY,false);
        else if(fixedMonth)
        {
            const bool compact=calendarPicker_.has_value()||calendarConfirmDelete_;
            // A picker needs its own full height. Capping it at the month grid
            // hid the time columns and confirmation actions behind a scrollbar.
            Finish(end+offsetY,false,compact?panelHeight:520.f,compact?520.f:560.f);
        }
        else Finish((std::max)(monthEnd,end+offsetY),false);
        return;
    }
    float y=agendaTop;
    const auto selectedText=calendarDisplaySecondary_&&calendarDetails_.contains(date_)?
        Wide(calendarDetails_.at(date_).fullDate):Wide(date_);
    auto sources = source_.calendar.subscriptions && source_.calendar.refreshSubscription ?
        source_.calendar.subscriptions() : std::vector<calendar::SubscriptionInfo>{};
    const bool showRefresh = !sources.empty() || hasFeishu;
    constexpr float actionSize = 36.f;
    const float headingHeight = calendarDisplaySecondary_ ? 48.f : actionSize;
    const bool separateToolbar = showRefresh && agendaWidth < 212.f;
    const float actionY = separateToolbar ? y + headingHeight : y;
    const auto actionBounds = [&](int columnFromRight) {
        const float left = scene_.width - 14.f - static_cast<float>(columnFromRight) * actionSize;
        return Rect(left, actionY, actionSize, actionSize);
    };
    const float reservedWidth = separateToolbar ? 0.f : showRefresh ? 116.f : 80.f;
    auto& selectedHeading=Add("calendar.selected",ui::Role::Text,
        Rect(agendaLeft,y,agendaWidth-reservedWidth,headingHeight),selectedText);
    selectedHeading.bold=true;selectedHeading.wrap=calendarDisplaySecondary_;selectedHeading.tooltip.clear();
    if (showRefresh)
    {
        const bool pending = (hasFeishu && calendarFeishu_.busy) || std::ranges::any_of(sources, [](const auto& source) {
            return source.status == calendar::SubscriptionStatus::Pending;
        });
        auto& refresh = Add("calendar.refresh", ui::Role::Icon, actionBounds(3), L"", L"\uE72C");
        refresh.enabled = !pending;
        refresh.accessibilityLabel = refresh.tooltip = _LW(pending ?
            "settings.calendar.subscriptionPending" : "settings.calendar.refresh");
        if (hasFeishu && !pending && !calendarFeishu_.failedCalendars.empty())
        {
            refresh.tooltip += L'\n';
            refresh.tooltip += _LW("settings.calendar.feishuRefreshFailedCalendars");
            for (const auto& calendar : calendarFeishu_.failedCalendars)
            {
                refresh.tooltip += L'\n';
                refresh.tooltip += Wide(calendar.name);
            }
        }
        Command(refresh.id, [this, sources = std::move(sources), hasFeishu, monthStart] {
            for (const auto& source : sources) source_.calendar.refreshSubscription(source.id);
            if (hasFeishu)
            {
                calendar::FeishuCommand command;
                command.date = monthStart;
                source_.calendar.feishuCommand(std::move(command));
            }
        });
    }
    Add("calendar.add",ui::Role::Icon,actionBounds(2),L"",L"\uE710").tooltip=_LW("settings.calendar.add");
    Command("calendar.add",[this]{calendar::CalendarEvent event;event.date=date_;event.startMinutes=9*60;event.endMinutes=10*60;EditCalendar(std::move(event));});
    Add("calendar.manage",ui::Role::Icon,actionBounds(1),L"",L"\uE713").tooltip=_LW("statusBar.manageCalendar");
    Command("calendar.manage",[this]{const auto manage=source_.calendar.manage;if(manage)manage();});
    y=actionY+(calendarDisplaySecondary_?56.f:actionSize);
    if(calendarDisplaySecondary_)
    {
        auto& n=Add("calendar.selectedSecondary",ui::Role::Text,Rect(agendaLeft,y-16,agendaWidth,36),Wide(date_));
        n.fontSize=12;n.secondary=true;n.tooltip.clear();y+=26;
    }
    else if(const auto selected=calendarAnnotations_.find(date_);selected!=calendarAnnotations_.end())
    {
        const auto text=Wide(selected->second);
        if(!text.empty())
        {
            auto& n=Add("calendar.selectedSecondary",ui::Role::Text,Rect(agendaLeft,y,agendaWidth,36),text);
            n.fontSize=12;n.secondary=n.wrap=true;n.tooltip.clear();y+=36;
        }
    }
    if(!calendarNotice_.empty())
    {
        auto& notice=Add("calendar.notice",ui::Role::Text,Rect(agendaLeft,y,agendaWidth,52),_LW(calendarNotice_.c_str()));
        notice.wrap=true;notice.fontSize=13;notice.tooltip=notice.text;y+=60;
    }
    const float agendaStart=y;
    std::array<std::pair<std::string,std::vector<calendar::CalendarEvent>>,3> agenda;
    bool hasEvents=false;
    for(int i=0;i<3;++i)if(const auto date=calendar::CalendarService::AddDays(date_,i))
    {
        agenda[i].first=*date;
        if(const auto found=eventsByDate.find(*date);found!=eventsByDate.end())agenda[i].second=found->second;
        hasEvents=hasEvents||!agenda[i].second.empty();
    }
    // The selected date is first; the following two days provide nearby agenda
    // without changing the selection or manufacturing events for empty dates.
    constexpr float dayHeadingHeight=22.f,groupGap=4.f,eventRowHeight=46.f,eventGap=4.f;
    for(int offsetDay=0;offsetDay<3;++offsetDay)
    {
        const auto& [agendaDate,events]=agenda[offsetDay];if(agendaDate.empty())continue;
        if(offsetDay&&events.empty())continue;
        if(offsetDay)
        {
            y+=groupGap;
            auto& n=Add("calendar.agenda:"+agendaDate,ui::Role::Text,
                Rect(agendaLeft,y,agendaWidth,dayHeadingHeight),Wide(agendaDate));
            n.fontSize=12;n.secondary=true;y+=dayHeadingHeight;
        }
        if(events.empty()&&hasEvents){Add("calendar.empty",ui::Role::Text,Rect(agendaLeft,y,agendaWidth,30),_LW("statusBar.calendarEmpty")).fontSize=12;y+=32;}
        for(const auto& e:events)
        {
            const bool subscribed = e.id.starts_with(calendar::SubscriptionEventIdPrefix) && !e.remoteWritable;
            auto& n=Add((subscribed ? "subscription-event:" : "event:")+agendaDate+":"+e.id,
                subscribed ? ui::Role::ReadOnlyListItem : ui::Role::ListItem,
                Rect(agendaLeft,y,agendaWidth,eventRowHeight),Wide(e.title));
            n.detail=e.allDay?_LW("settings.calendar.allDay"):ui::DateTimePicker::TimeText(e.startMinutes);
            auto timing=n.detail;
            if(subscribed&&!e.allDay&&e.endMinutes>e.startMinutes)
                timing+=L" – "+ui::DateTimePicker::TimeText(e.endMinutes);
            n.tooltip=n.text+L"\n"+Wide(e.date)+L" · "+timing;
            n.accessibilityLabel=n.text+L" · "+Wide(e.date)+L" · "+timing;
            std::wstring label;
            if (e.feishuBinding)
            {
                const auto& binding = *e.feishuBinding;
                label = CloudCalendarLabel(binding.region, Wide(binding.calendarName));
                n.trailingGlyph = LinkedCalendarGlyph;
            }
            else if (!e.remoteEventId.empty())
            {
                label = CloudCalendarLabel(calendarFeishu_.region, e.subscriptionName);
                n.trailingGlyph = CloudCalendarGlyph;
            }
            else if (!e.subscriptionId.empty() || subscribed)
            {
                label = e.subscriptionName.empty() ? _LW("settings.calendar.subscriptions") : e.subscriptionName;
                n.trailingGlyph = CloudCalendarGlyph;
            }
            if (!label.empty())
            {
                const auto source = _LFW("statusBar.calendarSubscriptionSource", label);
                n.tooltip += L"\n" + source;
                n.accessibilityLabel += L" · " + source;
            }
            constexpr std::string_view whitespace=" \t\r\n\v\f";
            const std::string_view notes=e.notes;
            const auto firstNote=notes.find_first_not_of(whitespace);
            if(firstNote!=std::string_view::npos)
            {
                const auto lastNote=notes.find_last_not_of(whitespace);
                n.tooltip+=L"\n"+Wide(notes.substr(firstNote,lastNote-firstNote+1));
            }
            if(subscribed)
            {
                if(!e.subscriptionId.empty())
                    calendarSubscriptionTargets_.emplace(n.id,e.subscriptionId);
            }
            else
            {
                calendarEvents_[n.id]=e;
                Command(n.id,[this,id=n.id]{CalendarEventCommand(id,false);});
            }
            y+=eventRowHeight+eventGap;
        }
    }
    if(!hasEvents){auto& empty=Add("calendar.empty",ui::Role::Text,Rect(agendaLeft,y,agendaWidth,48),_LW("statusBar.calendarEmpty"));empty.fontSize=12;empty.centered=empty.wrap=true;y+=two?48.f:104.f;}
    // Keep month navigation and the day grid stationary when the
    // full month fits. Short/narrow viewports retain one accessible scroll flow.
    bodyLeft_=fixedMonth?agendaLeft:0;bodyStart_=fixedMonth?agendaStart:0;
    if(calendarStacked_)FinishStackedCalendar(monthEnd,agendaTop,agendaStart,y,!hasEvents);
    else if(fixedMonth)Finish(y,false,panelHeight,panelHeight);
    else Finish((std::max)(monthEnd,y),false);
    if(calendarStacked_)return;
    if(!hasEvents)
        for(auto& node:scene_.nodes)if(node.id=="calendar.empty")
        {
            // Text paragraphs are vertically centered by the shared renderer.
            // Fill the visible agenda body rather than pinning empty state to
            // the selected-date heading or centering it over the month.
            const float top=agendaStart-scroll_;
            node.bounds.top=top;node.bounds.bottom=(std::max)(top+48,scene_.cards.front().bottom-8);
            break;
        }
}
void SystemPanelModel::FinishStackedCalendar(float monthEnd,float agendaTop,float agendaStart,float agendaEnd,bool empty)
{
    const float monthHeight=monthEnd+8.f,gap=8.f;
    const float room=available_-monthHeight-gap;
    const bool separate=room>=240.f;
    const float agendaHeight=separate?(std::min)(400.f,room):
        (std::max)(220.f,agendaEnd-agendaTop+24.f);
    const bool agendaAbove=settings_.position==DockPosition::Bottom;
    const float monthShift=agendaAbove?agendaHeight+gap:0.f;
    const float agendaCardTop=agendaAbove?0.f:monthHeight+gap;
    const float agendaBottom=agendaCardTop+agendaHeight,agendaShift=agendaCardTop+16.f-agendaTop;
    const float scrollTop=agendaStart+agendaShift;
    const auto shift=[](ui::Node& node,float amount) {
        node.bounds.top+=amount;node.bounds.bottom+=amount;
        for(auto& path:node.paths)for(auto& point:path)point.y+=amount;
    };
    if(separate)
    {
        maxScroll_=(std::max)(0.f,agendaEnd+agendaShift+8.f-agendaBottom);
        scroll_=std::clamp(scroll_,0.f,maxScroll_);
        scrollViewport_=Rect(0,scrollTop,scene_.width,agendaBottom-scrollTop-8.f);
        bodyLeft_=0;bodyStart_=scrollTop;
    }
    else
    {
        bodyLeft_=bodyStart_=0;
    }
    for(auto& node:scene_.nodes)
    {
        const bool monthNode=node.bounds.top<agendaTop;
        const bool scrollNode=!monthNode&&node.bounds.top>=agendaStart;
        shift(node,monthNode?monthShift:agendaShift);
        if(separate&&scrollNode){node.clip=scrollViewport_;shift(node,-scroll_);}
    }
    if(empty)
        for(auto& node:scene_.nodes)if(node.id=="calendar.empty")
        {
            node.bounds.top=separate?scrollTop:agendaStart+agendaShift;
            node.bounds.bottom=agendaBottom-8.f;
            break;
        }
    const float height=monthHeight+gap+agendaHeight;
    if(!separate)
    {
        Finish(height-8.f,false);
        return;
    }
    const auto monthCard=Rect(0,monthShift,scene_.width,monthHeight);
    const auto agendaCard=Rect(0,agendaCardTop,scene_.width,agendaHeight);
    scene_.cards={agendaAbove?agendaCard:monthCard,agendaAbove?monthCard:agendaCard};
    scene_.height=height;
    if(maxScroll_>0)
    {
        const auto axis=ScrollbarGeometry();
        Add("scrollbar",ui::Role::Scrollbar,Rect(scene_.width-4,static_cast<float>(axis.thumbStart),2,static_cast<float>(axis.ThumbExtent())));
    }
}
void SystemPanelModel::EditCalendar(calendar::CalendarEvent event)
{
    if(closed_||!source_.calendar.mutations.save)return;
    calendarReturnScroll_=scroll_;scroll_=0;++navigation_;page_="calendar-edit";calendarNotice_.clear();
    calendarConfirmDelete_=false;calendarDeleteOrigin_=CalendarDeleteOrigin::Editor;
    calendarPicker_.reset();calendarPickerDates_.clear();calendarPickerField_.clear();calendarFocus_="calendar.edit.title";
    calendarDestination_.clear();calendarRemoteRequest_.clear();
    calendarConverting_=calendarRemotePending_=calendarReminderEdited_=false;
    calendarFeishuOriginal_.reset();
    if(!event.remoteEventId.empty())
    {
        const auto original=std::ranges::find_if(calendarFeishu_.events,[&](const auto& row){
            return row.calendarId==event.remoteCalendarId&&row.id==event.remoteEventId;
        });
        if(original!=calendarFeishu_.events.end())calendarFeishuOriginal_=*original;
    }
    calendarEditor_=std::make_shared<SystemCalendarEditorState>();
    calendarEditor_->original=event;calendarEditor_->draft=std::move(event);
    if(calendarFeishuOriginal_)
    {
        auto& draft=calendarEditor_->draft;
        draft.date=calendarFeishuOriginal_->startDate;
        draft.startMinutes=calendarFeishuOriginal_->startMinutes;
        draft.endMinutes=calendarFeishuOriginal_->endMinutes;
        const int reminder = calendarFeishuOriginal_->reminderMinutes;
        draft.reminderMinutes = std::ranges::find(SystemCalendarReminderMinutes, reminder) !=
            SystemCalendarReminderMinutes.end() ? reminder : -1;
    }
    calendarEditor_->actions=source_.calendar.mutations;
    calendarSeriesOriginal_.reset();calendarScopeSeries_=calendarDiscardConfirmed_=false;
    calendarMode_="single";
    if(!calendarEditor_->original.seriesId.empty()&&source_.calendar.mutations.seriesById)
        calendarSeriesOriginal_=source_.calendar.mutations.seriesById(calendarEditor_->original.seriesId);
    if(calendarSeriesOriginal_)calendarRule_=calendarSeriesOriginal_->rule;
    else
    {
        const auto& date=calendarEditor_->draft.date;
        const auto info=calendar::CalendarService::GetDateInfo(date);
        calendarRule_={};calendarRule_.kind="dates";calendarRule_.dates={date};
        calendarRule_.startDate=date;calendarRule_.interval=1;
        calendarRule_.weekdays={info?info->weekday:1};calendarRule_.monthDay=info?info->day:1;
    }
    calendarEditor_->valid=[this,weak=std::weak_ptr(calendarEditor_)]{
        return !closed_&&page_=="calendar-edit"&&weak.lock()==calendarEditor_;
    };
    const auto time=[](int minutes){wchar_t value[16]{};swprintf_s(value,L"%02d:%02d",minutes/60,minutes%60);return std::wstring(value);};
    const auto& draft=calendarEditor_->draft;
    calendarText_={{"calendar.edit.title",Wide(draft.title)},{"calendar.edit.date",Wide(draft.date)},
        {"calendar.edit.start",time(draft.startMinutes)},{"calendar.edit.end",time(draft.endMinutes)},
        {"calendar.edit.notes",Wide(draft.notes)}};
}
void SystemPanelModel::SwitchCalendarScope(bool wholeSeries)
{
    if(!CalendarEditing()||!calendarSeriesOriginal_||calendarConverting_||calendarRemotePending_)return;
    calendarDestination_.clear();calendarRemoteRequest_.clear();
    calendarScopeSeries_=wholeSeries;calendarDiscardConfirmed_=false;
    calendarMode_=wholeSeries?calendarRule_.kind:"single";
    calendarEditor_->draft=wholeSeries?calendarSeriesOriginal_->event:calendarEditor_->original;
    const auto& draft=calendarEditor_->draft;
    const auto time=[](int minutes){wchar_t value[16]{};swprintf_s(value,L"%02d:%02d",minutes/60,minutes%60);return std::wstring(value);};
    calendarText_["calendar.edit.title"]=Wide(draft.title);
    calendarText_["calendar.edit.date"]=Wide(draft.date);
    calendarText_["calendar.edit.start"]=time(draft.startMinutes);
    calendarText_["calendar.edit.end"]=time(draft.endMinutes);
    calendarText_["calendar.edit.notes"]=Wide(draft.notes);
    calendarEditor_->error.clear();
}
bool SystemPanelModel::CalendarEditing() const
{return !closed_&&action_==StatusBarAction::Calendar&&page_=="calendar-edit"&&calendarEditor_;}
std::vector<SystemPanelModel::CalendarChoiceOption> SystemPanelModel::CalendarChoices(std::string_view field) const
{
    std::vector<CalendarChoiceOption> choices;
    if(!CalendarEditing()||calendarConfirmDelete_||calendarPicker_||calendarRemotePending_)return choices;
    const auto add=[&](std::wstring label,bool selected){choices.push_back({std::move(label),selected});};
    if(field=="calendar.edit.destination"&&source_.calendar.feishuCommand&&
        (calendarEditor_->original.id.empty()||calendarConverting_||
            (calendarScopeSeries_&&!calendarEditor_->original.feishuBinding)))
    {
        const auto writable=WritableFeishuCalendars();
        if(writable.empty())return choices;
        if(!calendarConverting_)add(_LW("settings.calendar.events"),calendarDestination_.empty());
        for(const auto& target:writable)
            add(CloudCalendarLabel(calendarFeishu_.region, Wide(target.name)),target.id==calendarDestination_);
    }
    else if(field=="calendar.edit.mode"&&(calendarEditor_->original.id.empty()||calendarScopeSeries_))
    {
        for(const auto* mode:{"single","dates","weekly","monthly"})
        {
            if(calendarScopeSeries_&&std::string_view(mode)=="single")continue;
            const auto key="settings.calendar.mode."+std::string(mode);
            add(_LW(key.c_str()),calendarMode_==mode);
        }
    }
    else if(field=="calendar.edit.monthDay"&&calendarMode_=="monthly")
    {
        add(_LW("settings.calendar.lastDay"),calendarRule_.monthDay==0);
        for(int day=1;day<=31;++day)add(std::to_wstring(day),calendarRule_.monthDay==day);
    }
    else if(field=="calendar.edit.endType"&&(calendarMode_=="weekly"||calendarMode_=="monthly"))
    {
        add(_LW("settings.calendar.neverEnds"),calendarRule_.endDate.empty());
        add(_LW("settings.calendar.endsOn"),!calendarRule_.endDate.empty());
    }
    else if(field=="calendar.edit.reminder")
        for(const auto minutes:SystemCalendarReminderMinutes)
        {
            const auto key="settings.calendar.reminder."+std::to_string(minutes);
            add(_LW(key.c_str()),calendarEditor_->draft.reminderMinutes==minutes);
        }
    else if(field=="calendar.edit.scope"&&calendarSeriesOriginal_&&!calendarConverting_)
    {
        add(_LW("settings.calendar.scope.once"),!calendarScopeSeries_);
        add(_LW("settings.calendar.scope.series"),calendarScopeSeries_);
    }
    return choices;
}
bool SystemPanelModel::SelectCalendarChoice(std::string_view field,std::size_t index)
{
    const auto choices=CalendarChoices(field);
    if(index>=choices.size())return false;
    if(field=="calendar.edit.destination")
    {
        if(index==0&&!calendarConverting_)calendarDestination_.clear();
        else
        {
            const auto writable=WritableFeishuCalendars();
            const auto target=calendarConverting_?index:index-1;
            if(target>=writable.size())return false;
            calendarDestination_=writable[target].id;
        }
        calendarRemoteRequest_.clear();
        calendarEditor_->error.clear();
    }
    else if(field=="calendar.edit.mode")
    {
        const std::string modes[]={"single","dates","weekly","monthly"};
        const auto& mode=modes[index+(calendarScopeSeries_?1:0)];
        const auto start=calendar::CalendarService::GetDateInfo(calendarRule_.startDate);
        if(mode=="dates"&&calendarRule_.dates.empty()&&start)
            calendarRule_.dates.push_back(calendarRule_.startDate);
        if(mode=="weekly"&&calendarRule_.weekdays.empty()&&start)
            calendarRule_.weekdays.push_back(start->weekday);
        if(mode=="monthly"&&calendarMode_!="monthly"&&calendarRule_.monthDay==0&&start)
            calendarRule_.monthDay=start->day;
        calendarMode_=mode;calendarRule_.kind=mode;calendarEditor_->error.clear();
    }
    else if(field=="calendar.edit.monthDay")calendarRule_.monthDay=static_cast<int>(index);
    else if(field=="calendar.edit.endType")
    {
        if(index==0)calendarRule_.endDate.clear();
        else if(calendarRule_.endDate.empty())calendarRule_.endDate=
            calendar::CalendarService::AddDays(calendarRule_.startDate,30).value_or(date_);
    }
    else if(field=="calendar.edit.reminder")
    {
        calendarEditor_->draft.reminderMinutes = SystemCalendarReminderMinutes[index];
        calendarReminderEdited_ = true;
    }
    else if(field=="calendar.edit.scope")SwitchCalendarScope(index==1);
    calendarDiscardConfirmed_=false;
    Refresh(available_);return true;
}
std::string SystemPanelModel::CalendarFocusTarget() const
{
    if(closed_||action_!=StatusBarAction::Calendar)return {};
    if(!CalendarEditing())return calendarFocus_.empty()?std::string{}:
        scene_.Find(calendarFocus_)?calendarFocus_:std::string("calendar.add");
    if(calendarPicker_)return calendarPicker_->FocusTarget();
    return calendarConfirmDelete_?"calendar.edit.cancelDelete":calendarFocus_;
}
std::vector<SystemCalendarInputField> SystemPanelModel::CalendarInputFields() const
{
    std::vector<SystemCalendarInputField> fields;if(!CalendarEditing()||calendarPicker_||
        (calendarConfirmDelete_&&calendarDeleteOrigin_==CalendarDeleteOrigin::ContextMenu))return fields;
    for(const auto* suffix:{"title","notes"})
    {
        const std::string id="calendar.edit."+std::string(suffix);
        const auto* node=scene_.Find(id);const auto value=calendarText_.find(id);
        if(!node||value==calendarText_.end())continue;
        const bool notes=std::string_view(suffix)=="notes";
        fields.push_back({id,node->accessibilityLabel,value->second,node->bounds,node->clip,notes,node->enabled,
            notes?8192:512});
    }
    return fields;
}
bool SystemPanelModel::SetCalendarInput(std::string_view id,std::wstring text)
{
    if(!CalendarEditing()||calendarConfirmDelete_||calendarPicker_||
        (id!="calendar.edit.title"&&id!="calendar.edit.notes"))return false;
    const auto found=calendarText_.find(std::string(id));if(found==calendarText_.end())return false;
    // Preserve native text and IME text verbatim. Validation belongs to
    // Save, and typing must not rebuild or reset the live native EDIT selection.
    found->second=std::move(text);return true;
}
void SystemPanelModel::LeaveCalendarEditor(bool followSavedDate)
{
    if(!CalendarEditing())return;
    if(followSavedDate&&calendar::CalendarService::GetDateInfo(calendarEditor_->draft.date))
    {date_=calendarEditor_->draft.date;month_=date_.substr(0,7)+"-01";scroll_=0;}
    else scroll_=calendarReturnScroll_;
    const auto& returning=followSavedDate?calendarEditor_->draft:calendarEditor_->original;
    calendarFocus_=returning.id.empty()?"calendar.add":"event:"+returning.date+":"+returning.id;
    ++navigation_;page_.clear();calendarEditor_.reset();calendarText_.clear();
    calendarSeriesOriginal_.reset();calendarRule_={};calendarMode_="single";
    calendarScopeSeries_=calendarDiscardConfirmed_=false;
    calendarConfirmDelete_=false;calendarDeleteOrigin_=CalendarDeleteOrigin::Editor;
    calendarPicker_.reset();calendarPickerDates_.clear();calendarPickerField_.clear();
}
bool SystemPanelModel::CalendarBack()
{
    if(!CalendarEditing()||calendarRemotePending_)return false;
    if(calendarPicker_){calendarPicker_.reset();calendarPickerDates_.clear();calendarFocus_=calendarPickerField_;calendarPickerField_.clear();scroll_=calendarEditorScroll_;}
    else if(calendarConfirmDelete_)
    {
        if(calendarDeleteOrigin_==CalendarDeleteOrigin::ContextMenu)LeaveCalendarEditor(false);
        else{calendarConfirmDelete_=false;calendarEditor_->error.clear();}
    }
    else LeaveCalendarEditor(false);
    Refresh(available_);return true;
}
bool SystemPanelModel::CalendarEventIsSeries(std::string_view nodeId) const
{
    const auto found=calendarEvents_.find(std::string(nodeId));
    return found!=calendarEvents_.end()&&!found->second.seriesId.empty();
}
std::vector<calendar::FeishuCalendarInfo> SystemPanelModel::WritableFeishuCalendars() const
{
    std::vector<calendar::FeishuCalendarInfo> writable;
    if(!calendarFeishu_.connected)return writable;
    for(const auto& entry:calendarFeishu_.calendars)
        if(entry.writable&&std::ranges::find(calendarFeishu_.selected,entry.id)!=calendarFeishu_.selected.end())
            writable.push_back(entry);
    return writable;
}
bool SystemPanelModel::CanConvertCalendarEvent(std::string_view nodeId) const
{
    const auto found=calendarEvents_.find(std::string(nodeId));
    if(!source_.calendar.feishuCommand||found==calendarEvents_.end())return false;
    const auto& event=found->second;
    return !event.feishuBinding&&event.remoteEventId.empty()&&event.subscriptionId.empty()&&
        (event.seriesId.empty()||source_.calendar.mutations.seriesById)&&!WritableFeishuCalendars().empty();
}
bool SystemPanelModel::CanLinkCalendarEvent(std::string_view nodeId) const
{
    const auto found = calendarEvents_.find(std::string(nodeId));
    return source_.calendar.feishuCommand && found != calendarEvents_.end() && found->second.remoteLinkable;
}
bool SystemPanelModel::LinkCalendarEvent(std::string_view nodeId)
{
    if (closed_ || CalendarEditing() || !CanLinkCalendarEvent(nodeId)) return false;
    const auto event = calendarEvents_.at(std::string(nodeId));
    calendar::FeishuCommand command;
    command.action = calendar::FeishuAction::LinkLocal;
    command.localId = event.id;
    command.localRevision = event.revision;
    const bool linked = source_.calendar.feishuCommand(std::move(command)) == calendar::FeishuResult::Ready;
    calendarNotice_ = linked ? "" : "settings.calendar.failed";
    Refresh(available_);
    return linked;
}
bool SystemPanelModel::ConvertCalendarEvent(std::string_view nodeId)
{
    if(!CanConvertCalendarEvent(nodeId)||!CalendarEventCommand(nodeId,false,CalendarEventIsSeries(nodeId)))return false;
    const auto writable=WritableFeishuCalendars();
    if(writable.empty()){LeaveCalendarEditor(false);Refresh(available_);return false;}
    calendarConverting_=true;calendarDestination_=writable.front().id;
    Refresh(available_);return true;
}
void SystemPanelModel::RefreshFeishuCalendar()
{
    using namespace calendar;
    if(!source_.calendar.feishuState)return;
    if(auto snapshot=source_.calendar.feishuState(calendarFeishu_.revision))calendarFeishu_=std::move(*snapshot);
    if(calendarRemotePending_&&calendarFeishu_.completedRequest==calendarRemoteRequest_)
    {
        calendarRemotePending_=false;
        if(CalendarEditing())
        {
            if(calendarFeishu_.completedResult==FeishuResult::Ready)LeaveCalendarEditor(!calendarConfirmDelete_);
            else calendarEditor_->error=calendarFeishu_.completedResult==FeishuResult::LocalRetained?
                "feishu_local_retained":calendarFeishu_.completedResult==FeishuResult::Partial?
                    "feishu_partial":calendarFeishu_.completedResult==FeishuResult::Conflict?
                    "conflict":calendarFeishu_.completedResult==FeishuResult::Unauthorized?
                    "feishu_failed":"unavailable";
        }
    }
}
void SystemPanelModel::SubmitFeishuEvent(const calendar::CalendarEvent& candidate, bool remove,
    std::optional<calendar::CalendarSeriesRule> rule)
{
    using namespace calendar;
    auto& editor=*calendarEditor_;
    if(!source_.calendar.feishuCommand||calendarRemotePending_)return;
    if(!calendarFeishuOriginal_&&!editor.original.feishuBinding)
    {
        const auto writable=WritableFeishuCalendars();
        if(std::ranges::find(writable,calendarDestination_,&FeishuCalendarInfo::id)==writable.end())
        {editor.error="feishu_failed";return;}
    }
    if(calendarRemoteRequest_.empty())
    {
        GUID value{};
        wchar_t buffer[39]{};
        if(FAILED(CoCreateGuid(&value))||StringFromGUID2(value,buffer,static_cast<int>(std::size(buffer)))!=39)
        {editor.error="feishu_failed";return;}
        for(const wchar_t* digit=buffer+1;digit!=buffer+37;++digit)
            calendarRemoteRequest_+=static_cast<char>(*digit);
    }
    FeishuCommand command;
    command.action=remove?FeishuAction::Remove:
        (calendarFeishuOriginal_||editor.original.feishuBinding)?FeishuAction::Update:FeishuAction::Create;
    command.requestId=calendarRemoteRequest_;
    command.event=calendarFeishuOriginal_.value_or(FeishuEvent{});
    command.bindLocal = !calendarFeishuOriginal_;
    command.wholeSeries = calendarScopeSeries_ && calendarSeriesOriginal_.has_value();
    command.rule = std::move(rule);
    if(!calendarFeishuOriginal_)command.event.calendarId=calendarDestination_;
    command.event.title=candidate.title;command.event.notes=candidate.notes;
    command.event.startDate=candidate.date;
    if(!calendarFeishuOriginal_||calendarFeishuOriginal_->startDate==calendarFeishuOriginal_->endDate)
        command.event.endDate=candidate.date;
    command.event.startMinutes=candidate.startMinutes;command.event.endMinutes=candidate.endMinutes;
    command.event.allDay=candidate.allDay;
    if (!remove && (!calendarFeishuOriginal_ || calendarReminderEdited_))
        command.reminderMinutes = candidate.reminderMinutes;
    if (command.bindLocal)
    {
        command.localId = command.wholeSeries ? calendarSeriesOriginal_->id : editor.original.id;
        command.localRevision = command.wholeSeries ? calendarSeriesOriginal_->revision : editor.original.revision;
    }
    const auto result=source_.calendar.feishuCommand(std::move(command));
    if(result==FeishuResult::Ready)
    {
        editor.draft=candidate;editor.error.clear();calendarRemotePending_=true;
    }
    else editor.error=result==FeishuResult::Conflict?"conflict":result==FeishuResult::Busy?"feishu_busy":result==FeishuResult::InvalidInput?
        "invalid_rule":result==FeishuResult::Unauthorized?"feishu_failed":"unavailable";
}
bool SystemPanelModel::CalendarCanRefreshSubscription(std::string_view nodeId) const
{
    return !closed_&&action_==StatusBarAction::Calendar&&!CalendarEditing()&&
        source_.calendar.refreshSubscription&&scene_.Find(nodeId)&&calendarSubscriptionTargets_.contains(nodeId);
}
std::wstring SystemPanelModel::CalendarSubscriptionManagementUrl(std::string_view nodeId) const
{
    if(!CalendarCanRefreshSubscription(nodeId)||!source_.calendar.subscriptionManagementUrl)return {};
    return source_.calendar.subscriptionManagementUrl(calendarSubscriptionTargets_.find(nodeId)->second);
}
bool SystemPanelModel::RefreshCalendarSubscription(std::string_view nodeId)
{
    if(!CalendarCanRefreshSubscription(nodeId))return false;
    const auto subscriptionId=calendarSubscriptionTargets_.find(nodeId)->second;
    return source_.calendar.refreshSubscription(subscriptionId);
}
bool SystemPanelModel::CalendarEventCommand(std::string_view nodeId,bool remove,bool wholeSeries)
{
    if(closed_||action_!=StatusBarAction::Calendar||CalendarEditing())return false;
    const auto found=calendarEvents_.find(std::string(nodeId));
    if(found==calendarEvents_.end()||!scene_.Find(nodeId))
    {
        if(nodeId.starts_with("event:")){calendarNotice_="settings.calendar.conflict";Refresh(available_);}
        return false;
    }
    const auto event=found->second;
    const auto generation=navigation_;
    const auto current=source_.calendar.mutations.current;
    if(!current){calendarNotice_="settings.calendar.failed";Refresh(available_);return false;}
    const auto present=current(event);
    // A context menu may have stayed open while this event was removed or
    // rescheduled. Never substitute a different row or silently adopt its edit.
    if(closed_||generation!=navigation_||CalendarEditing())return false;
    if(!present||present->id!=event.id||present->revision!=event.revision||present->date!=event.date)
    {calendarNotice_="settings.calendar.conflict";Refresh(available_);return false;}
    EditCalendar(event);if(!CalendarEditing())return false;
    if(wholeSeries)
    {
        if(!calendarSeriesOriginal_){LeaveCalendarEditor(false);return false;}
        SwitchCalendarScope(true);
    }
    calendarConfirmDelete_=remove;calendarDeleteOrigin_=remove?CalendarDeleteOrigin::ContextMenu:CalendarDeleteOrigin::Editor;
    Refresh(available_);return true;
}
void SystemPanelModel::SaveCalendar()
{
    if(!CalendarEditing()||calendarConfirmDelete_||calendarPicker_||calendarRemotePending_)return;
    const auto editor=calendarEditor_;
    const auto utf8=[](const std::wstring& value)->std::optional<std::string>{
        if(value.empty())return std::string{};
        if(value.size()>static_cast<std::size_t>((std::numeric_limits<int>::max)()))return {};
        const int length=static_cast<int>(value.size());
        const int count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,nullptr,0,nullptr,nullptr);
        if(count<=0)return {};
        std::string result(static_cast<std::size_t>(count),'\0');
        if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,result.data(),count,nullptr,nullptr)!=count)return {};
        return result;
    };
    auto candidate=editor->draft;
    const auto title=utf8(calendarText_.at("calendar.edit.title")),date=utf8(calendarText_.at("calendar.edit.date")),notes=utf8(calendarText_.at("calendar.edit.notes"));
    const auto start=ParseCalendarEditorTime(calendarText_.at("calendar.edit.start")),end=ParseCalendarEditorTime(calendarText_.at("calendar.edit.end"));
    if(!title||!date||!notes||!calendar::CalendarService::GetDateInfo(*date)||
        (!candidate.allDay&&(!start||!end||(*end<*start&&
            (!calendarFeishuOriginal_||calendarFeishuOriginal_->endDate<=*date)))))
    {editor->error="invalid_time";return;}
    candidate.title=*title;candidate.date=*date;candidate.notes=*notes;
    candidate.startMinutes=candidate.allDay?0:*start;candidate.endMinutes=candidate.allDay?1439:*end;
    const bool remote = !calendarDestination_.empty() || calendarFeishuOriginal_ ||
        calendarConverting_ || editor->original.feishuBinding;
    bool saved=false;
    if(calendarMode_=="single")
    {
        if(remote){SubmitFeishuEvent(candidate,false);return;}
        saved=editor->Save(std::move(candidate));
    }
    else
    {
        auto series=calendarSeriesOriginal_.value_or(calendar::CalendarSeries{});
        series.rule=calendarRule_;series.rule.kind=calendarMode_;
        if(calendarMode_=="dates")
        {
            auto& dates=series.rule.dates;
            std::sort(dates.begin(),dates.end());dates.erase(std::unique(dates.begin(),dates.end()),dates.end());
            if(dates.empty()||dates.size()>366){editor->error="invalid_date";return;}
            series.rule.startDate=dates.front();series.rule.endDate=dates.back();
            series.rule.interval=1;series.rule.weekdays.clear();series.rule.monthDay=0;
        }
        else
        {
            series.rule.startDate=*date;series.rule.dates.clear();
            if(!series.rule.endDate.empty()&&
                (!calendar::CalendarService::GetDateInfo(series.rule.endDate)||series.rule.endDate<*date))
            {editor->error="invalid_date";return;}
            if(calendarMode_=="weekly")
            {series.rule.monthDay=0;if(series.rule.weekdays.empty()){editor->error="invalid_rule";return;}}
            else series.rule.weekdays.clear();
        }
        candidate.date=series.rule.startDate;
        series.event=candidate;
        if(calendarSeriesOriginal_)
        {
            bool discards=false;
            for(const auto& [originalDate,exception]:calendarSeriesOriginal_->exceptions)
                if(!calendar::CalendarService::MatchesRule(series.rule,originalDate))
                {discards=true;break;}
            if(discards&&!calendarDiscardConfirmed_)
            {calendarDiscardConfirmed_=true;editor->error="discard_exceptions";return;}
        }
        if(remote){SubmitFeishuEvent(candidate,false,std::move(series.rule));return;}
        if(!source_.calendar.mutations.saveSeries){editor->error="unavailable";return;}
        editor->error.clear();const auto result=source_.calendar.mutations.saveSeries(std::move(series));
        if(result.ok){editor->draft=candidate;editor->draft.id=result.id;editor->draft.revision=result.revision;saved=true;}
        else editor->error=result.error;
    }
    if(closed_||calendarEditor_!=editor)return;
    if(saved)LeaveCalendarEditor(true);
}
void SystemPanelModel::RemoveCalendar()
{
    if(!CalendarEditing()||!calendarConfirmDelete_||calendarRemotePending_)return;
    if(calendarFeishuOriginal_||calendarEditor_->original.feishuBinding)
    {SubmitFeishuEvent(calendarEditor_->draft,true);return;}
    const auto editor=calendarEditor_;
    bool removed=false;
    if(calendarScopeSeries_&&calendarSeriesOriginal_)
    {
        if(!source_.calendar.mutations.removeSeries)editor->error="unavailable";
        else
        {
            const auto result=source_.calendar.mutations.removeSeries(
                calendarSeriesOriginal_->id,calendarSeriesOriginal_->revision);
            removed=result.ok;if(!removed)editor->error=result.error;
        }
    }
    else removed=editor->Remove();
    if(closed_||calendarEditor_!=editor)return;
    if(removed)LeaveCalendarEditor(false);
}
float SystemPanelModel::CalendarEditor(float viewportWidth)
{
    const auto editor=calendarEditor_;if(!editor)return 0;
    if(calendarPicker_)return CalendarPicker(viewportWidth);
    scene_.width=viewportWidth;
    auto deleteLabel = std::wstring(_LW("app.settings.delete"));
    if (calendarRemotePending_) deleteLabel += L"…";
    if(calendarConfirmDelete_&&calendarDeleteOrigin_==CalendarDeleteOrigin::ContextMenu)
    {
        const float width=scene_.width-32;
        auto& heading=Add("calendar.delete.heading",ui::Role::Text,Rect(16,10,width,36),_LW("app.settings.delete"));heading.bold=true;heading.fontSize=17;
        auto& title=Add("calendar.delete.target",ui::Role::Text,Rect(16,64,width,48),Wide(editor->original.title));title.wrap=true;title.bold=true;
        Add("calendar.delete.date",ui::Role::Text,Rect(16,116,width,28),Wide(calendarScopeSeries_&&calendarSeriesOriginal_?
            calendarSeriesOriginal_->rule.startDate:editor->original.date)).secondary=true;
        auto& question=Add("calendar.edit.confirmation",ui::Role::Text,Rect(16,152,width,52),_LW(editor->original.feishuBinding?
            "settings.calendar.feishuDeleteBound":calendarScopeSeries_?"settings.calendar.deleteSeries":"settings.calendar.confirmDelete"));question.wrap=true;
        float y=212;
        if(!editor->error.empty())
        {
            const auto& error=editor->error;
            const auto key=error=="conflict"||error=="not_found"?"settings.calendar.conflict":
                error=="feishu_busy"?"settings.calendar.feishuBusy":
                error=="feishu_partial"?"settings.calendar.feishuPartial":
                error=="feishu_local_retained"?"settings.calendar.feishuLocalRetained":
                error=="feishu_failed"?"settings.calendar.feishuPermissionError":"settings.calendar.failed";
            auto& message=Add("calendar.edit.error",ui::Role::Text,Rect(16,y,width,48),_LW(key));message.wrap=true;y+=56;
        }
        const float button=(width-12)/2;
        auto& cancel=Add("calendar.edit.cancelDelete",ui::Role::Button,Rect(16,y,button,36),_LW("settings.dialog.cancel"));
        cancel.centered=true;cancel.enabled=!calendarRemotePending_;
        Command("calendar.edit.cancelDelete",[this]{CalendarBack();});
        auto& confirm=Add("calendar.edit.confirmDelete",ui::Role::Button,Rect(28+button,y,button,36),deleteLabel);
        confirm.centered=confirm.accent=true;confirm.enabled=!calendarRemotePending_;
        Command("calendar.edit.confirmDelete",[this]{RemoveCalendar();});return y+36;
    }
    Add("calendar.edit.back",ui::Role::Icon,Rect(16,10,36,36),L"",L"\uE76B").tooltip=_LW("settings.shell.back");
    Command("calendar.edit.back",[this]{CalendarBack();});
    auto& heading=Add("calendar.edit.heading",ui::Role::Text,Rect(56,10,scene_.width-72,36),
        _LW(calendarConverting_?"settings.calendar.feishuConvert":
            editor->original.id.empty()?"settings.calendar.add":"settings.calendar.edit"));heading.bold=true;heading.fontSize=17;
    if(calendarConverting_&&calendarScopeSeries_)heading.text.append(L" · ").append(_LW("settings.calendar.scope.series"));
    const bool wide=scene_.width>=560;const float width=scene_.width-32;
    const float leftWidth=wide?(width-16)*.56f:width,right=wide?32+leftWidth:16,rightWidth=wide?width-leftWidth-16:width;
    const auto field=[&](const char* suffix,float x,float y,float w,float h,bool enabled=true){
        const std::string id="calendar.edit."+std::string(suffix),key=std::string_view(suffix)=="date"&&
            (calendarMode_=="weekly"||calendarMode_=="monthly")?
            "settings.calendar.startDate":"settings.calendar."+std::string(suffix);
        const auto label=_LW(key.c_str());
        auto& caption=Add(id+".label",ui::Role::Text,Rect(x,y,w,20),label);caption.fontSize=13;caption.secondary=true;
        const bool picker=std::string_view(suffix)=="date"||std::string_view(suffix)=="start"||std::string_view(suffix)=="end";
        std::wstring value=picker?calendarText_.at(id):std::wstring{};
        if(std::string_view(suffix)=="date"&&calendarMode_=="dates")
        {
            const auto& dates=calendarRule_.dates;
            value=dates.empty()?std::wstring(_LW("settings.calendar.chooseDates")):Wide(dates.front());
            if(dates.size()>1)value+=L" · "+Wide(dates[1]);
            if(dates.size()>2)value+=L" +"+std::to_wstring(dates.size()-2);
        }
        auto& node=Add(id,ui::Role::Button,Rect(x,y+24,w,h),std::move(value));node.accessibilityLabel=node.tooltip=label;
        node.enabled=enabled&&!calendarConfirmDelete_&&!calendarRemotePending_;
        if(picker){node.tooltip=node.accessibilityLabel=std::wstring(label)+L" · "+node.text;Command(id,[this,id]{OpenCalendarPicker(id);});}
    };
    const auto option=[&](const std::string& id,const std::wstring& label,float x,float y,float w,bool selected=false)->ui::Node&{
        auto& node=Add(id,ui::Role::Button,Rect(x,y,w,36),label);node.centered=true;node.selected=node.accent=selected;
        node.enabled=!calendarConfirmDelete_&&!calendarRemotePending_;node.accessibilityLabel=node.tooltip=label;
        return node;
    };
    const auto choiceField=[&](const std::string& id,const std::wstring& label,const std::wstring& value,
        float x,float y,float w){
        auto& caption=Add(id+".label",ui::Role::Text,Rect(x,y,w,20),label);
        caption.fontSize=13;caption.secondary=true;
        auto& node=Add(id,ui::Role::Button,Rect(x,y+24,w,36),value);
        node.enabled=!calendarConfirmDelete_&&!calendarRemotePending_;node.accessibilityLabel=node.tooltip=label+L" · "+value;
        Add(id+".chevron",ui::Role::Text,Rect(x+w-30,y+24,24,36),L"",L"\uE70D").secondary=true;
    };
    field("title",16,64,leftWidth,36);
    const float dateY=wide?64.f:136.f;
    field("date",right,dateY,rightWidth,36);
    float allDayY=dateY+72;
    const auto destinations=CalendarChoices("calendar.edit.destination");
    if(!destinations.empty()||!calendarDestination_.empty())
    {
        const auto selected=std::ranges::find(destinations,true,&CalendarChoiceOption::selected);
        const auto target = std::ranges::find(calendarFeishu_.calendars, calendarDestination_, &calendar::FeishuCalendarInfo::id);
        choiceField("calendar.edit.destination",_LW("settings.calendar.feishuDestination"),
            selected==destinations.end()?CloudCalendarLabel(calendarFeishu_.region,
                target==calendarFeishu_.calendars.end()?L"":Wide(target->name)):selected->label,right,allDayY,rightWidth);
        allDayY+=72;
    }
    if(editor->original.id.empty()||calendarScopeSeries_)
    {
        const auto modeKey="settings.calendar.mode."+calendarMode_;
        choiceField("calendar.edit.mode",_LW("settings.calendar.dateMode"),_LW(modeKey.c_str()),right,allDayY,rightWidth);
        allDayY+=72;
    }
    if(calendarMode_=="weekly"||calendarMode_=="monthly")
    {
        float ruleBottom=allDayY;
        const auto intervalLabel=std::wstring(_LW(calendarMode_=="weekly"?
            "settings.calendar.intervalWeeks":"settings.calendar.intervalMonths"));
        Add("calendar.edit.interval.label",ui::Role::Text,Rect(right,ruleBottom,rightWidth,24),intervalLabel).secondary=true;ruleBottom+=28;
        const float stepX=right+(rightWidth-176)/2;
        auto& intervalMinus=option("calendar.edit.interval.minus",L"−",stepX,ruleBottom,44);
        intervalMinus.enabled=intervalMinus.enabled&&calendarRule_.interval>1;
        intervalMinus.accessibilityLabel=intervalMinus.tooltip=intervalLabel+L" −";
        auto& intervalValue=Add("calendar.edit.interval.value",ui::Role::Text,Rect(stepX+52,ruleBottom,72,36),
            std::to_wstring(calendarRule_.interval));
        intervalValue.centered=intervalValue.bold=true;intervalValue.fontSize=16;
        intervalValue.accessibilityLabel=intervalLabel+L" "+intervalValue.text;
        auto& intervalPlus=option("calendar.edit.interval.plus",L"+",stepX+132,ruleBottom,44);
        intervalPlus.enabled=intervalPlus.enabled&&calendarRule_.interval<99;
        intervalPlus.accessibilityLabel=intervalPlus.tooltip=intervalLabel+L" +";
        Command("calendar.edit.interval.minus",[this]{calendarRule_.interval=(std::max)(1,calendarRule_.interval-1);calendarDiscardConfirmed_=false;});
        Command("calendar.edit.interval.plus",[this]{calendarRule_.interval=(std::min)(99,calendarRule_.interval+1);calendarDiscardConfirmed_=false;});
        ruleBottom+=44;
        if(calendarMode_=="weekly")
        {
            const float gap=4,dayWidth=(rightWidth-gap*6)/7;
            for(int day=1;day<=7;++day)
            {
                const auto id="calendar.edit.weekday."+std::to_string(day),key="settings.calendar.weekday."+std::to_string(day);
                const auto selected=std::find(calendarRule_.weekdays.begin(),calendarRule_.weekdays.end(),day)!=calendarRule_.weekdays.end();
                option(id,_LW(key.c_str()),right+(day-1)*(dayWidth+gap),ruleBottom,dayWidth,selected);
                Command(id,[this,day]{auto& days=calendarRule_.weekdays;
                    const auto found=std::find(days.begin(),days.end(),day);
                    if(found!=days.end())days.erase(found);else{days.push_back(day);std::sort(days.begin(),days.end());}
                    calendarDiscardConfirmed_=false;});
            }
            ruleBottom+=48;
        }
        else
        {
            choiceField("calendar.edit.monthDay",_LW("settings.calendar.monthDay"),
                calendarRule_.monthDay==0?std::wstring(_LW("settings.calendar.lastDay")):
                    std::to_wstring(calendarRule_.monthDay),right,ruleBottom,rightWidth);
            ruleBottom+=72;
        }
        const bool forever=calendarRule_.endDate.empty();
        choiceField("calendar.edit.endType",_LW("settings.calendar.endDate"),
            _LW(forever?"settings.calendar.neverEnds":"settings.calendar.endsOn"),right,ruleBottom,rightWidth);
        ruleBottom+=72;
        if(!forever)
        {
            option("calendar.edit.endDate",Wide(calendarRule_.endDate),right,ruleBottom,rightWidth);
            Command("calendar.edit.endDate",[this]{OpenCalendarPicker("calendar.edit.endDate");});ruleBottom+=44;
        }
        allDayY=ruleBottom+12;
    }
    auto& allDay=Add("calendar.edit.allDay",ui::Role::Toggle,Rect(right,allDayY,rightWidth,36),_LW("settings.calendar.allDay"));
    allDay.switchStyle=true;allDay.selected=editor->draft.allDay;allDay.enabled=!calendarConfirmDelete_&&!calendarRemotePending_;
    Command(allDay.id,[this]{calendarEditor_->draft.allDay=!calendarEditor_->draft.allDay;});
    const float timeY=allDayY+48,timeWidth=(rightWidth-12)/2;
    field("start",right,timeY,timeWidth,36,!editor->draft.allDay);
    field("end",right+timeWidth+12,timeY,timeWidth,36,!editor->draft.allDay);
    const float reminderY=timeY+72;
    const float rightEnd=reminderY+72;
    const auto reminderKey="settings.calendar.reminder."+std::to_string(editor->draft.reminderMinutes);
    choiceField("calendar.edit.reminder",_LW("settings.calendar.reminder"),
        _LW(reminderKey.c_str()),right,reminderY,rightWidth);
    const float notesY=wide?136.f:rightEnd;
    const float notesHeight=MeasureSystemCalendarNotesHeight(calendarText_.at("calendar.edit.notes"),leftWidth);
    field("notes",16,notesY,leftWidth,notesHeight);
    float footer=(std::max)(rightEnd,notesY+24+notesHeight)+16;
    if(calendarConverting_)
    {
        auto& hint=Add("calendar.edit.convertHint",ui::Role::Text,Rect(16,footer,width,48),
            _LW("settings.calendar.feishuConvertHint"));
        hint.wrap=true;hint.secondary=true;footer+=54;
    }
    if(calendarSeriesOriginal_&&!calendarConverting_)
    {
        choiceField("calendar.edit.scope",_LW("settings.calendar.scope"),
            _LW(calendarScopeSeries_?"settings.calendar.scope.series":"settings.calendar.scope.once"),
            16,footer,width);
        footer+=72;
    }
    if(!editor->error.empty())
    {
        const auto& error=editor->error;
        const char* key=error=="feishu_local_retained"?"settings.calendar.feishuLocalRetained":
            error=="feishu_busy"?"settings.calendar.feishuBusy":
            error=="feishu_partial"?"settings.calendar.feishuPartial":
            error=="feishu_failed"?"settings.calendar.feishuPermissionError":
            error=="discard_exceptions"?"settings.calendar.confirmExceptions":
            error=="conflict"||error=="not_found"?"settings.calendar.conflict":
            error=="title_required"||error=="text_too_long"||error=="invalid_date"||error=="invalid_time"||error=="invalid_rule"||error=="invalid_reminder"?"settings.calendar.invalid":"settings.calendar.failed";
        auto& message=Add("calendar.edit.error",ui::Role::Text,Rect(16,footer,width,48),_LW(key));message.wrap=true;message.fontSize=13;footer+=56;
    }
    if(calendarConfirmDelete_)
    {
        auto& question=Add("calendar.edit.confirmation",ui::Role::Text,Rect(16,footer,width,36),_LW(editor->original.feishuBinding?
            "settings.calendar.feishuDeleteBound":calendarScopeSeries_?"settings.calendar.deleteSeries":"settings.calendar.confirmDelete"));question.wrap=true;footer+=44;
        const float buttonWidth=(width-12)/2;
        auto& cancel=Add("calendar.edit.cancelDelete",ui::Role::Button,Rect(16,footer,buttonWidth,36),_LW("settings.dialog.cancel"));
        cancel.centered=true;cancel.enabled=!calendarRemotePending_;
        Command("calendar.edit.cancelDelete",[this]{CalendarBack();});
        auto& confirm=Add("calendar.edit.confirmDelete",ui::Role::Button,Rect(28+buttonWidth,footer,buttonWidth,36),deleteLabel);
        confirm.centered=confirm.accent=true;confirm.enabled=!calendarRemotePending_;
        Command("calendar.edit.confirmDelete",[this]{RemoveCalendar();});
    }
    else
    {
        const bool existing=!editor->original.id.empty()&&!calendarConverting_,separateSave=existing&&!wide;
        const float buttonWidth=(width-(existing&&!separateSave?24.f:12.f))/(existing&&!separateSave?3.f:2.f);
        float x=16;
        if(existing)
        {
            Add("calendar.edit.delete",ui::Role::Button,Rect(x,footer,buttonWidth,36),_LW("app.settings.delete")).centered=true;
            Command("calendar.edit.delete",[this]{calendarConfirmDelete_=true;calendarDeleteOrigin_=CalendarDeleteOrigin::Editor;calendarEditor_->error.clear();});x+=buttonWidth+12;
        }
        Add("calendar.edit.cancel",ui::Role::Button,Rect(x,footer,buttonWidth,36),_LW("settings.dialog.cancel")).centered=true;
        Command("calendar.edit.cancel",[this]{if(!calendarRemotePending_)LeaveCalendarEditor(false);});x+=buttonWidth+12;
        if(separateSave){x=16;footer+=44;}
        auto& save=Add("calendar.edit.save",ui::Role::Button,Rect(x,footer,separateSave?width:buttonWidth,36),
            _LW(calendarRemotePending_?"settings.calendar.feishuBusy":
                calendarConverting_||!calendarDestination_.empty()?"settings.calendar.feishuConvert":"settings.calendar.save"));
        save.centered=save.accent=true;save.enabled=!calendarRemotePending_;
        Command(save.id,[this]{SaveCalendar();});
    }
    return footer+36;
}
void SystemPanelModel::OpenCalendarPicker(std::string field)
{
    if(!CalendarEditing()||calendarConfirmDelete_||calendarPicker_)return;
    if(field=="calendar.edit.date"||field=="calendar.edit.endDate")
    {
        const auto text=field=="calendar.edit.endDate"?Wide(calendarRule_.endDate):calendarText_.at(field);
        std::string date;date.reserve(text.size());
        // The form holds an ISO date. Reject unexpected non-ASCII input rather
        // than silently truncating UTF-16 when handing it to the date control.
        for(const auto value:text){if(value>L'\x7f')return;date.push_back(static_cast<char>(value));}
        calendarPicker_.emplace(std::move(date));
    }
    else if((field=="calendar.edit.start"||field=="calendar.edit.end")&&!calendarEditor_->draft.allDay)
    {
        const auto value=ParseCalendarEditorTime(calendarText_.at(field));if(!value)return;calendarPicker_.emplace(*value);
    }
    else return;
    calendarPickerDates_.clear();
    if(field=="calendar.edit.date"&&calendarMode_=="dates")
    {
        calendarPickerDates_=calendarRule_.dates;
        std::sort(calendarPickerDates_.begin(),calendarPickerDates_.end());
        calendarPickerDates_.erase(std::unique(calendarPickerDates_.begin(),calendarPickerDates_.end()),calendarPickerDates_.end());
    }
    calendarPickerField_=std::move(field);calendarEditorScroll_=scroll_;scroll_=0;
}
float SystemPanelModel::CalendarPicker(float width)
{
    const auto key=calendarPickerField_=="calendar.edit.date"&&calendarMode_=="dates"?
        std::string("settings.calendar.chooseDates"):"settings.calendar."+calendarPickerField_.substr(14);
    const auto today=source_.calendar.today?source_.calendar.today():calendar::CalendarService::CurrentLocalNow().date;
    scene_=calendarPicker_->Build(width,_LW(key.c_str()),today);
    if(calendarPickerField_=="calendar.edit.date"&&calendarMode_=="dates")
    {
        const float actionsY=scene_.height-44;
        for(auto& node:scene_.nodes)
        {
            if(node.id.starts_with("picker.day:"))
            {
                const bool selected=std::binary_search(calendarPickerDates_.begin(),calendarPickerDates_.end(),node.id.substr(11));
                node.selected=node.accent=selected;
                if(!selected&&calendarPickerDates_.size()>=366)node.enabled=false;
            }
            else if(node.id=="picker.confirm")node.enabled=!calendarPickerDates_.empty();
            else if(node.id=="picker.today"&&calendarPickerDates_.size()>=366&&
                !std::binary_search(calendarPickerDates_.begin(),calendarPickerDates_.end(),today))node.enabled=false;
            if(node.id=="picker.cancel"||node.id=="picker.confirm")
            {node.bounds.top+=28;node.bounds.bottom+=28;node.clip=node.bounds;}
        }
        ui::Node summary;summary.id="picker.selection";summary.role=ui::Role::Text;
        summary.bounds=summary.clip=Rect(16,actionsY,width-32,24);
        summary.text=std::wstring(_LW("settings.calendar.selectedDates"))+L" · "+
            std::to_wstring(calendarPickerDates_.size());summary.fontSize=13;summary.secondary=true;
        scene_.nodes.push_back(std::move(summary));scene_.height+=28;
    }
    for(const auto& node:scene_.nodes)if(node.Interactive())Command(node.id,[this,id=node.id]{CalendarPickerCommand(id);});
    return scene_.height;
}
void SystemPanelModel::CalendarPickerCommand(std::string_view id)
{
    if(!CalendarEditing()||!calendarPicker_)return;
    const bool multiple=calendarPickerField_=="calendar.edit.date"&&calendarMode_=="dates";
    if(multiple&&id=="picker.confirm"&&calendarPickerDates_.empty())return;
    const auto today=source_.calendar.today?source_.calendar.today():calendar::CalendarService::CurrentLocalNow().date;
    if(multiple&&(id.starts_with("picker.day:")||id=="picker.today"))
    {
        const auto selected=id=="picker.today"?today:std::string(id.substr(11));
        if(!calendar::CalendarService::GetDateInfo(selected))return;
        const auto found=std::lower_bound(calendarPickerDates_.begin(),calendarPickerDates_.end(),selected);
        if(found!=calendarPickerDates_.end()&&*found==selected)calendarPickerDates_.erase(found);
        else if(calendarPickerDates_.size()<366)calendarPickerDates_.insert(found,selected);
        else return;
    }
    const auto result=calendarPicker_->Invoke(id,today);
    if(result==ui::DateTimePicker::Result::Confirmed)
    {
        if(calendarPickerField_=="calendar.edit.endDate")
        {calendarRule_.endDate=calendarPicker_->Date();calendarDiscardConfirmed_=false;}
        else if(calendarPickerField_=="calendar.edit.date"&&calendarMode_=="dates")
        {
            calendarRule_.dates=calendarPickerDates_;
            calendarText_["calendar.edit.date"]=Wide(calendarRule_.dates.front());
            calendarDiscardConfirmed_=false;
        }
        else
        {
            calendarText_[calendarPickerField_]=calendarPicker_->Type()==ui::DateTimePicker::Kind::Date?
                Wide(calendarPicker_->Date()):ui::DateTimePicker::TimeText(calendarPicker_->Minutes());
            if(calendarPickerField_=="calendar.edit.date"&&calendarMode_!="single")
                calendarRule_.startDate=calendarPicker_->Date();
            calendarDiscardConfirmed_=false;
        }
        calendarEditor_->error.clear();
    }
    if(result==ui::DateTimePicker::Result::Confirmed||result==ui::DateTimePicker::Result::Cancelled)
    {
        calendarFocus_=calendarPickerField_;calendarPicker_.reset();calendarPickerDates_.clear();calendarPickerField_.clear();scroll_=calendarEditorScroll_;
    }
    else if(result==ui::DateTimePicker::Result::Changed&&calendarPicker_->Type()==ui::DateTimePicker::Kind::Date)scroll_=0;
}
void SystemPanelModel::Resources()
{
    const char* labels[6]{};
    std::array<std::wstring,6> values{L"—",L"—",L"—",L"—",L"—",L"—"};
    std::wstring subtitle;
    bool available = false;
    const std::string topic = Topic(action_);
    const bool memoryPanel = action_ == StatusBarAction::Memory;
    const bool powerPanel = action_ == StatusBarAction::ProcessorPower;
    const bool diskPanel = action_ == StatusBarAction::DiskIo;
    const bool traffic = action_ == StatusBarAction::Traffic;
    const bool pairChart = traffic || memoryPanel || powerPanel || diskPanel;
    const std::wstring title = memoryPanel ? L"RAM / VRAM" :
        _LW(action_==StatusBarAction::Cpu?"statusBar.cpu":action_==StatusBarAction::Gpu?"statusBar.gpu":
            powerPanel?"statusBar.processorPower":diskPanel?"statusBar.diskIo":"statusBar.traffic");
    const auto now=source_.now?source_.now():0;
    const auto fresh=[now](std::int64_t stamp){return stamp<=0||now<=0||static_cast<double>(now)-static_cast<double>(stamp)<=5000;};
    std::optional<double> temperature, power, frequency;
    if(action_==StatusBarAction::Gpu&&page_=="gpu-select")Header(title);
    float y=0;bool gpuSelector=false;
    if(action_==StatusBarAction::Cpu)
    {
        labels[0]="resourcePanel.usage";labels[1]="resourcePanel.logical";
        if(auto v=source_.cpu?source_.cpu():std::nullopt)
        {
            available=v->available&&!v->warmingUp&&fresh(v->timestampMs)&&InRange(v->usagePercent,100);subtitle=Wide(v->name);
            if(available)values[0]=Percent(v->usagePercent);if(v->logicalProcessors)values[1]=std::to_wstring(v->logicalProcessors);
        }
        if (const auto telemetry = source_.cpuTelemetry ? source_.cpuTelemetry() : std::nullopt;
            telemetry && fresh(telemetry->timestampMs))
        {
            temperature = telemetry->metrics.temperatureCelsius;
            power = telemetry->metrics.packagePowerWatts;
            frequency = telemetry->metrics.frequencyMHz;
        }
    }
    else if(action_==StatusBarAction::Memory)
    {
        labels[0]="resourcePanel.used";labels[1]="resourcePanel.available";labels[2]="resourcePanel.total";labels[3]="resourcePanel.committed";
        labels[4]="resourcePanel.dedicated";labels[5]="resourcePanel.capacity";
        if(auto v=source_.memory?source_.memory():std::nullopt;v&&v->available&&v->totalBytes)
        {
            values[2]=Bytes(v->totalBytes);
            available=fresh(v->timestampMs)&&v->usedBytes<=v->totalBytes&&v->freeBytes<=v->totalBytes;
            if(available){values[0]=Bytes(v->usedBytes);values[1]=Bytes(v->freeBytes);}
            if(fresh(v->timestampMs)&&v->commitLimitBytes&&v->commitUsedBytes<=v->commitLimitBytes)values[3]=Bytes(v->commitUsedBytes);
        }
        gpu_.clear();
        if (const auto gpu = source_.gpu ? source_.gpu() : std::nullopt)
        {
            const auto* adapter = StatusBarPreferredGpu(gpu->adapters, settings_);
            if (!adapter) adapter = StatusBarPrimaryGpu(gpu->adapters);
            if (adapter && adapter->dedicatedMemoryBytes)
            {
                gpu_ = adapter->id;
                values[5] = Bytes(adapter->dedicatedMemoryBytes);
                if (!gpu->warmingUp && fresh(gpu->timestampMs) && adapter->dedicatedUsageAvailable &&
                    adapter->dedicatedUsedBytes <= adapter->dedicatedMemoryBytes)
                {
                    available = true;
                    values[4] = Bytes(adapter->dedicatedUsedBytes);
                }
            }
        }
    }
    else if(action_==StatusBarAction::Gpu)
    {
        labels[0]="resourcePanel.usage";labels[1]="resourcePanel.dedicated";labels[2]="resourcePanel.shared";labels[3]="resourcePanel.capacity";
        const auto v=source_.gpu?source_.gpu():std::nullopt;
        auto list=v?wr::PresentGpuAdapters(v->adapters):std::vector<wr::WidgetGpuAdapterDataSnapshot>{};
        std::erase_if(list,[](const auto& a){return a.id.empty();});
        const auto* preferred = StatusBarPreferredGpu(list, settings_);
        if (!preferred && !list.empty()) preferred = &list.front();
        gpu_ = preferred ? preferred->id : std::string{};
        for(const auto& a:list)if(a.id==gpu_)
        {
            subtitle=Wide(a.name);const bool sampled=v&&!v->warmingUp&&fresh(v->timestampMs);
            available=sampled&&a.usageAvailable&&InRange(a.usagePercent,100);
            if(available)values[0]=Percent(a.usagePercent);
            if(sampled&&a.dedicatedUsageAvailable)values[1]=Bytes(a.dedicatedUsedBytes);
            if(sampled&&a.sharedUsageAvailable)values[2]=Bytes(a.sharedUsedBytes);
            if(a.dedicatedMemoryBytes)values[3]=Bytes(a.dedicatedMemoryBytes);
            if (fresh(v->timestampMs)) temperature = a.ReadTemperature();
        }
        if(page_=="gpu-select")
        {
            y=bodyStart_;
            const auto choose = [this](std::string id) {
                settings_.gpuAdapterId = id;
                auto changed = source_.gpuSelectionChanged;
                Select("");
                if (changed) changed(std::move(id));
            };
            auto& automatic = Add("gpu.auto", ui::Role::ListItem, Rect(16, y, scene_.width - 32, 48),
                _LW("settings.animation.option.automatic"));
            automatic.selected = settings_.gpuAdapterId.empty();
            Command(automatic.id, [choose] { choose({}); });
            y += 52;
            for (const auto& adapter : list)
            {
                const std::string key(StatusBarGpuPreferenceKey(adapter));
                auto& item = Add("gpu:" + adapter.id, ui::Role::ListItem, Rect(16, y, scene_.width - 32, 48), Wide(adapter.name));
                item.selected = settings_.gpuAdapterId == key || settings_.gpuAdapterId == adapter.id;
                Command(item.id, [choose, key] { choose(key); });
                y += 52;
            }
            if(list.empty()){Add("gpu.empty",ui::Role::Text,Rect(16,y,408,44),_LW("resourcePanel.unavailable"));y+=52;}
            Finish(y,false);return;
        }
        gpuSelector=list.size()>1 || (!list.empty() && !settings_.gpuAdapterId.empty());
        if (const auto telemetry = source_.gpuTelemetry ? source_.gpuTelemetry() : std::nullopt;
            telemetry && fresh(telemetry->timestampMs))
        {
            const auto reading = std::find_if(telemetry->adapters.begin(), telemetry->adapters.end(),
                [this](const auto& adapter) { return adapter.id == gpu_; });
            if (reading != telemetry->adapters.end())
            {
                power = reading->powerWatts;
                frequency = reading->frequencyMHz;
            }
        }
    }
    else if (powerPanel)
    {
        labels[0] = "resourcePanel.cpuPackagePower"; labels[1] = "resourcePanel.gpuDraw";
        std::optional<double> cpuWatts, gpuWatts;
        if (const auto v = source_.cpuTelemetry ? source_.cpuTelemetry() : std::nullopt; v && fresh(v->timestampMs))
        {
            cpuWatts = v->metrics.packagePowerWatts;
        }
        const auto gpu = source_.gpu ? source_.gpu() : std::nullopt;
        const auto* adapter = gpu ? StatusBarPreferredGpu(gpu->adapters, settings_) : nullptr;
        if (!adapter && gpu) adapter = StatusBarPrimaryGpu(gpu->adapters);
        gpu_ = adapter ? adapter->id : std::string{};
        if (const auto v = source_.gpuTelemetry ? source_.gpuTelemetry() : std::nullopt; adapter && v && fresh(v->timestampMs))
        {
            const auto sample = std::find_if(v->adapters.begin(),v->adapters.end(),[&](const auto& reading) {return reading.id == gpu_;});
            if (sample != v->adapters.end()) gpuWatts = sample->powerWatts;
        }
        available = cpuWatts.has_value() || gpuWatts.has_value();
        values[0] = StatusBarHardwareQuantity(cpuWatts,L"W",1);
        values[1] = StatusBarHardwareQuantity(gpuWatts,L"W",1);
    }
    else if (diskPanel)
    {
        labels[0] = "resourcePanel.diskRead"; labels[1] = "resourcePanel.diskWrite";
        if (const auto v = source_.diskIo ? source_.diskIo() : std::nullopt;
            v && v->available && !v->warmingUp && fresh(v->timestampMs))
        {
            available = true;
            values[0] = StatusBarRate(v->readBytesPerSecond);
            values[1] = StatusBarRate(v->writeBytesPerSecond);
        }
    }
    else
    {
        labels[0]="resourcePanel.download";labels[1]="resourcePanel.upload";labels[2]="resourcePanel.received";labels[3]="resourcePanel.sent";
        if(auto v=source_.traffic?source_.traffic():std::nullopt;v&&v->available&&!v->warmingUp&&fresh(v->timestampMs))
        {available=true;values={StatusBarRate(v->downloadBytesPerSecond),StatusBarRate(v->uploadBytesPerSecond),Bytes(v->receivedBytes),Bytes(v->sentBytes)};}
    }
    const auto readHistory = [&](std::string_view historyTopic, std::string_view adapter = {}) {
        return source_.history ? source_.history(historyTopic, adapter) : std::vector<wr::WidgetResourcePoint>{};
    };
    const auto points = readHistory(topic, action_ == StatusBarAction::Gpu ? std::string_view(gpu_) : std::string_view{});
    const auto separate = memoryPanel ? readHistory("system.gpu", gpu_) :
        powerPanel ? readHistory("system.gpu.telemetry", gpu_) : std::vector<wr::WidgetResourcePoint>{};
    const auto& secondary = memoryPanel || powerPanel ? separate : points;
    const auto channelValue = [powerPanel](const wr::WidgetResourcePoint& point, int channel) -> const std::optional<double>& {
        return channel && !powerPanel ? point.secondary : point.primary;
    };
    const bool absolute = traffic || powerPanel || diskPanel;
    const auto valid=[absolute](const std::optional<double>& value){return value&&InRange(*value,absolute?(std::numeric_limits<double>::max)():100);};
    if(!memoryPanel&&!powerPanel&&!diskPanel&&(points.empty()||!fresh(points.back().timestampMs)||!valid(points.back().primary)))
    {available=false;values[0]=L"—";}
    if(traffic&&(points.empty()||!fresh(points.back().timestampMs)||!valid(points.back().secondary)))values[1]=L"—";
    bodyStart_=0;auto& chart=Add("resource.chart",ui::Role::Chart,Rect(0,0,scene_.width,152));chart.fillPaths=true;
    double maximum=traffic||diskPanel?1024:100;
    // Panel refreshes and independent CPU/GPU samples can arrive in either order.
    // Advance each trace with its own samples, exposing idle time only after a gap.
    constexpr std::int64_t gapMs = 2500;
    constexpr auto windowMs = wr::WidgetResourceHistory::WindowMs;
    const auto traceEnd = [now](const auto& history) {
        if (history.empty() || history.back().timestampMs < now - gapMs) return now;
        return history.back().timestampMs;
    };
    const std::array ends{traceEnd(points), traceEnd(secondary)};
    if (absolute)
        for (int channel = 0; channel < 2; ++channel)
            for (const auto& point : channel ? secondary : points)
            {
                const auto& value = channelValue(point, channel);
                if (point.timestampMs >= ends[channel] - windowMs && point.timestampMs <= ends[channel] && valid(value))
                    maximum = std::max(maximum, *value);
            }
    for(int channel=0;channel<(pairChart?2:1);++channel)
    {
        const auto end = ends[channel];
        std::vector<D2D1_POINT_2F> path;std::int64_t previous=0;
        const auto flush=[&]{if(!path.empty()){chart.paths.push_back(std::move(path));chart.dashedPaths.push_back(channel==1);}path.clear();};
        for(const auto& p:channel?secondary:points)
        {
            const auto& value = channelValue(p, channel);
            if (!valid(value) || p.timestampMs < end - windowMs || p.timestampMs > end)
            {
                flush();
                continue;
            }
            if (!path.empty() && (p.timestampMs <= previous || p.timestampMs - previous > gapMs)) flush();
            const auto x = scene_.width * static_cast<float>(1. - static_cast<double>(end - p.timestampMs) / windowMs);
            path.push_back({x, 150 - 148.f * static_cast<float>(std::clamp(*value / maximum, 0., 1.))});
            previous = p.timestampMs;
        }
        flush();
    }
    y = 161.f;
    constexpr float headingHeight = 32.f;
    const float headerWidth = scene_.width - 32.f;
    const float titleWidth = (pairChart || !subtitle.empty())
        ? std::min(headerWidth * .43f,std::max(102.f,static_cast<float>(title.size()) * 16.f + 8.f)) : headerWidth;
    auto& heading=Add("resource.title",ui::Role::Text,Rect(16,y,titleWidth,headingHeight),title);
    heading.bold=true;heading.fontSize=17;
    if (pairChart)
    {
        const auto legend = memoryPanel ? std::array<std::wstring,2>{L"RAM",L"VRAM"} :
            powerPanel ? std::array<std::wstring,2>{L"CPU",L"GPU"} :
            std::array<std::wstring,2>{_LW(labels[0]),_LW(labels[1])};
        constexpr float swatch = 18.f, labelGap = 5.f, legendGap = 12.f;
        const float right = scene_.width - 16.f;
        const float padding = 2.f * (swatch + labelGap) + legendGap;
        const float availableLabels = std::max(2.f, headerWidth - titleWidth - 10.f - padding);
        std::array<float, 2> widths{ResourceHeadingDetailWidth(legend[0]), ResourceHeadingDetailWidth(legend[1])};
        const float total = widths[0] + widths[1];
        if (total > availableLabels)
            for (auto& width : widths) width *= availableLabels / total;
        const float previousRight = right - widths[1] - swatch - labelGap - legendGap;
        for (int channel=0;channel<2;++channel)
        {
            const float labelRight = channel == 0 ? previousRight : right;
            const float labelLeft = labelRight - widths[channel];
            const float left = labelLeft - labelGap - swatch;
            const auto id="resource.legend:"+std::to_string(channel);
            auto& sample=Add(id,ui::Role::Chart,Rect(left,y,swatch,headingHeight));
            sample.chartGrid=false;
            sample.paths={{{left,y+headingHeight/2.f},{left+swatch,y+headingHeight/2.f}}};
            sample.dashedPaths={channel==1};
            auto& label = Add(id+".label",ui::Role::Text,Rect(labelLeft,y,widths[channel],headingHeight),legend[channel]);
            label.fontSize = kResourceHeadingDetailSize;
            label.trailing = true;
        }
    }
    else if (!subtitle.empty())
    {
        const float right = scene_.width - 16.f;
        const float titleEdge = 16.f + titleWidth + 10.f;
        const float left = gpuSelector ? std::max(titleEdge, right - std::max(44.f, ResourceHeadingDetailWidth(subtitle) + 24.f)) : titleEdge;
        auto& node = Add(gpuSelector?"gpu.select":"resource.subtitle",gpuSelector?ui::Role::Button:ui::Role::Text,
            Rect(left,y,right-left,headingHeight),subtitle);
        node.fontSize = kResourceHeadingDetailSize;
        node.secondary = true;
        node.trailing = true;
        node.tooltip = subtitle;
        if (gpuSelector) Command("gpu.select",[this]{Select("gpu-select");});
    }
    y += headingHeight + 6.f;
    if(!available){Add("resource.status",ui::Role::Text,Rect(16,y,408,28),_LW(points.empty()?"resourcePanel.waiting":"resourcePanel.unavailable")).fontSize=12;y+=34;}
    constexpr float inset = 16.f, gap = 12.f, cardHeight = 62.f, rowHeight = cardHeight + 8.f;
    const float cardArea = scene_.width - 2 * inset;
    const auto addMetricCard = [&](std::string id, float left, float top, float width,
        const std::wstring& value, const char* label) {
        auto& card = Add(std::move(id), ui::Role::Card, Rect(left, top, width, cardHeight), value);
        card.fontSize = 22;
        card.bold = true;
        card.compactDetail = true;
        card.detail = _LW(label);
    };
    const float cardWidth = (cardArea - gap) / 2;
    const int count = memoryPanel ? 6 : action_ == StatusBarAction::Cpu || powerPanel || diskPanel ? 2 : 4;
    for (int i = 0; i < count; ++i)
        addMetricCard("resource.card:" + std::to_string(i), inset + (i % 2) * (cardWidth + gap),
            y + (i / 2) * rowHeight, cardWidth, values[i], labels[i]);
    y += (count / 2) * rowHeight;
    if (action_ == StatusBarAction::Cpu || action_ == StatusBarAction::Gpu)
    {
        const std::array<const char*, 3> telemetryLabels{
            "resourcePanel.temperature", "resourcePanel.power", "resourcePanel.frequency"};
        if (frequency) *frequency /= 1000.0;
        const std::array readings{StatusBarHardwareQuantity(temperature, L"°C", 0),
            StatusBarHardwareQuantity(power, L"W", 1), StatusBarHardwareQuantity(frequency, L"GHz", 2)};
        const float columnWidth = (cardArea - 2 * gap) / 3;
        for (std::size_t i = 0; i < readings.size(); ++i)
            addMetricCard("resource.telemetry:" + std::to_string(i), inset + static_cast<float>(i) * (columnWidth + gap),
                y, columnWidth, readings[i], telemetryLabels[i]);
        y += rowHeight;
    }
    Finish(y,false);
}
}
