#include "widget_surface_interaction.h"
#include "widget/api/widget_api_registry.h"

#include "widget/runtime/widget_engine.h"
#include "widget/runtime/lua_runtime.h"
#include "widget/runtime/widget_lua_binding_context.h"
#include "widget/data/widget_resource_lua.h"
#include "widget/view/widget_render_host_context.h"
#include "widget/view/widget_surface_host.h"
#include "widget/view/widget_panel_layout.h"
#include "widget/view/widget_host_input_support.h"
#include "widget/preview/widget_preview_context.h"
#include "common/utils.h"
#include "common/l10n.h"
#include "theme/surface_theme.h"
#include "common/constants.h"
#include "widget/view/widget_ui_metrics.h"
#include "widget/storage/widget_storage_value.h"
#include "widget/settings/widget_settings_declarations.h"
#include "widget/view/widget_duration_picker_lua.h"
#include "widget/view/widget_time_picker_lua.h"
#include "widget/view/widget_date_picker_lua.h"
#include "widget/view/widget_interaction_lua_value.h"
#include "widget/view/widget_scroll_rules.h"
#include "widget/view/widget_view_lua.h"
#include "widget/view/widget_layout_lua.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

using snowdesktop::widget_runtime::BoundWidgetId;
using snowdesktop::widget_runtime::LuaReadStorageField;
using snowdesktop::widget_runtime::CurrentLayoutContentWidth;
using snowdesktop::widget_runtime::CurrentLayoutContentHeight;
using snowdesktop::widget_runtime::ReadInteractionValue;
using snowdesktop::widget_runtime::PushInteractionValue;

using snowdesktop::lua_runtime::LuaTableUsesOnlyFields;
using snowdesktop::lua_runtime::LuaTableIsContiguousArray;

static bool IsValidUtf8Local(std::string_view value)
{
    if (value.empty()) return false;
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0) > 0;
}

static std::string ReadRequiredStringField(lua_State* state, int table,
    const char* field)
{
    table = lua_absindex(state, table);
    lua_getfield(state, table, field);
    std::size_t length = 0;
    const char* value = luaL_checklstring(state, -1, &length);
    std::string result(value ? value : "", length);
    lua_pop(state, 1);
    return result;
}

static int SubmitLuaInteractionRegion(lua_State* state)
{
    using namespace snowdesktop::widget_runtime;
    using snowdesktop::lua_runtime::DeferLuaError;
    auto* d2d = GetD2D(state);
    if (d2d && d2d->backgroundLayerActive)
        return luaL_error(state,
            "interaction.region: backgroundLayer is decorative and cannot register interactions");
    luaL_checktype(state, 1, LUA_TTABLE);
    const int descriptor = lua_absindex(state, 1);
    InteractionRegion region;
    region.key = ReadRequiredStringField(state, descriptor, "key");

    lua_getfield(state, descriptor, "shape");
    luaL_checktype(state, -1, LUA_TTABLE);
    const int shape = lua_absindex(state, -1);
    const std::string type = ReadRequiredStringField(state, shape, "type");
    if (type == "rect")
        region.shape.type = InteractionShapeType::Rect;
    else if (type == "roundedRect")
        region.shape.type = InteractionShapeType::RoundedRect;
    else if (type == "circle")
        region.shape.type = InteractionShapeType::Circle;
    else
        return DeferLuaError(state, "interaction.region: unsupported shape type");
    lua_getfield(state, shape, "x");
    region.shape.x = static_cast<float>(luaL_checknumber(state, -1));
    lua_pop(state, 1);
    lua_getfield(state, shape, "y");
    region.shape.y = static_cast<float>(luaL_checknumber(state, -1));
    lua_pop(state, 1);
    if (region.shape.type == InteractionShapeType::Circle)
    {
        lua_getfield(state, shape, "radius");
        region.shape.radius = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
    }
    else
    {
        lua_getfield(state, shape, "width");
        region.shape.width = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
        lua_getfield(state, shape, "height");
        region.shape.height = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
        lua_getfield(state, shape, "radius");
        if (!lua_isnil(state, -1))
            region.shape.radius = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
    }
    lua_pop(state, 1);

    lua_getfield(state, descriptor, "clip");
    if (!lua_isnil(state, -1))
    {
        // Only an explicit rectangle needs this feature. A shared scope is
        // checked by draw.pushClip before the two rectangles can be combined.
        lua_getfield(state, LUA_REGISTRYINDEX, "interaction.region.clip");
        const bool declared = lua_toboolean(state, -1) != 0;
        lua_pop(state, 1);
        if (!declared)
            return DeferLuaError(state, "interaction.region: declare interaction.region.clip to clip a hit target");
        if (!lua_istable(state, -1))
            return DeferLuaError(state, "interaction.region: clip must be a table");
        InteractionClipRect clip{};
        for (const auto& [key, dst] : { std::pair{"x", &clip.x}, std::pair{"y", &clip.y},
            std::pair{"width", &clip.width}, std::pair{"height", &clip.height} })
        {
            lua_getfield(state, -1, key);
            int numeric = 0;
            *dst = static_cast<float>(lua_tonumberx(state, -1, &numeric));
            lua_pop(state, 1);
            if (!numeric || !std::isfinite(*dst))
                return DeferLuaError(state, std::string("interaction.region: invalid clip.") + key);
        }
        if (clip.width < 0 || clip.height < 0)
            return DeferLuaError(state, "interaction.region: negative clip extent");
        region.clip = clip;
    }
    lua_pop(state, 1);
    if (const auto* scope = d2d ? d2d->CurrentInteractionClip() : nullptr)
    {
        D2D1_RECT_F visible = *scope;
        if (region.clip)
        {
            const auto& local = *region.clip;
            visible.left = std::max(visible.left, local.x);
            visible.top = std::max(visible.top, local.y);
            visible.right = std::min(visible.right, local.x + local.width);
            visible.bottom = std::min(visible.bottom, local.y + local.height);
        }
        if (visible.right <= visible.left || visible.bottom <= visible.top) return 0;
        region.clip = InteractionClipRect{visible.left, visible.top,
            visible.right - visible.left, visible.bottom - visible.top};
    }
    if (region.clip)
    {
        const auto& clip = *region.clip;
        const auto& bounds = region.shape;
        const bool circle = bounds.type == InteractionShapeType::Circle;
        const float radius = circle ? bounds.radius : 0.f;
        if (clip.width == 0 || clip.height == 0 ||
            bounds.x - radius >= clip.x + clip.width || bounds.y - radius >= clip.y + clip.height ||
            bounds.x + (circle ? radius : bounds.width) <= clip.x ||
            bounds.y + (circle ? radius : bounds.height) <= clip.y)
            return 0;
    }
    lua_getfield(state, descriptor, "cursor");
    if (!lua_isnil(state, -1))
        region.cursor = luaL_checkstring(state, -1);
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "dragImage");
    if (!lua_isnil(state, -1))
    {
        const auto* image = TestResourceHandle(state, -1);
        if (!image || image->type != LuaResourceType::Image ||
            !IsWidgetRuntimeImageToken(image->name))
            return DeferLuaError(state, "interaction.region: dragImage must be a runtime image handle");
        region.dragImage = image->name;
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "tooltip");
    if (!lua_isnil(state, -1))
    {
        if (lua_isstring(state, -1))
        {
            std::size_t length = 0;
            const char* value = lua_tolstring(state, -1, &length);
            region.tooltip.assign(value ? value : "", length);
        }
        else if (lua_istable(state, -1))
        {
            const int tooltip = lua_absindex(state, -1);
            lua_pushnil(state);
            while (lua_next(state, tooltip) != 0)
            {
                std::size_t keyLength = 0;
                const char* key = lua_tolstring(state, -2, &keyLength);
                const std::string_view field(key ? key : "", keyLength);
                if (lua_type(state, -2) != LUA_TSTRING ||
                    (field != "title" && field != "text"))
                {
                    lua_pop(state, 3);
                    return DeferLuaError(state,
                        "interaction.region: tooltip supports only title and text");
                }
                lua_pop(state, 1);
            }
            lua_getfield(state, tooltip, "title");
            if (!lua_isnil(state, -1))
            {
                std::size_t length = 0;
                const char* value = luaL_checklstring(state, -1, &length);
                region.tooltipTitle.assign(value ? value : "", length);
            }
            lua_pop(state, 1);
            lua_getfield(state, tooltip, "text");
            if (!lua_isstring(state, -1))
            {
                lua_pop(state, 2);
                return DeferLuaError(state,
                    "interaction.region: rich tooltip requires string text");
            }
            std::size_t length = 0;
            const char* value = lua_tolstring(state, -1, &length);
            region.tooltip.assign(value ? value : "", length);
            lua_pop(state, 1);
            if (region.tooltip.empty())
            {
                lua_pop(state, 1);
                return DeferLuaError(state,
                    "interaction.region: rich tooltip text must not be empty");
            }
        }
        else
        {
            lua_pop(state, 1);
            return DeferLuaError(state,
                "interaction.region: tooltip must be a string or tooltip descriptor");
        }
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "tooltipAnchor");
    if (lua_istable(state, -1))
    {
        const int anchor = lua_absindex(state, -1);
        const auto read = [&](const char* field) {
            lua_pushstring(state, field);
            lua_rawget(state, anchor);
            const float value = lua_type(state, -1) == LUA_TNUMBER
                ? static_cast<float>(lua_tonumber(state, -1))
                : std::numeric_limits<float>::quiet_NaN();
            lua_pop(state, 1);
            return value;
        };
        region.tooltipAnchor = InteractionShape{
            InteractionShapeType::Rect, read("x"), read("y"), read("width"), read("height"), 0.0f};
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "enabled");
    region.enabled = lua_isnil(state, -1) || lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "dragWindow");
    if (!lua_isnil(state, -1) && !lua_isboolean(state, -1))
        return DeferLuaError(state, "interaction.region: dragWindow must be a boolean");
    region.dragWindow = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "capturePointer");
    if (!lua_isnil(state, -1))
    {
        if (!lua_isboolean(state, -1))
            return DeferLuaError(state,
                "interaction.region: capturePointer must be a boolean");
        region.capturePointer = lua_toboolean(state, -1) != 0;
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "focusable");
    if (!lua_isnil(state, -1))
    {
        if (!lua_isboolean(state, -1))
            return DeferLuaError(state,
                "interaction.region: focusable must be a boolean");
        region.focusable = lua_toboolean(state, -1) != 0;
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "tabIndex");
    if (!lua_isnil(state, -1))
    {
        if (!lua_isinteger(state, -1))
            return DeferLuaError(state,
                "interaction.region: tabIndex must be an integer");
        const lua_Integer value = lua_tointeger(state, -1);
        if (value < -1 || value > 32767)
            return DeferLuaError(state,
                "interaction.region: tabIndex must be between -1 and 32767");
        region.tabIndex = static_cast<int>(value);
    }
    lua_pop(state, 1);

    lua_getfield(state, descriptor, "accessibility");
    if (lua_istable(state, -1))
    {
        const int accessibility = lua_absindex(state, -1);
        lua_pushnil(state);
        while (lua_next(state, accessibility) != 0)
        {
            std::size_t keyLength = 0;
            const char* key = lua_tolstring(state, -2, &keyLength);
            const std::string_view field(key ? key : "", keyLength);
            const bool supported = lua_type(state, -2) == LUA_TSTRING &&
                (field == "role" || field == "label" ||
                    field == "value" || field == "hint" ||
                    field == "headingLevel" || field == "live" ||
                    field == "positionInSet" || field == "setSize" ||
                    field == "hidden");
            lua_pop(state, 1);
            if (!supported)
            {
                lua_pop(state, 2);
                return DeferLuaError(state,
                    "interaction.region: unsupported accessibility field");
            }
        }
        const auto readAccessibilityString = [&](const char* field,
            std::string& output) {
            lua_getfield(state, accessibility, field);
            if (!lua_isnil(state, -1))
            {
                std::size_t length = 0;
                const char* value = luaL_checklstring(
                    state, -1, &length);
                output.assign(value ? value : "", length);
            }
            lua_pop(state, 1);
        };
        readAccessibilityString("role", region.accessibilityRole);
        readAccessibilityString("label", region.accessibilityLabel);
        readAccessibilityString("value", region.accessibilityValue);
        readAccessibilityString("hint", region.accessibilityHint);
        const auto readAccessibilityInteger = [&](const char* field,
            int& output) {
            lua_getfield(state, accessibility, field);
            if (!lua_isnil(state, -1))
            {
                if (!lua_isinteger(state, -1))
                    return false;
                const lua_Integer value = lua_tointeger(state, -1);
                if (value < (std::numeric_limits<int>::min)() ||
                    value > (std::numeric_limits<int>::max)())
                    return false;
                output = static_cast<int>(value);
            }
            lua_pop(state, 1);
            return true;
        };
        if (!readAccessibilityInteger("headingLevel",
                region.accessibilityHeadingLevel) ||
            !readAccessibilityInteger("positionInSet",
                region.accessibilityPositionInSet) ||
            !readAccessibilityInteger("setSize",
                region.accessibilitySetSize))
            return DeferLuaError(state,
                "interaction.region: accessibility indices must be integers");
        std::string live;
        readAccessibilityString("live", live);
        if (live.empty() || live == "off")
            region.accessibilityLive = AccessibilityLive::Off;
        else if (live == "polite")
            region.accessibilityLive = AccessibilityLive::Polite;
        else if (live == "assertive")
            region.accessibilityLive = AccessibilityLive::Assertive;
        else
            return DeferLuaError(state,
                "interaction.region: accessibility live must be off, polite, or assertive");
        lua_getfield(state, accessibility, "hidden");
        if (!lua_isnil(state, -1))
        {
            if (!lua_isboolean(state, -1))
                return DeferLuaError(state,
                    "interaction.region: accessibility hidden must be a boolean");
            region.accessibilityHidden =
                lua_toboolean(state, -1) != 0;
        }
        lua_pop(state, 1);
    }
    else if (!lua_isnil(state, -1))
        return DeferLuaError(state,
            "interaction.region: accessibility must be a table");
    lua_pop(state, 1);

    lua_getfield(state, descriptor, "events");
    if (lua_istable(state, -1))
    {
        const int events = lua_absindex(state, -1);
        for (const char* eventName : { "pointerEnter", "pointerLeave",
            "pointerDown", "pointerUp", "pointerMove", "click", "dragStart",
            "doubleClick", "fileDrop", "wheel", "contextMenu", "keyDown", "keyUp" })
        {
            lua_getfield(state, events, eventName);
            if (lua_isnil(state, -1))
            {
                lua_pop(state, 1);
                continue;
            }
            luaL_checktype(state, -1, LUA_TTABLE);
            const int actionTable = lua_absindex(state, -1);
            InteractionAction action;
            action.id = ReadRequiredStringField(state, actionTable, "id");
            lua_getfield(state, actionTable, "scope");
            if (!lua_isnil(state, -1))
            {
                const char* scope = luaL_checkstring(state, -1);
                if (std::strcmp(scope, "component") == 0)
                    action.contextMenuScope =
                        InteractionAction::ContextMenuScope::Component;
                else if (std::strcmp(scope, "element") != 0)
                    return DeferLuaError(state,
                        "interaction.region: action scope must be element or component");
            }
            lua_pop(state, 1);
            lua_getfield(state, actionTable, "value");
            std::size_t nodes = 0;
            std::size_t bytes = 0;
            std::unordered_set<const void*> ancestors;
            std::string error;
            if (!ReadInteractionValue(state, -1, action.value, 0,
                    nodes, bytes, ancestors, error))
                return DeferLuaError(state, "interaction.region: " + error);
            lua_pop(state, 1);
            region.events.emplace(eventName, std::move(action));
            lua_pop(state, 1);
        }
    }
    lua_pop(state, 1);

    if (region.capturePointer &&
        !region.events.contains("pointerMove") &&
        !region.events.contains("pointerUp"))
    {
        return DeferLuaError(state,
            "interaction.region: capturePointer requires pointerMove or pointerUp");
    }

    std::string error;
    if (!d2d || !d2d->engine ||
        !d2d->engine->RuntimeSubmitInteractionRegion(
            BoundWidgetId(state), std::move(region), error))
    {
        if (error.empty()) error = "host context is unavailable";
        return DeferLuaError(state, "interaction.region: " + error);
    }
    return 0;
}

