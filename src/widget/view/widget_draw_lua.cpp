#include "widget_draw_lua.h"
#include "ui/render/d2d_color_text.h"

#include "widget_draw_geometry.h"
#include "widget_native_marquee.h"
#include "common/utf8.h"
#include "common/utils.h"
#include "widget/runtime/lua_runtime.h"

#include <d2d1_1.h>
#include <dwrite_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" {
#include <lauxlib.h>
}

namespace snowdesktop::widget_runtime
{
using Microsoft::WRL::ComPtr;
using snowdesktop::lua_runtime::LuaTableIsContiguousArray;
using snowdesktop::lua_runtime::LuaTableUsesOnlyFields;

namespace
{
const char kLuaDrawContextKey = 0;

enum class TextInkAnchor { Origin, Start, Center, End };

TextInkAnchor ReadTextInkAnchor(lua_State* state, int index, const char* axis)
{
    static const char* const names[] = { "start", "center", "end", nullptr };
    lua_pushstring(state, axis);
    lua_rawget(state, index);
    const auto anchor = lua_isnil(state, -1) ? TextInkAnchor::Origin
        : static_cast<TextInkAnchor>(1 + luaL_checkoption(state, -1, nullptr, names));
    lua_pop(state, 1);
    return anchor;
}

bool HasOnlyTextInkAnchorFields(lua_State* state, int index)
{
    std::string error;
    return LuaTableUsesOnlyFields(state, index, { "x", "y" },
        "draw.text.inkAlignment", error);
}

float TextInkAnchorOffset(TextInkAnchor anchor, float start, float end)
{
    switch (anchor)
    {
    case TextInkAnchor::Start: return start;
    case TextInkAnchor::Center: return (start + end) * 0.5f;
    case TextInkAnchor::End: return end;
    default: return 0.0f;
    }
}

// Layout is shared by measurement and painting. Ink anchors still position
// the resulting glyphs, independently of alignment inside the layout box.
struct TextLayoutStyle
{
    DWRITE_FONT_WEIGHT weight{};
    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;
    DWRITE_PARAGRAPH_ALIGNMENT vertical = DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
    float lineHeight = 0, baseline = 0, digitWidth = 0;

    void Apply(IDWriteTextLayout* layout, std::wstring_view text) const
    {
        layout->SetTextAlignment(align);
        layout->SetParagraphAlignment(vertical);
        if (lineHeight > 0) layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineHeight, baseline);
        if (digitWidth == 0) return;
        ComPtr<IDWriteTextLayout1> advanced;
        if (FAILED(layout->QueryInterface(IID_PPV_ARGS(&advanced)))) return;
        advanced->SetPairKerning(FALSE, {0, static_cast<UINT32>(text.size())});
        constexpr std::wstring_view digits = L"0123456789";
        for (auto i = text.find_first_of(digits); i != text.npos;)
        {
            const auto end = std::min(text.size(), text.find_first_not_of(digits, i));
            advanced->SetCharacterSpacing(0, 0, digitWidth,
                {static_cast<UINT32>(i), static_cast<UINT32>(end - i)});
            i = text.find_first_of(digits, end);
        }
    }
};

TextLayoutStyle ReadTextStyle(lua_State* L, int index, bool options)
{
    TextLayoutStyle style;
    if (lua_isnoneornil(L, index)) return style;
    luaL_checktype(L, index, LUA_TTABLE);
    std::string error;
    const bool valid = options
        ? LuaTableUsesOnlyFields(L, index, {"fontSize", "width", "height", "bold", "singleLine", "font",
            "weight", "align", "vertical", "lineHeight", "baseline", "digitWidth"}, "text layout", error)
        : LuaTableUsesOnlyFields(L, index, {"weight", "align", "vertical", "lineHeight", "baseline", "digitWidth"},
            "text layout", error);
    if (!valid)
        luaL_argerror(L, index, error.c_str());
    const auto number = [&](const char* key, float fallback) {
        lua_getfield(L, index, key);
        const float value = static_cast<float>(luaL_optnumber(L, -1, fallback));
        lua_pop(L, 1);
        if (!std::isfinite(value) || value < 0 || value > 4096) luaL_argerror(L, index, "invalid text metric");
        return value;
    };
    lua_getfield(L, index, "weight");
    if (!lua_isnil(L, -1))
    {
        const auto weight = luaL_checkinteger(L, -1);
        if (weight < 1 || weight > 999) luaL_argerror(L, index, "weight must be 1 to 999");
        style.weight = static_cast<DWRITE_FONT_WEIGHT>(weight);
    }
    lua_pop(L, 1);
    static const char* const names[] = {"start", "end", "center", nullptr};
    lua_getfield(L, index, "align");
    style.align = static_cast<DWRITE_TEXT_ALIGNMENT>(luaL_checkoption(L, -1, "start", names));
    lua_pop(L, 1);
    lua_getfield(L, index, "vertical");
    style.vertical = static_cast<DWRITE_PARAGRAPH_ALIGNMENT>(luaL_checkoption(L, -1, "start", names));
    lua_pop(L, 1);
    style.lineHeight = number("lineHeight", 0);
    style.baseline = number("baseline", style.lineHeight * .8f);
    style.digitWidth = number("digitWidth", 0);
    if (style.baseline > style.lineHeight) luaL_argerror(L, index, "baseline exceeds lineHeight");
    return style;
}

std::optional<std::wstring> ResolveDrawFont(lua_State* state, int index)
{
    const auto* context = GetLuaDrawContext(state);
    return context && context->services
        ? context->services->resolveFont(state, index) : std::nullopt;
}

// Both immediate APIs build a layout through this path. Only the positional
// forms retain their historical, different default measurement/paint extents.
struct ImmediateTextLayout
{
    TextLayoutStyle style;
    std::optional<std::wstring> font;
    float size = 14;
    bool bold = false;
    bool noWrap = false;
    bool styled = false;
    bool directDraw = false;
    WidgetTextLayoutCache::Options box{};

    IDWriteTextFormat* Format(LuaDrawContext* context) const
    {
        return GetCachedTextFormat(context, size,
            style.weight ? style.weight : (bold ? DWRITE_FONT_WEIGHT_BOLD : context->itemFontWeight),
            false, noWrap ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP,
            false, false, false, font ? &*font : nullptr);
    }

    ComPtr<IDWriteTextLayout> Create(LuaDrawContext* context, IDWriteTextFormat* format,
        std::wstring_view text) const
    {
        ComPtr<IDWriteTextLayout> layout;
        context->dwrite->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
            format, box.width, box.height, &layout);
        if (layout && styled) style.Apply(layout.Get(), text);
        if (layout && box.overflow == ViewTextOverflow::Ellipsis)
        {
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(context->dwrite->CreateEllipsisTrimmingSign(format, &ellipsis)) && ellipsis)
            {
                DWRITE_TRIMMING trimming{};
                trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
                layout->SetTrimming(&trimming, ellipsis.Get());
            }
        }
        return layout;
    }
};

ImmediateTextLayout ReadImmediateTextLayout(lua_State* L, bool measure)
{
    ImmediateTextLayout layout;
    const int index = measure ? 2 : 4;
    const bool options = lua_istable(L, index);
    if (options && lua_gettop(L) > (measure ? 2 : 7))
        luaL_argerror(L, index, "cannot mix text layout options and positional metrics");
    const int styleIndex = options ? index : (measure ? 6 : 13);
    layout.style = ReadTextStyle(L, styleIndex, options);
    layout.styled = options
        ? layout.style.align != DWRITE_TEXT_ALIGNMENT_LEADING ||
            layout.style.vertical != DWRITE_PARAGRAPH_ALIGNMENT_NEAR ||
            layout.style.lineHeight > 0 || layout.style.digitWidth > 0
        : !lua_isnoneornil(L, styleIndex);
    float width = 0, height = 0;
    int fontIndex = measure ? 5 : 11;
    if (options)
    {
        const auto metric = [&](const char* key, float fallback) {
            lua_getfield(L, index, key);
            if (lua_isnil(L, -1))
            {
                lua_pop(L, 1);
                return fallback;
            }
            if (lua_type(L, -1) != LUA_TNUMBER) luaL_argerror(L, index, "expected a numeric text metric");
            const float value = static_cast<float>(lua_tonumber(L, -1));
            lua_pop(L, 1);
            if (!std::isfinite(value) || value <= 0 || value > 1'000'000.0f)
                luaL_argerror(L, index, "text metrics must be finite, positive and bounded");
            return value;
        };
        const auto flag = [&](const char* key) {
            lua_getfield(L, index, key);
            if (!lua_isnil(L, -1) && !lua_isboolean(L, -1)) luaL_argerror(L, index, "expected a boolean text option");
            const bool value = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return value;
        };
        layout.size = metric("fontSize", 14);
        width = metric("width", 4096);
        height = metric("height", 0);
        layout.bold = flag("bold");
        layout.noWrap = flag("singleLine");
        lua_getfield(L, index, "font");
        fontIndex = lua_gettop(L);
    }
    else
    {
        layout.size = static_cast<float>(luaL_optnumber(L, index, 14));
        width = static_cast<float>(luaL_optnumber(L, measure ? 3 : 6, 0));
        layout.bold = lua_toboolean(L, measure ? 4 : 7) != 0;
        layout.noWrap = !measure && width > 0 && lua_toboolean(L, 8) != 0;
        if (!measure) height = static_cast<float>(luaL_optnumber(L, 9, 0));
    }
    if (!lua_isnoneornil(L, fontIndex))
    {
        layout.font = ResolveDrawFont(L, fontIndex);
        if (!layout.font)
            luaL_error(L, "%s: invalid font resource handle", measure ? "draw.measureText" : "draw.text");
    }
    if (options) lua_pop(L, 1);

    layout.box.width = width > 0 ? width : (measure ? 4096.0f : 800.0f);
    if (!options && measure) layout.box.height = 4096.0f;
    else if (width <= 0) layout.box.height = 200.0f;
    else if (height > 0) layout.box.height = height;
    else if (layout.noWrap) layout.box.height = std::max(layout.size * 1.35f, layout.size + 4.0f);
    else layout.box.height = options ? 100000.0f : 5000.0f;
    layout.box.overflow = width > 0 && (layout.noWrap || height > 0)
        ? ViewTextOverflow::Ellipsis : ViewTextOverflow::Clip;
    layout.directDraw = width <= 0 && !layout.styled;
    return layout;
}
}

