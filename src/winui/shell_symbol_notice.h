#pragma once

#include "settings_presenter_controls.h"
#include "taskbar_hook/taskbar_symbol_status.h"
#include <string_view>

namespace snowdesktop::winui
{
inline void UpdateShellSymbolNotice(
    const presenter_controls::muxc::InfoBar& bar,
    const std::function<std::wstring(std::string_view)>& localize,
    taskbar_hook::SymbolFile file, const taskbar_hook::SymbolStatus& status, bool systemFallback = false)
{
    using taskbar_hook::SymbolPhase;
    using presenter_controls::muxc::InfoBarSeverity;
    const bool explorer = file == taskbar_hook::SymbolFile::Explorer;
    const auto description = localize(explorer ? "settings.pdb.explorer.description" :
        "settings.pdb.taskbar.description");
    std::string_view key = "settings.pdb.idle";
    auto severity = InfoBarSeverity::Informational;
    switch (status.phase)
    {
    case SymbolPhase::Idle: break;
    case SymbolPhase::Checking: key = "settings.pdb.checking"; break;
    case SymbolPhase::Missing:
        key = "settings.pdb.missing";
        severity = InfoBarSeverity::Warning;
        break;
    case SymbolPhase::Downloading: key = "settings.pdb.downloading"; break;
    case SymbolPhase::Ready: key = "settings.pdb.ready"; break;
    case SymbolPhase::Unavailable: key = "settings.pdb.unavailable"; break;
    case SymbolPhase::Failed:
        key = "settings.pdb.failed";
        severity = InfoBarSeverity::Warning;
        break;
    }
    auto message = localize(key);
    if (status.phase == SymbolPhase::Downloading && status.total)
        message += L" " + std::to_wstring((std::min)(status.received, status.total) * 100u / status.total) + L"%";
    if (status.phase == SymbolPhase::Failed && status.error)
        message += L" (" + std::to_wstring(status.error) + L")";
    if (systemFallback)
        message += L"\n" + localize("settings.pdb.windowsFallback");
    message += L"\n" + description;
    const std::wstring_view title = explorer ? L"explorer.pdb" : L"Taskbar.pdb";
    if (std::wstring_view(bar.Title()) != title) bar.Title(title);
    if (bar.Severity() != severity) bar.Severity(severity);
    if (std::wstring_view(bar.Message()) != message) bar.Message(message);
    if (!bar.IsOpen()) bar.IsOpen(true);
}
}
