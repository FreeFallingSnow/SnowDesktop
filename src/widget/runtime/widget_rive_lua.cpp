#include "widget_rive_lua.h"
#include "widget_rive_client.h"
#include "widget_engine.h"
#include "widget_lua_binding_context.h"
#include "widget/data/widget_resource_lua.h"
#include "widget/packages/widget_package_read.h"
#include "widget/view/widget_draw_lua.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <string>

namespace snowdesktop::widget_runtime
{
namespace
{
using namespace rive;
constexpr char PlayerType[] = "SnowDesktop.RivePlayer";
char countKey;
struct Actor { Client* client; };

int Failure(lua_State* state, const char* message)
{
    lua_pushnil(state);
    lua_pushstring(state, message);
    return 2;
}

Actor* CheckActor(lua_State* state)
{
    return static_cast<Actor*>(luaL_checkudata(state, 1, PlayerType));
}

int Count(lua_State* state, int delta = 0)
{
    lua_rawgetp(state, LUA_REGISTRYINDEX, &countKey);
    const int value = static_cast<int>(lua_tointeger(state, -1)) + delta;
    lua_pop(state, 1);
    if (delta)
    {
        lua_pushinteger(state, value);
        lua_rawsetp(state, LUA_REGISTRYINDEX, &countKey);
    }
    return value;
}

bool Mutable(lua_State* state)
{
    lua_getfield(state, LUA_REGISTRYINDEX, "__widget_loading");
    const bool loading = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    if (loading) return true;
    const auto* draw = GetLuaDrawContext(state);
    if (draw && draw->ctx) return false;
    auto* engine = BoundWidgetEngine(state);
    return engine && engine->RuntimeCanWriteWidgetStorage(BoundWidgetId(state));
}

bool ReadName(lua_State* state, int index, char (&name)[Slot])
{
    if (lua_type(state, index) != LUA_TSTRING) return false;
    size_t length = 0;
    const char* text = lua_tolstring(state, index, &length);
    if (!length || length >= Slot || std::memchr(text, '\0', length)) return false;
    std::memcpy(name, text, length);
    name[length] = '\0';
    return true;
}

bool ParseOptions(lua_State* state, Options& options)
{
    options.width = options.height = 256;
    if (lua_isnoneornil(state, 2)) return true;
    if (!lua_istable(state, 2)) return false;
    lua_pushnil(state);
    while (lua_next(state, 2))
    {
        if (lua_type(state, -2) != LUA_TSTRING) return false;
        size_t length = 0;
        const char* text = lua_tolstring(state, -2, &length);
        const std::string_view key(text, length);
        if (key == "width" || key == "height")
        {
            if (!lua_isinteger(state, -1)) return false;
            const auto side = lua_tointeger(state, -1);
            if (side < 1 || side > MaxSide) return false;
            (key == "width" ? options.width : options.height) = static_cast<unsigned>(side);
        }
        else if (key == "artboard") { if (!ReadName(state, -1, options.artboard)) return false; }
        else if (key == "animation") { if (!ReadName(state, -1, options.animation)) return false; }
        else if (key == "stateMachine") { if (!ReadName(state, -1, options.machine)) return false; }
        else return false;
        lua_pop(state, 1);
    }
    return !options.machine[0] || !options.animation[0];
}

Error Open(lua_State* state, Client& client, const Options& options)
{
    const auto path = ResolveResourceHandlePath(state, 1, LuaResourceType::Rive);
    if (!path) return Error::Invalid;
    std::string bytes;
    if (!widget::detail::ReadPackageFile(*path, bytes, MaxBytes)) return Error::Invalid;
    return client.open(options, bytes);
}

int Dispose(lua_State* state)
{
    auto* actor = CheckActor(state);
    if (actor->client)
    {
        delete actor->client;
        actor->client = nullptr;
        Count(state, -1);
    }
    return 0;
}

int Close(lua_State* state)
{
    if (!Mutable(state)) return Failure(state, "rendering");
    Dispose(state);
    lua_pushboolean(state, true);
    return 1;
}

int Status(lua_State* state)
{
    const auto* client = CheckActor(state)->client;
    const auto* frame = client ? client->frame() : nullptr;
    if (!frame) return Failure(state, "closed");
    lua_createtable(state, 0, 7);
    lua_pushboolean(state, client->paused); lua_setfield(state, -2, "paused");
    lua_pushboolean(state, frame->machine); lua_setfield(state, -2, "stateMachine");
    lua_pushboolean(state, frame->active && !client->paused); lua_setfield(state, -2, "active");
    lua_pushnumber(state, frame->artboardWidth); lua_setfield(state, -2, "artboardWidth");
    lua_pushnumber(state, frame->artboardHeight); lua_setfield(state, -2, "artboardHeight");
    lua_pushinteger(state, client->width()); lua_setfield(state, -2, "width");
    lua_pushinteger(state, client->height()); lua_setfield(state, -2, "height");
    return 1;
}

template<bool Paused>
int Pause(lua_State* state)
{
    auto* client = CheckActor(state)->client;
    if (!client || !client->frame()) return Failure(state, "closed");
    if (!Mutable(state)) return Failure(state, "rendering");
    client->paused = Paused;
    lua_pushboolean(state, true);
    return 1;
}

template<Op operation>
int Submit(lua_State* state)
{
    auto* client = CheckActor(state)->client;
    if (!client || !client->frame()) return Failure(state, "closed");
    if (!Mutable(state)) return Failure(state, "rendering");
    Request request{};
    request.op = operation;
    if constexpr (operation == Op::Set)
    {
        if (!lua_istable(state, 2)) return Failure(state, "invalidInput");
        lua_pushnil(state);
        while (lua_next(state, 2))
        {
            if (request.count >= MaxInputs) return Failure(state, "tooManyInputs");
            auto& input = request.inputs[request.count++];
            if (!ReadName(state, -2, input.name)) return Failure(state, "invalidInput");
            if (lua_isboolean(state, -1))
            {
                input.kind = Kind::Boolean;
                input.number = lua_toboolean(state, -1) ? 1.f : 0.f;
            }
            else if (lua_type(state, -1) == LUA_TNUMBER)
            {
                input.kind = Kind::Number;
                input.number = static_cast<float>(lua_tonumber(state, -1));
                if (!std::isfinite(input.number)) return Failure(state, "invalidInput");
            }
            else return Failure(state, "invalidInput");
            lua_pop(state, 1);
        }
    }
    else if constexpr (operation == Op::Trigger)
    {
        request.count = 1;
        request.inputs[0].kind = Kind::Trigger;
        if (!ReadName(state, 2, request.inputs[0].name)) return Failure(state, "invalidInput");
    }
    else
    {
        const double milliseconds = luaL_checknumber(state, 2);
        if (!std::isfinite(milliseconds) || milliseconds < 0 ||
            milliseconds > (operation == Op::Advance ? 1000.0 : 3600000.0))
            return Failure(state, "invalidTime");
        request.seconds = static_cast<float>(milliseconds / 1000.0);
    }
    const auto result = client->submit(request);
    if (result != Error::None) return Failure(state, Message(result));
    lua_pushboolean(state, true);
    return 1;
}
}

int lua_AnimationCreate(lua_State* state)
{
    lua_getfield(state, LUA_REGISTRYINDEX, "__widget_loading");
    const bool loading = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    if (!loading) return Failure(state, "loadPhaseRequired");
    if (Count(state) >= 4) return Failure(state, "playerLimit");
    Options options{};
    if (lua_gettop(state) > 2 || !ParseOptions(state, options))
        return Failure(state, "invalidOptions");
    const auto* asset = TestResourceHandle(state, 1);
    if (!asset || asset->type != LuaResourceType::Rive) return Failure(state, "invalidResource");

    auto* actor = static_cast<Actor*>(lua_newuserdata(state, sizeof(Actor)));
    actor->client = nullptr;
    if (luaL_newmetatable(state, PlayerType))
    {
        lua_pushliteral(state, "Rive player");
        lua_setfield(state, -2, "__metatable");
        lua_pushcfunction(state, Dispose);
        lua_setfield(state, -2, "__gc");
        constexpr luaL_Reg methods[]{
            {"advance", Submit<Op::Advance>}, {"seek", Submit<Op::Seek>},
            {"set", Submit<Op::Set>}, {"trigger", Submit<Op::Trigger>},
            {"pause", Pause<true>}, {"resume", Pause<false>},
            {"status", Status}, {"close", Close}, {nullptr, nullptr}
        };
        lua_newtable(state);
        luaL_setfuncs(state, methods, 0);
        lua_setfield(state, -2, "__index");
    }
    lua_setmetatable(state, -2);
    Count(state, 1);
    actor->client = new (std::nothrow) Client();
    Error result = Error::Worker;
    if (actor->client)
    {
        try { result = Open(state, *actor->client, options); }
        catch (...) { result = Error::Worker; }
    }
    if (result == Error::None) return 1;
    delete actor->client;
    actor->client = nullptr;
    Count(state, -1);
    return Failure(state, Message(result));
}

int lua_DrawAnimation(lua_State* state)
{
    const auto* client = CheckActor(state)->client;
    const auto* frame = client ? client->frame() : nullptr;
    if (!frame) return Failure(state, "closed");
    const float x = static_cast<float>(luaL_checknumber(state, 2));
    const float y = static_cast<float>(luaL_checknumber(state, 3));
    const float w = static_cast<float>(luaL_checknumber(state, 4));
    const float h = static_cast<float>(luaL_checknumber(state, 5));
    const float alpha = static_cast<float>(luaL_optnumber(state, 6, 1.0));
    auto* draw = GetLuaDrawContext(state);
    if (!draw || !draw->ctx) return Failure(state, "notDrawing");
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
        !std::isfinite(alpha) || w <= 0 || h <= 0) return Failure(state, "invalidBounds");

    const auto size = D2D1::SizeU(client->width(), client->height());
    const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(
        DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ID2D1Bitmap* bitmap = nullptr;
    if (FAILED(draw->ctx->CreateBitmap(size, frame->buffer, size.width * 4, properties, &bitmap)))
        return Failure(state, "bitmapUnavailable");
    const float left = x + draw->widgetRect.left;
    const float top = y + draw->widgetRect.top;
    draw->ctx->DrawBitmap(bitmap, D2D1::RectF(left, top, left + w, top + h),
        std::clamp(alpha, 0.f, 1.f), D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    bitmap->Release();
    lua_pushboolean(state, true);
    return 1;
}
}