LuaDrawContext* GetLuaDrawContext(lua_State* state)
{
    lua_rawgetp(state, LUA_REGISTRYINDEX, &kLuaDrawContextKey);
    auto* context = static_cast<LuaDrawContext*>(lua_touserdata(state, -1));
    lua_pop(state, 1);
    return context;
}

void BindLuaDrawContext(lua_State* state, LuaDrawContext* context,
    const LuaDrawHostServices& services)
{
    if (context) context->services = &services;
    lua_pushlightuserdata(state, context);
    lua_rawsetp(state, LUA_REGISTRYINDEX, &kLuaDrawContextKey);
}

int lua_DrawText(lua_State* L)
{
    float x = static_cast<float>(luaL_checknumber(L, 1));
    float y = static_cast<float>(luaL_checknumber(L, 2));
    const char* text = luaL_checkstring(L, 3);
    const bool optionsTable = lua_istable(L, 4);
    const auto spec = ReadImmediateTextLayout(L, false);
    const int color = static_cast<int>(luaL_optinteger(L, 5, 0xFFFFFF));
    const float alpha = static_cast<float>(luaL_optnumber(L, optionsTable ? 6 : 10, 1.0));
    const int anchorIndex = optionsTable ? 7 : 12;
    TextInkAnchor inkX = TextInkAnchor::Origin;
    TextInkAnchor inkY = TextInkAnchor::Origin;
    if (!lua_isnoneornil(L, anchorIndex))
    {
        luaL_checktype(L, anchorIndex, LUA_TTABLE);
        if (!HasOnlyTextInkAnchorFields(L, anchorIndex))
            return luaL_argerror(L, anchorIndex, "expected only x and y ink anchors");
        inkX = ReadTextInkAnchor(L, anchorIndex, "x");
        inkY = ReadTextInkAnchor(L, anchorIndex, "y");
    }
    const bool alignInk = inkX != TextInkAnchor::Origin ||
        inkY != TextInkAnchor::Origin;

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx || !s->dwrite) return 0;

    IDWriteTextFormat* format = spec.Format(s);
    if (!format) return 0;
    const auto wtext = Utf8ToWide(text);

    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color, alpha);
    if (!brush) return 0;

    float bx = x + s->widgetRect.left;
    float by = y + s->widgetRect.top;

    if (!spec.directDraw || alignInk)
    {
        ComPtr<IDWriteTextLayout> layout;
        const auto create = [&]() { return spec.Create(s, format, wtext); };
        if (!spec.styled && CurrentWidgetSurface(s) == "dock")
        {
            const auto& options = spec.box;
            // Alternating Dock sizes must not evict each other's layout for
            // the same label. Keep the slot short for fractional DPI values.
            // Resolve still checks the exact format and unrounded dimensions.
            const auto slot = std::format("dock/{:.2f}x{:.2f}@{:.2f}", options.width, options.height, spec.size);
            layout = s->textLayoutCache.Resolve(s->currentWidgetId, slot, text, format, options,
                wtext, {}, create);
        }
        else layout = create();
        if (layout)
        {
            D2D1_RECT_F ink{};
            if (alignInk && GetTextLayoutInkBounds(*layout.Get(), ink) &&
                ink.right > ink.left && ink.bottom > ink.top)
            {
                bx -= TextInkAnchorOffset(inkX, ink.left, ink.right);
                by -= TextInkAnchorOffset(inkY, ink.top, ink.bottom);
            }
            DrawColorTextLayout(s->ctx, D2D1::Point2F(bx, by), layout.Get(), brush);
        }
    }
    else
    {
        D2D1_RECT_F rect = { bx, by, bx + 800, by + 200 };
        DrawColorText(s->ctx, wtext.c_str(), static_cast<UINT32>(wtext.size()),
            format, rect, brush);
    }
    return 0;
}

int lua_MeasureText(lua_State* L)
{
    const char* text = luaL_checkstring(L, 1);
    const auto spec = ReadImmediateTextLayout(L, true);
    auto pushSize = [&](float width, float height,
        const std::optional<D2D1_RECT_F>& ink = std::nullopt) {
        lua_createtable(L, 0, ink ? 3 : 2);
        lua_pushnumber(L, width);
        lua_setfield(L, -2, "width");
        lua_pushnumber(L, height);
        lua_setfield(L, -2, "height");
        if (ink)
        {
            lua_createtable(L, 0, 4);
            lua_pushnumber(L, ink->left);
            lua_setfield(L, -2, "left");
            lua_pushnumber(L, ink->top);
            lua_setfield(L, -2, "top");
            lua_pushnumber(L, std::max(0.0f, ink->right - ink->left));
            lua_setfield(L, -2, "width");
            lua_pushnumber(L, std::max(0.0f, ink->bottom - ink->top));
            lua_setfield(L, -2, "height");
            lua_setfield(L, -2, "ink");
        }
        return 1;
    };

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->dwrite)
        return pushSize(0.0f, 0.0f);

    IDWriteTextFormat* format = spec.Format(s);
    if (!format) return pushSize(0.0f, 0.0f);
    const auto layout = spec.Create(s, format, Utf8ToWide(text));
    if (!layout) return pushSize(0.0f, spec.size);

    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    D2D1_RECT_F ink{};
    if (GetTextLayoutInkBounds(*layout.Get(), ink))
    {
        return pushSize(metrics.widthIncludingTrailingWhitespace,
            metrics.height, metrics.width > 0.0f ? ink : D2D1_RECT_F{});
    }
    return pushSize(metrics.widthIncludingTrailingWhitespace, metrics.height);
}

int lua_DrawRect(lua_State* L)
{
    float x = static_cast<float>(luaL_checknumber(L, 1));
    float y = static_cast<float>(luaL_checknumber(L, 2));
    float w = static_cast<float>(luaL_checknumber(L, 3));
    float h = static_cast<float>(luaL_checknumber(L, 4));
    int color = static_cast<int>(luaL_optinteger(L, 5, 0xFFFFFF));
    float radius = static_cast<float>(luaL_optnumber(L, 6, 0));
    float alpha = static_cast<float>(luaL_optnumber(L, 7, 1.0));

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx) return 0;

    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color, alpha);
    if (!brush) return 0;

    D2D1_RECT_F rect = { x + s->widgetRect.left, y + s->widgetRect.top,
        x + s->widgetRect.left + w, y + s->widgetRect.top + h };
    if (radius > 0)
    {
        D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(rect, radius, radius);
        s->ctx->FillRoundedRectangle(rounded, brush);
    }
    else
    {
        s->ctx->FillRectangle(rect, brush);
    }
    return 0;
}