int lua_InteractionRegion(lua_State* state)
{
    const int result = SubmitLuaInteractionRegion(state);
    return result < 0 ? lua_error(state) : result;
}

int lua_InteractionIsHovered(lua_State* state)
{
    const char* key = luaL_checkstring(state, 1);
    auto* d2d = GetD2D(state);
    lua_pushboolean(state, d2d && d2d->engine &&
        d2d->engine->RuntimeInteractionHovered(
            BoundWidgetId(state), key ? key : ""));
    return 1;
}

int lua_InteractionIsPressed(lua_State* state)
{
    const char* key = luaL_checkstring(state, 1);
    auto* d2d = GetD2D(state);
    lua_pushboolean(state, d2d && d2d->engine &&
        d2d->engine->RuntimeInteractionPressed(
            BoundWidgetId(state), key ? key : ""));
    return 1;
}

int lua_InteractionIsFocused(lua_State* state)
{
    const char* key = luaL_checkstring(state, 1);
    auto* d2d = GetD2D(state);
    lua_pushboolean(state, d2d && d2d->engine &&
        d2d->engine->RuntimeInteractionFocused(
            BoundWidgetId(state), key ? key : ""));
    return 1;
}

static int RegisterScrollViewport(lua_State* state, bool list)
{
    const char* api = list ? "interaction.scrollList" : "interaction.scroll";
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 1);
    const int descriptor = lua_absindex(state, 1);
    // Lua validation can longjmp. Keep the key rooted on the Lua stack and
    // construct owning C++ values only after the last argument check.
    lua_getfield(state, descriptor, "key");
    std::size_t keyLength = 0;
    const char* keyValue = luaL_checklstring(state, -1, &keyLength);
    const std::string_view key(keyValue, keyLength);
    if ((list && key.empty()) || key.size() > 128 || key.find('\0') != std::string_view::npos ||
        !IsValidUtf8Local(key))
    {
        return luaL_error(state,
            "%s: key must contain 1 to 128 bytes of valid UTF-8", api);
    }

    lua_getfield(state, descriptor, "shape");
    luaL_checktype(state, -1, LUA_TTABLE);
    const int shape = lua_absindex(state, -1);
    if (ReadRequiredStringField(state, shape, "type") != "rect")
        return luaL_error(state,
            "%s: shape type must be 'rect'", api);
    const auto readNumber = [&](const char* field) {
        lua_getfield(state, shape, field);
        const double value = luaL_checknumber(state, -1);
        lua_pop(state, 1);
        return value;
    };
    const double x = readNumber("x");
    const double y = readNumber("y");
    const double width = readNumber("width");
    const double height = readNumber("height");
    lua_pop(state, 1);
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(width) || !std::isfinite(height) ||
        std::abs(x) > 1'000'000.0 || std::abs(y) > 1'000'000.0 ||
        width <= 0.0 || height <= 0.0 ||
        width > 1'000'000.0 || height > 1'000'000.0)
    {
        return luaL_error(state,
            "%s: shape geometry must be finite, positive, and bounded", api);
    }

    bool horizontal = false;
    lua_getfield(state, descriptor, "orientation");
    if (!lua_isnil(state, -1))
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, -1, &length);
        const std::string_view orientation(value, length);
        horizontal = orientation == "horizontal";
        if (!horizontal && orientation != "vertical")
            return luaL_error(state,
                "%s: orientation must be vertical or horizontal", api);
    }
    lua_pop(state, 1);
    const char* contentField = horizontal ? "contentWidth" : "contentHeight";
    const char* rejectedField = horizontal ? "contentHeight" : "contentWidth";
    lua_getfield(state, descriptor, rejectedField);
    const bool hasRejectedExtent = !lua_isnil(state, -1);
    lua_pop(state, 1);
    if (hasRejectedExtent)
        return luaL_error(state, horizontal
            ? "%s: horizontal scrolling uses contentWidth, not contentHeight"
            : "%s: vertical scrolling uses contentHeight, not contentWidth", api);
    double inset = 0.0;
    bool overlay = false;
    using Scrollbar = LuaWidget::HostControl::Scrollbar;
    auto visibility = Scrollbar::Hover;
    if (list)
    {
        lua_getfield(state, descriptor, "scrollbarVisibility");
        if (!lua_isnil(state, -1))
        {
            std::size_t length = 0;
            const char* value = luaL_checklstring(state, -1, &length);
            const std::string_view mode(value, length);
            if (mode == "always") visibility = Scrollbar::Always;
            else if (mode == "hidden") visibility = Scrollbar::Hidden;
            else if (mode != "hover")
                return luaL_error(state, "interaction.scrollList: scrollbarVisibility must be hover, always or hidden");
        }
        lua_pop(state, 1);
        lua_getfield(state, descriptor, "scrollbarLayout");
        if (!lua_isnil(state, -1))
        {
            std::size_t length = 0;
            const char* value = luaL_checklstring(state, -1, &length);
            const std::string_view mode(value, length);
            overlay = mode == "overlay";
            if (!overlay && mode != "reserve")
                return luaL_error(state, "interaction.scrollList: scrollbarLayout must be reserve or overlay");
        }
        lua_pop(state, 1);
        lua_getfield(state, descriptor, "inset");
        inset = luaL_optnumber(state, -1, 0.0);
        lua_pop(state, 1);
        if (!std::isfinite(inset) || inset < 0.0 || inset > 1'000'000)
            return luaL_error(state, "interaction.scrollList: inset must be from 0 to 1000000");
    }

    auto* d2d = GetD2D(state);
    if (!d2d || !d2d->engine)
        return luaL_error(state,
            "%s: host context is unavailable", api);
    const int viewportWidth = std::max(
        1, static_cast<int>(std::lround(width)));
    const int viewportHeight = std::max(
        1, static_cast<int>(std::lround(height)));
    const int viewportExtent = horizontal ? viewportWidth : viewportHeight;
    const double cross = horizontal ? height : width;
    const double leading = std::min(inset, cross * 0.5);
    double available = cross - 2 * leading;
    lua_getfield(state, descriptor, contentField);
    const bool measure = list && lua_isfunction(state, -1);
    const auto measureExtent = [&]() {
        if (measure)
        {
            lua_pushvalue(state, -1);
            lua_pushnumber(state, available);
            lua_call(state, 1, 1);
        }
        if (list ? lua_type(state, -1) != LUA_TNUMBER : !lua_isinteger(state, -1))
            return luaL_error(state, "%s: %s must be %s", api, contentField,
                list ? "a number or a measurement returning a number" : "an integer");
        const double extent = lua_tonumber(state, -1);
        if (measure) lua_pop(state, 1);
        if (!std::isfinite(extent) || extent < 0 || extent > 1'000'000)
            return luaL_error(state, "%s: %s must be from 0 to 1000000", api, contentField);
        return std::max(viewportExtent, static_cast<int>(std::lround(extent)));
    };
    int contentExtent = measureExtent();
    if (list && !overlay && visibility != Scrollbar::Hidden && contentExtent > viewportExtent)
    {
        // Reserve the thumb's whole hit area. The control's far edge is rounded
        // independently of its extent. Reflow text only if its width changed.
        const float scale = CalculateWidgetCellScale(
            std::max(4, d2d->gridCellW), std::max(4, d2d->gridCellH));
        const double end = horizontal ? y + height : x + width;
        const double reserve = snowdesktop::widget_scroll_rules::ScrollbarHitThickness(scale)
            + end - std::round(end);
        if (reserve > leading)
        {
            available = std::max(0.0, cross - leading - reserve);
            if (measure) contentExtent = measureExtent();
        }
    }
    lua_pop(state, 1);
    int offset = 0;
    {
        const auto widgetId = BoundWidgetId(state);
        const std::string controlId(key);
        LuaWidget::HostControl control;
        control.type = LuaWidget::HostControl::Type::Scroll;
        control.id = controlId;
        control.horizontal = horizontal;
        control.scrollbar = visibility;
        control.contentWidth = horizontal ? contentExtent : viewportWidth;
        control.viewportWidth = viewportWidth;
        control.contentHeight = horizontal ? viewportHeight : contentExtent;
        control.viewportHeight = viewportHeight;
        control.rect = {
            static_cast<LONG>(std::lround(x)),
            static_cast<LONG>(std::lround(y)),
            static_cast<LONG>(std::lround(x + width)),
            static_cast<LONG>(std::lround(y + height)),
        };
        d2d->engine->RuntimeRegisterHostControl(widgetId, std::move(control));
        offset = d2d->engine->RuntimeGetScrollOffset(widgetId, controlId);
    }
    lua_createtable(state, 0, list ? 8 : 7);
    lua_pushinteger(state, offset);
    lua_setfield(state, -2, "offset");
    lua_pushinteger(state, std::max(0, contentExtent - viewportExtent));
    lua_setfield(state, -2, "maximum");
    lua_pushstring(state, horizontal ? "horizontal" : "vertical");
    lua_setfield(state, -2, "orientation");
    lua_pushinteger(state, viewportExtent);
    lua_setfield(state, -2, "viewportExtent");
    lua_pushinteger(state, contentExtent);
    lua_setfield(state, -2, "contentExtent");
    lua_pushinteger(state, viewportExtent);
    lua_setfield(state, -2,
        horizontal ? "viewportWidth" : "viewportHeight");
    lua_pushinteger(state, contentExtent);
    lua_setfield(state, -2,
        horizontal ? "contentWidth" : "contentHeight");
    if (list)
    {
        lua_createtable(state, 0, 5);
        lua_pushliteral(state, "rect"); lua_setfield(state, -2, "type");
        lua_pushnumber(state, horizontal ? x : x + leading); lua_setfield(state, -2, "x");
        lua_pushnumber(state, horizontal ? y + leading : y); lua_setfield(state, -2, "y");
        lua_pushnumber(state, horizontal ? width : available); lua_setfield(state, -2, "width");
        lua_pushnumber(state, horizontal ? available : height); lua_setfield(state, -2, "height");
        lua_setfield(state, -2, "content");
    }
    return 1;
}

