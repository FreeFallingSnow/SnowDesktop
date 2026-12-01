#pragma once

#include <span>
#include <string>
#include <string_view>

struct lua_State;
struct LuaWidget;

namespace snowdesktop::widget_runtime
{
bool DeclaresSharedWork(const LuaWidget& widget);
void BindSharedWorkModuleTracking(lua_State* state);
void RecordSharedWorkModule(lua_State* state, std::string_view path,
    std::string_view source);
std::string CaptureSharedWorkScope(lua_State* state, const LuaWidget& widget,
    std::string_view entry, std::string_view packageHash,
    std::span<const std::string> permissions,
    std::span<const std::string> networkDomains);
}
