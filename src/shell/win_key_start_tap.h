#pragma once

#include <windows.h>

namespace snowdesktop
{
inline constexpr wchar_t kWinKeyStartTapMessage[] = L"SnowDesktop.WinKeyStart";

// Installs a low-level hook while enabled. A lone Windows-key tap is reported
// to the target window; Windows-key shortcuts continue through the system.
void SyncWinKeyStartTap(HWND target, bool enabled);
// Observe the system Win+D chord with the same hook thread, independently
// of lone Win-key handling. Both chord events continue to Windows.
void SyncWinKeyShowDesktopObserver(HWND target);
// Called by the desktop after it accepts a real middle press on wallpaper.
void ObserveWallpaperMiddlePress(DWORD messageTime) noexcept;
void StopWinKeyStartTap();
[[nodiscard]] bool ConsumeWinKeyStartTap() noexcept;
}
