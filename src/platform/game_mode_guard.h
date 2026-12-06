#pragma once

#include <windows.h>
#include <optional>
#include <string>
#include <string_view>

namespace snowdesktop::game_mode_guard
{
struct Presentation
{
    UINT modifiers = 0;
    UINT virtualKey = 0;
    bool light = false;
    std::wstring title;
    std::wstring reason;
    std::wstring shortcut;
    std::wstring dismiss;
    std::wstring launchHint;
    std::wstring error;
};

// Returns only after the child owns the restoration shortcut and has prepared
// its windows. The caller can then use the normal, data-saving exit path.
DWORD Start(const Presentation& presentation);
std::optional<int> TryRun(HINSTANCE instance, std::wstring_view arguments);

struct LaunchHandoff
{
    bool restoring = false;
    DWORD error = ERROR_SUCCESS;
};

// Ordinary desktop launches release the guard before taking the host mutex.
// A launch initiated by the guard waits for its shortcut and windows to close.
LaunchHandoff PrepareHostLaunch(std::wstring_view arguments);
}
