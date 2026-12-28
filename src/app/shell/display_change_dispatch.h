#pragma once

#include <windows.h>
#include <cwchar>

namespace snowdesktop::display_change
{
// The hidden control window survives desktop and Dock recreation. Its first
// extra LONG holds the UI thread's pending work, never a broadcast LPARAM.
inline constexpr int WindowBytes = sizeof(LONG);
inline constexpr UINT ApplyMessage = WM_APP + 99;
enum Work : LONG
{
    Display = 1 << 0,
    Animation = 1 << 1,
    TraySettings = 1 << 2,
    ImmersiveColor = 1 << 3,
    Theme = 1 << 4,
    ReloadDesktop = 1 << 5,
    DockAppearance = 1 << 6,
    Applying = 1 << 7,
};

// A sent WM_SETTINGCHANGE can hold up Explorer. Copy only the meaning
// of its optional string before returning to the sender.
inline LONG Settings(const wchar_t* area) noexcept
{
    if (area && !_wcsicmp(area, L"TraySettings")) return Animation | TraySettings;
    if (area && !_wcsicmp(area, L"ImmersiveColorSet")) return Animation | ImmersiveColor;
    return Animation;
}

void Queue(HWND control, LONG work) noexcept;

// Shell calls can pump a nested loop. Keep new work pending until this
// pass unwinds and give queued input a turn before processing it.
template<class Apply>
void Drain(HWND control, Apply apply)
{
    const LONG work = GetWindowLongW(control, 0);
    if (!work || (work & Applying)) return;
    struct Finish
    {
        HWND window;
        ~Finish()
        {
            const LONG next = SetWindowLongW(window, 0, 0) & ~Applying;
            if (next) Queue(window, next);
        }
    } finish{control};
    SetWindowLongW(control, 0, Applying);
    apply(work);
}
}
