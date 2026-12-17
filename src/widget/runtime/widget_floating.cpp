#include "widget_floating.h"

#include "widget_engine.h"
#include "widget_lua_binding_context.h"
#include "widget/view/widget_interaction_lua_value.h"
#include "widget/view/widget_render_host_context.h"
#include "widget/view/widget_surface_host.h"
#include "widget/view/widget_surface_interaction.h"
#include "common/utils.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

using namespace snowdesktop::widget_runtime;

namespace
{
using Type = InteractionValue::Type;

bool ReadInteger(const InteractionValue& value, int& result, int low, int high)
{
    if (value.type != Type::Integer && value.type != Type::Number) return false;
    const double number = value.type == Type::Integer ? static_cast<double>(value.integer) : value.number;
    if (!std::isfinite(number) || number < low || number > high) return false;
    result = static_cast<int>(std::lround(number));
    return true;
}

bool ReadPlacementBounds(const InteractionValue& value, FloatingOptions& options)
{
    if (value.type != Type::Object) return false;
    FloatingPlacementBounds bounds;
    for (const auto& [name, field] : value.object)
    {
        if (field.type != Type::Integer && field.type != Type::Number) return false;
        const double n = field.type == Type::Integer ? static_cast<double>(field.integer) : field.number;
        if (!std::isfinite(n)) return false;
        if (name == "marginPx")
        {
            if (!ReadInteger(field, bounds.marginPx, 0, 4096) || bounds.marginPx != n) return false;
        }
        else if (n < 0 || n > 1) return false;
        else if (name == "left") bounds.left = n;
        else if (name == "top") bounds.top = n;
        else if (name == "right") bounds.right = n;
        else if (name == "bottom") bounds.bottom = n;
        else return false;
    }
    if (bounds.left >= bounds.right || bounds.top >= bounds.bottom) return false;
    options.placementBounds = bounds;
    return true;
}

bool ReadLocation(const InteractionValue& value, FloatingOptions& options, bool absolute)
{
    if (value.type != Type::Object) return false;
    int x = 0, y = 0;
    if (absolute && (!value.object.contains("x") || !value.object.contains("y"))) return false;
    for (const auto& [name, field] : value.object)
    {
        if (absolute && (name == "x" || name == "y"))
        {
            if (!ReadInteger(field, name == "x" ? x : y, -100000, 100000)) return false;
        }
        else if (absolute) return false;
        else if (name == "anchor")
        {
            if (field.type != Type::String) return false;
            options.anchor = field.string;
            if (field.string != "center" && field.string != "widget" && field.string != "topLeft" && field.string != "topRight" &&
                field.string != "bottomLeft" && field.string != "bottomRight" && field.string != "cursor")
                return false;
        }
        else if (name == "offsetX" || name == "offsetY" || name == "inset")
        {
            int& target = name == "inset" ? options.inset :
                (name == "offsetX" ? options.offsetX : options.offsetY);
            if (!ReadInteger(field, target, -100000, 100000)) return false;
        }
        else return false;
    }
    if (absolute) options.position = POINT{x, y};
    else options.position.reset();
    return true;
}

bool ReadOptions(lua_State* state, FloatingOptions& options, bool& reposition, bool create,
    std::string& followerId, std::optional<POINT>& followPoint)
{
    if (lua_isnoneornil(state, 2)) return true;
    InteractionValue input;
    std::size_t nodes = 0, bytes = 0;
    std::unordered_set<const void*> ancestors;
    std::string error;
    if (!lua_istable(state, 2) ||
        !ReadInteractionValue(state, 2, input, 0, nodes, bytes, ancestors, error) ||
        (input.type != Type::Object && (input.type != Type::Array || !input.array.empty())))
        return false;
    for (const auto& [name, value] : input.object)
    {
        if (name == "followPoint" && !create && input.object.size() == 1)
        {
            FloatingOptions point;
            if (!ReadLocation(value, point, true)) return false;
            followPoint = point.position;
        }
        else if (name == "followSpeed" && create)
        {
            if (!ReadInteger(value, options.followSpeed, 64, 1200)) return false;
            options.dragMotion = true;
        }
        else if (name == "placementBounds")
        {
            if (!ReadPlacementBounds(value, options)) return false;
        }
        else if (name == "placement" || name == "position")
        {
            if (reposition || !ReadLocation(value, options, name == "position")) return false;
            reposition = true;
        }
        else if (name == "width" || name == "height" || name == "minWidth" || name == "minHeight")
        {
            int& size = name == "width" ? options.width : name == "height" ? options.height :
                name == "minWidth" ? options.minWidth : options.minHeight;
            if (!ReadInteger(value, size, 32, 2048)) return false;
        }
        else if (name == "cornerRadius")
        {
            if (!ReadInteger(value, options.cornerRadius, 0, snowdesktop::widget_api::kMaxPanelCornerRadius) ||
                (value.type == Type::Number && value.number != options.cornerRadius)) return false;
        }
        else if (name == "padding")
        {
            if (!ReadInteger(value, options.padding, 0, 512)) return false;
        }
        else if (name == "opacity")
        {
            if (value.type != Type::Integer && value.type != Type::Number) return false;
            options.opacity = value.type == Type::Integer ? static_cast<float>(value.integer) :
                static_cast<float>(value.number);
            if (!(options.opacity >= 0.05f && options.opacity <= 1.f)) return false;
        }
        else if (value.type == Type::Boolean)
        {
            if (name == "showHeader") options.header = value.boolean;
            else if (name == "draggable") options.draggable = value.boolean;
            else if (create && name == "defaultTopmost") options.defaultTopmost = value.boolean;
            else if (create && name == "startDrag") options.startDrag = value.boolean;
            else if (name == "resizable") options.resizable = value.boolean;
            else if (name == "rememberPosition") options.rememberPosition = value.boolean;
            else if (name == "rememberSize") options.rememberSize = value.boolean;
            else if (name == "closeOnEscape") options.closeOnEscape = value.boolean;
            else return false;
        }
        else if (value.type == Type::String)
        {
            const auto& text = value.string;
            if (name == "title" && text.size() <= 512) options.title = Utf8ToWide(text);
            else if (create && name == "followerId" && !text.empty() && text.size() <= 128) followerId = text;
            else if (name == "background" && (text == "popup" || text == "none"))
                options.popup = text == "popup";
            else if (name == "focus" && (text == "onClick" || text == "none"))
                options.focusable = text == "onClick";
            else if (name == "scope")
            {
                // Both legacy values now follow the lifetime of the instance.
                if (text != "page" && text != "instance") return false;
            }
            else if (name == "hitTest")
            {
                if (text == "regions") options.hit = FloatingOptions::Hit::Regions;
                else if (text == "bounds") options.hit = FloatingOptions::Hit::Bounds;
                else if (text == "none") options.hit = FloatingOptions::Hit::None;
                else return false;
            }
            else return false;
        }
        else return false;
    }
    if (options.placementBounds && (options.header || options.popup)) return false;
    return options.width >= options.minWidth && options.height >= options.minHeight &&
        options.width > options.padding * 2 && options.height > options.padding * 2 + (options.header ? 40 : 0);
}

void PushState(lua_State* state, const FloatingWindow& window)
{
    lua_pushboolean(state, window.visible); lua_setfield(state, -2, "visible");
    lua_pushboolean(state, window.focused); lua_setfield(state, -2, "focused");
    lua_pushboolean(state, window.dragging); lua_setfield(state, -2, "dragging");
    lua_pushboolean(state, window.opened); lua_setfield(state, -2, "opened");
    lua_pushinteger(state, window.cornerRadius); lua_setfield(state, -2, "cornerRadius");
    lua_pushinteger(state, window.size.cx); lua_setfield(state, -2, "width");
    lua_pushinteger(state, window.size.cy); lua_setfield(state, -2, "height");
    lua_createtable(state, 0, 2);
    lua_pushinteger(state, window.position.x); lua_setfield(state, -2, "x");
    lua_pushinteger(state, window.position.y); lua_setfield(state, -2, "y");
    lua_setfield(state, -2, "position");
}

int FloatingCall(lua_State* state, std::string_view operation)
{
    auto* draw = GetD2D(state);
    if (draw && draw->engine) return draw->engine->RuntimeFloatingLua(state, operation);
    lua_pushnil(state);
    lua_pushliteral(state, "hostUnavailable");
    return 2;
}
}

