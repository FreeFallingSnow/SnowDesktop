#pragma once
struct lua_State;

namespace snowdesktop::widget_runtime
{
int lua_AnimationCreate(lua_State* state);
int lua_DrawAnimation(lua_State* state);
}
