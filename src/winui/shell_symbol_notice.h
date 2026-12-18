#pragma once

#include "settings_presenter_controls.h"
#include "taskbar_hook/taskbar_symbol_status.h"
#include <algorithm>
#include <functional>
#include <string>
#include <string_view>

namespace snowdesktop::winui
{
inline std::string_view SymbolStepKey(taskbar_hook::SymbolStep step) noexcept
{
    using taskbar_hook::SymbolStep;
    switch (step)
    {
    case SymbolStep::HelperStart:
    case SymbolStep::HelperWait:
    case SymbolStep::HelperResult: return "settings.pdb.step.helper";
    case SymbolStep::SystemPath:
    case SymbolStep::OpenFile: return "settings.pdb.step.open";
    case SymbolStep::CreateMapping:
    case SymbolStep::MapView:
    case SymbolStep::QueryRegion:
    case SymbolStep::ShortRegion: return "settings.pdb.step.map";
    case SymbolStep::DosHeader:
    case SymbolStep::NtHeader:
    case SymbolStep::ImageSize:
    case SymbolStep::PeHeader: return "settings.pdb.step.header";
    case SymbolStep::Architecture: return "settings.pdb.step.architecture";
    case SymbolStep::DebugDirectory: return "settings.pdb.step.debug";
    case SymbolStep::CodeView: return "settings.pdb.step.identity";
    case SymbolStep::CacheDirectory:
    case SymbolStep::CacheLookup: return "settings.pdb.step.cache";
    case SymbolStep::Session:
    case SymbolStep::Connect:
    case SymbolStep::Request:
    case SymbolStep::Send:
    case SymbolStep::Response: return "settings.pdb.step.request";
    case SymbolStep::ContentLength:
    case SymbolStep::Receive:
    case SymbolStep::DownloadSize: return "settings.pdb.step.download";
    case SymbolStep::CreatePartial:
    case SymbolStep::WritePartial:
    case SymbolStep::ClosePartial:
    case SymbolStep::ReplaceCache: return "settings.pdb.step.save";
    case SymbolStep::Initialize: return "settings.pdb.step.init";
    case SymbolStep::LoadCached:
    case SymbolStep::LoadDownloaded: return "settings.pdb.step.load";
    case SymbolStep::VerifyCached:
    case SymbolStep::VerifyDownloaded: return "settings.pdb.step.verify";
    case SymbolStep::LookupFunction:
    case SymbolStep::ValidateFunction: return "settings.pdb.step.resolve";
    default: return {};
    }
}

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
    if (status.phase == SymbolPhase::Failed)
    {
        if (const auto stepKey = SymbolStepKey(status.step); !stepKey.empty())
        {
            message = localize(stepKey);
            constexpr std::wstring_view marker = L"{file}";
            if (const auto pos = message.find(marker); pos != std::wstring::npos)
                message.replace(pos, marker.size(), explorer ? L"explorer.exe" : L"Taskbar.dll");
            message += L"\nPDB-" + std::to_wstring(static_cast<unsigned>(status.step));
        }
        if (status.error) message += L" · " + localize("settings.pdb.errorCode") + L" " + std::to_wstring(status.error);
    }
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