int lua_DrawPushClip(lua_State* L)
{
    float x = static_cast<float>(luaL_checknumber(L, 1));
    float y = static_cast<float>(luaL_checknumber(L, 2));
    float width = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 3)));
    float height = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 4)));
    float fadeLength = 0.0f;
    float offset = 0.0f;
    float maximum = 0.0f;
    bool horizontal = false;
    bool interaction = false;
    if (!lua_isnoneornil(L, 5))
    {
        luaL_checktype(L, 5, LUA_TTABLE);
        lua_getfield(L, 5, "interaction");
        if (!lua_isnil(L, -1) && !lua_isboolean(L, -1))
            return luaL_argerror(L, 5, "interaction must be a boolean");
        interaction = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (interaction)
        {
            lua_getfield(L, LUA_REGISTRYINDEX, "draw.clip.interaction");
            const bool declared = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (!declared)
                return luaL_error(L, "draw.pushClip: declare draw.clip.interaction for interaction=true");
        }
        if (interaction && (!std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(x + width) || !std::isfinite(y + height)))
            return luaL_error(L, "draw.pushClip: interaction requires finite coordinates");
        lua_getfield(L, 5, "fadeLength");
        fadeLength = static_cast<float>(luaL_optnumber(L, -1, 0.0));
        lua_pop(L, 1);
        if (!std::isfinite(fadeLength) || fadeLength < 0.0f || fadeLength > 4096.0f)
            return luaL_argerror(L, 5, "fadeLength must be between 0 and 4096");
        if (fadeLength > 0.0f)
        {
            lua_getfield(L, 5, "scroll");
            if (!lua_istable(L, -1))
                return luaL_argerror(L, 5, "fadeLength requires a scroll state from interaction.scrollList");
            lua_getfield(L, -1, "offset");
            offset = static_cast<float>(luaL_checkinteger(L, -1));
            lua_pop(L, 1);
            lua_getfield(L, -1, "maximum");
            maximum = static_cast<float>(luaL_checkinteger(L, -1));
            lua_pop(L, 1);
            lua_getfield(L, -1, "orientation");
            horizontal = std::string_view(luaL_optstring(L, -1, "vertical")) == "horizontal";
            lua_pop(L, 2);
            offset = std::clamp(offset, 0.0f, std::max(0.0f, maximum));
        }
    }
    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx) return 0;
    D2D1_RECT_F clip = D2D1::RectF(
        s->widgetRect.left + x,
        s->widgetRect.top + y,
        s->widgetRect.left + x + width,
        s->widgetRect.top + y + height);
    if (!s->immediateClipRects.empty())
    {
        const auto& parent = s->immediateClipRects.back();
        clip.left = std::max(clip.left, parent.left);
        clip.top = std::max(clip.top, parent.top);
        clip.right = std::min(clip.right, parent.right);
        clip.bottom = std::min(clip.bottom, parent.bottom);
    }
    s->immediateClipRects.push_back(clip);
    if (interaction)
        s->PushInteractionClip(D2D1::RectF(x, y, x + width, y + height));
    s->PushContentClip(clip, s->backgroundLayerActive ? 0.0f : fadeLength,
        offset, maximum, horizontal);
    return 0;
}

int lua_DrawPopClip(lua_State* L)
{
    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx || s->widgetClipDepth <= 0) return 0;
    s->PopContentClip();
    s->PopImmediateClip();
    return 0;
}

int lua_DrawStrokeRect(lua_State* L)
{
    float x = static_cast<float>(luaL_checknumber(L, 1));
    float y = static_cast<float>(luaL_checknumber(L, 2));
    float w = static_cast<float>(luaL_checknumber(L, 3));
    float h = static_cast<float>(luaL_checknumber(L, 4));
    int color = static_cast<int>(luaL_optinteger(L, 5, 0xFFFFFF));
    float radius = static_cast<float>(luaL_optnumber(L, 6, 0));
    float thickness = static_cast<float>(luaL_optnumber(L, 7, 1.0));
    float alpha = static_cast<float>(luaL_optnumber(L, 8, 1.0));
    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx) return 0;
    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color, alpha);
    if (!brush) return 0;
    D2D1_RECT_F rect = { x + s->widgetRect.left, y + s->widgetRect.top,
        x + s->widgetRect.left + w, y + s->widgetRect.top + h };
    if (radius > 0)
        s->ctx->DrawRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush, thickness);
    else
        s->ctx->DrawRectangle(rect, brush, thickness);
    return 0;
}

static int LuaDrawColor(lua_State* state, int index,
    int fallback, const char* api)
{
    if (lua_isnoneornil(state, index)) return fallback;
    const lua_Integer value = luaL_checkinteger(state, index);
    if (value < 0 || value > 0xFFFFFF)
        luaL_error(state, "%s: colors must be between 0 and 0xFFFFFF", api);
    return static_cast<int>(value);
}

static float LuaDrawAlpha(lua_State* state, int index, const char* api)
{
    const float value = static_cast<float>(luaL_optnumber(state, index, 1.0));
    if (!std::isfinite(value) || value < 0.0f || value > 1.0f)
        luaL_error(state, "%s: alpha must be between 0 and 1", api);
    return value;
}

enum class DrawMarqueeError
{
    None,
    Options,
    Key,
    Text,
    Number,
    Geometry,
    Color,
    Alpha,
    Bold,
    InkCentered,
    Font,
    Host,
    Format,
    Layout,
    Measure,
    Submit,
};

static const char* DrawMarqueeErrorMessage(DrawMarqueeError error) noexcept
{
    switch (error)
    {
    case DrawMarqueeError::Options:
        return "options must be a closed plain table";
    case DrawMarqueeError::Key:
        return "key must be 1 to 128 bytes of valid UTF-8";
    case DrawMarqueeError::Text:
        return "text must be 1 to 4096 bytes of valid UTF-8";
    case DrawMarqueeError::Number:
        return "x, y, width, height, size, speed, gap, and alpha must be numbers";
    case DrawMarqueeError::Geometry:
        return "geometry, size, speed, and gap must be finite and bounded";
    case DrawMarqueeError::Color:
        return "color must be an integer between 0 and 0xFFFFFF";
    case DrawMarqueeError::Alpha:
        return "alpha must be between 0 and 1";
    case DrawMarqueeError::Bold:
        return "bold must be a boolean";
    case DrawMarqueeError::InkCentered:
        return "inkCentered must be a boolean";
    case DrawMarqueeError::Font:
        return "font must be a valid package font resource handle";
    case DrawMarqueeError::Host:
        return "host context is unavailable";
    case DrawMarqueeError::Format:
        return "text format is unavailable";
    case DrawMarqueeError::Layout:
        return "text layout could not be created";
    case DrawMarqueeError::Measure:
        return "text layout could not be measured";
    case DrawMarqueeError::Submit:
        return "host rejected the marquee submission";
    case DrawMarqueeError::None:
        break;
    }
    return "unknown error";
}

