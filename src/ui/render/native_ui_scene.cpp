#include "native_ui_scene.h"
#include "tray_icon_sampling.h"
#include "d2d_color_text.h"
#include "app_font.h"
#include "common/utils.h"
#include <d2d1_1helper.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>
#include "native_control_geometry.h"
#include "smooth_corner_geometry.h"
#include "scroll_content_clip.h"
#include "system/status_bar/status_bar_battery.h"
#include "layout/logical_slot_keyboard_rules.h"

namespace snowdesktop::native_ui
{
using Microsoft::WRL::ComPtr;
namespace
{
bool Contains(D2D1_RECT_F r, D2D1_POINT_2F p)
{ return p.x >= r.left && p.y >= r.top && p.x < r.right && p.y < r.bottom; }
bool HasClip(D2D1_RECT_F r) { return r.right > r.left && r.bottom > r.top; }
bool Overlaps(D2D1_RECT_F a,D2D1_RECT_F b)
{return a.left<b.right&&a.right>b.left&&a.top<b.bottom&&a.bottom>b.top;}
bool ControlRole(Role role)
{return role==Role::Button||role==Role::Toggle||role==Role::CheckBox||role==Role::Slider||role==Role::ListItem||role==Role::Icon;}
}
bool Node::Interactive() const
{ return enabled && !id.empty() && ControlRole(role); }
bool Node::CanOpenContextMenu() const
{ return enabled && !id.empty() && (ControlRole(role) || role == Role::ReadOnlyListItem); }
const Node* Scene::Find(std::string_view id) const
{
    const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const auto& n) { return n.id == id; });
    return it == nodes.end() ? nullptr : &*it;
}
const Node* Scene::Hit(D2D1_POINT_2F p, bool interactiveOnly) const
{
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
        if ((!interactiveOnly || it->Interactive()) && Contains(it->bounds, p) && (!HasClip(it->clip) || Contains(it->clip, p))) return &*it;
    return nullptr;
}
D2D1_RECT_F Scene::VisibleBounds(const Node& node) const
{
    auto visible = node.bounds;
    const auto intersect = [&](D2D1_RECT_F clip) {
        visible.left = (std::max)(visible.left, clip.left);
        visible.top = (std::max)(visible.top, clip.top);
        visible.right = (std::min)(visible.right, clip.right);
        visible.bottom = (std::min)(visible.bottom, clip.bottom);
    };
    intersect({0, 0, width, height});
    if (HasClip(node.clip)) intersect(node.clip);
    return visible;
}
namespace
{
std::string Utf8(std::wstring_view text)
{
    const int count=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    std::string result(count,'\0');
    WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),result.data(),count,nullptr,nullptr);
    return result;
}
std::string RegionKey(std::string_view id)
{
    // OS device identifiers may exceed the component key length. Keep that
    // identity in the adapter; the common input/UIA layer gets a bounded key.
    std::uint64_t value=14695981039346656037ull;
    for(unsigned char ch:id){value^=ch;value*=1099511628211ull;}
    return "native."+std::to_string(value);
}
bool SameRect(D2D1_RECT_F a,D2D1_RECT_F b)
{return a.left==b.left&&a.top==b.top&&a.right==b.right&&a.bottom==b.bottom;}
}
bool Scene::SameContent(const Scene& other)const
{
    if(width!=other.width||height!=other.height||cards.size()!=other.cards.size()||nodes.size()!=other.nodes.size())return false;
    for(std::size_t i=0;i<cards.size();++i)if(!SameRect(cards[i],other.cards[i]))return false;
    if (horizontalScrollClips.size() != other.horizontalScrollClips.size()) return false;
    for (std::size_t index = 0; index < horizontalScrollClips.size(); ++index)
    {
        const auto& a = horizontalScrollClips[index];
        const auto& b = other.horizontalScrollClips[index];
        if (a.firstNode != b.firstNode || a.endNode != b.endNode || !SameRect(a.bounds, b.bounds) ||
            a.offset != b.offset || a.maximum != b.maximum) return false;
    }
    for(std::size_t i=0;i<nodes.size();++i)
    {
        const auto& a=nodes[i];const auto& b=other.nodes[i];
        if(a.id!=b.id||a.hoverGroup!=b.hoverGroup||a.role!=b.role||!SameRect(a.bounds,b.bounds)||!SameRect(a.clip,b.clip)||
            !SameRect(a.paintInset,b.paintInset)||
            a.text!=b.text||a.detail!=b.detail||a.glyph!=b.glyph||a.detailGlyph!=b.detailGlyph||a.trailingGlyph!=b.trailingGlyph||
            a.tooltip!=b.tooltip||a.accessibilityLabel!=b.accessibilityLabel||
            a.fontSize!=b.fontSize||a.value!=b.value||a.glyphSize!=b.glyphSize||a.fluentGlyph!=b.fluentGlyph||a.enabled!=b.enabled||a.selected!=b.selected||
            a.accent!=b.accent||a.centered!=b.centered||a.trailing!=b.trailing||a.bold!=b.bold||a.outlined!=b.outlined||
            a.secondary!=b.secondary||a.charging!=b.charging||a.pluggedIn!=b.pluggedIn||a.positiveGlyph!=b.positiveGlyph||a.marked!=b.marked||a.wrap!=b.wrap||a.joinLeft!=b.joinLeft||a.joinRight!=b.joinRight||
            a.switchStyle!=b.switchStyle||a.busy!=b.busy||a.batteryStyle!=b.batteryStyle||a.compactDetail!=b.compactDetail||a.dashedPaths!=b.dashedPaths||a.fillPaths!=b.fillPaths||a.chartGrid!=b.chartGrid||
            bool(a.image)!=bool(b.image)||a.paths.size()!=b.paths.size())return false;
        if(a.image&&a.image!=b.image&&(a.image->width!=b.image->width||a.image->height!=b.image->height||
            a.image->stride!=b.image->stride||a.image->pixels!=b.image->pixels))return false;
        for(std::size_t p=0;p<a.paths.size();++p)
        {
            if(a.paths[p].size()!=b.paths[p].size())return false;
            for(std::size_t q=0;q<a.paths[p].size();++q)
                if(a.paths[p][q].x!=b.paths[p][q].x||a.paths[p][q].y!=b.paths[p][q].y)return false;
        }
    }
    return true;
}
void Input::Sync(const Scene& scene)
{
    regions_.BeginFrame();std::map<std::string,std::string> identities;std::string error;
    std::vector<widget_runtime::InteractionRegion> semantics;
    std::vector<std::string> focusable;
    widget_runtime::WidgetInteractionRegions validation;validation.BeginFrame();std::size_t validated=0;
    for(const auto& n:scene.nodes)
    {
        if(n.id.empty()||n.role==Role::Separator||n.role==Role::Chart||n.role==Role::Scrollbar)continue;
        widget_runtime::InteractionRegion r;r.key=RegionKey(n.id);
        if(!identities.emplace(r.key,n.id).second){regions_.AbortFrame();throw std::runtime_error("native scene identity collision");}
        r.shape={widget_runtime::InteractionShapeType::Rect,n.bounds.left,n.bounds.top,n.bounds.right-n.bounds.left,n.bounds.bottom-n.bounds.top,0};
        if(HasClip(n.clip))r.clip=widget_runtime::InteractionClipRect{n.clip.left,n.clip.top,n.clip.right-n.clip.left,n.clip.bottom-n.clip.top};
        r.enabled=n.enabled;r.focusable=n.CanOpenContextMenu();r.tooltip=Utf8(n.tooltip);
        r.accessibilityLabel=Utf8(!n.accessibilityLabel.empty()?n.accessibilityLabel:n.text.empty()?n.tooltip:n.text);
        r.accessibilityValue=Utf8(n.detail);r.accessibilityRole=ControlRole(n.role)?"button":"text";
        if(n.role==Role::Slider)
        {
            r.controlKind=widget_runtime::InteractionControlKind::Slider;r.accessibilityRole="slider";
            r.controlValue=std::clamp(n.value,0.f,1.f);r.step=.02f;
            r.controlStart=n.bounds.left+10;r.controlLength=(std::max)(1.f,n.bounds.right-n.bounds.left-20);
            r.capturePointer=true;r.events["change"].id=r.key;
        }
        else if(n.role==Role::Toggle||n.role==Role::CheckBox)
        {
            r.controlKind=widget_runtime::InteractionControlKind::Toggle;r.accessibilityRole="switch";
            r.checked=n.selected;r.events["change"].id=r.key;
        }
        else if(ControlRole(n.role)){r.events["click"].id=r.key;r.events["contextMenu"].id=r.key;r.capturePointer=n.id.starts_with("tray:");}
        else if(n.role==Role::ReadOnlyListItem)r.events["contextMenu"].id=r.key;
        if(r.capturePointer){r.events["pointerMove"].id=r.key;r.events["pointerUp"].id=r.key;}
        const bool visible=Overlaps(n.bounds,{0,0,scene.width,scene.height})&&(!HasClip(n.clip)||Overlaps(n.bounds,n.clip));
        if(visible)
        {
            if(!regions_.Submit(r,error)){regions_.AbortFrame();throw std::runtime_error(error);}
        }
        else
        {
            // Validate the same metadata contract without filling the bounded
            // pointer bank with a whole device list outside the viewport.
            if(validated==widget_runtime::WidgetInteractionRegions::kMaximumRegions)
            {validation.AbortFrame();validation.BeginFrame();validated=0;}
            if(!validation.Submit(r,error)){regions_.AbortFrame();throw std::runtime_error(error);}
            ++validated;
        }
        if(r.focusable.value_or(false))focusable.push_back(n.id);
        semantics.push_back(std::move(r));
    }
    validation.AbortFrame();regions_.CommitFrame();identities_=std::move(identities);
    semanticRegions_=std::move(semantics);focusable_=std::move(focusable);
    if(!focused_.empty()&&std::find(focusable_.begin(),focusable_.end(),focused_)==focusable_.end())
    {
        const bool replaced=focusVisible_&&!scene.Find(focused_);
        focused_=replaced&&!focusable_.empty()?focusable_.front():std::string{};
        if(focused_.empty())focusVisible_=false;
    }
    const auto* pressed=scene.Find(Pressed());
    if(!pressed||!(right_?pressed->CanOpenContextMenu():pressed->Interactive()))Cancel();
}
std::string Input::Pressed()const
{
    if (Dragging()) return draggedTray_;
    const auto it = identities_.find(regions_.PressedKey());
    return it == identities_.end() ? std::string{} : it->second;
}
std::string Input::Identity(std::string_view key)const
{const auto it=identities_.find(std::string(key));return it==identities_.end()?std::string{}:it->second;}
bool Input::Focus(std::string_view id,bool visible)
{if(std::find(focusable_.begin(),focusable_.end(),id)==focusable_.end())return false;focused_=id;focusVisible_=visible;return true;}
bool Input::PointerInput()
{const bool changed=focusVisible_;focusVisible_=false;return changed;}
std::vector<widget_runtime::InteractionRegion> Input::AccessibilityRegions()const{return semanticRegions_;}
InputResult Input::Resolve(const std::optional<widget_runtime::InteractionResolvedAction>& action)const
{
    if(!action)return {};
    if(action->controlValue)return {InputResult::Kind::Value,Identity(action->action.id),*action->controlValue};
    return {InputResult::Kind::Invoke,Identity(action->action.id)};
}
bool Input::Press(const Scene& scene,D2D1_POINT_2F p,bool right)
{
    PointerInput();Cancel();Sync(scene);const auto pressed=regions_.PointerDown(p.x,p.y,right?2:1);
    const auto it=identities_.find(pressed.targetKey);if(it==identities_.end())return false;
    const auto* node=scene.Find(it->second);
    if(node&&node->role==Role::ReadOnlyListItem&&!right){Cancel();return false;}
    Focus(it->second,false);origin_=p;right_=right;return true;
}
InputResult Input::Move(const Scene& scene,D2D1_POINT_2F p)
{
    Sync(scene);const auto id=Pressed();const auto* n=scene.Find(id);
    if(!n||!(right_?n->CanOpenContextMenu():n->Interactive())){Cancel();return {};}
    if(!right_&&n->role==Role::Slider)return Resolve(regions_.ResolveAction(RegionKey(id),"change",p.x,p.y,0));
    if (!right_ && id.starts_with("tray:") && regions_.HasPointerCapture() &&
        (std::abs(p.x - origin_.x) >= 8 || std::abs(p.y - origin_.y) >= 8))
        draggedTray_ = id;
    return {};
}
InputResult Input::Release(const Scene& scene,D2D1_POINT_2F p,bool right)
{
    Sync(scene);const auto id=Pressed();const auto* n=scene.Find(id);const bool dragged=Dragging(),matching=right==right_;
    const auto result=regions_.PointerUp(p.x,p.y,right?2:1);draggedTray_.clear();right_=false;
    if(!n||!(right?n->CanOpenContextMenu():n->Interactive())||!matching)return {};
    if(dragged)return {InputResult::Kind::Drag,id};
    if(!right&&n->role==Role::Slider)return Resolve(regions_.ResolveAction(RegionKey(id),"change",p.x,p.y,0));
    if(result.clickTargetKey!=RegionKey(id))return {};
    return {right?InputResult::Kind::Context:InputResult::Kind::Invoke,id};
}
InputResult Input::Key(const Scene& scene,unsigned key,bool shift)
{
    Sync(scene);
    if(key==VK_TAB||key==VK_LEFT||key==VK_RIGHT||key==VK_UP||key==VK_DOWN||
        key==VK_HOME||key==VK_END||key==VK_PRIOR||key==VK_NEXT||key==VK_RETURN||
        key==VK_SPACE||key==VK_APPS||(key==VK_F10&&shift))focusVisible_=true;
    if(key==VK_TAB)
    {
        if(focusable_.empty()){focused_.clear();return {};}
        const auto it=std::find(focusable_.begin(),focusable_.end(),focused_);
        const auto index=it==focusable_.end()?(shift?focusable_.size()-1:0):(static_cast<std::size_t>(it-focusable_.begin())+(shift?focusable_.size()-1:1))%focusable_.size();
        focused_=focusable_[index];return {};
    }
    if(focused_.empty())
    {
        if(!focusable_.empty()&&(key==VK_LEFT||key==VK_RIGHT||key==VK_UP||key==VK_DOWN||key==VK_RETURN||key==VK_SPACE))
            focused_=focusable_.front();
        return {};
    }
    if(key==VK_LEFT||key==VK_RIGHT||key==VK_UP||key==VK_DOWN||key==VK_HOME||key==VK_END)
    {
        const auto regionKey=RegionKey(focused_);
        const auto it=std::find_if(semanticRegions_.begin(),semanticRegions_.end(),[&](const auto& r){return r.key==regionKey;});
        if(it==semanticRegions_.end()||it->controlKind!=widget_runtime::InteractionControlKind::Slider)
        {
            if(key==VK_HOME||key==VK_END)return {};
            std::vector<widget_runtime::LogicalSlotFocusRect> bounds;
            std::optional<std::size_t> current;
            for(const auto& id:focusable_)
            {
                const auto* node=scene.Find(id);if(!node)return {};
                if(id==focused_)current=bounds.size();
                bounds.push_back({static_cast<int>(std::floor(node->bounds.left)),static_cast<int>(std::floor(node->bounds.top)),
                    static_cast<int>(std::ceil(node->bounds.right)),static_cast<int>(std::ceil(node->bounds.bottom))});
            }
            const auto direction=key==VK_LEFT?widget_runtime::LogicalSlotFocusDirection::Left:
                key==VK_RIGHT?widget_runtime::LogicalSlotFocusDirection::Right:
                key==VK_UP?widget_runtime::LogicalSlotFocusDirection::Up:widget_runtime::LogicalSlotFocusDirection::Down;
            if(current)if(const auto next=widget_runtime::FindLogicalSlotSpatialFocus(bounds,*current,direction))focused_=focusable_[*next];
            return {};
        }
        widget_runtime::WidgetInteractionRegions keyboard;keyboard.BeginFrame();std::string error;
        if(!keyboard.Submit(*it,error)){keyboard.AbortFrame();throw std::runtime_error(error);}keyboard.CommitFrame();
        if(key==VK_HOME||key==VK_END)return Resolve(keyboard.ResolveRangeValue(regionKey,key==VK_HOME?0.f:1.f));
        return Resolve(keyboard.ResolveKeyboardStep(regionKey,key==VK_LEFT||key==VK_DOWN?-1:1));
    }
    if(key==VK_RETURN||key==VK_SPACE)
    {
        const auto* node=scene.Find(focused_);
        if(node&&node->Interactive())return {InputResult::Kind::Invoke,focused_};
    }
    if(key==VK_APPS||(key==VK_F10&&shift))return {InputResult::Kind::Context,focused_};
    return {};
}
void Input::Cancel(){regions_.CancelPointerPress();draggedTray_.clear();right_=false;}

