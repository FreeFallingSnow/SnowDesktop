#pragma once

#include <windows.h>

namespace snowdesktop::window_support
{
// A taskbar button can represent a window that deliberately avoids activation.
// These styles alone do not prove that another window has taken foreground.
inline bool IsNonActivatingTaskbarWindow(HWND window) noexcept
{
    constexpr LONG_PTR required = WS_EX_APPWINDOW | WS_EX_NOACTIVATE;
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & required) == required;
}
}
