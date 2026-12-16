#pragma once

#include <windows.h>

namespace snowdesktop
{
class StatusBar;
class UiAnimationScheduler;
namespace modern_menu { struct EventPump; }

namespace diagnostics::window_order
{
// Called on the host UI thread after the existing observers deliver their events.
void ObservePress(UiAnimationScheduler& scheduler, const StatusBar* bar, POINT point, DWORD time);
void ObserveForeground(UiAnimationScheduler& scheduler, const StatusBar* bar, HWND window, DWORD time);
void ObserveTrayMenu(modern_menu::EventPump& pump, HWND panel);
}
}
