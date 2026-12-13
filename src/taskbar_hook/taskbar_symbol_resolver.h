#pragma once

#include "taskbar_autohide_adapter.h"
#include "tray_modern_adapter.h"
#include "thumbnail_toolbar_protocol.h"
#include "show_desktop_hook_protocol.h"
#include "taskbar_symbol_status.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace snowdesktop::taskbar_hook
{
inline constexpr wchar_t kSymbolHelperCommand[] = L"--internal-taskbar-symbols";
struct AutoHideResolution
{
    DWORD magic = 0x53445359, version = 6;
    DWORD error = ERROR_IO_PENDING;
    AutoHideAdapter adapter;
    DWORD modernTrayError = ERROR_IO_PENDING;
    ModernTrayAdapter modernTray;
    DWORD thumbnailError = ERROR_IO_PENDING;
    thumbnail_toolbar::Adapter thumbnail;
    show_desktop::Adapter showDesktop;
};
// These functions run in the host/helper, never inside Explorer. DbgHelp has
// process-global, single-threaded state; the isolated helper owns all its calls.
std::optional<int> TryRunTaskbarSymbolHelper();
AutoHideResolution RunTaskbarSymbolHelper(const std::filesystem::path& executable,
    const std::filesystem::path& cacheRoot, HANDLE cancel, SymbolFile file = SymbolFile::Taskbar,
    const std::function<bool()>& cancelled = {});
SymbolStatus InspectSymbolStatus(SymbolFile file);
std::optional<std::wstring> CurrentSymbolCacheKey(SymbolFile file);
}