int lua_InteractionScroll(lua_State* state)
{
    return RegisterScrollViewport(state, false);
}

int lua_InteractionScrollList(lua_State* state)
{
    return RegisterScrollViewport(state, true);
}

int lua_InteractionSetScrollOffset(lua_State* state)
{
    std::size_t keyLength = 0;
    const char* keyValue = luaL_checklstring(state, 1, &keyLength);
    const std::string_view key(keyValue, keyLength);
    if (key.size() > 128 || key.find('\0') != std::string_view::npos ||
        !IsValidUtf8Local(key))
    {
        return luaL_error(state,
            "interaction.setScrollOffset: key must contain 1 to 128 bytes of valid UTF-8");
    }
    const lua_Integer requested = luaL_checkinteger(state, 2);
    auto* d2d = GetD2D(state);
    if (!d2d || !d2d->engine)
        return luaL_error(state,
            "interaction.setScrollOffset: host context is unavailable");
    int offset = 0;
    {
        const auto widgetId = BoundWidgetId(state);
        const std::string controlId(key);
        d2d->engine->RuntimeSetScrollOffset(widgetId, controlId,
            static_cast<int>(std::clamp<lua_Integer>(requested, 0, 1'000'000)));
        offset = d2d->engine->RuntimeGetScrollOffset(widgetId, controlId);
    }
    lua_pushinteger(state, offset);
    return 1;
}

int lua_UiDurationPicker(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    if (luaL_loadbuffer(state, kWidgetDurationPickerLua,
            sizeof(kWidgetDurationPickerLua) - 1, "@host/ui.durationPicker") != LUA_OK)
        return lua_error(state);
    lua_pushvalue(state, 1);
    lua_newtable(state);
    lua_pushstring(state, _L("app.widget.time_picker.hour")); lua_setfield(state, -2, "hours");
    lua_pushstring(state, _L("app.widget.time_picker.minute")); lua_setfield(state, -2, "minutes");
    lua_pushstring(state, _L("app.widget.duration_picker.second")); lua_setfield(state, -2, "seconds");
    lua_pushstring(state, _L("app.widget.duration_picker.invalid")); lua_setfield(state, -2, "invalid");
    lua_pushstring(state, _L("app.widget.duration_picker.increase")); lua_setfield(state, -2, "increase");
    lua_pushstring(state, _L("app.widget.duration_picker.decrease")); lua_setfield(state, -2, "decrease");
    lua_pushstring(state, _L("app.widget.date_picker.confirm")); lua_setfield(state, -2, "confirm");
    lua_call(state, 2, 1);
    return 1;
}

int lua_UiTimePicker(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    if (luaL_loadbuffer(state, kWidgetTimePickerLua, sizeof(kWidgetTimePickerLua)-1, "@host/ui.timePicker") != LUA_OK) return lua_error(state);
    lua_pushvalue(state,1);
    lua_newtable(state);
    lua_pushstring(state, _L("app.widget.time_picker.time")); lua_setfield(state,-2,"time");
    lua_pushstring(state, _L("app.widget.time_picker.startTime")); lua_setfield(state,-2,"startTime");
    lua_pushstring(state, _L("app.widget.time_picker.endTime")); lua_setfield(state,-2,"endTime");
    lua_pushstring(state, _L("app.widget.time_picker.hour")); lua_setfield(state,-2,"hour");
    lua_pushstring(state, _L("app.widget.time_picker.minute")); lua_setfield(state,-2,"minute");
    lua_pushstring(state, _L("app.widget.time_picker.invalid")); lua_setfield(state,-2,"invalid");
    lua_pushstring(state, _L("app.widget.time_picker.order")); lua_setfield(state,-2,"order");
    lua_pushstring(state, _L("app.widget.date_picker.clear")); lua_setfield(state,-2,"clear");
    lua_pushstring(state, _L("app.widget.date_picker.confirm")); lua_setfield(state,-2,"confirm");
    lua_call(state,2,1);
    return 1;
}

int lua_UiDatePicker(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    if (luaL_loadbuffer(state, kWidgetDatePickerLua,
            sizeof(kWidgetDatePickerLua) - 1, "@host/ui.datePicker") != LUA_OK)
        return lua_error(state);
    lua_pushvalue(state, 1);
    lua_newtable(state);
    lua_pushstring(state, _L("app.widget.date_picker.date"));
    lua_setfield(state, -2, "date");
    lua_pushstring(state, _L("app.widget.date_picker.startDate"));
    lua_setfield(state, -2, "startDate");
    lua_pushstring(state, _L("app.widget.date_picker.endDate"));
    lua_setfield(state, -2, "endDate");
    lua_pushstring(state, _L("app.widget.date_picker.year"));
    lua_setfield(state, -2, "year");
    lua_pushstring(state, _L("app.widget.date_picker.month"));
    lua_setfield(state, -2, "month");
    lua_pushstring(state, _L("app.widget.date_picker.previous"));
    lua_setfield(state, -2, "previous");
    lua_pushstring(state, _L("app.widget.date_picker.next"));
    lua_setfield(state, -2, "next");
    lua_pushstring(state, _L("app.widget.date_picker.today"));
    lua_setfield(state, -2, "today");
    lua_pushstring(state, _L("app.widget.date_picker.clear"));
    lua_setfield(state, -2, "clear");
    lua_pushstring(state, _L("app.widget.date_picker.confirm"));
    lua_setfield(state, -2, "confirm");
    lua_pushstring(state, _L("app.widget.date_picker.invalid"));
    lua_setfield(state, -2, "invalid");
    lua_pushstring(state, _L("app.widget.date_picker.order"));
    lua_setfield(state, -2, "order");
    lua_pushstring(state, _L("app.widget.date_picker.weekday1"));
    lua_setfield(state, -2, "weekday1");
    lua_pushstring(state, _L("app.widget.date_picker.weekday2"));
    lua_setfield(state, -2, "weekday2");
    lua_pushstring(state, _L("app.widget.date_picker.weekday3"));
    lua_setfield(state, -2, "weekday3");
    lua_pushstring(state, _L("app.widget.date_picker.weekday4"));
    lua_setfield(state, -2, "weekday4");
    lua_pushstring(state, _L("app.widget.date_picker.weekday5"));
    lua_setfield(state, -2, "weekday5");
    lua_pushstring(state, _L("app.widget.date_picker.weekday6"));
    lua_setfield(state, -2, "weekday6");
    lua_pushstring(state, _L("app.widget.date_picker.weekday7"));
    lua_setfield(state, -2, "weekday7");
    lua_call(state, 2, 1);
    return 1;
}

int lua_UiMenu(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 1);
    return 1;
}

int lua_UiMetrics(lua_State* L)
{
    auto* d2d = GetD2D(L);
    const WidgetSystemEnvironment system = QueryWidgetSystemEnvironment();
    const auto metrics = snowdesktop::widget_runtime::
        ResolveSemanticUiMetrics(
            d2d ? d2d->semanticUiMetrics :
                snowdesktop::widget_runtime::SemanticUiMetricTokens{},
            d2d ? d2d->semanticCuScale : 1.0f,
            static_cast<float>(system.textScale),
            IsPanelSurface(CurrentWidgetSurface(d2d)) ? 1.0f :
                snowdesktop::widget_runtime::ResolveSemanticRowScale(
                    d2d ? d2d->gridRows : 2));

    lua_createtable(L, 0, 1);
    lua_pushnumber(L, metrics.layoutRowHeight);
    lua_setfield(L, -2, "layoutRowHeight");
    return 1;
}

int lua_WidgetInfo(lua_State* L)
{
    auto* s = GetD2D(L);
    lua_createtable(L, 0, 5);
    if (!s)
        return 1;
    lua_pushstring(L, WideToUtf8(BoundWidgetId(L)).c_str()); lua_setfield(L, -2, "id");
    lua_pushnumber(L, s->widgetRect.right - s->widgetRect.left); lua_setfield(L, -2, "width");
    lua_pushnumber(L, s->widgetRect.bottom - s->widgetRect.top); lua_setfield(L, -2, "height");
    lua_pushboolean(L, s->engine &&
        s->engine->RuntimeIsWidgetSelected(BoundWidgetId(L)));
    lua_setfield(L, -2, "selected");
    const std::wstring selectedPackageId =
        s->engine
            ? s->engine->RuntimeSelectedWidgetPackageId()
            : std::wstring{};
    lua_pushstring(
        L, WideToUtf8(selectedPackageId).c_str());
    lua_setfield(L, -2, "selectedPackageId");
    return 1;
}

