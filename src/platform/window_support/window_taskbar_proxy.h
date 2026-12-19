#pragma once

#include <windows.h>
#include <string_view>

namespace snowdesktop::window_support
{
inline bool IsSkydiveTaskbarProxy(HWND window) noexcept
{
    wchar_t name[256]{};
    return GetClassNameW(window, name, 256) &&
        std::wstring_view{name}.starts_with(L"OpenAI.Skydive.Taskbar.");
}
}