static DrawMarqueeError TryDrawMarqueeText(
    lua_State* state, bool& scrolling)
{
    scrolling = false;
    if (lua_type(state, 1) != LUA_TTABLE)
        return DrawMarqueeError::Options;
    const int descriptor = lua_absindex(state, 1);
    std::string validationError;
    if (!LuaTableUsesOnlyFields(state, descriptor,
            { "key", "x", "y", "width", "height", "text", "size",
                "color", "bold", "speed", "gap", "alpha", "font", "inkCentered" },
            "draw.marqueeText", validationError))
        return DrawMarqueeError::Options;

    const auto readString = [state, descriptor](
            const char* field, std::string& value) {
        lua_getfield(state, descriptor, field);
        if (lua_type(state, -1) != LUA_TSTRING)
        {
            lua_pop(state, 1);
            return false;
        }
        std::size_t length = 0;
        const char* raw = lua_tolstring(state, -1, &length);
        value.assign(raw ? raw : "", length);
        lua_pop(state, 1);
        return raw != nullptr;
    };
    std::string key;
    std::string text;
    if (!readString("key", key) || key.empty() || key.size() > 128 ||
        key.find('\0') != std::string::npos || !snowdesktop::utf8::IsValid(key))
        return DrawMarqueeError::Key;
    if (!readString("text", text) || text.empty() || text.size() > 4096 ||
        text.find('\0') != std::string::npos || !snowdesktop::utf8::IsValid(text))
        return DrawMarqueeError::Text;

    const auto readNumber = [state, descriptor](const char* field,
            float fallback, bool required, float& value) {
        lua_getfield(state, descriptor, field);
        if (lua_isnil(state, -1) && !required)
        {
            value = fallback;
            lua_pop(state, 1);
            return true;
        }
        if (lua_type(state, -1) != LUA_TNUMBER)
        {
            lua_pop(state, 1);
            return false;
        }
        value = static_cast<float>(lua_tonumber(state, -1));
        lua_pop(state, 1);
        return true;
    };
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float size = 14.0f;
    float speed = 24.0f;
    float gap = 24.0f;
    float alpha = 1.0f;
    if (!readNumber("x", 0.0f, true, x) ||
        !readNumber("y", 0.0f, true, y) ||
        !readNumber("width", 0.0f, true, width) ||
        !readNumber("height", 0.0f, true, height) ||
        !readNumber("size", 14.0f, false, size) ||
        !readNumber("speed", 24.0f, false, speed) ||
        !readNumber("gap", 24.0f, false, gap) ||
        !readNumber("alpha", 1.0f, false, alpha))
        return DrawMarqueeError::Number;
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(width) || !std::isfinite(height) ||
        !std::isfinite(size) || !std::isfinite(speed) ||
        !std::isfinite(gap) || std::abs(x) > 1'000'000.0f ||
        std::abs(y) > 1'000'000.0f || width <= 0.0f ||
        height <= 0.0f || width > 100'000.0f ||
        height > 100'000.0f || std::abs(x + width) > 1'000'000.0f ||
        std::abs(y + height) > 1'000'000.0f || size < 1.0f ||
        size > 512.0f || speed < 1.0f || speed > 512.0f ||
        gap < 0.0f || gap > 4096.0f)
        return DrawMarqueeError::Geometry;
    if (!std::isfinite(alpha) || alpha < 0.0f || alpha > 1.0f)
        return DrawMarqueeError::Alpha;

    int color = 0xFFFFFF;
    lua_getfield(state, descriptor, "color");
    if (!lua_isnil(state, -1))
    {
        if (!lua_isinteger(state, -1) || lua_tointeger(state, -1) < 0 ||
            lua_tointeger(state, -1) > 0xFFFFFF)
        {
            lua_pop(state, 1);
            return DrawMarqueeError::Color;
        }
        color = static_cast<int>(lua_tointeger(state, -1));
    }
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "bold");
    if (!lua_isnil(state, -1) && !lua_isboolean(state, -1))
    {
        lua_pop(state, 1);
        return DrawMarqueeError::Bold;
    }
    const bool bold = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    lua_getfield(state, descriptor, "inkCentered");
    if (!lua_isnil(state, -1) && !lua_isboolean(state, -1))
    {
        lua_pop(state, 1);
        return DrawMarqueeError::InkCentered;
    }
    const bool inkCentered = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);

    std::optional<std::wstring> privateFontPath;
    lua_getfield(state, descriptor, "font");
    if (!lua_isnil(state, -1))
    {
        privateFontPath = ResolveDrawFont(state, -1);
        if (!privateFontPath)
        {
            lua_pop(state, 1);
            return DrawMarqueeError::Font;
        }
    }
    lua_pop(state, 1);

    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx || !d2d->dwrite || !d2d->services)
        return DrawMarqueeError::Host;
    IDWriteTextFormat* format = GetCachedTextFormat(d2d, size,
        bold ? DWRITE_FONT_WEIGHT_BOLD : d2d->itemFontWeight,
        false, DWRITE_WORD_WRAPPING_NO_WRAP, false, false, false,
        privateFontPath ? &*privateFontPath : nullptr);
    if (!format) return DrawMarqueeError::Format;

    const std::wstring wideText = Utf8ToWide(text);
    if (wideText.empty()) return DrawMarqueeError::Layout;
    const WidgetTextLayoutCache::Options options{
        .width = 100'000.0f, .height = std::max(height, size * 1.5f)};
    const auto target = CurrentWidgetSurface(d2d);
    const auto surface = target == "dock" ? "dock.marquee" :
        target == "statusBar" ? "statusBar.marquee" : "desktop.marquee";
    auto layout = d2d->textLayoutCache.Resolve(d2d->currentWidgetId, surface, key,
        format, options, wideText, {}, [&]() {
            ComPtr<IDWriteTextLayout> created;
            if (FAILED(d2d->dwrite->CreateTextLayout(wideText.data(), static_cast<UINT32>(wideText.size()),
                    format, options.width, options.height, &created)))
                return ComPtr<IDWriteTextLayout>{};
            return created;
        });
    if (!layout) return DrawMarqueeError::Layout;
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics)))
        return DrawMarqueeError::Measure;

    NativeMarqueeText marquee;
    marquee.key = std::move(key);
    marquee.viewport = D2D1::RectF(
        x + d2d->widgetRect.left,
        y + d2d->widgetRect.top,
        x + d2d->widgetRect.left + width,
        y + d2d->widgetRect.top + height);
    if (!d2d->immediateClipRects.empty())
    {
        const auto& clip = d2d->immediateClipRects.back();
        marquee.viewport.left = std::max(marquee.viewport.left, clip.left);
        marquee.viewport.top = std::max(marquee.viewport.top, clip.top);
        marquee.viewport.right = std::min(marquee.viewport.right, clip.right);
        marquee.viewport.bottom = std::min(
            marquee.viewport.bottom, clip.bottom);
    }
    marquee.originX = x + d2d->widgetRect.left;
    marquee.originY = y + d2d->widgetRect.top + std::max(
        0.0f, (height - metrics.height) * 0.5f);
    D2D1_RECT_F ink{};
    if (inkCentered && GetTextLayoutInkBounds(*layout.Get(), ink) &&
        ink.bottom > ink.top && ink.bottom - ink.top <= height)
        marquee.originY = y + d2d->widgetRect.top +
            (height - ink.top - ink.bottom) * 0.5f;
    marquee.layout = std::move(layout);
    marquee.textWidth = metrics.widthIncludingTrailingWhitespace;
    marquee.textHeight = metrics.height;
    marquee.speed = speed;
    marquee.gap = gap;
    marquee.color = color;
    marquee.alpha = alpha;
    scrolling = snowdesktop::widget_runtime::ShouldScrollDrawMarquee(
        marquee.textWidth, width);
    marquee.scrolling = marquee.viewport.right > marquee.viewport.left &&
        marquee.viewport.bottom > marquee.viewport.top && scrolling;
    if (!d2d->services->submitMarquee(state, std::move(marquee)))
        return DrawMarqueeError::Submit;
    return DrawMarqueeError::None;
}

int lua_DrawMarqueeText(lua_State* state)
{
    if (auto* d2d = GetLuaDrawContext(state); d2d && d2d->backgroundLayerActive)
        return luaL_error(state,
            "draw.marqueeText: backgroundLayer does not support native marquee state");
    bool scrolling = false;
    const DrawMarqueeError error = TryDrawMarqueeText(state, scrolling);
    if (error != DrawMarqueeError::None)
        return luaL_error(state, "draw.marqueeText: %s",
            DrawMarqueeErrorMessage(error));
    lua_pushboolean(state, scrolling ? 1 : 0);
    return 1;
}