int lua_WidgetHasPermission(lua_State* L)
{
    const char* permission = luaL_checkstring(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, "__widget_permissions");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_pushboolean(L, false);
        return 1;
    }
    lua_getfield(L, -1, permission ? permission : "");
    const bool granted = lua_toboolean(L, -1) != 0;
    lua_pop(L, 2);
    lua_pushboolean(L, granted);
    return 1;
}

int lua_WidgetSetTitle(lua_State* L)
{
    const char* title = luaL_checkstring(L, 1);
    auto* s = GetD2D(L);
    if (s && s->engine)
        s->engine->RuntimeSetWidgetTitle(BoundWidgetId(L), Utf8ToWide(title ? title : ""));
    return 0;
}

int lua_WidgetOpenSettings(lua_State* L)
{
    auto* s = GetD2D(L);
    if (s && s->engine)
        s->engine->RuntimeOpenWidgetSettings(BoundWidgetId(L));
    return 0;
}

int lua_WidgetInvalidate(lua_State* L)
{
    auto* s = GetD2D(L);
    if (lua_isnoneornil(L, 1))
    {
        if (s && s->engine) s->engine->RuntimeInvalidateHost(BoundWidgetId(L));
        return 0;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "surface");
    if (std::string_view(luaL_checkstring(L, -1)) == "floating")
    {
        lua_pop(L, 1);
        lua_getfield(L, 1, "floatingId");
        return s && s->engine ? s->engine->RuntimeFloatingLua(L, "invalidate", -1) : 0;
    }
    if (std::string_view(luaL_checkstring(L, -1)) != "dock")
        return luaL_argerror(L, 1, "expected surface=dock or floating");
    lua_pop(L, 1);
    const auto number = [L](const char* field) {
        lua_getfield(L, 1, field);
        const double value = luaL_checknumber(L, -1);
        lua_pop(L, 1);
        if (!std::isfinite(value) || std::abs(value) > 1000000)
            luaL_error(L, "widget.invalidate: invalid %s", field);
        return value;
    };
    const double x = number("x"), y = number("y"), w = number("width"), h = number("height");
    if (w <= 0 || h <= 0) return luaL_argerror(L, 1, "expected positive width and height");
    const RECT local{static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y)),
        static_cast<LONG>(std::ceil(x + w)), static_cast<LONG>(std::ceil(y + h))};
    if (s && s->engine && !s->engine->RuntimeInvalidateDockContent(BoundWidgetId(L), local))
        return luaL_error(L, "widget.invalidate: declare widget.invalidate.dockRect");
    return 0;
}

int lua_WidgetLog(lua_State* L)
{
    const char* level = luaL_optstring(L, 1, "info");
    const char* message = luaL_optstring(L, 2, "");
    auto* s = GetD2D(L);
    if (s && s->engine)
        s->engine->RuntimeAddLog(BoundWidgetId(L), level ? level : "info", message ? message : "");
    return 0;
}

int lua_WidgetTheme(lua_State* L)
{
    auto* s = GetD2D(L);
    LuaWidgetTheme theme;
    if (s && s->engine)
        theme = s->engine->RuntimeGetWidgetTheme(BoundWidgetId(L));
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, theme.bg); lua_setfield(L, -2, "bg");
    lua_pushinteger(L, theme.border); lua_setfield(L, -2, "border");
    lua_pushnumber(L, theme.alpha); lua_setfield(L, -2, "alpha");
    lua_pushnumber(L, theme.borderAlpha); lua_setfield(L, -2, "borderAlpha");
    lua_pushnumber(L, theme.gradientEndA); lua_setfield(L, -2, "gradientEndA");
    lua_pushnumber(L, theme.cornerRadius); lua_setfield(L, -2, "cornerRadius");
    lua_pushinteger(L, theme.contentTheme); lua_setfield(L, -2, "contentTheme");
    return 1;
}

static void ApplyWidgetPanelOverrides(LuaWidgetPanelRequest& request,
    const snowdesktop::widget_api::WidgetPanelOverrides& options)
{
    if (options.title) request.title = Utf8ToWide(*options.title);
    request.showHeader = options.showHeader.value_or(request.surface != "popover" || !request.title.empty());
    request.width = options.width.value_or(request.width);
    request.height = options.height.value_or(request.height);
    request.cornerRadius = options.cornerRadius.value_or(request.cornerRadius);
    request.dismissOnOutside = options.dismissOnOutside.value_or(request.dismissOnOutside);
    request.dismissOnEscape = options.dismissOnEscape.value_or(request.dismissOnEscape);
    request.padding = options.padding;
}

static void ClampWidgetPopupSize(LuaWidgetPanelRequest& request, bool compact)
{
    const bool popover = request.surface == "popover";
    request.width = std::clamp(request.width, popover ? 200 : compact ? 1 : 320, popover ? 720 : 900);
    request.height = std::clamp(request.height, popover ? 120 : compact ? 1 : 280, popover ? 720 : 900);
}

static bool SupportedPopoverPlacement(std::string_view placement)
{
    static constexpr std::array<std::string_view, 9> placements = {
        "auto", "top", "bottom", "left", "right",
        "topStart", "topEnd", "bottomStart", "bottomEnd"
    };
    return std::find(placements.begin(), placements.end(), placement) != placements.end();
}

// Both explicit opens and offline previews resolve the same descriptor at
// the point of use. Loading a package or enumerating its surfaces never runs it.
static bool ResolveSurfaceOptions(const LuaWidget& widget, std::string_view surface,
    std::string_view variant, int payloadIndex, bool preview,
    LuaWidgetPanelRequest& request, std::string& error)
{
    lua_State* state = widget.state;
    lua_rawgeti(state, LUA_REGISTRYINDEX, widget.ref);
    if (!lua_istable(state, -1)) { error = "missing widget descriptor"; return false; }
    lua_getfield(state, -1, request.surface.c_str());
    if (!lua_isfunction(state, -1))
    {
        error = "the requested surface has no render callback";
        return false;
    }
    lua_pop(state, 1);
    lua_getfield(state, -1, "surfaceOptions");
    const bool legacy = preview && (lua_isnil(state, -1) || surface == "floating");
    if (legacy)
    {
        lua_pop(state, 1);
        lua_getfield(state, -1, "previewSurface");
    }
    if (!lua_isfunction(state, -1))
    {
        error = surface == "floating" ? "missing previewSurface for floating id" :
            "missing surfaceOptions for the requested opener";
        return false;
    }
    const auto pushContext = +[](lua_State* current) { (void)lua_WidgetContext(current); };
    if (!widget.lifecycle.PushRenderArguments(state, pushContext))
    {
        error = "widget lifecycle is not initialized";
        return false;
    }
    lua_pushlstring(state, surface.data(), surface.size());
    if (variant.empty()) lua_pushnil(state);
    else lua_pushlstring(state, variant.data(), variant.size());
    if (!legacy)
    {
        if (payloadIndex) lua_pushvalue(state, payloadIndex);
        else lua_pushnil(state);
    }
    if (snowdesktop::lua_runtime::ProtectedCall(state, legacy ? 4 : 5, 1) != LUA_OK)
    {
        const char* detail = lua_tostring(state, -1);
        error = detail ? detail : "surface options callback failed";
        return false;
    }
    if (lua_isnil(state, -1))
    {
        if (preview) error = "unsupported preview surface, variant or floating id";
        return false;
    }
    if (!lua_istable(state, -1))
    {
        error = "surface options must be a table or nil";
        return false;
    }
    snowdesktop::widget_api::WidgetPanelOverrides options;
    if (!snowdesktop::widget_api::ReadWidgetPanelOverrides(state, -1, options, error)) return false;
    if (surface == "floating" && (!options.width || !options.height))
    {
        error = "floating preview requires explicit dimensions";
        return false;
    }
    if (request.surface == "dialog")
    {
        request.height = 420;
        request.dismissOnOutside = false;
    }
    else if (request.surface == "popover")
    {
        request.width = 360;
        request.height = 280;
        request.anchorKey = LuaReadStorageField(state, -1, "anchorKey");
        const auto placement = LuaReadStorageField(state, -1, "placement");
        if (!placement.empty()) request.placement = placement;
        if (request.anchorKey.empty() || !SupportedPopoverPlacement(request.placement))
        {
            error = "popover requires an anchorKey and a supported placement";
            return false;
        }
    }
    ApplyWidgetPanelOverrides(request, options);
    return true;
}

bool WidgetEngine::RuntimeOpenWidgetSurface(lua_State* state, std::string_view surface,
    std::string_view variant, int payloadIndex, std::string& error)
{
    if (snowdesktop::widget_runtime::IsDryLoad() || IsPreviewOnly() || !openWidgetPanelCallback_)
        return false;
    const auto source = CurrentWidgetSurface(d2dState_);
    const bool dock = surface == "dock-panel" || surface == "dock-panel-vertical";
    const bool status = surface == "status-panel";
    if ((dock && source != "dock") || (status && source != "statusBar") ||
        (surface == "popover" && (source != "desktop" || !trustedGestureState_.Active())))
        return false;
    LuaWidgetPanelRequest request;
    request.widgetId = BoundWidgetId(state);
    request.surface = dock || status ? "panel" : std::string(surface);
    const int index = FindWidget(request.widgetId);
    if (index < 0 || !widgets_[index].valid || widgets_[index].preview ||
        widgets_[index].state != state) return false;
    {
        snowdesktop::lua_runtime::StackGuard stackGuard(state);
        if (!ResolveSurfaceOptions(widgets_[index], surface, variant, payloadIndex, false, request, error))
            return false;
    }
    if (request.surface == "popover") return RuntimeOpenWidgetPopover(std::move(request));
    if (request.surface == "dialog") RuntimeOpenWidgetDialog(std::move(request));
    else RuntimeOpenWidgetPanel(std::move(request));
    return true;
}

int lua_WidgetOpenSurface(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TSTRING);
    std::size_t length = 0;
    const char* name = lua_tolstring(state, 1, &length);
    const std::string_view surface(name, length);
    if (surface != "panel" && surface != "dialog" && surface != "popover" &&
        surface != "dock-panel" && surface != "dock-panel-vertical" && surface != "status-panel")
        return luaL_error(state, "widget.openSurface: unsupported surface");
    std::string_view variant;
    if (!lua_isnoneornil(state, 2))
    {
        luaL_checktype(state, 2, LUA_TSTRING);
        const char* id = lua_tolstring(state, 2, &length);
        variant = std::string_view(id, length);
        if (variant.size() > 128 || variant.find('\0') != std::string_view::npos ||
            !IsValidUtf8Local(variant))
            return luaL_error(state, "widget.openSurface: variant must be 1 to 128 bytes of UTF-8");
    }
    {
        auto* engine = snowdesktop::widget_runtime::BoundWidgetEngine(state);
        std::string error;
        const bool opened = engine && engine->RuntimeOpenWidgetSurface(state, surface,
            variant, lua_isnoneornil(state, 3) ? 0 : 3, error);
        if (error.empty())
        {
            lua_pushboolean(state, opened);
            return 1;
        }
        lua_pushfstring(state, "widget.openSurface: %s", error.c_str());
    }
    return lua_error(state);
}

