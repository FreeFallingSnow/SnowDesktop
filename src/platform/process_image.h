#pragma once

#include <filesystem>
#include <string_view>

namespace snowdesktop::process_image
{
inline constexpr wchar_t Desktop[] = L"SnowDesktop.exe";
inline constexpr wchar_t Settings[] = L"SnowDesktop.Settings.exe";
inline constexpr wchar_t Recovery[] = L"SnowDesktop.Recovery.exe";
inline constexpr wchar_t ShellMenu[] = L"SnowDesktop.ShellMenu.exe";
inline constexpr wchar_t ShellOpen[] = L"SnowDesktop.ShellOpen.exe";
inline constexpr wchar_t StartMenu[] = L"SnowDesktop.StartMenu.exe";
inline constexpr wchar_t GameGuard[] = L"SnowDesktop.GameGuard.exe";
inline constexpr wchar_t IconRestore[] = L"SnowDesktop.IconRestore.exe";
inline constexpr wchar_t Startup[] = L"SnowDesktop.Startup.exe";
inline constexpr wchar_t PackagedStartup[] = L"SnowDesktop.PackagedStartup.exe";
inline constexpr wchar_t Symbols[] = L"SnowDesktop.Symbols.exe";
inline constexpr wchar_t WidgetPreview[] = L"SnowDesktop.WidgetPreview.exe";
inline constexpr wchar_t WidgetInstall[] = L"SnowDesktop.WidgetInstall.exe";
inline constexpr wchar_t NativePreview[] = L"SnowDesktop.NativePreview.exe";
inline constexpr wchar_t SettingsPreview[] = L"SnowDesktop.SettingsPreview.exe";
inline constexpr wchar_t AnimationTest[] = L"SnowDesktop.AnimationTest.exe";

// Preserve the caller's selected installation, including test hosts and renamed
// launchers. Recognize only the entry points shipped with the application.
inline bool IsEntry(const std::filesystem::path& image)
{
    const auto leaf = image.filename().wstring();
    for (const auto name : {Desktop, Settings, Recovery, ShellMenu, ShellOpen, StartMenu,
            GameGuard, IconRestore, Startup, PackagedStartup, Symbols, WidgetPreview,
            WidgetInstall, NativePreview, SettingsPreview, AnimationTest})
        if (_wcsicmp(leaf.c_str(), name) == 0) return true;
    return false;
}

inline std::filesystem::path ForRole(const std::filesystem::path& image, const wchar_t* role)
{
    if (image.empty() || !IsEntry(image)) return image;
    return image.parent_path() / role;
}

// The authoring CLI reads resources from a selected installation, which
// can be an arranged package, a raw build or an older single executable.
inline std::filesystem::path ResourceModule(const std::filesystem::path& host)
{
    if (!IsEntry(host)) return host;
    const auto root = host.parent_path();
    std::error_code error;
    for (const auto& folder : {root / L"SnowDesktop.Runtime", root})
    {
        const auto module = folder / L"SnowDesktop.dll";
        if (std::filesystem::is_regular_file(module, error)) return module;
    }
    return host;
}

// The authoring CLI can intentionally target a previous installation.
inline std::filesystem::path ForExternalHost(const std::filesystem::path& image, const wchar_t* role)
{
    const auto entry = ForRole(image, role);
    std::error_code error;
    return std::filesystem::is_regular_file(entry, error) ? entry : image;
}
} // namespace snowdesktop::process_image