int lua_DrawArc(lua_State* state)
{
    const float centerX = static_cast<float>(luaL_checknumber(state, 1));
    const float centerY = static_cast<float>(luaL_checknumber(state, 2));
    const float radius = static_cast<float>(luaL_checknumber(state, 3));
    const float start = static_cast<float>(luaL_checknumber(state, 4));
    const float sweep = static_cast<float>(luaL_checknumber(state, 5));
    const float thickness = static_cast<float>(
        luaL_optnumber(state, 6, 1.0));
    const int color = LuaDrawColor(state, 7, 0xFFFFFF, "draw.arc");
    const float alpha = LuaDrawAlpha(state, 8, "draw.arc");
    if (!std::isfinite(thickness) || thickness <= 0.0f ||
        thickness > 4096.0f)
        return luaL_error(state,
            "draw.arc: thickness must be positive and bounded");
    std::vector<snowdesktop::widget_runtime::DrawArcPiece> pieces;
    std::string error;
    if (!snowdesktop::widget_runtime::BuildDrawArc(centerX, centerY,
            radius, start, sweep, pieces, error))
        return luaL_error(state, "draw.arc: %s", error.c_str());
    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx) return 0;
    ComPtr<ID2D1Factory> factory;
    d2d->ctx->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) ||
        !geometry || FAILED(geometry->Open(&sink)) || !sink)
        return 0;
    const auto absolute = [d2d](const auto& point) {
        return D2D1::Point2F(point.x + d2d->widgetRect.left,
            point.y + d2d->widgetRect.top);
    };
    sink->BeginFigure(absolute(pieces.front().start),
        D2D1_FIGURE_BEGIN_HOLLOW);
    for (const auto& piece : pieces)
        sink->AddArc(D2D1::ArcSegment(absolute(piece.end),
            D2D1::SizeF(piece.radius, piece.radius), 0.0f,
            piece.clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE :
                D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return 0;
    if (ID2D1SolidColorBrush* brush = GetCachedBrush(d2d, color, alpha))
        d2d->ctx->DrawGeometry(geometry.Get(), brush, thickness);
    return 0;
}

bool ReadLuaDrawPath(lua_State* state, int index,
    std::vector<DrawPathCommand>& commands, std::string& error)
{
    using Type = DrawPathCommandType;
    const ::snowdesktop::lua_runtime::StackGuard stack(state);
    index = lua_absindex(state, index);
    if (!lua_istable(state, index) ||
        !LuaTableIsContiguousArray(state, index, "draw path commands", error))
    {
        if (error.empty()) error = "draw path commands must be an array";
        return false;
    }
    const std::size_t count = lua_rawlen(state, index);
    if (count == 0 || count > 256)
    {
        error = "draw path commands must contain 1 to 256 items";
        return false;
    }
    commands.clear();
    commands.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        lua_rawgeti(state, index, static_cast<lua_Integer>(i + 1));
        if (!lua_istable(state, -1))
        {
            error = "every draw path command must be a table";
            return false;
        }
        const int table = lua_absindex(state, -1);
        lua_pushliteral(state, "op");
        lua_rawget(state, table);
        std::size_t length = 0;
        const char* value = lua_type(state, -1) == LUA_TSTRING
            ? lua_tolstring(state, -1, &length) : nullptr;
        const auto op = value ? std::string_view(value, length) : std::string_view{};
        lua_pop(state, 1);

        DrawPathCommand command;
        static constexpr std::string_view close[] = { "op" };
        static constexpr std::string_view point[] = { "op", "x", "y" };
        static constexpr std::string_view quadratic[] = { "op", "x1", "y1", "x", "y" };
        static constexpr std::string_view cubic[] = { "op", "x1", "y1", "x2", "y2", "x", "y" };
        std::span<const std::string_view> allowed = point;
        if (op == "move") command.type = Type::Move;
        else if (op == "line") command.type = Type::Line;
        else if (op == "quadratic")
        {
            command.type = Type::Quadratic;
            allowed = quadratic;
        }
        else if (op == "cubic")
        {
            command.type = Type::Cubic;
            allowed = cubic;
        }
        else if (op == "close")
        {
            command.type = Type::Close;
            allowed = close;
        }
        else
        {
            error = "unsupported draw path command";
            return false;
        }

        const auto coordinate = [&](const char* key, float& destination) {
            lua_pushstring(state, key);
            lua_rawget(state, table);
            int isNumber = 0;
            destination = static_cast<float>(lua_tonumberx(state, -1, &isNumber));
            lua_pop(state, 1);
            return isNumber != 0;
        };
        if ((command.type != Type::Close &&
                (!coordinate("x", command.point.x) || !coordinate("y", command.point.y))) ||
            ((command.type == Type::Quadratic || command.type == Type::Cubic) &&
                (!coordinate("x1", command.control1.x) || !coordinate("y1", command.control1.y))) ||
            (command.type == Type::Cubic &&
                (!coordinate("x2", command.control2.x) || !coordinate("y2", command.control2.y))))
        {
            error = "draw path coordinates must be numbers";
            return false;
        }
        if (!LuaTableUsesOnlyFields(state, table, allowed, "draw path command", error))
            return false;
        commands.push_back(command);
        lua_pop(state, 1);
    }
    return ValidateDrawPath(commands, error);
}

ComPtr<ID2D1PathGeometry> BuildDrawPathGeometry(ID2D1Factory* factory,
    const std::vector<DrawPathCommand>& commands, D2D1_FILL_MODE fillMode,
    DrawPoint origin, bool filled)
{
    using Type = DrawPathCommandType;
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) ||
        FAILED(geometry->Open(&sink)))
        return nullptr;
    sink->SetFillMode(fillMode);
    bool open = false;
    const auto point = [origin](DrawPoint value) {
        return D2D1::Point2F(value.x + origin.x, value.y + origin.y);
    };
    for (const auto& command : commands)
    {
        switch (command.type)
        {
        case Type::Move:
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->BeginFigure(point(command.point), filled
                ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
            open = true;
            break;
        case Type::Line:
            sink->AddLine(point(command.point));
            break;
        case Type::Cubic:
            sink->AddBezier(D2D1::BezierSegment(point(command.control1),
                point(command.control2), point(command.point)));
            break;
        case Type::Quadratic:
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
                point(command.control1), point(command.point)));
            break;
        case Type::Close:
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
            break;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return nullptr;
    return geometry;
}

int lua_DrawPath(lua_State* state)
{
    std::string error;
    std::vector<DrawPathCommand> commands;
    if (!ReadLuaDrawPath(state, 1, commands, error))
        return luaL_error(state, "draw.path: %s", error.c_str());

    std::optional<int> fillColor;
    std::optional<int> strokeColor;
    float thickness = 1.0f;
    float alpha = 1.0f;
    auto style = D2D1::StrokeStyleProperties();
    D2D1_FILL_MODE fillMode = D2D1_FILL_MODE_ALTERNATE;
    if (!lua_isnoneornil(state, 2))
    {
        luaL_checktype(state, 2, LUA_TTABLE);
        if (!LuaTableUsesOnlyFields(state, 2,
                { "fillColor", "strokeColor", "thickness", "alpha",
                    "fillRule", "dash", "cap" }, "draw.path options", error))
            return luaL_error(state, "draw.path: %s", error.c_str());
        lua_getfield(state, 2, "fillColor");
        if (!lua_isnil(state, -1))
            fillColor = LuaDrawColor(
                state, -1, 0xFFFFFF, "draw.path");
        lua_pop(state, 1);
        lua_getfield(state, 2, "strokeColor");
        if (!lua_isnil(state, -1))
            strokeColor = LuaDrawColor(
                state, -1, 0xFFFFFF, "draw.path");
        lua_pop(state, 1);
        lua_getfield(state, 2, "thickness");
        if (!lua_isnil(state, -1))
            thickness = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
        lua_getfield(state, 2, "alpha");
        if (!lua_isnil(state, -1))
            alpha = static_cast<float>(luaL_checknumber(state, -1));
        lua_pop(state, 1);
        static const char* const patterns[] = {"solid", "dash", "dot", "dashDot", "dashDotDot", nullptr};
        static const char* const caps[] = {"flat", "square", "round", "triangle", nullptr};
        lua_getfield(state, 2, "dash");
        style.dashStyle = static_cast<D2D1_DASH_STYLE>(luaL_checkoption(state, -1, "solid", patterns));
        lua_pop(state, 1);
        lua_getfield(state, 2, "cap");
        style.startCap = style.endCap = style.dashCap =
            static_cast<D2D1_CAP_STYLE>(luaL_checkoption(state, -1, "flat", caps));
        lua_pop(state, 1);
        lua_getfield(state, 2, "fillRule");
        if (!lua_isnil(state, -1))
        {
            const char* value = luaL_checkstring(state, -1);
            const std::string rule = value ? value : "";
            if (rule == "winding") fillMode = D2D1_FILL_MODE_WINDING;
            else if (rule != "alternate")
            {
                lua_pop(state, 1);
                return luaL_error(state,
                    "draw.path: fillRule must be alternate or winding");
            }
        }
        lua_pop(state, 1);
    }
    if (!fillColor && !strokeColor) strokeColor = 0xFFFFFF;
    if (!std::isfinite(thickness) || thickness <= 0.0f ||
        thickness > 4096.0f || !std::isfinite(alpha) || alpha < 0.0f ||
        alpha > 1.0f)
        return luaL_error(state,
            "draw.path: thickness and alpha are out of range");

    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx) return 0;
    ComPtr<ID2D1Factory> factory;
    d2d->ctx->GetFactory(&factory);
    const auto geometry = BuildDrawPathGeometry(factory.Get(), commands,
        fillMode, {d2d->widgetRect.left, d2d->widgetRect.top}, fillColor.has_value());
    if (!geometry) return 0;
    if (fillColor)
    {
        if (ID2D1SolidColorBrush* brush = GetCachedBrush(
                d2d, *fillColor, alpha))
            d2d->ctx->FillGeometry(geometry.Get(), brush);
    }
    if (strokeColor)
    {
        if (ID2D1SolidColorBrush* brush = GetCachedBrush(
                d2d, *strokeColor, alpha))
        {
            ComPtr<ID2D1StrokeStyle> stroke;
            if (style.dashStyle != D2D1_DASH_STYLE_SOLID || style.startCap != D2D1_CAP_STYLE_FLAT)
                factory->CreateStrokeStyle(style, nullptr, 0, &stroke);
            d2d->ctx->DrawGeometry(geometry.Get(), brush, thickness, stroke.Get());
        }
    }
    return 0;
}