int lua_WidgetOpenFloating(lua_State* state) { return FloatingCall(state, "open"); }
int lua_WidgetCloseFloating(lua_State* state) { return FloatingCall(state, "close"); }
int lua_WidgetUpdateFloating(lua_State* state) { return FloatingCall(state, "update"); }
int lua_WidgetFloatingInfo(lua_State* state) { return FloatingCall(state, "info"); }
int lua_WidgetListFloating(lua_State* state) { return FloatingCall(state, "list"); }

bool WidgetEngine::BeginDesktopFloatingDrag(const std::wstring& id, int x, int y)
{
    const int index = FindWidget(id);
    if (index < 0 || !floatingWake_ || floatingDrag_.source) return false;
    auto& widget = widgets_[index];
    auto& regions = widget.interactionRegions;
    const auto key = regions.PressedKey();
    if (key.empty() || !regions.IsPressed(key) || !widget.valid || widget.preview ||
        !WidgetDeclaresFeature(widget, "widget.floating") ||
        !WidgetDeclaresFeature(widget, "widget.floating.dragDrop")) return false;
    const auto* region = regions.Find(key);
    if (!region || !region->enabled || !region->events.contains("dragStart") ||
        region->capturePointer || !region->dragImage.empty() ||
        region->controlKind != InteractionControlKind::None) return false;

    // Consume the desktop press once. Only the originating VM may take this
    // drag, and it grants no general gesture privilege to unrelated APIs.
    regions.CancelPointerPress();
    WidgetTrustedGestureScope gesture(trustedGestureState_, false);
    struct DragScope
    {
        FloatingDragGesture& drag;
        ~DragScope() { drag = {}; }
    } scope{floatingDrag_};
    floatingDrag_.source = widget.state;
    DispatchInteractionAction(widget, key, "dragStart", x, y, 1, 0);
    return true;
}

