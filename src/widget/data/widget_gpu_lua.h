#pragma once
#include "widget_gpu_sampler.h"
#include <string_view>
extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

namespace snowdesktop::widget_runtime
{
// Detailed subscriptions can display an enumerated device even when one or all
// counters fail. The legacy aggregate availability contract is unchanged.
inline bool WidgetGpuValueAvailable(const WidgetGpuDataSnapshot& snapshot, bool includeDetails)
{
    return snapshot.available || (includeDetails && !snapshot.adapters.empty());
}

// Keep the scalar in the snapshot. A lookup records demand for a future
// sample, never calls a driver or changes the value of an old Lua table.
namespace gpu_temperature
{
struct Field
{
    std::shared_ptr<WidgetGpuTemperatureDemand> demand;
    std::optional<double> value;
};
inline constexpr char Key[] = "temperatureCelsius";
inline bool IsKey(lua_State* state, int index)
{
    if (lua_type(state, index) != LUA_TSTRING) return false;
    size_t length = 0;
    const auto* text = lua_tolstring(state, index, &length);
    return std::string_view(text, length) == Key;
}
inline Field* Lookup(lua_State* state)
{
    if (!lua_getmetatable(state, 1)) return nullptr;
    lua_rawgetp(state, -1, Key);
    auto* field = static_cast<Field*>(lua_touserdata(state, -1));
    lua_pop(state, 2);
    return field;
}
inline int Index(lua_State* state)
{
    if (!IsKey(state, 2)) return 0;
    auto* field = Lookup(state);
    field->demand->Request();
    if (!field->value) return 0;
    lua_pushnumber(state, *field->value);
    return 1;
}
inline int Assign(lua_State* state)
{
    // Writes, including assigning nil, belong to the caller's local copy.
    if (IsKey(state, 2))
    {
        lua_pushnil(state);
        lua_setmetatable(state, 1);
    }
    lua_rawset(state, 1);
    return 0;
}
// A full traversal reads the virtual field last. Merely walking the list
// of adapters or reading another key does not request temperatures.
inline int Next(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 2);
    if (!(IsKey(state, 2) && Lookup(state)))
    {
        if (lua_next(state, 1)) return 2;
        if (auto* field = Lookup(state))
        {
            field->demand->Request();
            if (field->value)
            {
                lua_pushstring(state, Key);
                lua_pushnumber(state, *field->value);
                return 2;
            }
        }
    }
    lua_pushnil(state);
    return 1;
}
inline int Pairs(lua_State* state)
{
    lua_pushcfunction(state, Next);
    lua_pushvalue(state, 1);
    lua_pushnil(state);
    return 3;
}
inline int Collect(lua_State* state)
{
    std::destroy_at(static_cast<Field*>(lua_touserdata(state, 1)));
    return 0;
}
inline void Attach(lua_State* state, const WidgetGpuAdapterDataSnapshot& adapter)
{
    lua_createtable(state, 0, 4);
    lua_pushcfunction(state, Index);
    lua_setfield(state, -2, "__index");
    lua_pushcfunction(state, Assign);
    lua_setfield(state, -2, "__newindex");
    lua_pushcfunction(state, Pairs);
    lua_setfield(state, -2, "__pairs");
    auto* field = static_cast<Field*>(lua_newuserdatauv(state, sizeof(Field), 0));
    if (luaL_newmetatable(state, "SnowDesktop.GpuTemperature"))
    {
        lua_pushcfunction(state, Collect);
        lua_setfield(state, -2, "__gc");
    }
    std::construct_at(field, adapter.temperatureDemand, adapter.temperatureCelsius);
    lua_setmetatable(state, -2);
    lua_rawsetp(state, -2, Key);
    lua_setmetatable(state, -2);
}
}

inline void PushWidgetGpuAdapters(lua_State* state,
    const WidgetGpuDataSnapshot& snapshot, bool includeDetails)
{
    lua_createtable(state, static_cast<int>(snapshot.adapters.size()), 0);
    int adapterIndex = 1;
    for (const auto& adapter : snapshot.adapters)
    {
        lua_createtable(state, 0, includeDetails ? 12 : 7);
        const auto string = [state](const char* key, const std::string& value) {
            lua_pushlstring(state, value.data(), value.size()); lua_setfield(state, -2, key);
        };
        const auto bytes = [state](const char* key, std::uint64_t value) {
            lua_pushinteger(state, static_cast<lua_Integer>(value)); lua_setfield(state, -2, key);
        };
        const auto flag = [state](const char* key, bool value) {
            lua_pushboolean(state, value); lua_setfield(state, -2, key);
        };
        string("id", adapter.id);
        string("name", adapter.name);
        lua_pushnumber(state, adapter.usagePercent);
        lua_setfield(state, -2, "usagePercent");
        bytes("dedicatedMemoryBytes", adapter.dedicatedMemoryBytes);
        bytes("dedicatedUsedBytes", adapter.dedicatedUsedBytes);
        bytes("sharedMemoryBytes", adapter.sharedMemoryBytes);
        bytes("sharedUsedBytes", adapter.sharedUsedBytes);
        if (includeDetails)
        {
            if (!adapter.temperatureDemand && adapter.temperatureCelsius)
            {
                lua_pushnumber(state, *adapter.temperatureCelsius);
                lua_setfield(state, -2, "temperatureCelsius");
            }
            lua_createtable(state, static_cast<int>(adapter.aliasIds.size()), 0);
            int aliasIndex = 1;
            for (const auto& id : adapter.aliasIds)
            {
                lua_pushlstring(state, id.data(), id.size());
                lua_rawseti(state, -2, aliasIndex++);
            }
            lua_setfield(state, -2, "aliasIds");
            flag("usageAvailable", adapter.usageAvailable && !snapshot.warmingUp);
            flag("dedicatedUsageAvailable", adapter.dedicatedUsageAvailable);
            flag("sharedUsageAvailable", adapter.sharedUsageAvailable);
            lua_createtable(state, static_cast<int>(adapter.engines.size()), 0);
            int engineIndex = 1;
            if (adapter.usageAvailable && !snapshot.warmingUp)
                for (const auto& engine : adapter.engines)
                {
                    lua_createtable(state, 0, 4);
                    lua_pushinteger(state, engine.physical);
                    lua_setfield(state, -2, "physicalIndex");
                    lua_pushinteger(state, engine.engine);
                    lua_setfield(state, -2, "engineIndex");
                    string("type", engine.type);
                    lua_pushnumber(state, engine.usagePercent);
                    lua_setfield(state, -2, "usagePercent");
                    lua_rawseti(state, -2, engineIndex++);
                }
            lua_setfield(state, -2, "engines");
            if (adapter.temperatureDemand) gpu_temperature::Attach(state, adapter);
        }
        lua_rawseti(state, -2, adapterIndex++);
    }
}
}