namespace
{
constexpr std::size_t kMaximumGradientStops = 32;

bool IsPlainGradientArray(lua_State* state, int index)
{
    std::string error;
    return LuaTableIsContiguousArray(state, index, "gradient stops", error);
}

D2D1_COLOR_F GradientStopColor(int value, float alpha)
{
    return D2D1::ColorF(((value >> 16) & 0xFF) / 255.0f,
        ((value >> 8) & 0xFF) / 255.0f,
        (value & 0xFF) / 255.0f, alpha);
}

void ReadGradientStops(lua_State* state, std::span<D2D1_GRADIENT_STOP> stops,
    float alpha)
{
    if (!IsPlainGradientArray(state, 5))
        luaL_error(state, "draw.gradientRect: stops must be a plain contiguous array");
    float previous = -1.0f;
    for (std::size_t index = 0; index < stops.size(); ++index)
    {
        lua_rawgeti(state, 5, static_cast<lua_Integer>(index + 1));
        if (!lua_istable(state, -1) || lua_rawlen(state, -1) != 2 ||
            !IsPlainGradientArray(state, -1))
            luaL_error(state, "draw.gradientRect: every stop must contain {offset, color}");
        lua_rawgeti(state, -1, 1);
        lua_rawgeti(state, -2, 2);
        const double offset = luaL_checknumber(state, -2);
        const float position = static_cast<float>(offset);
        if (!std::isfinite(offset) || offset < 0.0 || offset > 1.0 ||
            position <= previous)
            luaL_error(state,
                "draw.gradientRect: stop offsets must strictly increase within 0 to 1");
        if (lua_isnil(state, -1))
            luaL_error(state, "draw.gradientRect: stop color is required");
        stops[index] = {position, GradientStopColor(
            LuaDrawColor(state, -1, 0, "draw.gradientRect"), alpha)};
        previous = position;
        lua_pop(state, 3);
    }
}
}

int lua_DrawGradientRect(lua_State* state)
{
    const DrawRect bounds{
        static_cast<float>(luaL_checknumber(state, 1)),
        static_cast<float>(luaL_checknumber(state, 2)),
        static_cast<float>(luaL_checknumber(state, 3)),
        static_cast<float>(luaL_checknumber(state, 4)),
    };
    const bool multiStop = lua_istable(state, 5);
    const int directionArg = multiStop ? 6 : 7;
    const std::string_view direction = luaL_optstring(state, directionArg, "vertical");
    const float radius = static_cast<float>(luaL_optnumber(state, directionArg + 1, 0.0));
    const float alpha = LuaDrawAlpha(state, directionArg + 2, "draw.gradientRect");
    if (!IsValidDrawRect(bounds) || !std::isfinite(radius) || radius < 0.0f ||
        radius > std::min(bounds.width, bounds.height) * 0.5f)
        return luaL_error(state,
            "draw.gradientRect: geometry must be positive and bounded");
    if (direction != "horizontal" && direction != "vertical" &&
        direction != "diagonalDown" && direction != "diagonalUp")
        return luaL_error(state, "draw.gradientRect: unsupported direction");

    std::array<D2D1_GRADIENT_STOP, kMaximumGradientStops> stops;
    const std::size_t count = multiStop ? lua_rawlen(state, 5) : 2;
    if (count < 2 || count > stops.size())
        return luaL_error(state, "draw.gradientRect: expected 2 to 32 stops");
    if (multiStop)
        ReadGradientStops(state, std::span(stops).first(count), alpha);
    else
    {
        stops[0] = {0.0f, GradientStopColor(
            LuaDrawColor(state, 5, 0xFFFFFF, "draw.gradientRect"), alpha)};
        stops[1] = {1.0f, GradientStopColor(
            LuaDrawColor(state, 6, 0x000000, "draw.gradientRect"), alpha)};
    }

    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx) return 0;
    const D2D1_RECT_F rect = D2D1::RectF(
        d2d->widgetRect.left + bounds.x, d2d->widgetRect.top + bounds.y,
        d2d->widgetRect.left + bounds.x + bounds.width,
        d2d->widgetRect.top + bounds.y + bounds.height);
    D2D1_POINT_2F startPoint = D2D1::Point2F(rect.left, rect.top);
    D2D1_POINT_2F endPoint = D2D1::Point2F(rect.left, rect.bottom);
    if (direction == "horizontal")
        endPoint = D2D1::Point2F(rect.right, rect.top);
    else if (direction == "diagonalDown")
        endPoint = D2D1::Point2F(rect.right, rect.bottom);
    else if (direction == "diagonalUp")
    {
        startPoint = D2D1::Point2F(rect.left, rect.bottom);
        endPoint = D2D1::Point2F(rect.right, rect.top);
    }
    ComPtr<ID2D1GradientStopCollection> collection;
    ComPtr<ID2D1LinearGradientBrush> brush;
    if (FAILED(d2d->ctx->CreateGradientStopCollection(
            stops.data(), static_cast<UINT32>(count), D2D1_GAMMA_2_2,
            D2D1_EXTEND_MODE_CLAMP,
            &collection)) || !collection ||
        FAILED(d2d->ctx->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(startPoint, endPoint),
            collection.Get(), &brush)) || !brush)
        return 0;
    if (radius > 0.0f)
        d2d->ctx->FillRoundedRectangle(
            D2D1::RoundedRect(rect, radius, radius), brush.Get());
    else
        d2d->ctx->FillRectangle(rect, brush.Get());
    return 0;
}

int lua_DrawShadow(lua_State* state)
{
    snowdesktop::widget_runtime::DrawRect bounds{
        static_cast<float>(luaL_checknumber(state, 1)),
        static_cast<float>(luaL_checknumber(state, 2)),
        static_cast<float>(luaL_checknumber(state, 3)),
        static_cast<float>(luaL_checknumber(state, 4)),
    };
    const int color = LuaDrawColor(
        state, 5, 0x000000, "draw.shadow");
    const float blur = static_cast<float>(luaL_optnumber(state, 6, 12.0));
    const float radius = static_cast<float>(luaL_optnumber(state, 7, 0.0));
    const float offsetX = static_cast<float>(luaL_optnumber(state, 8, 0.0));
    const float offsetY = static_cast<float>(luaL_optnumber(state, 9, 4.0));
    const float alpha = LuaDrawAlpha(state, 10, "draw.shadow");
    std::vector<snowdesktop::widget_runtime::DrawShadowLayer> layers;
    std::string error;
    if (!snowdesktop::widget_runtime::BuildDrawShadowLayers(bounds, blur,
            radius, offsetX, offsetY, alpha, layers, error))
        return luaL_error(state, "draw.shadow: %s", error.c_str());
    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx) return 0;
    for (const auto& layer : layers)
    {
        ID2D1SolidColorBrush* brush = GetCachedBrush(
            d2d, color, layer.alpha);
        if (!brush) continue;
        const D2D1_RECT_F rect = D2D1::RectF(
            d2d->widgetRect.left + layer.bounds.x,
            d2d->widgetRect.top + layer.bounds.y,
            d2d->widgetRect.left + layer.bounds.x + layer.bounds.width,
            d2d->widgetRect.top + layer.bounds.y + layer.bounds.height);
        if (layer.radius > 0.0f)
            d2d->ctx->FillRoundedRectangle(D2D1::RoundedRect(
                rect, layer.radius, layer.radius), brush);
        else
            d2d->ctx->FillRectangle(rect, brush);
    }
    return 0;
}

int lua_DrawSparkline(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    std::string error;
    if (!LuaTableIsContiguousArray(
            state, 1, "draw.sparkline values", error))
        return luaL_error(state, "draw.sparkline: %s", error.c_str());
    const std::size_t count = lua_rawlen(state, 1);
    if (count == 0 || count > 512)
        return luaL_error(state,
            "draw.sparkline: values must contain 1 to 512 items");
    std::vector<float> values;
    values.reserve(count);
    for (std::size_t index = 0; index < count; ++index)
    {
        lua_rawgeti(state, 1, static_cast<lua_Integer>(index + 1));
        values.push_back(static_cast<float>(luaL_checknumber(state, -1)));
        lua_pop(state, 1);
    }
    snowdesktop::widget_runtime::DrawRect bounds{
        static_cast<float>(luaL_checknumber(state, 2)),
        static_cast<float>(luaL_checknumber(state, 3)),
        static_cast<float>(luaL_checknumber(state, 4)),
        static_cast<float>(luaL_checknumber(state, 5)),
    };
    const int color = LuaDrawColor(
        state, 6, 0xFFFFFF, "draw.sparkline");
    const float thickness = static_cast<float>(
        luaL_optnumber(state, 7, 1.0));
    std::optional<float> minimum;
    std::optional<float> maximum;
    if (!lua_isnoneornil(state, 8))
        minimum = static_cast<float>(luaL_checknumber(state, 8));
    if (!lua_isnoneornil(state, 9))
        maximum = static_cast<float>(luaL_checknumber(state, 9));
    const float alpha = LuaDrawAlpha(state, 10, "draw.sparkline");
    if (!std::isfinite(thickness) || thickness <= 0.0f ||
        thickness > 4096.0f)
        return luaL_error(state,
            "draw.sparkline: thickness must be positive and bounded");
    std::vector<snowdesktop::widget_runtime::DrawPoint> points;
    if (!snowdesktop::widget_runtime::BuildDrawSparkline(values, bounds,
            minimum, maximum, points, error))
        return luaL_error(state, "draw.sparkline: %s", error.c_str());
    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->ctx) return 0;
    ID2D1SolidColorBrush* brush = GetCachedBrush(d2d, color, alpha);
    if (!brush) return 0;
    const auto point = [d2d](const auto& value) {
        return D2D1::Point2F(value.x + d2d->widgetRect.left,
            value.y + d2d->widgetRect.top);
    };
    if (points.size() == 1)
        d2d->ctx->FillEllipse(D2D1::Ellipse(
            point(points.front()), thickness, thickness), brush);
    else
    {
        for (std::size_t index = 1; index < points.size(); ++index)
            d2d->ctx->DrawLine(point(points[index - 1]),
                point(points[index]), brush, thickness);
    }
    return 0;
}

