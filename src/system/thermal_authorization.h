#pragma once
#include <windows.h>
#include <string>
#include <cstdint>

namespace snowdesktop
{
enum class ThermalReading : std::uint32_t { Unknown, Checking, Available, Incomplete, DriverMissing, SomeAvailable };
// Exit codes of SnowDesktop.Thermal.exe status.
enum class ThermalAuthorization : DWORD { Disabled = 0, Failed = 1, Enabled = 10, Repair = 11, Update = 12 };

// Runs off the UI thread. Only explicit enable/disable requests can invoke UAC.
inline DWORD ThermalAuthorizationCommand(const wchar_t* operation)
{
    std::wstring path(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!size || size >= path.size()) return 1;
    path.resize(size);
    path.resize(path.find_last_of(L'\\') + 1);
    path += L"thermal\\SnowDesktop.Thermal.exe";
    auto command = L"\"" + path + L"\" " + operation;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return 1;
    CloseHandle(process.hThread);
    DWORD result = 1;
    if (WaitForSingleObject(process.hProcess, 90000) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &result);
    CloseHandle(process.hProcess);
    return result;
}
}