bool WidgetEngine::ResolvePreviewSurface(const std::wstring& widgetId,
    std::string_view surface, std::string_view variant, RECT bounds, UINT dpi,
    bool merged, LuaWidgetPanelRequest& request, bool& transparent, std::string& error)
{
    const auto fail = [&](const char* message) { error = message; return false; };
    const int index = FindWidget(widgetId);
    if (!IsPreviewOnly() || index < 0 || !widgets_[index].preview || !widgets_[index].state)
        return fail("surface resolution requires an offline preview");
    auto& widget = widgets_[index];
    lua_State* state = widget.state;
    const bool dock = surface == "dock-panel" || surface == "dock-panel-vertical";
    const bool status = surface == "status-panel";
    const bool floating = surface == "floating";
    request.widgetId = widgetId;
    request.surface = dock || status ? "panel" : std::string(surface);
    snowdesktop::widget_runtime::PreviewExecutionScope previewScope(&widget.previewStorage);
    WidgetExecutionContextGuard contextGuard(d2dState_, widgetId);
    const WidgetBarSurfaceContext bar{nullptr, dpi, surface == "dock-panel-vertical", nullptr, -1, merged};
    WidgetSurfaceScope surfaceScope(d2dState_, dock ? "dock" : status ? "statusBar" : "desktop",
        false, {}, dock || status ? &bar : nullptr);
    SetWidgetRectContext(d2dState_, bounds);
    snowdesktop::lua_runtime::StackGuard stackGuard(state);
    if (!ResolveSurfaceOptions(widget, surface, variant, 0, true, request, error)) return false;
    if (floating)
    {
        transparent = LuaReadStorageField(state, -1, "background") == "none";
        if (request.width < 1 || request.height < 1 ||
            !transparent || request.showHeader || request.padding.left != 0 || request.padding.top != 0 ||
            request.padding.right != 0 || request.padding.bottom != 0)
            return fail("floating preview requires explicit dimensions, background=none, showHeader=false and padding=0");
    }
    else ClampWidgetPopupSize(request, dock || status);
    return true;
}

static bool ReadWidgetPanelRequest(lua_State* L, LuaWidgetPanelRequest& request, std::string& error)
{
    if (!lua_istable(L, 1)) return true;
    snowdesktop::widget_api::WidgetPanelOverrides overrides;
    if (!snowdesktop::widget_api::ReadWidgetPanelOverrides(L, 1, overrides, error))
        return false;
    ApplyWidgetPanelOverrides(request, overrides);
    return true;
}

int lua_WidgetOpenPanel(lua_State* L)
{
    LuaWidgetPanelRequest request;
    std::string error;
    if (!ReadWidgetPanelRequest(L, request, error))
        return luaL_error(L, "widget.openPanel: %s", error.c_str());
    auto* s = GetD2D(L);
    if (s && s->engine)
    {
        request.widgetId = BoundWidgetId(L);
        s->engine->RuntimeOpenWidgetPanel(std::move(request));
    }
    return 0;
}

int lua_WidgetClosePanel(lua_State* L)
{
    auto* s = GetD2D(L);
    if (s && s->engine)
        s->engine->RuntimeCloseWidgetPanel(
            BoundWidgetId(L));
    return 0;
}

int lua_ViewVirtualRange(lua_State* state)
{
    using snowdesktop::widget_runtime::ComputeViewVirtualRange;
    using snowdesktop::widget_runtime::ComputeViewVirtualItemScrollOffset;
    using snowdesktop::widget_runtime::ViewTreeLimits;
    using snowdesktop::widget_runtime::ViewVirtualRange;
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 1);
    const int descriptor = lua_absindex(state, 1);
    std::string error;
    if (!LuaTableUsesOnlyFields(state, descriptor,
            { "key", "itemCount", "itemExtent", "viewportExtent",
                "estimatedItemSize", "layoutRevision", "columns",
                "orientation", "columnGap", "rowGap", "overscan",
                "initialScrollIndex",
                "sectionHeaderIndices" },
            "view.virtualRange", error))
        return luaL_error(state, "view.virtualRange: %s", error.c_str());

    const std::string key = ReadRequiredStringField(
        state, descriptor, "key");
    if (key.empty() || key.size() > 128 ||
        key.find('\0') != std::string::npos || !IsValidUtf8Local(key))
    {
        return luaL_error(state,
            "view.virtualRange: key must contain 1 to 128 bytes of valid UTF-8");
    }
    const auto readInteger = [&](const char* field, lua_Integer fallback) {
        lua_getfield(state, descriptor, field);
        const lua_Integer value = lua_isnil(state, -1)
            ? fallback : luaL_checkinteger(state, -1);
        lua_pop(state, 1);
        return value;
    };
    const auto readNumber = [&](const char* field, double fallback) {
        lua_getfield(state, descriptor, field);
        const double value = lua_isnil(state, -1)
            ? fallback : static_cast<double>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
        return value;
    };
    const auto hasField = [&](const char* field) {
        lua_getfield(state, descriptor, field);
        const bool present = !lua_isnil(state, -1);
        lua_pop(state, 1);
        return present;
    };
    const lua_Integer itemCountValue = readInteger("itemCount", -1);
    const lua_Integer columnsValue = readInteger("columns", 1);
    const lua_Integer overscanValue = readInteger("overscan", 2);
    const lua_Integer initialScrollIndexValue =
        readInteger("initialScrollIndex", 0);
    const lua_Integer layoutRevisionValue =
        readInteger("layoutRevision", 0);
    const double itemExtentValue = readNumber(
        "itemExtent", std::numeric_limits<double>::quiet_NaN());
    const double estimatedItemSizeValue = readNumber(
        "estimatedItemSize", std::numeric_limits<double>::quiet_NaN());
    const double viewportExtentValue = readNumber(
        "viewportExtent", std::numeric_limits<double>::quiet_NaN());
    const double columnGapValue = readNumber("columnGap", 0.0);
    const double rowGapValue = readNumber("rowGap", 0.0);
    std::string orientation = "vertical";
    lua_getfield(state, descriptor, "orientation");
    if (!lua_isnil(state, -1))
    {
        size_t length = 0;
        const char* value = luaL_checklstring(state, -1, &length);
        orientation.assign(value, length);
    }
    lua_pop(state, 1);
    if (orientation != "vertical" && orientation != "horizontal")
        return luaL_error(state,
            "view.virtualRange: orientation must be vertical or horizontal");
    const bool horizontal = orientation == "horizontal";
    if ((horizontal && hasField("rowGap")) ||
        (!horizontal && hasField("columnGap")))
        return luaL_error(state, horizontal
            ? "view.virtualRange: horizontal ranges use columnGap, not rowGap"
            : "view.virtualRange: vertical ranges use rowGap, not columnGap");
    const double mainGapValue = horizontal
        ? columnGapValue : rowGapValue;
    if (itemCountValue < 0 ||
        itemCountValue > static_cast<lua_Integer>(
            ViewTreeLimits::MaximumVirtualItemCount) ||
        columnsValue <= 0 || columnsValue > 64 ||
        overscanValue < 0 ||
        overscanValue > static_cast<lua_Integer>(
            ViewTreeLimits::MaximumVirtualOverscan) ||
        initialScrollIndexValue < 0 ||
        initialScrollIndexValue > itemCountValue ||
        layoutRevisionValue < 0)
    {
        return luaL_error(state,
            "view.virtualRange: integer arguments exceed their limits");
    }

    std::vector<std::size_t> sectionHeaderIndices;
    lua_getfield(state, descriptor, "sectionHeaderIndices");
    if (!lua_isnil(state, -1))
    {
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            return luaL_error(state,
                "view.virtualRange: sectionHeaderIndices must be an array");
        }
        if (!LuaTableIsContiguousArray(state, -1,
                "view.virtualRange.sectionHeaderIndices", error))
        {
            lua_pop(state, 1);
            return luaL_error(state, "view.virtualRange: %s",
                error.c_str());
        }
        const std::size_t count = lua_rawlen(state, -1);
        if (count > ViewTreeLimits::MaximumVirtualSectionHeaders)
        {
            lua_pop(state, 1);
            return luaL_error(state,
                "view.virtualRange: sectionHeaderIndices exceeds its item limit");
        }
        sectionHeaderIndices.reserve(count);
        std::size_t previous = 0;
        for (std::size_t item = 1; item <= count; ++item)
        {
            lua_rawgeti(state, -1, static_cast<lua_Integer>(item));
            const bool valid = lua_isinteger(state, -1) &&
                lua_tointeger(state, -1) > 0 &&
                lua_tointeger(state, -1) <= itemCountValue &&
                static_cast<std::size_t>(lua_tointeger(state, -1)) >
                    previous;
            if (!valid)
            {
                lua_pop(state, 2);
                return luaL_error(state,
                    "view.virtualRange: sectionHeaderIndices must be sorted unique bounded 1-based indices");
            }
            previous = static_cast<std::size_t>(
                lua_tointeger(state, -1));
            sectionHeaderIndices.push_back(previous);
            lua_pop(state, 1);
        }
    }
    lua_pop(state, 1);

    auto* d2d = GetD2D(state);
    if (!d2d || !d2d->engine)
        return luaL_error(state,
            "view.virtualRange: host context is unavailable");
    const bool fixedExtent = std::isfinite(itemExtentValue);
    const bool variableExtent = std::isfinite(estimatedItemSizeValue);
    if (fixedExtent == variableExtent ||
        (variableExtent && columnsValue != 1) ||
        (!sectionHeaderIndices.empty() && columnsValue != 1) ||
        (horizontal && (columnsValue != 1 ||
            !sectionHeaderIndices.empty())))
    {
        return luaL_error(state,
            "view.virtualRange: provide exactly one extent; horizontal ranges require one list column and reject section headers");
    }
    ViewVirtualRange range;
    ViewVirtualRange visibleRange;
    if (variableExtent)
    {
        if (!d2d->engine->RuntimeComputeVariableVirtualRange(
                BoundWidgetId(state), key,
                static_cast<std::size_t>(itemCountValue),
                static_cast<float>(estimatedItemSizeValue),
                static_cast<float>(mainGapValue),
                static_cast<float>(viewportExtentValue),
                horizontal,
                static_cast<std::uint64_t>(layoutRevisionValue),
                static_cast<std::size_t>(overscanValue),
                static_cast<std::size_t>(initialScrollIndexValue),
                range, error))
            return luaL_error(state, "view.virtualRange: %s", error.c_str());
        if (!d2d->engine->RuntimeComputeVariableVirtualRange(
                BoundWidgetId(state), key,
                static_cast<std::size_t>(itemCountValue),
                static_cast<float>(estimatedItemSizeValue),
                static_cast<float>(mainGapValue),
                static_cast<float>(viewportExtentValue),
                horizontal,
                static_cast<std::uint64_t>(layoutRevisionValue), 0,
                static_cast<std::size_t>(initialScrollIndexValue),
                visibleRange, error))
            return luaL_error(state, "view.virtualRange: %s", error.c_str());
    }
    else
    {
        float requestedOffset = static_cast<float>(
            d2d->engine->RuntimeGetScrollOffset(BoundWidgetId(state), key));
        if (initialScrollIndexValue > 0 &&
            !d2d->engine->RuntimeHasScrollOffset(
                BoundWidgetId(state), key))
        {
            if (!ComputeViewVirtualItemScrollOffset(
                    static_cast<std::size_t>(itemCountValue),
                    static_cast<float>(itemExtentValue),
                    static_cast<std::size_t>(columnsValue),
                    static_cast<float>(mainGapValue),
                    static_cast<float>(viewportExtentValue), 0.0f,
                    static_cast<std::size_t>(initialScrollIndexValue),
                    "nearest", requestedOffset, error))
                return luaL_error(state,
                    "view.virtualRange: %s", error.c_str());
        }
        if (!ComputeViewVirtualRange(
            static_cast<std::size_t>(itemCountValue),
            static_cast<float>(itemExtentValue),
            static_cast<std::size_t>(columnsValue),
            static_cast<float>(mainGapValue),
            static_cast<float>(viewportExtentValue),
            requestedOffset,
            static_cast<std::size_t>(overscanValue), range, error))
            return luaL_error(state,
                "view.virtualRange: %s", error.c_str());
        if (!ComputeViewVirtualRange(
            static_cast<std::size_t>(itemCountValue),
            static_cast<float>(itemExtentValue),
            static_cast<std::size_t>(columnsValue),
            static_cast<float>(mainGapValue),
            static_cast<float>(viewportExtentValue), range.offset, 0,
            visibleRange, error))
            return luaL_error(state,
                "view.virtualRange: %s", error.c_str());
    }

    std::optional<std::size_t> stickyHeaderIndex;
    const auto nextHeader = std::upper_bound(sectionHeaderIndices.begin(),
        sectionHeaderIndices.end(), visibleRange.firstIndex);
    if (nextHeader != sectionHeaderIndices.begin())
        stickyHeaderIndex = *std::prev(nextHeader);

    lua_createtable(state, 0, 7);
    lua_pushinteger(state, static_cast<lua_Integer>(range.firstIndex));
    lua_setfield(state, -2, "firstIndex");
    lua_pushinteger(state, static_cast<lua_Integer>(range.lastIndex));
    lua_setfield(state, -2, "lastIndex");
    lua_pushnumber(state, range.offset);
    lua_setfield(state, -2, "offset");
    lua_pushnumber(state, range.maximum);
    lua_setfield(state, -2, "maximum");
    lua_pushnumber(state, range.viewportExtent);
    lua_setfield(state, -2, "viewportExtent");
    lua_pushnumber(state, range.contentExtent);
    lua_setfield(state, -2, "contentExtent");
    if (stickyHeaderIndex)
    {
        lua_pushinteger(state,
            static_cast<lua_Integer>(*stickyHeaderIndex));
        lua_setfield(state, -2, "stickyHeaderIndex");
    }
    return 1;
}