HRESULT Draw(ID2D1DeviceContext* dc, IDWriteFactory* factory, const Scene& scene, const Palette& p,
    std::string_view hovered, std::string_view focused, std::string_view pressed)
{
    if (!dc || !factory) return E_INVALIDARG;
    ComPtr<ID2D1SolidColorBrush> brush; HRESULT hr = dc->CreateSolidColorBrush(p.text, &brush); if (FAILED(hr)) return hr;
    ComPtr<ID2D1Factory> geometryFactory;dc->GetFactory(&geometryFactory);
    ComPtr<ID2D1StrokeStyle> dashed;
    std::map<std::tuple<float,bool,bool,bool,bool,bool,bool>,ComPtr<IDWriteTextFormat>> formats;
    auto color = [&](D2D1_COLOR_F value, bool enabled = true) { if (!enabled) value.a *= .4f; brush->SetColor(value); };
    auto text = [&](std::wstring_view value, D2D1_RECT_F r, float size, D2D1_COLOR_F ink, bool bold, bool center, bool glyph, bool wrap=false, bool trailing=false, bool fluent=false) {
        if (value.empty() || r.right <= r.left || r.bottom <= r.top) return;
        auto& format=formats[{size,bold,center,glyph,wrap,trailing,fluent}];
        if(!format)
        {
        const auto weight = bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        HRESULT result = S_OK;
        if(glyph&&fluent){format.Attach(CreateFluentTextFormat(factory,size));if(!format)result=E_FAIL;}
        else result = glyph
            ? factory->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, size, L"", &format)
            : app_fonts::CreateTextFormat(factory, L"Segoe UI", weight, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
        if (FAILED(result)) return;
        format->SetWordWrapping(wrap?DWRITE_WORD_WRAPPING_WRAP:DWRITE_WORD_WRAPPING_NO_WRAP); format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : trailing ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        ComPtr<IDWriteInlineObject> ellipsis; factory->CreateEllipsisTrimmingSign(format.Get(), &ellipsis);
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0}; format->SetTrimming(&trimming, ellipsis.Get());
        }
        color(ink);
        if (glyph)
            dc->DrawTextW(value.data(), static_cast<UINT32>(value.size()), format.Get(),
                r, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        else
            DrawColorText(dc, value.data(), static_cast<UINT32>(value.size()), format.Get(),
                r, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    const auto* hoverNode=scene.Find(hovered);
    const auto* pressedNode=scene.Find(pressed);
    ScrollContentFadeCache scrollFadeCache;
    std::optional<ScopedContentOpacityLayer> scrollOpacity;
    std::size_t scrollClipIndex = 0;
    for (std::size_t nodeIndex = 0; nodeIndex < scene.nodes.size(); ++nodeIndex)
    {
        if (scrollClipIndex < scene.horizontalScrollClips.size() &&
            scene.horizontalScrollClips[scrollClipIndex].endNode == nodeIndex)
        {
            scrollOpacity.reset();
            ++scrollClipIndex;
        }
        if (scrollClipIndex < scene.horizontalScrollClips.size())
        {
            const auto& clip = scene.horizontalScrollClips[scrollClipIndex];
            if (clip.firstNode == nodeIndex)
            {
                const auto fade = ResolveScrollContentFade(clip.bounds.right - clip.bounds.left,
                    clip.offset, clip.maximum, 16.f, ScrollContentAxis::Horizontal);
                if (auto* fadeBrush = scrollFadeCache.Resolve(dc, clip.bounds, fade.leading, fade.trailing, fade.axis))
                    scrollOpacity.emplace(dc, clip.bounds, 1.f, fadeBrush, fade);
            }
        }
        const auto& n = scene.nodes[nodeIndex];
        if (HasClip(n.clip)) dc->PushAxisAlignedClip(n.clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const auto r = D2D1::RectF(n.bounds.left + n.paintInset.left, n.bounds.top + n.paintInset.top,
            n.bounds.right - n.paintInset.right, n.bounds.bottom - n.paintInset.bottom);
        const bool groupedCard=n.role==Role::Card&&!n.hoverGroup.empty();
        const bool hot = groupedCard ? hoverNode&&hoverNode->hoverGroup==n.hoverGroup :
            n.id==hovered&&n.CanOpenContextMenu();
        const bool down = groupedCard ? pressedNode&&pressedNode->hoverGroup==n.hoverGroup :
            n.id==pressed&&n.CanOpenContextMenu();
        const bool sharedRow=n.role==Role::ListItem&&!n.hoverGroup.empty();
        const bool checkBox = n.role == Role::CheckBox;
        const bool fill = n.role == Role::Button || n.role == Role::Toggle || n.role == Role::Card || n.selected || ((hot || down)&&!sharedRow);
        if (fill && !n.switchStyle && !checkBox)
        {
            color(n.accent || (n.role == Role::Toggle && n.selected) ? p.accent : hot || down ? p.hover : p.control, n.enabled);
            const float radius = n.role == Role::Card ? 10.f : 7.f;
            auto fillBounds = r;
            if (n.joinLeft || n.joinRight)
            {
                // Clip an extended rounded shape instead of filling twice:
                // translucent controls must have uniform opacity at the join.
                dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
                if (n.joinLeft) fillBounds.left -= radius;
                if (n.joinRight) fillBounds.right += radius;
            }
            smooth_corners::Fill(dc, fillBounds, radius, brush.Get());
            if (n.joinLeft || n.joinRight) dc->PopAxisAlignedClip();
        }
        if(n.outlined){color(p.accent);auto outline=r;outline.left+=1;outline.top+=1;outline.right-=1;outline.bottom-=1;smooth_corners::Stroke(dc,outline,7,brush.Get(),2);}
        auto ink = (n.accent || (n.role == Role::Toggle && n.selected)) ? p.accentText : n.secondary?p.secondary:p.text;
        if (!n.enabled) ink.a *= .4f;
        if (n.role == Role::Separator) { color(p.stroke); dc->DrawLine({r.left, r.top}, {r.right, r.top}, brush.Get(), 1); }
        else if (n.role == Role::Scrollbar)
        {color(p.secondary);dc->FillRoundedRectangle(D2D1::RoundedRect(r,2,2),brush.Get());}
        else if (checkBox)
        {
            constexpr float halfSide = 9.f;
            const float x = (r.left + r.right) / 2;
            const float y = (r.top + r.bottom) / 2;
            const auto box = D2D1::RoundedRect({x - halfSide, y - halfSide, x + halfSide, y + halfSide}, 4, 4);
            color(hot || down ? p.hover : p.control, n.enabled);
            dc->FillRoundedRectangle(box, brush.Get());
            color(p.secondary, n.enabled);
            dc->DrawRoundedRectangle(box, brush.Get(), 1);
            if (n.selected) text(L"\uE73E", r, 12, ink, false, true, true);
        }
        else if (n.role == Role::Toggle && n.switchStyle)
        {
            const float width=(std::min)(40.f,r.right-r.left-4),height=20;
            const float left=n.text.empty()?(r.left+r.right-width)/2:r.right-width-4;
            const auto track=D2D1::RectF(left,(r.top+r.bottom-height)/2,left+width,(r.top+r.bottom+height)/2);
            color(n.selected?p.accent:hot||down?p.hover:p.control,n.enabled);
            dc->FillRoundedRectangle(D2D1::RoundedRect(track,10,10),brush.Get());
            if(!n.selected){color(p.secondary,n.enabled);dc->DrawRoundedRectangle(D2D1::RoundedRect(track,10,10),brush.Get(),1);}
            color(n.selected?p.accentText:p.text,n.enabled);
            if(n.busy)
            {
                // A pending radio keeps its authoritative track color. Dots
                // acknowledge the action without inventing a checked state.
                for(int dot=-1;dot<=1;++dot)
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F((track.left+track.right)/2+dot*6.f,(track.top+track.bottom)/2),1.5f,1.5f),brush.Get());
            }
            else dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(n.selected?track.right-10:track.left+10,(track.top+track.bottom)/2),6,6),brush.Get());
            auto labelInk=p.text;if(!n.enabled)labelInk.a*=.4f;
            text(n.text,{r.left,r.top,track.left-12,r.bottom},n.fontSize,labelInk,n.bold,false,false);
        }
        else if (n.role == Role::Slider)
        {
            const auto geometry=native_controls::Slider(r,10,4,n.value,false);
            color(p.stroke, n.enabled); dc->FillRoundedRectangle(D2D1::RoundedRect(geometry.track,2,2),brush.Get());
            color(p.accent,n.enabled); dc->FillRoundedRectangle(D2D1::RoundedRect(geometry.fill,2,2),brush.Get());
            color(p.control); dc->FillEllipse(D2D1::Ellipse(geometry.thumb,9,9),brush.Get());
            color(p.accent,n.enabled); dc->FillEllipse(D2D1::Ellipse(geometry.thumb,6,6),brush.Get());
        }
        else if (n.role == Role::Chart)
        {
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            auto frame=r;
            for(const auto& card:scene.cards)if(r.left>=card.left&&r.right<=card.right&&r.bottom>card.top&&r.top<card.bottom){frame=card;break;}
            const float radius=std::isfinite(p.cornerRadius)?std::clamp(p.cornerRadius,0.f,(std::min)(frame.right-frame.left,frame.bottom-frame.top)/2):0;
            dc->PushAxisAlignedClip(r,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if(n.chartGrid&&SUCCEEDED(geometryFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(frame,radius,radius),&clip)))
                dc->PushLayer(D2D1::LayerParameters(frame,clip.Get()),nullptr);
            if(n.chartGrid)
            {
                auto grid=p.stroke;grid.a*=.45f;color(grid);
                for (int i=0;i<=6;++i) { const float at=r.left+(r.right-r.left)*i/6; dc->DrawLine({at,r.top},{at,r.bottom},brush.Get(),.5f); }
                for (int i=0;i<=4;++i) { const float at=r.top+(r.bottom-r.top)*i/4; dc->DrawLine({r.left,at},{r.right,at},brush.Get(),.5f); }
            }
            for(std::size_t index=0;index<n.paths.size();++index)
            {
                const auto& path=n.paths[index];if(path.size()<2)continue;
                auto geometry=[&](bool area) {
                    ComPtr<ID2D1PathGeometry> result;ComPtr<ID2D1GeometrySink> sink;
                    if(FAILED(geometryFactory->CreatePathGeometry(&result))||FAILED(result->Open(&sink)))return ComPtr<ID2D1PathGeometry>{};
                    sink->BeginFigure(path.front(),area?D2D1_FIGURE_BEGIN_FILLED:D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLines(path.data()+1,static_cast<UINT32>(path.size()-1));
                    if(area){sink->AddLine({path.back().x,r.bottom});sink->AddLine({path.front().x,r.bottom});}
                    sink->EndFigure(area?D2D1_FIGURE_END_CLOSED:D2D1_FIGURE_END_OPEN);
                    if(FAILED(sink->Close()))return ComPtr<ID2D1PathGeometry>{};return result;
                };
                if(n.fillPaths)if(const auto area=geometry(true)){auto tint=p.accent;tint.a*=.10f;color(tint);dc->FillGeometry(area.Get(),brush.Get());}
                const bool dash=index<n.dashedPaths.size()&&n.dashedPaths[index];
                if(dash&&!dashed)
                {
                    auto style=D2D1::StrokeStyleProperties();style.dashStyle=D2D1_DASH_STYLE_DASH;
                    style.startCap=style.endCap=style.dashCap=D2D1_CAP_STYLE_ROUND;
                    geometryFactory->CreateStrokeStyle(style,nullptr,0,&dashed);
                }
                if(const auto line=geometry(false)){color(p.accent);dc->DrawGeometry(line.Get(),brush.Get(),1.5f,dash?dashed.Get():nullptr);}
            }
            if(clip)dc->PopLayer();dc->PopAxisAlignedClip();
        }
        else
        {
            D2D1_RECT_F label = r;
            const bool iconOnly = n.text.empty();
            if(n.busy&&n.role==Role::Icon)
            {
                color(ink);
                for(int dot=-1;dot<=1;++dot)
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F((r.left+r.right)/2+dot*6.f,(r.top+r.bottom)/2),1.5f,1.5f),brush.Get());
            }
            else if(n.batteryStyle)
            {
                const auto frame=D2D1::RectF(r.left,(r.top+r.bottom-20)/2,r.left+20,(r.top+r.bottom+20)/2);
                if(std::isfinite(n.value)&&n.value>=0&&n.value<=1)
                    DrawStatusBarBattery(dc,brush.Get(),frame,n.value*100,n.charging,n.pluggedIn,ink,
                        (n.pluggedIn||n.charging||n.positiveGlyph)&&!p.highContrast?D2D1::ColorF(0x34c759):ink);
                else text(n.glyph,frame,18,ink,false,true,true);
                label.left+=32;
            }
            else if(n.charging)
            {
                if(auto geometry=CreateChargingBatteryGeometry(geometryFactory.Get()))
                {
                    D2D1_MATRIX_3X2_F previous;dc->GetTransform(&previous);
                    dc->SetTransform(D2D1::Matrix3x2F::Translation(r.left+12,(r.top+r.bottom-20)/2)*previous);
                    color(p.highContrast?ink:D2D1::ColorF(0x34c759));dc->FillGeometry(geometry.Get(),brush.Get());dc->SetTransform(previous);
                }
                label.left+=44;
            }
            else if (n.image && n.image->width && n.image->height && n.image->stride >= n.image->width * 4 &&
                n.image->pixels.size() * 4 >= static_cast<std::size_t>(n.image->stride) * n.image->height)
            {
                ComPtr<ID2D1Bitmap> bitmap;
                const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
                if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(n.image->width,n.image->height),n.image->pixels.data(),n.image->stride,props,&bitmap)))
                {
                    const float opacity = n.enabled ? 1.f : .4f;
                    if (n.role == Role::Icon && n.id.starts_with("tray:"))
                    {
                        // Panel units are scaled and translated onto a 96-DPI surface.
                        D2D1_MATRIX_3X2_F transform{};
                        dc->GetTransform(&transform);
                        if (transform._11 > 0.f && transform._22 > 0.f)
                        {
                            const float widthPx = tray_icon_sampling::SidePixels(transform._11);
                            const float heightPx = tray_icon_sampling::SidePixels(transform._22);
                            const float x = std::round(((r.left + r.right) * transform._11 - widthPx) / 2 + transform._31) - transform._31;
                            const float y = std::round(((r.top + r.bottom) * transform._22 - heightPx) / 2 + transform._32) - transform._32;
                            const auto destination = D2D1::RectF(x / transform._11, y / transform._22,
                                (x + widthPx) / transform._11, (y + heightPx) / transform._22);
                            const auto mode = tray_icon_sampling::Mode(n.image->width, n.image->height, widthPx, heightPx);
                            dc->DrawBitmap(bitmap.Get(), &destination, opacity, mode, nullptr, nullptr);
                        }
                    }
                    else
                    {
                        const float side = n.role == Role::Image ? (std::min)(r.right-r.left,r.bottom-r.top) : 20.f;
                        const float left = (r.left+r.right-side)/2, top=(r.top+r.bottom-side)/2;
                        dc->DrawBitmap(bitmap.Get(),{left,top,left+side,top+side},opacity);
                    }
                }
            }
            else if (!n.glyph.empty())
            {
                const auto glyphRect = iconOnly ? r : D2D1::RectF(r.left+10,r.top,r.left+38,r.bottom);
                // Navigation is a secondary affordance. Keep its visual weight
                // below device/action icons without shrinking the hit target.
                const bool chevron=n.glyph==L"\uE76B"||n.glyph==L"\uE76C"||n.glyph==L"\uE70D"||n.glyph==L"\uE70E";
                const float glyphSize=std::isfinite(n.glyphSize)&&n.glyphSize>0?std::clamp(n.glyphSize,6.f,48.f):chevron?12.f:18.f;
                text(n.glyph,glyphRect,glyphSize,n.positiveGlyph&&!p.highContrast?D2D1::ColorF(0x34c759):ink,false,true,true,false,false,n.fluentGlyph);
                if (!iconOnly) label.left += 44;
            }
            else if (n.role != Role::Text && !n.centered) label.left += 12;
            if (!n.trailingGlyph.empty())
            {
                const auto iconBounds = D2D1::RectF(r.right - 33, r.top, r.right - 9, r.bottom);
                text(n.trailingGlyph, iconBounds, 14.f, n.accent ? p.accentText : p.secondary,
                    false, true, true, false, false, true);
                label.right = iconBounds.left;
            }
            if (!iconOnly)
            {
                label.right -= n.role == Role::Text || n.centered ? 0 : 12;
                if (!n.detail.empty())
                {
                    const float mid=(r.top+r.bottom)/2;
                    const float valueHeight = n.fontSize + 5.f;
                    const float top = mid - (valueHeight + 17.f) / 2.f;
                    const auto primaryBounds = n.compactDetail ? D2D1::RectF(label.left,top,label.right,top+valueHeight)
                        : D2D1::RectF(label.left,r.top+4,label.right,mid+3);
                    auto detailBounds = n.compactDetail ? D2D1::RectF(label.left,top+valueHeight+1,label.right,top+valueHeight+17)
                        : D2D1::RectF(label.left,mid+1,label.right,r.bottom-4);
                    text(n.text,primaryBounds,n.fontSize,ink,n.bold,n.centered,false,false,n.trailing);
                    auto secondary=n.accent||(n.role==Role::Toggle&&n.selected)?p.accentText:p.secondary; if(!n.enabled)secondary.a*=.4f;
                    if (!n.detailGlyph.empty())
                    {
                        const auto iconBounds = D2D1::RectF(detailBounds.left, detailBounds.top,
                            (std::min)(detailBounds.left + 16.f, detailBounds.right), detailBounds.bottom);
                        text(n.detailGlyph, iconBounds, 14.f, secondary, false, true, true, false, false, true);
                        detailBounds.left += 20.f;
                    }
                    text(n.detail,detailBounds,12,secondary,false,n.centered,false,false,n.trailing);
                }
                else text(n.text,label,n.fontSize,ink,n.bold,n.centered,false,n.wrap,n.trailing);
            }
        }
        if(n.marked)
        {
            color(n.accent?p.accentText:p.accent,n.enabled);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F((r.left+r.right)/2,r.bottom-4),1.5f,1.5f),brush.Get());
        }
        if (!n.id.empty() && n.id == focused && n.CanOpenContextMenu())
        { color(checkBox ? p.text : p.accent); auto focus=r; focus.left+=2;focus.top+=2;focus.right-=2;focus.bottom-=2; dc->DrawRoundedRectangle(D2D1::RoundedRect(focus,5,5),brush.Get(),2); }
        if (HasClip(n.clip)) dc->PopAxisAlignedClip();
    }
    return S_OK;
}
}
