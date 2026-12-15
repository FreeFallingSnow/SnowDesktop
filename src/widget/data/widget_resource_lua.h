#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>

extern "C" {
#include <lauxlib.h>
}

namespace snowdesktop::widget_runtime
{
enum class LuaResourceType : unsigned char
{
    Image,
    Font,
    Audio,
    Rive,
};

inline constexpr const char* ResourceKind(LuaResourceType type)
{
    switch (type)
    {
    case LuaResourceType::Image: return "image";
    case LuaResourceType::Audio: return "audio";
    case LuaResourceType::Font: return "font";
    case LuaResourceType::Rive: return "rive";
    }
    return "";
}

struct LuaResourceHandle
{
    LuaResourceType type = LuaResourceType::Image;
    char name[65]{};
};

inline constexpr char kResourceHandleMetatable[] =
    "SnowDesktop.PackageResourceHandle";

inline LuaResourceHandle* TestResourceHandle(lua_State* state, int index)
{
    return static_cast<LuaResourceHandle*>(
        luaL_testudata(state, index, kResourceHandleMetatable));
}

inline int LuaResourceHandleToString(lua_State* state)
{
    const auto* handle = TestResourceHandle(state, 1);
    if (!handle)
        return luaL_error(state, "invalid package resource handle");
    const char* type = ResourceKind(handle->type);
    lua_pushfstring(state, "resource.%s(%s)", type, handle->name);
    return 1;
}

inline void PushResourceHandle(lua_State* state, LuaResourceType type,
    const std::string& name)
{
    auto* handle = static_cast<LuaResourceHandle*>(
        lua_newuserdata(state, sizeof(LuaResourceHandle)));
    *handle = {};
    handle->type = type;
    std::memcpy(handle->name, name.data(),
        std::min(name.size(), sizeof(handle->name) - 1));
    if (luaL_newmetatable(state, kResourceHandleMetatable))
    {
        lua_pushcfunction(state, LuaResourceHandleToString);
        lua_setfield(state, -2, "__tostring");
        lua_pushliteral(state, "package resource handle");
        lua_setfield(state, -2, "__metatable");
    }
    lua_setmetatable(state, -2);
}

class WidgetPackageImageCache;

// The engine provides its device and instance-owned caches. The package Lua
// binding owns resource declarations, handles and status reporting.
struct LuaResourceHost
{
    WidgetPackageImageCache* (*imageCache)(lua_State*);
    bool (*ensureImageBitmap)(lua_State*, const std::string&);
    std::string (*hashFile)(const std::wstring&);
    std::string (*hashBytes)(std::span<const std::uint8_t>);
    bool (*fontDeviceAvailable)(lua_State*);
    bool (*preloadFont)(lua_State*, const std::wstring&);
    bool (*hasPrivateFont)(lua_State*, const std::wstring&);
    bool (*hasRuntimeImage)(lua_State*, const char*);
};

std::optional<std::wstring> ResolveResourceHandlePath(
    lua_State* state, int index, LuaResourceType expected);
std::optional<std::string> ResolveResourceHandleImageContentKey(
    lua_State* state, int index);

int lua_ResourceExists(lua_State* state);
int lua_ResourceAudio(lua_State* state);
int lua_ResourceRive(lua_State* state);
int LoadLuaPackageImage(lua_State* state, const LuaResourceHost& host);
int LoadLuaPackageFont(lua_State* state, const LuaResourceHost& host);
int PushLuaResourceStatus(lua_State* state, const LuaResourceHost& host);
}
