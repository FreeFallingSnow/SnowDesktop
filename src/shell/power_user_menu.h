#pragma once

#include <windows.h>
#include <functional>

namespace snowdesktop::power_user_menu
{
using IconSetter = std::function<void(HMENU, UINT_PTR, const wchar_t*)>;
// Takes ownership of barMenu only on success. The caller destroys the root.
HMENU Create(HMENU barMenu, const IconSetter& setIcon, bool merged = false);
bool IsRootMenu(HMENU menu) noexcept;
// Returns false for commands belonging to the nested Dock menu.
bool Execute(UINT command, HWND owner);
DWORD ToggleDesktop();
// Shared host entry for the status-bar system menu; owner must be durable.
bool OpenTerminal(HWND owner, bool administrator);
}
