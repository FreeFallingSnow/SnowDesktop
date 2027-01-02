#pragma once

#include <windows.h>

// Resources are linked into the shared host, or directly into standalone tests.
extern "C" IMAGE_DOS_HEADER __ImageBase;
inline HMODULE SnowDesktopResourceModule() noexcept
{
    return reinterpret_cast<HMODULE>(&__ImageBase);
}
