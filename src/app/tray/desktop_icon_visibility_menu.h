#pragma once

#include <windows.h>

namespace snowdesktop::tray_context_menu
{

// A tray visibility menu owns copies of its rows and can outlive a desktop
// item refresh. Item and background menus keep their normal refresh fence.
bool AllowsDesktopIconRefresh(HWND activeMenu) noexcept;

} // namespace snowdesktop::tray_context_menu