int WidgetEngine::RuntimeFloatingLua(lua_State* state, std::string_view operation, int idIndex)
{
    const auto fail = [state](const char* code) {
        lua_pushnil(state);
        lua_pushstring(state, code);
        return 2;
    };
    const auto id = BoundWidgetId(state);
    const int index = FindWidget(id);
    if (index < 0 || !floatingWake_ || !widgets_[index].valid || widgets_[index].preview || IsDryLoad())
        return fail("hostUnavailable");
    auto& widget = widgets_[index];
    if (!WidgetDeclaresFeature(widget, "widget.floating")) return fail("featureNotDeclared");
    if (operation == "list")
    {
        lua_createtable(state, static_cast<int>(widget.floating.size()), 0);
        int n = 0;
        for (const auto& [surface, frame] : widget.floating)
        {
            if (frame.window.closing) continue;
            lua_pushstring(state, surface.c_str() + 9);
            lua_rawseti(state, -2, ++n);
        }
        return 1;
    }
    std::size_t len = 0;
    const char* key = lua_type(state, idIndex) == LUA_TSTRING ? lua_tolstring(state, idIndex, &len) : nullptr;
    if (!key || !len || len > 128 || std::string_view(key, len).find('\0') != std::string_view::npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key, static_cast<int>(len), nullptr, 0))
        return fail("invalidId");
    const std::string surface = std::string("floating:") + key;
    auto it = widget.floating.find(surface);
    if (it == widget.floating.end() && operation != "open") return fail("notFound");
    if (it != widget.floating.end() && it->second.window.closing) return fail("closing");
    if (operation == "info")
    {
        lua_createtable(state, 0, 8);
        PushState(state, it->second.window);
        return 1;
    }
    if (!RuntimeCanWriteWidgetStorage(id)) return fail("rendering");
    if (operation == "invalidate")
        RuntimeInvalidateHost(id, std::nullopt, surface);
    else if (operation == "close")
    {
        it->second.window.closing = true;
        floatingWake_();
    }
    else if (it == widget.floating.end() || operation == "update")
    {
        const bool create = it == widget.floating.end();
        if (create)
        {
            if (!trustedGestureState_.Active() && floatingDrag_.source != state) return fail("gestureRequired");
            std::size_t total = 0;
            for (const auto& owner : widgets_) total += owner.floating.size();
            if (widget.floating.size() >= 8 || total >= 32) return fail("quotaExceeded");
        }
        auto options = create ? FloatingOptions{} : it->second.window.options;
        if (create) options.title = Utf8ToWide(widget.name);
        bool reposition = false;
        std::string followerId;
        std::optional<POINT> followPoint;
        if (!ReadOptions(state, options, reposition, create, followerId, followPoint)) return fail("invalidOptions");
        if (options.placementBounds && !WidgetDeclaresFeature(widget, "widget.floating.placementBounds"))
            return fail("featureNotDeclared");
        if (options.dragMotion && !WidgetDeclaresFeature(widget, "widget.floating.dragMotion"))
            return fail("featureNotDeclared");
        if (options.dragMotion && !options.startDrag) return fail("invalidOptions");
        if (followPoint)
        {
            auto& window = it->second.window;
            if (!options.dragMotion || !options.followerGeneration || !window.dragPoint ||
                followPoint->x < 0 || followPoint->y < 0 ||
                followPoint->x > window.size.cx || followPoint->y > window.size.cy)
                return fail("invalidOptions");
            // Consumed by the active drag timer. No option revision or layout pass.
            window.followPoint = followPoint;
            lua_pushboolean(state, true);
            return 1;
        }
        if ((options.anchor == "widget" || !followerId.empty()) &&
            !WidgetDeclaresFeature(widget, "widget.floating.followDrag")) return fail("featureNotDeclared");
        if (!followerId.empty())
        {
            if (!options.startDrag) return fail("invalidOptions");
            const auto follower = widget.floating.find("floating:" + followerId);
            if (follower == widget.floating.end() || follower->second.window.closing) return fail("notFound");
            options.followerGeneration = follower->second.window.generation;
        }
        if (create && options.defaultTopmost && !WidgetDeclaresFeature(widget, "widget.floating.defaultTopmost"))
            return fail("featureNotDeclared");
        if (create && options.startDrag)
        {
            if (floatingDrag_.source != state) return fail("gestureRequired");
            if (!options.draggable || options.hit == FloatingOptions::Hit::None) return fail("invalidOptions");
            floatingDrag_.source = nullptr;
        }
        else if (create && !trustedGestureState_.Active())
        {
            if (options.anchor != "widget" || floatingDrag_.openedCompanion) return fail("gestureRequired");
            floatingDrag_.openedCompanion = true;
        }
        if (!create && it->second.window.dragging) return fail("dragging");
        if (create)
        {
            it = widget.floating.try_emplace(surface).first;
            it->second.panelSurface = surface;
            it->second.window.generation = ++nextFloatingGeneration_;
        }
        auto& window = it->second.window;
        window.options = std::move(options);
        ++window.revision;
        if (reposition) ++window.placementRevision;
        floatingWake_();
    }
    lua_pushboolean(state, true);
    return 1;
}

