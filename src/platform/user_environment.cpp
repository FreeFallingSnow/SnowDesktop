#include "user_environment.h"

#include <windows.h>
#include <userenv.h>
#include <cwchar>
#include <map>
#include <memory>
#include <string>

namespace snowdesktop
{
namespace
{
struct NameLess
{
    bool operator()(const std::wstring& left, const std::wstring& right) const
    {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};
using Environment = std::map<std::wstring, std::wstring, NameLess>;
}

void RefreshUserEnvironment()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token))
        return;
    void* block = nullptr;
    // Inheriting here would resurrect deleted variables and carry the old PATH.
    const BOOL created = CreateEnvironmentBlock(&block, token, FALSE);
    CloseHandle(token);
    if (!created) return;
    const std::unique_ptr<void, decltype(&DestroyEnvironmentBlock)> owner(block, DestroyEnvironmentBlock);

    Environment current;
    for (auto entry = static_cast<const wchar_t*>(block); *entry; entry += std::wcslen(entry) + 1)
    {
        const auto separator = std::wcschr(entry, L'=');
        if (!separator || separator == entry) continue; // Per-drive working directories.
        current.emplace(std::wstring(entry, separator), separator + 1);
    }

    // Only retire names previously supplied by Windows. Keep process-only
    // settings (e.g. Steam) and leave unchanged entries alone on rebroadcast.
    static Environment previous;
    for (auto it = previous.begin(); it != previous.end();)
    {
        if (!current.contains(it->first) &&
            (SetEnvironmentVariableW(it->first.c_str(), nullptr) || GetLastError() == ERROR_ENVVAR_NOT_FOUND))
            it = previous.erase(it);
        else
            ++it;
    }
    for (const auto& [name, value] : current)
    {
        const auto old = previous.find(name);
        if (old != previous.end() && old->second == value) continue;
        if (SetEnvironmentVariableW(name.c_str(), value.c_str()))
            previous.insert_or_assign(name, value);
    }
}
}