static std::string LuaViewScrollKey(lua_State* state, const char* api)
{
    std::size_t length = 0;
    const char* raw = luaL_checklstring(state, 1, &length);
    std::string key(raw ? raw : "", length);
    if (key.empty() || key.size() > 128 ||
        key.find('\0') != std::string::npos || !IsValidUtf8Local(key))
    {
        luaL_error(state,
            "%s: key must contain 1 to 128 bytes of valid UTF-8", api);
    }
    return key;
}

static int PushViewScrollResult(lua_State* state, bool succeeded,
    int offset, int maximum, bool changed, const std::string& error)
{
    if (!succeeded)
    {
        lua_pushnil(state);
        lua_pushlstring(state, error.data(), error.size());
        return 2;
    }
    lua_createtable(state, 0, 3);
    lua_pushinteger(state, offset);
    lua_setfield(state, -2, "offset");
    lua_pushinteger(state, maximum);
    lua_setfield(state, -2, "maximum");
    lua_pushboolean(state, changed ? 1 : 0);
    lua_setfield(state, -2, "changed");
    return 1;
}

static int LuaViewScroll(lua_State* state, bool relative)
{
    const char* api = relative ? "view.scrollBy" : "view.scrollTo";
    if (lua_gettop(state) != 2)
        return luaL_error(state, "%s: expected key and offset", api);
    const std::string key = LuaViewScrollKey(state, api);
    const lua_Integer requested = luaL_checkinteger(state, 2);
    if ((!relative && requested < 0) || requested < -1'000'000 ||
        requested > 1'000'000)
        return luaL_error(state, "%s: offset exceeds its limit", api);
    auto* d2d = GetD2D(state);
    if (!d2d || !d2d->engine)
        return luaL_error(state, "%s: host context is unavailable", api);
    if (!d2d->engine->RuntimeCanWriteWidgetStorage(BoundWidgetId(state)))
        return luaL_error(state, "%s cannot mutate scroll state during render", api);
    int offset = 0;
    int maximum = 0;
    bool changed = false;
    std::string error;
    const bool succeeded = d2d->engine->RuntimeScrollView(
        BoundWidgetId(state), key, static_cast<int>(requested), relative,
        offset, maximum, changed, error);
    return PushViewScrollResult(
        state, succeeded, offset, maximum, changed, error);
}

int lua_ViewScrollTo(lua_State* state)
{
    return LuaViewScroll(state, false);
}

int lua_ViewScrollBy(lua_State* state)
{
    return LuaViewScroll(state, true);
}

int lua_ViewScrollToIndex(lua_State* state)
{
    if (lua_gettop(state) < 2 || lua_gettop(state) > 3)
        return luaL_error(state,
            "view.scrollToIndex: expected key, index, and optional alignment");
    const std::string key = LuaViewScrollKey(state, "view.scrollToIndex");
    const lua_Integer index = luaL_checkinteger(state, 2);
    if (index <= 0 || index > 1'000'000)
        return luaL_error(state,
            "view.scrollToIndex: index must be between 1 and 1000000");
    const std::string_view alignment = luaL_optstring(state, 3, "nearest");
    if (alignment != "nearest" && alignment != "start" &&
        alignment != "center" && alignment != "end")
        return luaL_error(state,
            "view.scrollToIndex: alignment must be nearest, start, center, or end");
    auto* d2d = GetD2D(state);
    if (!d2d || !d2d->engine)
        return luaL_error(state,
            "view.scrollToIndex: host context is unavailable");
    if (!d2d->engine->RuntimeCanWriteWidgetStorage(BoundWidgetId(state)))
        return luaL_error(state,
            "view.scrollToIndex cannot mutate scroll state during render");
    int offset = 0;
    int maximum = 0;
    bool changed = false;
    std::string error;
    const bool succeeded = d2d->engine->RuntimeScrollViewToIndex(
        BoundWidgetId(state), key, static_cast<std::size_t>(index),
        alignment, offset, maximum, changed, error);
    return PushViewScrollResult(
        state, succeeded, offset, maximum, changed, error);
}

int lua_WidgetOpenDialog(lua_State* L)
{
    LuaWidgetPanelRequest request;
    request.surface = "dialog";
    request.height = 420;
    request.dismissOnOutside = false;
    std::string error;
    if (!ReadWidgetPanelRequest(L, request, error))
        return luaL_error(L, "widget.openDialog: %s", error.c_str());
    auto* s = GetD2D(L);
    if (s && s->engine)
    {
        request.widgetId = BoundWidgetId(L);
        s->engine->RuntimeOpenWidgetDialog(std::move(request));
    }
    return 0;
}

int lua_WidgetOpenPopover(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    LuaWidgetPanelRequest request;
    request.surface = "popover";
    request.width = 360;
    request.height = 280;
    std::string error;
    if (!ReadWidgetPanelRequest(L, request, error))
        return luaL_error(L, "widget.openPopover: %s", error.c_str());
    request.anchorKey = LuaReadStorageField(L, 1, "anchorKey");
    const auto placement = LuaReadStorageField(L, 1, "placement");
    if (!placement.empty()) request.placement = placement;
    request.widgetId = BoundWidgetId(L);
    auto* s = GetD2D(L);
    const bool opened = s && s->engine &&
        s->engine->RuntimeOpenWidgetPopover(std::move(request));
    lua_pushboolean(L, opened ? 1 : 0);
    return 1;
}

void WidgetEngine::CloseWidgetPanelSurface(
    const std::wstring& widgetId, std::string_view surface)
{
    const int index = FindWidget(widgetId);
    if (index < 0) return;
    auto& widget = widgets_[index];
    const std::string closingSurface = IsPanelSurface(surface)
        ? NormalizeWidgetSurface(surface)
        : NormalizeWidgetSurface(widget.panelSurface);
    CloseHostInputPanel(widgetId);
    widget.panelActive = false;
    widget.statusBarPanelMonitor = nullptr;
    widget.statusBarPanelDpi = 0;
    if (d2dState_)
        for (const char* closing : {"panel", "dialog", "popover"})
            d2dState_->packageImageCache.ForgetOwner(
                WideToUtf8(widgetId) + "|" + closing);
    if (d2dState_) d2dState_->textLayoutCache.Erase(widgetId, closingSurface);
    ApplyWidgetHostVisibility(
        widget, widget.desktopVisible || widget.HasVisibleAuxiliarySurface() ||
            widget.keepRuntimeActiveForHiddenPage);
    widget.panelSurface = "panel";
    widget.panelInitialKeyboardFocusPending = false;
    widget.panelViewTransitions.Clear();
    widget.panelViewTransitionFramePending = false;
    widget.panelViewKeyboardFocusKey.clear();
    widget.panelViewFocusCueVisible = false;
    widget.panelInteractionRegions.CancelPointerPress();
    widget.panelInteractionRegions.ForgetExpandedSelects();
    const auto transition = widget.panelInteractionRegions.ClearHover();
    if (transition.Changed())
        DispatchInteractionTransition(
            widget, transition, 0, 0, closingSurface);
    std::erase_if(widget.hostControls, [](const auto& control) {
        return IsPanelSurface(control.surface) && !snowdesktop::widget_runtime::IsFloatingSurface(control.surface);
    });
    std::erase_if(pressedViewKeyTargets_,
        [&widgetId](const auto& entry) {
            return entry.second.widgetId == widgetId &&
                IsPanelSurface(entry.second.surface) && !snowdesktop::widget_runtime::IsFloatingSurface(entry.second.surface);
        });
}

LuaWidgetTheme WidgetEngine::RuntimeGetWidgetTheme(const std::wstring& widgetId) const
{
    int idx = FindWidget(widgetId);
    auto desktop = idx >= 0 ? widgets_[idx].theme : LuaWidgetTheme{};
    const auto surface = d2dState_ && d2dState_->currentWidgetId == widgetId
        ? CurrentWidgetSurface(d2dState_) : std::string_view("desktop");
    if (d2dState_ && d2dState_->currentWidgetId == widgetId && d2dState_->barSurface &&
        d2dState_->barSurface->contentTheme >= 0)
        desktop.contentTheme = d2dState_->barSurface->contentTheme;
    if (idx >= 0 && snowdesktop::widget_runtime::IsFloatingSurface(surface))
    {
        auto it = widgets_[idx].floating.find(surface);
        if (it == widgets_[idx].floating.end()) return desktop;
        const auto& window = it->second.window;
        auto theme = window.options.popup && floatingTheme_ ? *floatingTheme_ : desktop;
        theme.cornerRadius = static_cast<float>(window.cornerRadius);
        return theme;
    }
    return snowdesktop::widget_runtime::ResolveSurfaceTheme(
        desktop, panelTheme_ ? &*panelTheme_ : nullptr, surface);
}