const LuaFloatingPanel* WidgetEngine::GetFloating(const std::wstring& id, std::string_view surface,
    std::uint64_t generation) const
{
    const int index = FindWidget(id);
    if (index < 0 || !widgets_[index].valid) return nullptr;
    const auto& frames = widgets_[index].floating;
    const auto it = frames.find(surface);
    return it != frames.end() && it->second.window.generation == generation ? &it->second : nullptr;
}

bool WidgetEngine::FloatingHasInput(const std::wstring& id, std::string_view surface) const
{
    return focusedHostInput_.active && focusedHostInput_.widgetId == id && focusedHostInput_.surface == surface;
}

void WidgetEngine::CancelFloatingPress(const std::wstring& id, std::string_view surface)
{
    const int index = FindWidget(id);
    if (index < 0) return;
    auto it = widgets_[index].floating.find(surface);
    if (it == widgets_[index].floating.end()) return;
    it->second.panelInteractionRegions.CancelPointerPress();
    if (FloatingHasInput(id, surface))
    {
        focusedHostInput_.pointerSelecting = false;
        focusedHostInput_.selectionDragArmed = false;
    }
    if (hostScrollbarDrag_.widgetId == id && hostScrollbarDrag_.surface == surface)
        hostScrollbarDrag_ = {};
    RuntimeInvalidateHost(id, std::nullopt, surface);
}