int lua_DrawImage(lua_State* L)
{
    float x = static_cast<float>(luaL_checknumber(L, 2));
    float y = static_cast<float>(luaL_checknumber(L, 3));
    float w = static_cast<float>(luaL_checknumber(L, 4));
    float h = static_cast<float>(luaL_checknumber(L, 5));
    float alpha = static_cast<float>(luaL_optnumber(L, 6, 1.0));
    auto* s = GetLuaDrawContext(L);
    if (!s || !s->services) return 0;
    const auto image = s->services->resolveImage(
        L, 1, w, h, DrawImageFit::Fill, nullptr, false);
    if (image.error) return luaL_error(L, "draw.image: %s", image.error);
    auto* bmp = image.bitmap;
    if (!s->ctx || !bmp) return 0;
    D2D1_RECT_F dst = D2D1::RectF(x + s->widgetRect.left, y + s->widgetRect.top,
        x + s->widgetRect.left + w, y + s->widgetRect.top + h);
    const auto size = bmp->GetSize();
    const auto sampled = s->imageSamplingCache.Resolve(s->ctx, bmp, dst,
        D2D1::RectF(0, 0, size.width, size.height));
    s->ctx->DrawBitmap(sampled.bitmap.Get(), dst, alpha,
        sampled.interpolation, sampled.source);
    return 0;
}

namespace
{
struct ImageFitOptions
{
    DrawRect bounds;
    const char* fit;
    const char* alignment;
    float alpha;
    const char* interpolation;
    float rotationDegrees;
    float originX;
    float originY;
    float cornerRadius;
    float spinSpeed;
};

// Return the diagnostic before the Lua entry raises it. This also keeps
// Direct2D handles out of the frame that Lua can leave through a nonlocal jump.
__declspec(noinline) const char* TryDrawImageFit(
    lua_State* state, const ImageFitOptions& options)
{
    const float cornerRadius = options.cornerRadius;
    if (!std::isfinite(cornerRadius) || cornerRadius < 0.0f ||
        cornerRadius > 100000.0f)
        return "cornerRadius must be finite and between 0 and 100000";

    using Fit = DrawImageFit;
    using Alignment = DrawImageAlignment;
    Fit fit = Fit::Contain;
    const std::string_view fitName = options.fit;
    if (fitName == "fill") fit = Fit::Fill;
    else if (fitName == "cover") fit = Fit::Cover;
    else if (fitName == "none") fit = Fit::None;
    else if (fitName != "contain") return "unsupported fit";

    Alignment alignment = Alignment::Center;
    const std::string_view alignmentName = options.alignment;
    if (alignmentName == "start") alignment = Alignment::Start;
    else if (alignmentName == "end") alignment = Alignment::End;
    else if (alignmentName != "center") return "unsupported alignment";

    const std::string_view interpolation = options.interpolation;
    const bool nearest = interpolation == "nearest";
    if (interpolation != "linear" && !nearest)
        return "interpolation must be linear or nearest";

    const float rotationDegrees = options.rotationDegrees;
    const float originX = options.originX;
    const float originY = options.originY;
    if (const char* error = DrawImageTransformError(rotationDegrees, originX, originY))
        return error;

    auto* d2d = GetLuaDrawContext(state);
    if (!d2d || !d2d->services) return nullptr;
    D2D1_SIZE_F originalSize{};
    const auto image = d2d->services->resolveImage(state, 1, options.bounds.width,
        options.bounds.height, fit, &originalSize, nearest);
    if (image.error) return image.error;
    auto* bitmap = image.bitmap;
    if (!bitmap || !d2d->ctx) return nullptr;

    const D2D1_SIZE_F sourceSize = bitmap->GetSize();
    const auto placement = ResolveDrawImagePlacement(
        originalSize.width, originalSize.height, options.bounds, fit, alignment);
    if (!placement.valid) return "dimensions must be positive and bounded";
    const D2D1_RECT_F destination = D2D1::RectF(
        d2d->widgetRect.left + placement.destination.x,
        d2d->widgetRect.top + placement.destination.y,
        d2d->widgetRect.left + placement.destination.x +
            placement.destination.width,
        d2d->widgetRect.top + placement.destination.y +
            placement.destination.height);
    const D2D1_RECT_F source = D2D1::RectF(
        placement.source.x * sourceSize.width / originalSize.width,
        placement.source.y * sourceSize.height / originalSize.height,
        (placement.source.x + placement.source.width) * sourceSize.width / originalSize.width,
        (placement.source.y + placement.source.height) * sourceSize.height / originalSize.height);
    ComPtr<ID2D1RoundedRectangleGeometry> roundedClip;
    if (cornerRadius > 0.0f)
    {
        ComPtr<ID2D1Factory> factory;
        d2d->ctx->GetFactory(&factory);
        const float clipRadius = std::min(cornerRadius,
            std::min(placement.destination.width,
                placement.destination.height) * 0.5f);
        if (!factory || FAILED(factory->CreateRoundedRectangleGeometry(
                D2D1::RoundedRect(destination, clipRadius, clipRadius),
                &roundedClip)) || !roundedClip)
            return "cannot create the rounded clip";
    }
    if (!std::isfinite(options.spinSpeed) || options.spinSpeed < 0 || options.spinSpeed > 360)
        return "spin speed must be in the range 0..360";
    if (auto* spin = d2d->barImageSpin; spin && !lua_isnoneornil(state, 14))
    {
        if (spin->bitmap || !roundedClip || rotationDegrees != 0 || originX != 0.5f || originY != 0.5f ||
            std::abs(placement.destination.width - placement.destination.height) > 0.01f ||
            cornerRadius < placement.destination.width * 0.5f || d2d->widgetClipDepth)
            return "bar spin requires one circular image with no transform or additional clip";
        const auto sampled = d2d->imageSamplingCache.Resolve(d2d->ctx, bitmap, destination, source, nearest);
        *spin = {sampled.bitmap, roundedClip, destination, sampled.source, sampled.interpolation,
            options.alpha, options.spinSpeed, 0};
        return nullptr;
    }
    if (roundedClip)
        d2d->ctx->PushLayer(D2D1::LayerParameters(
            destination, roundedClip.Get(),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
    D2D1_MATRIX_3X2_F previousTransform{};
    const bool rotated = std::abs(rotationDegrees) > 0.0001f;
    if (rotated)
    {
        d2d->ctx->GetTransform(&previousTransform);
        const D2D1_POINT_2F origin = D2D1::Point2F(
            destination.left +
                (destination.right - destination.left) * originX,
            destination.top +
                (destination.bottom - destination.top) * originY);
        d2d->ctx->SetTransform(
            D2D1::Matrix3x2F::Rotation(rotationDegrees, origin) *
            previousTransform);
    }
    const auto sampled = d2d->imageSamplingCache.Resolve(d2d->ctx, bitmap,
        destination, source, nearest);
    d2d->ctx->DrawBitmap(sampled.bitmap.Get(), destination, options.alpha,
        sampled.interpolation, sampled.source);
    if (rotated)
        d2d->ctx->SetTransform(previousTransform);
    if (roundedClip)
        d2d->ctx->PopLayer();
    return nullptr;
}
}

int lua_DrawImageFit(lua_State* state)
{
    const ImageFitOptions options{
        .bounds = {
            static_cast<float>(luaL_checknumber(state, 2)),
            static_cast<float>(luaL_checknumber(state, 3)),
            static_cast<float>(luaL_checknumber(state, 4)),
            static_cast<float>(luaL_checknumber(state, 5)),
        },
        .fit = luaL_optstring(state, 6, "contain"),
        .alignment = luaL_optstring(state, 7, "center"),
        .alpha = LuaDrawAlpha(state, 8, "draw.imageFit"),
        .interpolation = luaL_optstring(state, 9, "linear"),
        .rotationDegrees = static_cast<float>(luaL_optnumber(state, 10, 0.0)),
        .originX = static_cast<float>(luaL_optnumber(state, 11, 0.5)),
        .originY = static_cast<float>(luaL_optnumber(state, 12, 0.5)),
        .cornerRadius = static_cast<float>(luaL_optnumber(state, 13, 0.0)),
        .spinSpeed = static_cast<float>(luaL_optnumber(state, 14, 0.0)),
    };
    if (const char* error = TryDrawImageFit(state, options))
        return luaL_error(state, "draw.imageFit: %s", error);
    return 0;
}

int lua_DrawImageRegion(lua_State* state)
{
    const double sourceX = static_cast<double>(luaL_checkinteger(state, 2));
    const double sourceY = static_cast<double>(luaL_checkinteger(state, 3));
    const double sourceWidth = static_cast<double>(luaL_checkinteger(state, 4));
    const double sourceHeight = static_cast<double>(luaL_checkinteger(state, 5));
    if (sourceX < 0 || sourceY < 0 || sourceWidth <= 0 || sourceHeight <= 0)
        return luaL_error(state, "draw.imageRegion: invalid source rectangle");
    const DrawRect bounds{
        static_cast<float>(luaL_checknumber(state, 6)),
        static_cast<float>(luaL_checknumber(state, 7)),
        static_cast<float>(luaL_checknumber(state, 8)),
        static_cast<float>(luaL_checknumber(state, 9)),
    };
    const float alpha = LuaDrawAlpha(state, 10, "draw.imageRegion");
    if (!IsValidDrawRect(bounds))
        return luaL_error(state, "draw.imageRegion: invalid destination rectangle");
    auto* draw = GetLuaDrawContext(state);
    if (!draw || !draw->ctx || !draw->services) return 0;
    D2D1_SIZE_F original{};
    const auto image = draw->services->resolveImage(state, 1, bounds.width,
        bounds.height, DrawImageFit::Fill, &original, true);
    if (image.error)
        return luaL_error(state, "draw.imageRegion: %s", image.error);
    if (original.width > 0 && original.height > 0 &&
        (sourceX + sourceWidth > original.width ||
         sourceY + sourceHeight > original.height))
        return luaL_error(state, "draw.imageRegion: source rectangle is outside the image");
    if (!image.bitmap) return 0;

    const auto bitmapSize = image.bitmap->GetSize();
    const double scaleX = bitmapSize.width / static_cast<double>(original.width);
    const double scaleY = bitmapSize.height / static_cast<double>(original.height);
    const D2D1_RECT_F source = D2D1::RectF(
        static_cast<float>(sourceX * scaleX),
        static_cast<float>(sourceY * scaleY),
        static_cast<float>((sourceX + sourceWidth) * scaleX),
        static_cast<float>((sourceY + sourceHeight) * scaleY));
    const float left = draw->widgetRect.left + bounds.x;
    const float top = draw->widgetRect.top + bounds.y;
    const D2D1_RECT_F destination =
        D2D1::RectF(left, top, left + bounds.width, top + bounds.height);
    draw->ctx->DrawBitmap(image.bitmap, destination, alpha,
        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, source);
    return 0;
}

int lua_DrawLine(lua_State* L)
{
    float x1 = (float)luaL_checknumber(L, 1);
    float y1 = (float)luaL_checknumber(L, 2);
    float x2 = (float)luaL_checknumber(L, 3);
    float y2 = (float)luaL_checknumber(L, 4);
    float thick = (float)luaL_optnumber(L, 5, 1);
    int color = (int)luaL_optinteger(L, 6, 0xFFFFFF);
    float alpha = (float)luaL_optnumber(L, 7, 1.0);

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx) return 0;

    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color, alpha);
    if (!brush) return 0;

