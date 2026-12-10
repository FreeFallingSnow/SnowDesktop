#pragma once

#include <windows.h>
#include <limits>
#include <string_view>

namespace snowdesktop::process_lifetime
{
inline bool Exited(std::wstring_view processId)
{
    if (processId.empty() || processId.size() > 10) return false;
    unsigned long long value = 0;
    for (const wchar_t digit : processId)
    {
        if (digit < L'0' || digit > L'9') return false;
        value = value * 10 + static_cast<unsigned>(digit - L'0');
    }
    if (!value || value > (std::numeric_limits<DWORD>::max)() ||
        value == GetCurrentProcessId()) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(value));
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
    const bool exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
    CloseHandle(process);
    return exited;
}
}