void WidgetEngine::ReportFloating(const std::wstring& id, const std::string& surface,
    const FloatingWindow& actual, const char* action, const char* reason, std::string_view key,
    const FloatingDrop* drop)
{
    const int index = FindWidget(id);
    if (index < 0) return;
    auto& widget = widgets_[index];
    auto it = widget.floating.find(surface);
    if (it == widget.floating.end() || it->second.window.generation != actual.generation) return;
    auto& frame = it->second;
    auto& state = frame.window;
    const bool ending = action && (std::string_view(action) == "closed" || std::string_view(action) == "failed");
    const bool hiding = state.visible && !actual.visible;
    state.position = actual.position;
    state.size = actual.size;
    state.cornerRadius = actual.cornerRadius;
    state.visible = actual.visible && !ending;
    state.opened = actual.opened && !ending;
    state.focused = actual.focused && state.visible;
    state.dragging = actual.dragging && state.visible;
    state.dragPoint = state.dragging ? actual.dragPoint : std::nullopt;
    if (!state.dragging) state.followPoint.reset();
    state.closing |= ending;
    if (hiding || ending)
    {
        if (FloatingHasInput(id, surface)) BlurHostInput(false);
        CancelFloatingPress(id, surface);
        frame.panelViewTransitions.Clear();
        frame.panelViewTransitionFramePending = false;
        for (auto i = widget.floatingFrames.begin(); i != widget.floatingFrames.end(); )
        {
            if (i->second != surface) { ++i; continue; }
            widget.animationFrames.Cancel(i->first);
            i = widget.floatingFrames.erase(i);
        }
    }
    ApplyWidgetHostVisibility(widget, widget.desktopVisible || widget.HasVisibleAuxiliarySurface() ||
        widget.keepRuntimeActiveForHiddenPage);
    if (action && widget.valid)
    {
        std::string dropKey;
        if (drop && WidgetDeclaresFeature(widget, "widget.floating.dragDrop"))
        {
            const auto* regions = widget.desktopVisible ? &widget.interactionRegions : nullptr;
            if (IsFloatingSurface(drop->surface))
            {
                const auto other = widget.floating.find(drop->surface);
                regions = other != widget.floating.end() && other->second.window.visible &&
                    !other->second.window.closing ? &other->second.panelInteractionRegions : nullptr;
            }
            if (regions) dropKey = regions->TargetAt(static_cast<float>(drop->local.x), static_cast<float>(drop->local.y));
        }
        WidgetSurfaceScope scope(d2dState_, surface.c_str());
        WidgetTrustedGestureScope gesture(trustedGestureState_, false);
        (void)InvokeLifecycleEvent(widget, "floating", [&](lua_State* L) {
            lua_pushstring(L, action); lua_setfield(L, -2, "action");
            if (reason) { lua_pushstring(L, reason); lua_setfield(L, -2, "reason"); }
            if (!key.empty()) { lua_pushlstring(L, key.data(), key.size()); lua_setfield(L, -2, "targetKey"); }
            if (!dropKey.empty())
            {
                lua_pushlstring(L, dropKey.data(), dropKey.size()); lua_setfield(L, -2, "dropTargetKey");
                if (IsFloatingSurface(drop->surface))
                {
                    lua_pushstring(L, drop->surface.c_str() + 9); lua_setfield(L, -2, "dropFloatingId");
                }
            }
            const std::string_view eventName(action);
            if (actual.dragPoint && (eventName == "dragStart" || eventName == "dragMove"))
            {
                lua_pushinteger(L, actual.dragPoint->x); lua_setfield(L, -2, "dragX");
                lua_pushinteger(L, actual.dragPoint->y); lua_setfield(L, -2, "dragY");
            }
            if (actual.travel && (eventName == "dragMove" || eventName == "followMove"))
            {
                lua_pushinteger(L, actual.travel->x); lua_setfield(L, -2, "travelX");
                lua_pushinteger(L, actual.travel->y); lua_setfield(L, -2, "travelY");
            }
            if (eventName == "followMove")
            {
                lua_pushinteger(L, actual.followOffset.x); lua_setfield(L, -2, "offsetX");
                lua_pushinteger(L, actual.followOffset.y); lua_setfield(L, -2, "offsetY");
            }
            PushState(L, state);
        });
    }
    if (!ending) return;
    if (d2dState_)
    {
        d2dState_->packageImageCache.ForgetOwner(WideToUtf8(id) + "|" + surface);
        d2dState_->textLayoutCache.Erase(id, surface);
    }
    std::erase_if(widget.hostControls, [&](const auto& control) { return control.surface == surface; });
    std::erase_if(pressedViewKeyTargets_, [&](const auto& entry) {
        return entry.second.widgetId == id && entry.second.surface == surface;
    });
    widget.floating.erase(it);
}