    s->ctx->DrawLine(
        D2D1::Point2F(x1 + s->widgetRect.left, y1 + s->widgetRect.top),
        D2D1::Point2F(x2 + s->widgetRect.left, y2 + s->widgetRect.top),
        brush, thick);
    return 0;
}

int lua_DrawCircle(lua_State* L)
{
    float cx = (float)luaL_checknumber(L, 1);
    float cy = (float)luaL_checknumber(L, 2);
    float r = (float)luaL_checknumber(L, 3);
    int color = (int)luaL_optinteger(L, 4, 0xFFFFFF);
    float alpha = (float)luaL_optnumber(L, 5, 1.0);

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx) return 0;

    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color, alpha);
    if (!brush) return 0;

    s->ctx->FillEllipse(
        D2D1::Ellipse(D2D1::Point2F(cx + s->widgetRect.left, cy + s->widgetRect.top), r, r),
        brush);
    return 0;
}

static int LuaDrawFontGlyph(lua_State* L, bool fluent)
{
    const char* glyph = luaL_checkstring(L, 1);
    float x = static_cast<float>(luaL_checknumber(L, 2));
    float y = static_cast<float>(luaL_checknumber(L, 3));
    float size = static_cast<float>(luaL_optnumber(L, 4, 20));
    int color = static_cast<int>(luaL_optinteger(L, 5, 0xFFFFFF));

    auto* s = GetLuaDrawContext(L);
    if (!s || !s->ctx || !s->dwrite) return 0;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, glyph, -1, nullptr, 0);
    if (wlen <= 1) return 0;
    std::wstring wtext(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, glyph, -1, wtext.data(), wlen);

    IDWriteTextFormat* format = GetCachedTextFormat(s, size,
        DWRITE_FONT_WEIGHT_NORMAL, true, DWRITE_WORD_WRAPPING_NO_WRAP,
        !fluent, false, fluent);
    if (!format) return 0;

    ID2D1SolidColorBrush* brush = GetCachedBrush(s, color);
    if (!brush) return 0;

    float bx = x + s->widgetRect.left;
    float by = y + s->widgetRect.top;

    // Use a layout box much larger than size so DirectWrite centering has room
    // to work even when the glyph's advance width equals the font size (1em).
    // The box is centered on the target rect's center.
    const float box = size * 4.0f;
    const float boxX = bx + size * 0.5f - box * 0.5f;
    const float boxY = by + size * 0.5f - box * 0.5f;

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(s->dwrite->CreateTextLayout(wtext.c_str(),
            static_cast<UINT32>(wtext.size() - 1), format, box, box, &layout)) || !layout)
    {
        D2D1_RECT_F rect = { bx, by, bx + size, by + size };
        s->ctx->DrawTextW(wtext.c_str(), static_cast<UINT32>(wtext.size() - 1),
            format, &rect, brush);
        return 0;
    }

    // GetOverhangMetrics returns how far the drawn pixels extend beyond each
    // edge of the layout box. Positive = overhang, negative = gap (inside).
    // Visual center offset from box center = (overhang.right - overhang.left) / 2.
    // Shift the drawing origin to align the visual center with the target center.
    DWRITE_OVERHANG_METRICS overhang{};
    float drawX = boxX;
    float drawY = boxY;
    if (SUCCEEDED(layout->GetOverhangMetrics(&overhang)))
    {
        drawX -= (overhang.right - overhang.left) * 0.5f;
        drawY -= (overhang.bottom - overhang.top) * 0.5f;
    }

    s->ctx->DrawTextLayout(D2D1::Point2F(drawX, drawY), layout.Get(), brush);
    return 0;
}

int lua_DrawFa(lua_State* L)
{
    return LuaDrawFontGlyph(L, false);
}

int lua_DrawFluent(lua_State* L)
{
    return LuaDrawFontGlyph(L, true);
}

int lua_DrawGlyph(lua_State* state)
{
    std::size_t length = 0;
    const char* glyph = luaL_checklstring(state, 1, &length);
    const auto codepoint = DecodeIconGlyph(std::string_view(glyph, length));
    const float cx = static_cast<float>(luaL_checknumber(state, 2));
    const float cy = static_cast<float>(luaL_checknumber(state, 3));
    const float size = static_cast<float>(luaL_checknumber(state, 4));
    const int color = static_cast<int>(luaL_optinteger(state, 5, 0xFFFFFF));
    const std::string_view font = luaL_optstring(state, 6, "fluent");
    const float alpha = static_cast<float>(luaL_optnumber(state, 7, 1.0));
    const bool fluent = font == "fluent" || font == "fluent-regular";
    if (!codepoint || !std::isfinite(cx) || !std::isfinite(cy) ||
        !std::isfinite(size) || size <= 0.0f || size > 4096.0f ||
        !std::isfinite(alpha) || (!fluent && font != "fa"))
        return luaL_error(state, "draw.glyph: expected one icon scalar, finite geometry, and a bundled icon font");
    auto* draw = GetLuaDrawContext(state);
    auto* brush = draw ? GetCachedBrush(draw, color, alpha) : nullptr;
    lua_pushboolean(state, brush && draw->DrawCenteredGlyph(codepoint, fluent,
        draw->widgetRect.left + cx, draw->widgetRect.top + cy, size, *brush));
    return 1;
}
}
