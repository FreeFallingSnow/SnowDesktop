// Keep one process per role. The shared host runs on the original GUI thread,
// with the caller's original arguments, inherited handles and process token.
#include <windows.h>
#include <shellapi.h>
#include <string_view>

#ifdef SNOWDESKTOP_ROLE_SWITCH
static bool AcceptsCommand()
{
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return false;
    constexpr std::wstring_view expected = SNOWDESKTOP_ROLE_SWITCH;
    const std::wstring_view command = count > 1 ? args[1] : L"";
    bool matches = expected.ends_with(L'=') ?
        command.starts_with(expected) && command.size() > expected.size() : command == expected;
    if (expected == L"--widget-author-preview")
    {
        const bool install = count > 2 && std::wstring_view(args[2]) == L"--install-check";
#ifdef SNOWDESKTOP_INSTALL_CHECK
        matches = matches && install;
#else
        matches = matches && !install;
#endif
    }
    LocalFree(args);
    return matches;
}
#endif

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int show)
{
#ifdef SNOWDESKTOP_ROLE_SWITCH
    if (!AcceptsCommand()) return ERROR_INVALID_PARAMETER;
#endif
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return static_cast<int>(GetLastError());
    auto leaf = wcsrchr(path, L'\\');
    if (!leaf) return ERROR_BAD_PATHNAME;
    const auto space = ARRAYSIZE(path) - (leaf + 1 - path);
    if (wcscpy_s(leaf + 1, space, L"SnowDesktop.Runtime\\SnowDesktop.dll") != 0)
        return ERROR_BAD_PATHNAME;
    // A raw build still has the DLL beside its executables until layout runs.
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES &&
        wcscpy_s(leaf + 1, space, L"SnowDesktop.dll") != 0)
        return ERROR_BAD_PATHNAME;
    const auto host = LoadLibraryExW(path, nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!host) return static_cast<int>(GetLastError());
    using Run = int (WINAPI*)(HINSTANCE, PWSTR, int);
    const auto run = reinterpret_cast<Run>(reinterpret_cast<void*>(GetProcAddress(host, "RunSnowDesktop")));
    if (!run) return ERROR_PROC_NOT_FOUND;
    // Keep the module alive through process shutdown (WinRT and worker teardown).
    return run(instance, commandLine, show);
}