void WidgetEngine::SetPanelTheme(const PersonalizationSettings& appearance, int cornerRadius, bool floating)
{
    const auto rgb = [](float r, float g, float b) {
        const auto byte = [](float v) {
            return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        return (byte(r) << 16) | (byte(g) << 8) | byte(b);
    };
    LuaWidgetTheme theme;
    theme.bg = rgb(appearance.widgetBgR, appearance.widgetBgG, appearance.widgetBgB);
    theme.border = rgb(appearance.widgetBorderR, appearance.widgetBorderG, appearance.widgetBorderB);
    theme.alpha = appearance.widgetAlpha;
    theme.borderAlpha = appearance.widgetBorderAlpha;
    theme.gradientEndA = appearance.gradientEndA;
    theme.cornerRadius = static_cast<float>(cornerRadius);
    theme.contentTheme = appearance.contentTheme;
    (floating ? floatingTheme_ : panelTheme_) = theme;
}

void WidgetEngine::SetWidgetTheme(const std::wstring& widgetId, const LuaWidgetTheme& theme)
{
    int idx = FindWidget(widgetId);
    if (idx >= 0)
    {
        auto& widget = widgets_[idx];
        widget.theme = theme;
        widget.barPresentation.statusRevision = widget.barPresentation.dockRevision = ++barRevision_;
    }
}

void WidgetEngine::SetWidgetLayoutMetrics(
    const std::wstring& widgetId,
    int columns, int rows, int cellWidth, int cellHeight,
    int gapY, int barHeight,
    DWRITE_FONT_WEIGHT fontWeight, float semanticCuScale,
    const snowdesktop::widget_runtime::SemanticUiMetricTokens&
        semanticUiMetrics)
{
    const int index = FindWidget(widgetId);
    const auto metrics = snowdesktop::widget_runtime::NormalizeLayoutMetrics(
            cellWidth, cellHeight, gapY, barHeight,
            fontWeight, semanticCuScale, semanticUiMetrics);
    if (index >= 0)
        widgets_[index].layoutMetrics = metrics;
    // A package chunk and its setup callback may query ui.metrics() before the
    // LuaWidget has entered widgets_. Keep the pending execution state aligned
    // with the instance and span that the host is about to load.
    if (d2dState_)
    {
        snowdesktop::widget_runtime::ApplyLayoutSpan(
            *d2dState_, columns, rows);
        snowdesktop::widget_runtime::ApplyLayoutMetrics(*d2dState_, metrics);
    }
}

void WidgetEngine::SetWidgetSurfaceContext(
    const std::wstring& widgetId,
    const LuaWidgetSurfaceContext& context)
{
    const int index = FindWidget(widgetId);
    if (index < 0) return;
    widgets_[index].surfaceContext = context;
    widgets_[index].surfaceContext.dpiX =
        std::max<UINT>(USER_DEFAULT_SCREEN_DPI, context.dpiX);
    widgets_[index].surfaceContext.dpiY =
        std::max<UINT>(USER_DEFAULT_SCREEN_DPI, context.dpiY);
}

void WidgetEngine::SetDesktopImageSpinOutput(
    snowdesktop::widget_runtime::WidgetImageSpin* output)
{
    if (d2dState_) d2dState_->desktopImageSpin = output;
}

void WidgetEngine::SetDesktopSurfacePaintOutput(
    snowdesktop::widget_runtime::WidgetSurfacePaint* output)
{
    if (d2dState_) d2dState_->desktopSurfacePaint = output;
}

LuaWidgetContextState WidgetEngine::RuntimeGetWidgetContextState(
    const std::wstring& widgetId) const
{
    LuaWidgetContextState result;
    const int index = FindWidget(widgetId);
    if (index < 0) return result;
    const LuaWidget& widget = widgets_[index];
    result.surface = widget.surfaceContext;
    if (d2dState_ && d2dState_->currentWidgetId == widgetId)
    {
        const auto applyMonitor = [&result](HMONITOR source, UINT dpi) {
            result.surface = {};
            result.surface.dpiX = result.surface.dpiY = dpi ? dpi : USER_DEFAULT_SCREEN_DPI;
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (source && GetMonitorInfoW(source, &monitor))
            {
                result.surface.monitorAvailable = true;
                result.surface.monitorBounds = monitor.rcMonitor;
                result.surface.workArea = monitor.rcWork;
                result.surface.primaryMonitor = (monitor.dwFlags & MONITORINFOF_PRIMARY) != 0;
            }
        };
        if (const auto* bar = d2dState_->barSurface)
        {
            applyMonitor(bar->monitor, bar->dpi);
        }
        else if (auto it = widget.floating.find(CurrentWidgetSurface(d2dState_)); it != widget.floating.end())
        {
            applyMonitor(it->second.statusBarPanelMonitor, it->second.statusBarPanelDpi);
            result.visible = it->second.window.visible || (widget.panelFrameOpen && !it->second.window.closing);
            result.focused = it->second.window.focused;
            result.preview = widget.preview;
            return result;
        }
        else if (widget.panelActive && widget.statusBarPanelMonitor &&
            CurrentWidgetSurface(d2dState_) == widget.panelSurface)
            applyMonitor(widget.statusBarPanelMonitor, widget.statusBarPanelDpi);
    }
    result.visible = widget.hostVisible;
    result.preview = widget.preview;
    result.focused = !widget.viewKeyboardFocusKey.empty() ||
        !widget.panelViewKeyboardFocusKey.empty() ||
        HasFocusedHostInputFor(widgetId);
    result.selected = widgetSelectedProvider_
        ? widgetSelectedProvider_(widgetId) : false;
    return result;
}

void WidgetEngine::RuntimeOpenWidgetSettings(const std::wstring& widgetId)
{
    if (snowdesktop::widget_runtime::IsDryLoad()) return;
    if (openWidgetSettingsCallback_)
        openWidgetSettingsCallback_(widgetId, L"");
}

void WidgetEngine::PrepareWidgetPanelFocus(const std::wstring& widgetId, bool focusOnOpen)
{
    if (const int index = FindWidget(widgetId); index >= 0)
    {
        widgets_[index].panelInitialKeyboardFocusPending = focusOnOpen;
        widgets_[index].panelViewKeyboardFocusKey.clear();
        widgets_[index].panelViewFocusCueVisible = false;
    }
}

std::optional<WidgetBarPresentation> WidgetEngine::GetBarPresentation(
    const std::wstring& widgetId) const
{
    const int index = FindWidget(widgetId);
    if (index < 0 || !widgets_[index].valid || (widgets_[index].preview && !previewOnly_))
        return std::nullopt;
    const auto& presentation = widgets_[index].barPresentation;
    if (presentation.statusGlyph.empty() && !presentation.statusContent && !presentation.dock)
        return std::nullopt;
    return presentation;
}

LuaWidgetPanelRequest snowdesktop::widget_panel_layout::StatusPanel(
    const WidgetBarPresentation& presentation, UINT dpi, DockPosition edge)
{
    LuaWidgetPanelRequest request;
    request.title = presentation.title;
    request.surface = "popover";
    ApplyWidgetPanelOverrides(request, presentation.panelOptions);
    request.width = presentation.panelWidth;
    request.height = presentation.panelHeight;
    request.statusBarPanel = true;
    request.statusBarDpi = dpi;
    request.barPopupEdge = edge;
    return request;
}

bool WidgetEngine::OpenStatusBarWidgetPanel(const std::wstring& widgetId,
    const LuaWidgetBarPopupAnchor& anchor, HMONITOR monitor, UINT dpi, bool keyboard)
{
    if (previewOnly_ || snowdesktop::widget_runtime::IsDryLoad() || !openWidgetPanelCallback_ ||
        IsRectEmpty(&anchor.bounds))
        return false;
    const auto presentation = GetBarPresentation(widgetId);
    if (!presentation || !presentation->statusPanel)
        return false;
    auto request = snowdesktop::widget_panel_layout::StatusPanel(*presentation, dpi, anchor.edge);
    request.widgetId = widgetId;
    request.anchorKey = "__statusBarWidgetIcon";
    request.barOpenerKey = request.anchorKey;
    request.anchorRect = anchor.bounds;
    request.hasAnchor = true;
    request.focusOnOpen = keyboard;
    request.statusBarMonitor = monitor;
    request.barPopupOwner = anchor.owner;
    openWidgetPanelCallback_(request);
    return true;
}

void WidgetEngine::SetDockRegionFocus(const std::wstring& widgetId, HMONITOR monitor, std::string_view key)
{
    const int index = FindWidget(widgetId);
    if (index < 0) return;
    auto& frames = widgets_[index].dockFrames;
    const auto it = frames.find(monitor);
    if (it == frames.end() || it->second.focusedKey == key) return;
    it->second.focusedKey = key;
    RuntimeInvalidateHost(widgetId, {}, "dock");
}

bool WidgetEngine::RuntimeInvalidateDockContent(const std::wstring& widgetId, RECT local)
{
    const int index = FindWidget(widgetId);
    if (index < 0 || !WidgetDeclaresFeature(widgets_[index], "widget.invalidate.dockRect")) return false;
    RuntimeInvalidateHost(widgetId, local, "dock");
    return true;
}

std::vector<WidgetEngine::DockFocusTarget> WidgetEngine::DockFocusTargets(
    const std::wstring& widgetId, HMONITOR monitor) const
{
    std::vector<DockFocusTarget> targets;
    const int index = FindWidget(widgetId);
    if (index < 0 || !widgets_[index].barVisible) return targets;
    const auto& frames = widgets_[index].dockFrames;
    const auto bar = frames.find(monitor);
    if (bar == frames.end()) return targets;
    const auto& regions = bar->second.regions;
    for (auto key : regions.KeyboardFocusableKeys())
    {
        const auto* region = regions.Find(key);
        if (!region || !regions.ResolveAction(key, "click")) continue;
        const auto& shape = region->shape;
        RECT bounds{static_cast<LONG>(std::floor(shape.x)), static_cast<LONG>(std::floor(shape.y)),
            static_cast<LONG>(std::ceil(shape.x + shape.width)), static_cast<LONG>(std::ceil(shape.y + shape.height))};
        targets.push_back({std::move(key), bounds});
    }
    return targets;
}

bool WidgetEngine::InvokeWidgetBarAction(const std::wstring& widgetId, HMONITOR monitor,
    int localX, int localY, bool dock, const LuaWidgetBarPopupAnchor& popupAnchor, BarActivation activation, std::string_view keyboardKey)
{
    const int index = FindWidget(widgetId);
    if (index < 0 || !d2dState_) return false;
    auto& widget = widgets_[index];
    if (!widget.valid || widget.preview) return false;
    auto& frames = dock ? widget.dockFrames : widget.statusBarFrames;
    const auto found = frames.find(monitor);
    if (found == frames.end()) return false;
    auto& frame = found->second;
    const bool keyboard = activation == BarActivation::Keyboard;
    const float x = static_cast<float>(localX);
    const float y = static_cast<float>(localY);
    std::string targetKey;
    const auto* hit = activation == BarActivation::DoubleClick
        ? frame.regions.ActionAt(x, y, "doubleClick", &targetKey) : nullptr;
    const bool doubleClick = hit != nullptr;
    if (dock)
    {
        if (keyboard && !keyboardKey.empty())
        {
            if (!frame.regions.IsKeyboardFocusable(keyboardKey)) return false;
            targetKey = keyboardKey;
        }
        else if (!hit) targetKey = frame.regions.TargetAt(x, y);
        if (!frame.regions.ResolveAction(targetKey, doubleClick ? "doubleClick" : "click", x, y, keyboard ? 0 : 1))
            return false;
    }
    else
    {
        if (!hit)
            hit = keyboard
                ? frame.regions.FullFrameClickAction(static_cast<float>(frame.bounds.right - frame.bounds.left),
                    static_cast<float>(frame.bounds.bottom - frame.bounds.top), &targetKey)
                : frame.regions.ActionAt(x, y, "click", &targetKey);
        if (!hit) return false;
    }
    WidgetExecutionContextGuard contextGuard(d2dState_, widgetId);
    const WidgetBarSurfaceContext bar{monitor, frame.dpi, frame.vertical,
        &frame.regions, frame.contentTheme, frame.merged, &popupAnchor, targetKey, keyboard};
    const char* surface = dock ? "dock" : "statusBar";
    WidgetSurfaceScope surfaceScope(d2dState_, surface, false, {}, &bar);
    SetWidgetRectContext(d2dState_, frame.bounds);
    snowdesktop::widget_runtime::WidgetTrustedGestureScope gestureScope(
        trustedGestureState_, true);
    if (dock)
    {
        DispatchInteractionAction(widget, targetKey, doubleClick ? "doubleClick" : "click",
            localX, localY, keyboard ? 0 : 1, 0, doubleClick ? 2 : 1, false,
            keyboard ? "keyboard" : "pointer", 0, std::nullopt, std::nullopt, "dock");
        return true;
    }
    const auto action = *hit;
    return InvokeLifecycleEvent(widget, "action",
        [&](lua_State* state) {
            lua_pushlstring(state, action.id.data(), action.id.size());
            lua_setfield(state, -2, "id");
            PushInteractionValue(state, action.value);
            lua_setfield(state, -2, "value");
            lua_pushlstring(state, targetKey.data(), targetKey.size());
            lua_setfield(state, -2, "targetKey");
            lua_pushstring(state, doubleClick ? "doubleClick" : "click");
            lua_setfield(state, -2, "action");
            lua_pushstring(state, keyboard ? "keyboard" : "pointer");
            lua_setfield(state, -2, "source");
            lua_pushstring(state, surface);
            lua_setfield(state, -2, "surface");
            lua_pushboolean(state, 1);
            lua_setfield(state, -2, "trustedGesture");
            lua_pushinteger(state, localX);
            lua_setfield(state, -2, "x");
            lua_pushinteger(state, localY);
            lua_setfield(state, -2, "y");
            lua_pushinteger(state, keyboard ? 0 : 1);
            lua_setfield(state, -2, "button");
            lua_pushinteger(state, doubleClick ? 2 : 1);
            lua_setfield(state, -2, "clickCount");
        });
}

void WidgetEngine::RuntimeOpenWidgetPanel(LuaWidgetPanelRequest request)
{
    if (snowdesktop::widget_runtime::IsDryLoad() || !openWidgetPanelCallback_)
        return;
    const std::string_view sourceSurface = CurrentWidgetSurface(d2dState_);
    const bool trustedGesture = trustedGestureState_.Active();
    request.desktopGesture = trustedGesture && sourceSurface == "desktop";
    request.panelGesture = trustedGesture && sourceSurface == "panel";
    if (request.desktopGesture && d2dState_)
        request.desktopOpenerKey = d2dState_->desktopPopupOpenerKey;
    const int index = FindWidget(request.widgetId);
    const auto* bar = d2dState_ ? d2dState_->barSurface : nullptr;
    const bool barAnchored = bar && bar->popupAnchor;
    // In-place navigation keeps the original bar anchor in RefreshLuaWidgetPanel.
    // Inside the panel there is no longer a direct bar input context.
    const bool fromBarPanel = request.panelGesture && index >= 0 &&
        widgets_[index].PanelFor(sourceSurface).statusBarPanelMonitor != nullptr;
    const bool compact = barAnchored || fromBarPanel;
    ClampWidgetPopupSize(request, compact);
    if (barAnchored)
    {
        request.anchorRect = bar->popupAnchor->bounds;
        request.hasAnchor = true;
        request.barPopupEdge = bar->popupAnchor->edge;
        request.barPopupOwner = bar->popupAnchor->owner;
        request.statusBarMonitor = bar->monitor;
        request.statusBarDpi = bar->dpi;
        if (trustedGesture && !bar->popupOpenerKey.empty())
        {
            request.focusOnOpen = bar->keyboardPopup;
            request.barOpenerKey = sourceSurface;
            request.barOpenerKey += ':';
            request.barOpenerKey += bar->popupOpenerKey;
        }
    }
    else if (trustedGesture && snowdesktop::widget_runtime::IsFloatingSurface(sourceSurface))
        request.floatingGesture = true;
    else if (trustedGesture && IsPanelSurface(sourceSurface) && index >= 0)
    {
        const auto& widget = widgets_[index];
        float x = 0.0f, y = 0.0f;
        if (InteractionRegionsForSurface(widget, sourceSurface).LastPointer(x, y))
        {
            const LONG left = widget.PanelFor(sourceSurface).panelBounds.left + static_cast<LONG>(std::floor(x));
            const LONG top = widget.PanelFor(sourceSurface).panelBounds.top + static_cast<LONG>(std::floor(y));
            request.hasAnchor = true;
            request.anchorRect = {left, top, left, top};
        }
    }
    openWidgetPanelCallback_(request);
}

void WidgetEngine::RuntimeOpenWidgetDialog(LuaWidgetPanelRequest request)
{
    if (snowdesktop::widget_runtime::IsDryLoad() ||
        !openWidgetPanelCallback_)
        return;
    request.desktopGesture = trustedGestureState_.Active() &&
        CurrentWidgetSurface(d2dState_) == "desktop";
    if (request.desktopGesture && d2dState_)
        request.desktopOpenerKey = d2dState_->desktopPopupOpenerKey;
    ClampWidgetPopupSize(request, false);
    request.modal = true;
    openWidgetPanelCallback_(request);
}

bool WidgetEngine::RuntimeOpenWidgetPopover(LuaWidgetPanelRequest request)
{
    if (snowdesktop::widget_runtime::IsDryLoad() ||
        !openWidgetPanelCallback_ ||
        !trustedGestureState_.Active() || request.anchorKey.empty() ||
        CurrentWidgetSurface(d2dState_) != "desktop")
        return false;
    if (!SupportedPopoverPlacement(request.placement)) return false;
    const int index = FindWidget(request.widgetId);
    if (index < 0 || !widgets_[index].valid ||
        widgets_[index].preview)
        return false;
    const auto* anchor =
        widgets_[index].interactionRegions.Find(request.anchorKey);
    if (!anchor || !anchor->enabled)
        return false;
    float left = anchor->shape.x;
    float top = anchor->shape.y;
    float right = anchor->shape.x + anchor->shape.width;
    float bottom = anchor->shape.y + anchor->shape.height;
    if (anchor->shape.type ==
        snowdesktop::widget_runtime::InteractionShapeType::Circle)
    {
        left = anchor->shape.x - anchor->shape.radius;
        top = anchor->shape.y - anchor->shape.radius;
        right = anchor->shape.x + anchor->shape.radius;
        bottom = anchor->shape.y + anchor->shape.radius;
    }
    if (anchor->clip)
    {
        left = std::max(left, anchor->clip->x);
        top = std::max(top, anchor->clip->y);
        right = std::min(right,
            anchor->clip->x + anchor->clip->width);
        bottom = std::min(bottom,
            anchor->clip->y + anchor->clip->height);
    }
    if (right <= left || bottom <= top)
        return false;
    const RECT ownerBounds = widgets_[index].lastBounds;
    request.desktopGesture = trustedGestureState_.Active() &&
        CurrentWidgetSurface(d2dState_) == "desktop";
    request.anchorRect = {
        ownerBounds.left + static_cast<LONG>(std::floor(left)),
        ownerBounds.top + static_cast<LONG>(std::floor(top)),
        ownerBounds.left + static_cast<LONG>(std::ceil(right)),
        ownerBounds.top + static_cast<LONG>(std::ceil(bottom))
    };
    request.hasAnchor = true;
    ClampWidgetPopupSize(request, false);
    openWidgetPanelCallback_(request);
    return true;
}

void WidgetEngine::RuntimeCloseWidgetPanel(
    const std::wstring& widgetId)
{
    if (!snowdesktop::widget_runtime::IsDryLoad() && closeWidgetPanelCallback_)
        closeWidgetPanelCallback_(widgetId);
}

bool WidgetEngine::RuntimeSubmitNativeMarquee(
    const std::wstring& widgetId,
    LuaWidget::NativeMarqueeText marquee, std::string& error)
{
    const int index = FindWidget(widgetId);
    if (index < 0)
    {
        error = "host widget instance is unavailable";
        return false;
    }
    auto& widget = widgets_[index];
    const auto target = CurrentWidgetSurface(d2dState_);
    LuaWidget::NativeMarqueeSurface* recording = nullptr;
    if (target == "desktop" && WidgetDeclaresNativeMarquee(widget))
        recording = &widget.desktopMarquee;
    else if (d2dState_->barSurface &&
        ((target == "dock" && WidgetDeclaresFeature(widget, "draw.marqueeText.dock")) ||
         (target == "statusBar" && WidgetDeclaresFeature(widget, "draw.marqueeText.statusBar"))))
    {
        auto& frames = target == "dock" ? widget.dockFrames : widget.statusBarFrames;
        const auto it = frames.find(d2dState_->barSurface->monitor);
        if (it != frames.end() && it->second.marquee)
            recording = &*it->second.marquee;
    }
    if (!recording)
    {
        error = "declare draw.marqueeText for desktop, draw.marqueeText.dock for Dock or draw.marqueeText.statusBar for status bar";
        return false;
    }
    auto& surface = *recording;
    if (!surface.collecting)
    {
        error = "the API is only available while the host records render()";
        return false;
    }
    if (surface.pendingMarquees.size() >= 32)
    {
        error = "a render may submit at most 32 marquee texts";
        return false;
    }
    if (std::any_of(surface.pendingMarquees.begin(),
            surface.pendingMarquees.end(), [&marquee](const auto& value) {
                return value.key == marquee.key;
            }))
    {
        error = "duplicate key: " + marquee.key;
        return false;
    }
    surface.pendingMarquees.push_back(std::move(marquee));
    error.clear();
    return true;
}

bool WidgetEngine::RuntimeSubmitInteractionRegion(
    const std::wstring& widgetId,
    snowdesktop::widget_runtime::InteractionRegion region,
    std::string& error)
{
    const int index = FindWidget(widgetId);
    if (index < 0)
    {
        error = "interaction regions require API v2";
        return false;
    }
    if (d2dState_ && d2dState_->barSurface)
    {
        const auto* bar = d2dState_->barSurface;
        if (!bar->regions)
        {
            error = "interaction regions require a bar render frame";
            return false;
        }
        return bar->regions->Submit(std::move(region), error);
    }
    auto& regions = InteractionRegionsForSurface(
        widgets_[index], CurrentWidgetSurface(d2dState_));
    return regions.Submit(
        std::move(region), error);
}

bool WidgetEngine::RuntimeInteractionHovered(
    const std::wstring& widgetId, std::string_view key) const
{
    const int index = FindWidget(widgetId);
    if (d2dState_ && d2dState_->barSurface)
        return index >= 0 && d2dState_->barSurface->regions &&
            d2dState_->barSurface->regions->IsHovered(key);
    return index >= 0 &&
        InteractionRegionsForSurface(widgets_[index],
            CurrentWidgetSurface(d2dState_)).IsHovered(key);
}

bool WidgetEngine::RuntimeInteractionPressed(
    const std::wstring& widgetId, std::string_view key) const
{
    const int index = FindWidget(widgetId);
    if (d2dState_ && d2dState_->barSurface)
        return index >= 0 && d2dState_->barSurface->regions &&
            d2dState_->barSurface->regions->IsPressed(key);
    return index >= 0 &&
        InteractionRegionsForSurface(widgets_[index],
            CurrentWidgetSurface(d2dState_)).IsPressed(key);
}

bool WidgetEngine::RuntimeInteractionFocused(
    const std::wstring& widgetId, std::string_view key) const
{
    const int index = FindWidget(widgetId);
    if (d2dState_ && d2dState_->barSurface)
    {
        if (index < 0 || key.empty() || CurrentWidgetSurface(d2dState_) != "dock") return false;
        const auto& frames = widgets_[index].dockFrames;
        const auto frame = frames.find(d2dState_->barSurface->monitor);
        return frame != frames.end() && frame->second.focusedKey == key;
    }
    return index >= 0 && !key.empty() &&
        ViewFocusForSurface(widgets_[index],
            CurrentWidgetSurface(d2dState_)) == key;
}
