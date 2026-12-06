#pragma once

#include <Windows.h>

namespace snowdesktop::modern_menu
{
inline constexpr unsigned kTouchCommandEditorDelayMs = 80;

// Read immediately after the menu returns its selected command.
bool ConsumeTouchCommand(unsigned command) noexcept;
bool IsNativeMenuInputWindow(HWND window) noexcept;
}
