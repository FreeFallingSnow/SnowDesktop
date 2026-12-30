#include "data/atomic_file.h"
#include "desktop/windows_desktop_layout_registry.h"
#include "common/json_value.h"
#include <sstream>
#include "dock_settings.h"
#include "taskbar_autohide_recovery.h"
#include "bar_monitor_overrides_storage.h"
#include "dock_settings_rules.h"
#include "dock_minimize_protocol.h"
#include "dock_fullscreen_policy.h"
#include "dock_tray_rules.h"
#include "platform/runtime_module_policy.h"
#include "platform/explorer_shell_launch.h"
#include "settings/animation_settings.h"
#include <cmath>
#include "theme/personalization.h"
#include "theme/taskbar_appearance.h"
#include "dock_gradient_storage.h"
#include "dock_fullscreen_storage.h"
#include "dock_tray_storage.h"
#include "common/utils.h"
#include "theme/surface_theme.h"

#include "data/data_paths.h"
#include "platform/deployment_context.h"
#include "platform/injectable_runtime_cache.h"
#include "taskbar_hook/taskbar_hook_protocol.h"
#include "taskbar_hook/taskbar_native.h"
#include "taskbar_hook/taskbar_autohide_rules.h"
#include "taskbar_minimize_input.h"
#include "platform/taskbar_monitor.h"
#include "taskbar_hook/taskbar_connection.h"
#include "taskbar_hook/taskbar_failure_feedback.h"
#include "diagnostics/diagnostic_log.h"
#include "platform/operation_feedback.h"
#include "diagnostics/performance_trace.h"
#include "ui/render/graphics_device_recovery.h"

#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <climits>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

static std::atomic<DWORD> taskbarRecoverySequence{};

void NotifySystemTaskbarRecovery() noexcept
{
    ++taskbarRecoverySequence;
}

static bool IsTaskbarWindow(HWND window)
{
    wchar_t name[64]{};
    return window && GetClassNameW(window, name, 64) &&
        (!_wcsicmp(name, L"Shell_TrayWnd") || !_wcsicmp(name, L"Shell_SecondaryTrayWnd"));
}

std::vector<HWND> FindSystemTaskbarWindows(const std::vector<HWND>& previous)
{
    struct Bars
    {
        std::vector<HWND> windows;
        void Add(HWND window)
        {
            if (!IsTaskbarWindow(window)) return;
            if (std::find(windows.begin(), windows.end(), window) == windows.end())
                windows.push_back(window);
        }
    } bars;
    // Start and Task View can temporarily reparent the live taskbars.
    const auto primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    bars.Add(primary);
    for (HWND window : previous) bars.Add(window);
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        reinterpret_cast<Bars*>(value)->Add(window);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&bars));
    DWORD pid = 0;
    if (primary && GetWindowThreadProcessId(primary, &pid))
        snowdesktop::taskbar_hook::RemoveStaleTaskbarWindows(bars.windows, pid);
    return std::move(bars.windows);
}

void ConfigureSystemTaskbarTargetProtection(
    SystemTaskbarTargetAppearance& target,
    bool suppressionRequested, bool protectActivation, bool hasDock,
    bool allMonitors) noexcept
{
    // Permanent hiding follows the selected monitor scope. Passive activation
    // from a minimized application can reach taskbars on screens without a
    // Dock; intentional shell-panel access still releases that protection.
    target.suppressTaskbar = suppressionRequested && (allMonitors || hasDock);
    // Keep the controller attached while a shell panel is open. Its per-window
    // decision releases the current request without disabling future requests.
    target.protectAutoHideActivation = protectActivation;
}

bool ShouldSuppressSystemTaskbar(const DockSettings& settings,
    bool dockEnabled) noexcept
{
    return settings.suppressSystemTaskbar &&
        (settings.suppressSystemTaskbarAllMonitors || dockEnabled);
}

bool ShowDockWindowsButton(const DockSettings& settings) noexcept
{
    return settings.showWindowsButton;
}

bool ShouldProtectAutoHideTaskbar(const DockSettings& settings,
    bool dockEnabled, bool autoHideEnabled) noexcept
{
    // Protection belongs to an active Dock on any edge. Windows auto-hide
    // alone must not activate integration. Permanent hiding also needs it
    // when the original Windows auto-hide preference was disabled.
    return snowdesktop::runtime_modules::ProtectAutoHide(dockEnabled, autoHideEnabled, settings.suppressSystemTaskbar);
}

PersonalizationSettings ResolveDockAppearance(const DockSettings& settings, const PersonalizationSettings& global)
{
    auto value = settings.followComponentAppearance ? global :
        settings.appearancePreset == kAppearancePresetCustom ? settings.customAppearance : MakeAppearancePreset(settings.appearancePreset);
    value.cornerRadius = settings.followComponentCornerRadius ? global.cornerRadius : settings.cornerRadius;
    return value;
}

PersonalizationSettings ResolveDockRuleAppearance(const DockSettings& settings,
    const DockAppearanceRule& rule, const PersonalizationSettings& global)
{
    auto value = rule.appearancePreset == -1 ? global :
        rule.appearancePreset == kAppearancePresetCustom ? rule.appearance : MakeAppearancePreset(rule.appearancePreset);
    value.cornerRadius = settings.followComponentCornerRadius ? global.cornerRadius : settings.cornerRadius;
    return value;
}

PersonalizationSettings ResolveDockMonitorAppearance(const DockSettings& settings,
    const PersonalizationSettings& global, BarMonitorRole role, bool appWindow, bool maximized)
{
    using namespace snowdesktop;
    static const BarMonitorThemes first;
    const auto& themes = role == BarMonitorRole::First ? first :
        role == BarMonitorRole::Last ? settings.lastMonitorThemes : settings.otherMonitorThemes;
    const auto scene = ActiveBarThemeScene(themes, appWindow, maximized,
        settings.appWindow.enabled, settings.maximizedWindow.enabled);
    const auto& selection = themes.At(scene);
    if (!selection && scene != BarThemeScene::Default)
        return ResolveDockRuleAppearance(settings,
            scene == BarThemeScene::MaximizedWindow ? settings.maximizedWindow : settings.appWindow, global);
    const auto& theme = BarThemeUsesScreenDefault(selection) ? themes.defaultTheme : selection;
    if (!theme) return ResolveDockAppearance(settings, global);
    auto appearance = ResolveBarMonitorTheme(*theme, global);
    appearance.cornerRadius = settings.followComponentCornerRadius ? global.cornerRadius : settings.cornerRadius;
    return appearance;
}

void SelectDockAppearance(DockSettings& settings, bool followGlobal,
    int preset, const PersonalizationSettings& global)
{
    if (!followGlobal && preset == kAppearancePresetCustom &&
        (settings.followComponentAppearance || settings.appearancePreset != kAppearancePresetCustom))
    {
        settings.customAppearance = ResolveDockAppearance(settings, global);
        settings.customAppearance.backgroundPreset = kAppearancePresetCustom;
    }
    settings.followComponentAppearance = followGlobal;
    if (!followGlobal) settings.appearancePreset = preset;
}

void NormalizeDockSettings(DockSettings& settings)
{
    for (const auto role : {BarMonitorRole::First, BarMonitorRole::Last, BarMonitorRole::Other})
    {
        auto& position = settings.desktopStylePresets.For(role).companionPosition;
        if (position < DockPosition::Bottom || position > DockPosition::Right)
            position = DockPosition::Bottom;
    }
    // Legacy files may have per-display suppression on and auto-hide off.
    if (settings.suppressSystemTaskbar) settings.systemTaskbarAutoHide = true;
    settings.edgeDistanceScale = ClampDockEdgeDistanceScale(settings.edgeDistanceScale);
    settings.mergedCenterWidthScalePercent = std::clamp(settings.mergedCenterWidthScalePercent,
        kMergedCenterMinimumWidthScalePercent, kMergedCenterMaximumWidthScalePercent);
    settings.attentionDotSizeScale = snowdesktop::dock_attention_dot::NormalizeSizeScale(settings.attentionDotSizeScale);
    settings.attentionDotOffset = snowdesktop::dock_attention_dot::NormalizeOffset(settings.attentionDotOffset);
    settings.cornerRadius = std::isfinite(settings.cornerRadius)
        ? std::clamp(settings.cornerRadius, 0.0f, 28.0f) : DockSettings{}.cornerRadius;
    switch (settings.appearancePreset)
    {
    case kAppearancePresetDark: case kAppearancePresetLight:
    case kAppearancePresetGlassDark: case kAppearancePresetGlassLight:
    case kAppearancePresetGlassTransparent:
    case kAppearancePresetAcrylicDark: case kAppearancePresetAcrylicLight:
    case kAppearancePresetCustom: break;
    default: settings.appearancePreset = kAppearancePresetCustom; break;
    }
    settings.hoverEffect = snowdesktop::animation::NormalizeHoverEffect(settings.hoverEffect);
    settings.hoverScale = snowdesktop::animation::NormalizeHoverScale(settings.hoverScale);
    settings.launchEffect = snowdesktop::animation::NormalizeLaunchEffect(settings.launchEffect);
    settings.windowEffect = snowdesktop::animation::NormalizeWindowEffect(settings.windowEffect);
    for (auto* monitor : {&settings.lastMonitorOverride, &settings.otherMonitorOverride})
    {
        if (monitor->hoverEffect) monitor->hoverEffect = snowdesktop::animation::NormalizeHoverEffect(*monitor->hoverEffect);
        if (monitor->hoverScale) monitor->hoverScale = snowdesktop::animation::NormalizeHoverScale(*monitor->hoverScale);
        if (monitor->launchEffect) monitor->launchEffect = snowdesktop::animation::NormalizeLaunchEffect(*monitor->launchEffect);
        if (monitor->windowEffect) monitor->windowEffect = snowdesktop::animation::NormalizeWindowEffect(*monitor->windowEffect);
    }
    settings.edgeRevealGesture = settings.edgeRevealGesture == 1 ? 1 : 0;
    settings.edgeHoverDelayMs = snowdesktop::dock_settings_rules::NormalizeEdgeHoverDelayMs(settings.edgeHoverDelayMs);
    settings.fullscreenPolicy = snowdesktop::dock_fullscreen::Normalize(static_cast<int>(settings.fullscreenPolicy));
    snowdesktop::dock_fullscreen::NormalizeExceptions(settings.fullscreenExceptions);
    snowdesktop::dock_fullscreen::NormalizeApplications(settings.maximizedAppExceptions, 128);
    snowdesktop::dock_tray::NormalizeRules(settings.trayApplications);
    snowdesktop::dock_settings_rules::NormalizeAlwaysEnabledFeatures(
        settings.showRunningApps,
        settings.showWindowPreviews);
}

PersonalizationSettings MakeTransparentTaskbarAppearance()
{
    auto appearance = PersonalizationSettings::DarkPreset();
    appearance.widgetBgR = appearance.widgetBgG = appearance.widgetBgB = 0.f;
    appearance.widgetBorderR = appearance.widgetBorderG = appearance.widgetBorderB = 0.f;
    appearance.widgetAlpha = appearance.widgetBorderAlpha = appearance.gradientEndA = 0.f;
    appearance.widgetEdgeHighlightEnabled = false;
    appearance.backgroundPreset = kAppearancePresetTaskbarTransparent;
    appearance.glassEnabled = appearance.acrylicEnabled = false;
    return appearance;
}

namespace
{
bool ReadBoolField(const std::string& text, const char* field, bool& out)
{
    const std::string marker = "\"" + std::string(field) + "\"";
    size_t position = text.find(marker);
    if (position == std::string::npos) return false;
    position = text.find(':', position);
    if (position == std::string::npos) return false;
    position = text.find_first_not_of(" \t\r\n", position + 1);
    if (position == std::string::npos) return false;
    if (text.compare(position, 4, "true") == 0) { out = true; return true; }
    if (text.compare(position, 5, "false") == 0) { out = false; return true; }
    return false;
}

bool ReadDoubleField(const std::string& text, const char* field, double& out)
{
    const std::string marker = "\"" + std::string(field) + "\"";
    size_t position = text.find(marker);
    if (position == std::string::npos) return false;
    position = text.find(':', position);
    if (position == std::string::npos) return false;
    position = text.find_first_not_of(" \t\r\n", position + 1);
    if (position == std::string::npos) return false;
    try
    {
        out = std::stod(text.substr(position));
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void ReadDynamicRule(const std::string& text, const char* prefix,
    SystemTaskbarDynamicRule& rule)
{
    const std::string base(prefix);
    const auto key = [&base](const char* suffix) {
        return base + suffix;
    };
    double value = 0.0;
    ReadBoolField(text, key("Enabled").c_str(), rule.enabled);
    if (ReadDoubleField(text, key("Mode").c_str(), value))
    {
        rule.themeMode = static_cast<SystemTaskbarThemeMode>(
            std::clamp(static_cast<int>(value), 0, kSystemTaskbarThemeModeCount - 1));
    }
    if (ReadDoubleField(text, key("ContentTheme").c_str(), value))
        rule.contentTheme = std::clamp(static_cast<int>(value), -1, 1);

    PersonalizationSettings& style = rule.appearance;
    if (ReadDoubleField(text, key("BackgroundR").c_str(), value))
        style.widgetBgR = static_cast<float>(value);
    if (ReadDoubleField(text, key("BackgroundG").c_str(), value))
        style.widgetBgG = static_cast<float>(value);
    if (ReadDoubleField(text, key("BackgroundB").c_str(), value))
        style.widgetBgB = static_cast<float>(value);
    if (ReadDoubleField(text, key("BorderR").c_str(), value))
        style.widgetBorderR = static_cast<float>(value);
    if (ReadDoubleField(text, key("BorderG").c_str(), value))
        style.widgetBorderG = static_cast<float>(value);
    if (ReadDoubleField(text, key("BorderB").c_str(), value))
        style.widgetBorderB = static_cast<float>(value);
    if (ReadDoubleField(text, key("BackgroundAlpha").c_str(), value))
        style.widgetAlpha = static_cast<float>(value);
    if (ReadDoubleField(text, key("BorderAlpha").c_str(), value))
        style.widgetBorderAlpha = static_cast<float>(value);
    if (ReadDoubleField(text, key("BlurRadius").c_str(), value))
        style.glassBlurRadius = static_cast<float>(value);
    ReadBoolField(text, key("GlassEnabled").c_str(), style.glassEnabled);
    ReadBoolField(text, key("AcrylicEnabled").c_str(),
        style.acrylicEnabled);
    style.backgroundPreset = kAppearancePresetCustom;
}

void WriteDynamicRule(std::ostream& file, const char* prefix,
    const SystemTaskbarDynamicRule& rule)
{
    const PersonalizationSettings& style = rule.appearance;
    file << "  \"" << prefix << "Enabled\": "
         << (rule.enabled ? "true" : "false") << ",\n";
    file << "  \"" << prefix << "Mode\": "
         << static_cast<int>(rule.themeMode) << ",\n";
    file << "  \"" << prefix << "ContentTheme\": "
         << rule.contentTheme << ",\n";
    file << "  \"" << prefix << "BackgroundR\": "
         << style.widgetBgR << ",\n";
    file << "  \"" << prefix << "BackgroundG\": "
         << style.widgetBgG << ",\n";
    file << "  \"" << prefix << "BackgroundB\": "
         << style.widgetBgB << ",\n";
    file << "  \"" << prefix << "BorderR\": "
         << style.widgetBorderR << ",\n";
    file << "  \"" << prefix << "BorderG\": "
         << style.widgetBorderG << ",\n";
    file << "  \"" << prefix << "BorderB\": "
         << style.widgetBorderB << ",\n";
    file << "  \"" << prefix << "BackgroundAlpha\": "
         << style.widgetAlpha << ",\n";
    file << "  \"" << prefix << "BorderAlpha\": "
         << style.widgetBorderAlpha << ",\n";
    file << "  \"" << prefix << "GlassEnabled\": "
         << (style.glassEnabled ? "true" : "false") << ",\n";
    file << "  \"" << prefix << "AcrylicEnabled\": "
         << (style.acrylicEnabled ? "true" : "false") << ",\n";
    file << "  \"" << prefix << "BlurRadius\": "
         << style.glassBlurRadius << ",\n";
}

bool IsWindows11OrGreater()
{
    using RtlGetVersionProc = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionProc>(
        GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    if (!rtlGetVersion) return false;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    return rtlGetVersion(&version) == 0 &&
        version.dwMajorVersion >= 10 && version.dwBuildNumber >= 22000;
}

bool ReadSystemTaskbarAutoHideEnabled()
{
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    return (SHAppBarMessage(ABM_GETSTATE, &data) & ABS_AUTOHIDE) != 0;
}

// Native Windows 11 taskbar location, stored as an ABE_* value.
constexpr wchar_t kTaskbarLocationKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
constexpr wchar_t kTaskbarLocationValue[] = L"TaskbarLocation";

std::optional<DWORD> ReadStoredTaskbarLocation()
{
    DWORD edge = 0;
    DWORD size = sizeof(edge);
    if (RegGetValueW(HKEY_CURRENT_USER, kTaskbarLocationKey, kTaskbarLocationValue,
            RRF_RT_REG_DWORD, nullptr, &edge, &size) != ERROR_SUCCESS || edge > ABE_BOTTOM)
        return std::nullopt;
    return edge;
}

std::optional<UINT> ReadAppliedTaskbarEdge(HWND taskbar)
{
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.hWnd = taskbar;
    data.uEdge = UINT_MAX;
    if (!SHAppBarMessage(ABM_GETTASKBARPOS, &data) || data.uEdge > ABE_BOTTOM)
        return std::nullopt;
    return data.uEdge;
}

bool ReadSystemTaskbarAlignmentCentered()
{
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
            L"TaskbarAl", RRF_RT_REG_DWORD, nullptr,
            &value, &size) != ERROR_SUCCESS)
        return true;
    return value != 0;
}

bool ReadWindowsSystemLightThemeEnabled()
{
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr,
            &value, &size) != ERROR_SUCCESS)
        return true;
    return value != 0;
}

using snowdesktop::dock::AutoHideAction;
using snowdesktop::dock::AutoHideWrite;

AutoHideWrite ApplySystemTaskbarAutoHideEnabled(bool enabled, ULONGLONG disableUntil)
{
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    const DWORD explorer = snowdesktop::ShellDesktopProcessId();
    data.hWnd = snowdesktop::ExplorerTaskbarWindow(explorer);
    if (!data.hWnd) return AutoHideWrite::Failed;
    const UINT_PTR currentState = SHAppBarMessage(ABM_GETSTATE, &data);
    const bool current = (currentState & ABS_AUTOHIDE) != 0;
    // A queued request can outlive the taskbar that triggered it. Check
    // before accepting even an unchanged state, especially a zero result.
    if (snowdesktop::ExplorerTaskbarWindow(explorer) != data.hWnd) return AutoHideWrite::Failed;
    if (current == enabled) return AutoHideWrite::Unchanged;
    if (enabled && !IsWindows11OrGreater() && !IsWindowVisible(data.hWnd)) return AutoHideWrite::Failed;
    data.lParam = static_cast<LPARAM>(enabled
        ? (currentState | ABS_AUTOHIDE)
        : (currentState & ~static_cast<UINT_PTR>(ABS_AUTOHIDE)));
    // Do not execute an old off command after a long queue or Shell stall.
    if (!enabled && GetTickCount64() >= disableUntil) return AutoHideWrite::Failed;
    SHAppBarMessage(ABM_SETSTATE, &data);
    // ABM_SETSTATE itself always succeeds. A missing Shell must never
    // masquerade as successful confirmation of an explicit off request.
    return ReadSystemTaskbarAutoHideEnabled() == enabled &&
        snowdesktop::ExplorerTaskbarWindow(explorer) == data.hWnd ? AutoHideWrite::Changed : AutoHideWrite::Failed;
}

bool ApplySystemTaskbarAlignmentCentered(bool centered)
{
    if (ReadSystemTaskbarAlignmentCentered() == centered)
        return true;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
            0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD value = centered ? 1 : 0;
    const LONG result = RegSetValueExW(key, L"TaskbarAl", 0,
        REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    if (result != ERROR_SUCCESS)
        return false;

    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
        reinterpret_cast<LPARAM>(L"TraySettings"),
        SMTO_ABORTIFHUNG | SMTO_NORMAL, 1500, &ignored);
    return ReadSystemTaskbarAlignmentCentered() == centered;
}

bool ApplyWindowsSystemLightThemeEnabled(bool enabled)
{
    if (ReadWindowsSystemLightThemeEnabled() == enabled)
        return true;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const DWORD value = enabled ? 1 : 0;
    const LONG result = RegSetValueExW(key, L"SystemUsesLightTheme", 0,
        REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    if (result != ERROR_SUCCESS)
        return false;

    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
        reinterpret_cast<LPARAM>(L"ImmersiveColorSet"),
        SMTO_ABORTIFHUNG | SMTO_NORMAL, 1500, &ignored);
    SendNotifyMessageW(HWND_BROADCAST, WM_THEMECHANGED, 0, 0);
    return ReadWindowsSystemLightThemeEnabled() == enabled;
}

class WindowsShellSettingsController
{
public:
    WindowsShellSettingsController()
        : worker_([this] { Run(); })
    {
    }

    ~WindowsShellSettingsController()
    {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (worker_.joinable())
            worker_.join();
    }

    bool RequestAutoHide(bool enabled)
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return false;
        recovery_.Select(GetTickCount64(), enabled);
        Queue(autoHide_, enabled);
        return true;
    }

    void LayoutChanged()
    {
        std::lock_guard lock(mutex_);
        recovery_.EnvironmentChanged(GetTickCount64(), true);
    }

    SystemTaskbarAutoHideSample ReconcileAutoHide(bool required)
    {
        // Shell calls may pump messages. Never hold the queue lock across
        // them or apply a sample taken before a newer settings request.
        std::uint64_t generation;
        {
            std::lock_guard lock(mutex_);
            if (autoHide_.visible)
            {
                if (!recovery_.disableUntil || GetTickCount64() < recovery_.disableUntil)
                    return {autoHide_.value};
                // Abandon an expired queued request and ignore a late completion.
                autoHide_.pending = autoHide_.visible = false;
                ++autoHide_.generation;
                recovery_.Reset();
                return {false, false, true};
            }
            generation = autoHide_.generation;
        }
        const DWORD explorer = snowdesktop::ShellDesktopProcessId();
        const HWND primary = snowdesktop::ExplorerTaskbarWindow(explorer);
        const bool enabled = primary && ReadSystemTaskbarAutoHideEnabled();
        const bool available = primary && snowdesktop::ExplorerTaskbarWindow(explorer) == primary;
        const auto now = GetTickCount64();
        const auto sequence = taskbarRecoverySequence.load();
        std::lock_guard lock(mutex_);
        if (stopping_ || generation != autoHide_.generation) return {autoHide_.value};
        const bool replaced = available && explorer_ && explorer != explorer_;
        if (replaced || (available && primary_ && primary != primary_) || sequence != recoverySequence_)
            recovery_.EnvironmentChanged(now, replaced);
        if (available)
        {
            primary_ = primary;
            explorer_ = explorer;
        }
        recoverySequence_ = sequence;
        const auto action = recovery_.Observe(now, required, enabled, available);
        if (action == AutoHideAction::Enable || action == AutoHideAction::Disable)
            Queue(autoHide_, action == AutoHideAction::Enable);
        return {available && enabled, action == AutoHideAction::Notify, action == AutoHideAction::DisableFailed};
    }

    bool RequestAlignment(bool centered)
    {
        return Request(alignment_, centered);
    }

    bool RequestSystemTheme(bool enabled)
    {
        return Request(systemTheme_, enabled);
    }

    std::optional<bool> RequestedAutoHide() const
    {
        std::lock_guard lock(mutex_);
        // Do not let a failed Always visible request get imported as a
        // new auto-hide preference while Explorer is coming back.
        if (recovery_.disableUntil) return false;
        if (autoHide_.visible) return autoHide_.value;
        return std::nullopt;
    }

    std::optional<bool> RequestedAlignment() const
    {
        return Requested(alignment_);
    }

    std::optional<bool> RequestedSystemTheme() const
    {
        return Requested(systemTheme_);
    }

private:
    struct SettingRequest
    {
        bool pending = false;
        bool visible = false;
        bool value = false;
        std::uint64_t generation = 0;
    };

    struct WorkItem
    {
        bool valid = false;
        bool value = false;
        std::uint64_t generation = 0;
    };

    void Queue(SettingRequest& request, bool value)
    {
        request.pending = request.visible = true;
        request.value = value;
        ++request.generation;
        wake_.notify_one();
    }

    bool Request(SettingRequest& request, bool value)
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return false;
        Queue(request, value);
        return true;
    }

    std::optional<bool> Requested(const SettingRequest& request) const
    {
        std::lock_guard lock(mutex_);
        if (!request.visible)
            return std::nullopt;
        return request.value;
    }

    static WorkItem Take(SettingRequest& request)
    {
        if (!request.pending)
            return {};
        request.pending = false;
        return { true, request.value, request.generation };
    }

    void Complete(SettingRequest& request, const WorkItem& work)
    {
        if (!work.valid)
            return;
        std::lock_guard lock(mutex_);
        if (!request.pending && request.generation == work.generation)
            request.visible = false;
    }

    void Run()
    {
        for (;;)
        {
            WorkItem autoHide;
            ULONGLONG disableUntil = 0;
            WorkItem alignment;
            WorkItem systemTheme;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] {
                    return stopping_ || autoHide_.pending ||
                        alignment_.pending || systemTheme_.pending;
                });
                if (stopping_ && !autoHide_.pending &&
                    !alignment_.pending && !systemTheme_.pending)
                    return;
                autoHide = Take(autoHide_);
                disableUntil = recovery_.disableUntil;
                alignment = Take(alignment_);
                systemTheme = Take(systemTheme_);
            }

            if (autoHide.valid)
            {
                const auto result = ApplySystemTaskbarAutoHideEnabled(autoHide.value, disableUntil);
                unsigned attempt = 0;
                {
                    std::lock_guard lock(mutex_);
                    if (autoHide.generation == autoHide_.generation)
                    {
                        autoHide_.visible = false;
                        recovery_.Complete(GetTickCount64(), autoHide.value, result);
                        attempt = recovery_.attempts;
                    }
                }
                if (attempt)
                {
                    wchar_t line[160]{};
                    swprintf_s(line, L"TaskbarRecovery phase=write enabled=%d attempt=%u result=%ls",
                        autoHide.value, attempt, result == AutoHideWrite::Changed ? L"changed" :
                        result == AutoHideWrite::Unchanged ? L"unchanged" : L"failed");
                    WriteDiagnosticLogEntry(line, result == AutoHideWrite::Failed ?
                        DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
                }
            }
            if (alignment.valid)
                ApplySystemTaskbarAlignmentCentered(alignment.value);
            Complete(alignment_, alignment);
            if (systemTheme.valid)
                ApplyWindowsSystemLightThemeEnabled(systemTheme.value);
            Complete(systemTheme_, systemTheme);
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    SettingRequest autoHide_;
    snowdesktop::dock::AutoHideRecovery recovery_;
    HWND primary_ = nullptr;
    DWORD explorer_ = 0, recoverySequence_ = 0;
    SettingRequest alignment_;
    SettingRequest systemTheme_;
    bool stopping_ = false;
    std::thread worker_;
};

WindowsShellSettingsController& GetWindowsShellSettingsController()
{
    static WindowsShellSettingsController controller;
    return controller;
}

class TaskbarBackdropController
{
public:
    TaskbarBackdropController()
        : injectionCancelEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
    }

    ~TaskbarBackdropController()
    {
        if (injectionCancelEvent_)
            SetEvent(injectionCancelEvent_);
        if (injectionThread_.joinable())
            injectionThread_.join();
        if (injectionCancelEvent_)
            CloseHandle(injectionCancelEvent_);
    }

    void NotifyTaskbarCreated()
    {
        std::lock_guard lock(mutex_);
        if (!OpenState()) return;

        DWORD currentExplorerProcessId = 0;
        if (HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr))
            GetWindowThreadProcessId(taskbar, &currentExplorerProcessId);

        // A TaskbarCreated broadcast can arrive before Shell_TrayWnd is fully
        // available. Clear only stale-process state; same-process taskbar
        // recreation is still owned by the existing visual-tree watcher.
        const bool explorerProcessChanged = !currentExplorerProcessId ||
            state_->explorerProcessId != currentExplorerProcessId;
        if (explorerProcessChanged)
        {
            if (injectionCancelEvent_)
                SetEvent(injectionCancelEvent_);
            state_->explorerProcessId = 0;
            InterlockedExchange(&state_->status,
                snowdesktop::taskbar_hook::kStatusIdle);
            InterlockedExchange(&state_->lastError, ERROR_SUCCESS);
            InterlockedExchange(&state_->diagnosticStage, 0);
        }
        // Duplicate broadcasts must not postpone an outstanding retry forever.
        if (explorerProcessChanged) lastInjectionAttemptTick_ = 0;
    }

    bool Apply(bool hookEnabled, bool defaultEnabled,
        const PersonalizationSettings& appearance,
        const std::vector<SystemTaskbarTargetAppearance>& targets, bool appearanceEnabled,
        bool suppressTaskbar)
    {
        snowdesktop::performance::Scope trace("shared.taskbar", "controller.apply");
        hookEnabled = hookEnabled && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar);
        if (!hookEnabled) snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::Taskbar, 0);
        // Reap a completed worker before reusing its std::thread object. The
        // actual injection never runs on the UI thread.
        if (!injectionInFlight_.load(std::memory_order_acquire) &&
            injectionThread_.joinable())
            injectionThread_.join();

        std::lock_guard lock(mutex_);
        if (!OpenState())
            return false;

        // The shared flag records the previous publication, including one
        // left by a previous host. Only an enabled -> disabled transition
        // needs a synchronous release. Native detach retries on its own timer.
        if (!hookEnabled && !state_->enabled)
        {
            RetryRelease();
            return true;
        }
        releaseWindows_.clear();

        HWND primaryTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!primaryTaskbar && state_->primaryTaskbar)
        {
            // Task View can reparent a live primary. Keep its identity
            // only while both its class and its Explorer process still match.
            const auto previous = reinterpret_cast<HWND>(state_->primaryTaskbar);
            wchar_t name[64]{};
            DWORD process = 0;
            if (GetWindowThreadProcessId(previous, &process) && process == state_->explorerProcessId &&
                GetClassNameW(previous, name, 64) && wcscmp(name, L"Shell_TrayWnd") == 0)
                primaryTaskbar = previous;
        }
        DWORD explorerProcessId = 0;
        if (primaryTaskbar)
            GetWindowThreadProcessId(primaryTaskbar, &explorerProcessId);
        // A surviving secondary bar may still need its XAML reset while
        // Explorer is recreating the primary taskbar.
        if (!hookEnabled && !explorerProcessId)
            explorerProcessId = state_->explorerProcessId ? state_->explorerProcessId : injectedExplorerProcessId_;

        // TAP can fail after the native attach acknowledged.
        const DWORD appearanceError = static_cast<DWORD>(state_->lastError);
        if (hookEnabled && appearanceEnabled && state_->enabled && state_->appearanceEnabled &&
            state_->status == snowdesktop::taskbar_hook::kStatusFailed &&
            state_->ownerProcessId == GetCurrentProcessId() &&
            state_->explorerProcessId == explorerProcessId &&
            (!appearanceFailureReported_ || reportedFailureExplorer_ != explorerProcessId ||
                reportedFailureError_ != appearanceError))
        {
            const std::wstring diagnostic = L"[TaskbarAppearance] failed; explorerPid=" + std::to_wstring(explorerProcessId) +
                L" stage=" + std::to_wstring(state_->diagnosticStage) + L" error=" +
                std::to_wstring(static_cast<HRESULT>(appearanceError));
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, diagnostic.c_str(), DiagnosticLogLevel::Error);
            appearanceFailureReported_ = true;
            reportedFailureExplorer_ = explorerProcessId;
            reportedFailureError_ = appearanceError;
            const snowdesktop::taskbar_hook::AppearanceFailureKey failure{
                GetCurrentProcessId(), explorerProcessId, appearanceError};
            using snowdesktop::operation_feedback::WarningAction;
            const bool deviceLost = snowdesktop::GraphicsDeviceRecovery::IsDeviceFailure(
                static_cast<HRESULT>(appearanceError), S_OK);
            snowdesktop::operation_feedback::Report({
                deviceLost ? "app.settings.taskbar_gpu_restart" : "app.settings.taskbar_connect_failed",
                {}, appearanceError, true, [failure] { return failure.IsCurrent(); },
                deviceLost ? WarningAction::RestartApplication : WarningAction::None});
        }
        if (!hookEnabled || !appearanceEnabled || state_->status == snowdesktop::taskbar_hook::kStatusApplied)
            appearanceFailureReported_ = false;

        // The host already enumerated every live bar for an enabled pass.
        // On release include reparented targets from the previous publication.
        std::vector<HWND> taskbars;
        if (!hookEnabled)
        {
            for (LONG i = 0; i < state_->targetCount &&
                i < static_cast<LONG>(snowdesktop::taskbar_hook::kMaximumTaskbarTargets); ++i)
                taskbars.push_back(reinterpret_cast<HWND>(state_->targets[i].taskbar));
            taskbars = FindSystemTaskbarWindows(taskbars);
        }
        else if (primaryTaskbar) taskbars.push_back(primaryTaskbar);

        InterlockedIncrement(&state_->generation); // odd: write in progress
        if (!hookEnabled || state_->ownerProcessId != GetCurrentProcessId())
        {
            state_->minimizeSequence = 0;
            state_->minimizeStarted = 0;
            state_->minimizeSource = 0;
            state_->dockStartMenuUntil = 0;
            InterlockedExchange(&state_->minimizeCancelled, 0);
        }
        state_->enabled = hookEnabled ? TRUE : FALSE;
        state_->defaultEnabled = defaultEnabled ? TRUE : FALSE;
        state_->appearanceEnabled = hookEnabled && appearanceEnabled ? TRUE : FALSE;
        state_->suppressTaskbar = hookEnabled && suppressTaskbar ? TRUE : FALSE;
        state_->primaryTaskbar = reinterpret_cast<std::uintptr_t>(primaryTaskbar);
        state_->recoverySequence = taskbarRecoverySequence.load();
        state_->style = appearance.glassEnabled
            ? snowdesktop::taskbar_hook::kStyleGlassBackdrop : 0;
        if (appearance.glassEnabled && appearance.acrylicEnabled)
            state_->style |= snowdesktop::taskbar_hook::kStyleAcrylicBackdrop;
        state_->contentTheme = appearance.contentTheme;
        state_->systemUsesLightTheme = IsWindowsSystemLightThemeEnabled()
            ? TRUE : FALSE;
        state_->ownerProcessId = GetCurrentProcessId();
        state_->red = std::clamp(appearance.widgetBgR, 0.0f, 1.0f);
        state_->green = std::clamp(appearance.widgetBgG, 0.0f, 1.0f);
        state_->blue = std::clamp(appearance.widgetBgB, 0.0f, 1.0f);
        state_->alpha = std::clamp(appearance.widgetAlpha, 0.0f, 1.0f);
        state_->blurAmount = std::clamp(appearance.glassBlurRadius, 0.0f, 48.0f);
        state_->borderRed = std::clamp(appearance.widgetBorderR, 0.0f, 1.0f);
        state_->borderGreen = std::clamp(appearance.widgetBorderG, 0.0f, 1.0f);
        state_->borderBlue = std::clamp(appearance.widgetBorderB, 0.0f, 1.0f);
        state_->borderAlpha = std::clamp(appearance.widgetBorderAlpha, 0.0f, 1.0f);
        state_->gradient = snowdesktop::taskbar_hook::EncodeGradient(appearance.panelGradient);
        state_->edge.borderWidth = appearance.widgetBorderWidth;
        state_->edge.highlightEnabled = appearance.widgetEdgeHighlightEnabled;
        state_->edge.highlightWidth = appearance.widgetEdgeHighlightWidth;
        state_->edge.highlightStrength = appearance.widgetEdgeHighlightStrength;
        state_->edge.light = appearance.edgeLight;
        const LONG targetCount = static_cast<LONG>(std::min<std::size_t>(
            targets.size(),
            snowdesktop::taskbar_hook::kMaximumTaskbarTargets));
        state_->targetCount = targetCount;
        for (LONG index = 0; index < targetCount; ++index)
        {
            const SystemTaskbarTargetAppearance& source =
                targets[static_cast<std::size_t>(index)];
            snowdesktop::taskbar_hook::TargetAppearance& destination =
                state_->targets[static_cast<std::size_t>(index)];
            destination.taskbar =
                reinterpret_cast<std::uintptr_t>(source.taskbar);
            destination.monitor = reinterpret_cast<std::uintptr_t>(source.monitor);
            destination.enabled = source.enabled ? TRUE : FALSE;
            destination.protectAutoHideActivation = source.protectAutoHideActivation ? TRUE : FALSE;
            destination.shellPanelVisible = source.shellPanelVisible ? TRUE : FALSE;
            destination.suppressTaskbar = source.suppressTaskbar ? TRUE : FALSE;
            destination.style = source.appearance.glassEnabled
                ? snowdesktop::taskbar_hook::kStyleGlassBackdrop : 0;
            if (source.appearance.glassEnabled &&
                source.appearance.acrylicEnabled)
            {
                destination.style |=
                    snowdesktop::taskbar_hook::kStyleAcrylicBackdrop;
            }
            destination.contentTheme = source.appearance.contentTheme;
            destination.red = std::clamp(source.appearance.widgetBgR,
                0.0f, 1.0f);
            destination.green = std::clamp(source.appearance.widgetBgG,
                0.0f, 1.0f);
            destination.blue = std::clamp(source.appearance.widgetBgB,
                0.0f, 1.0f);
            destination.alpha = std::clamp(source.appearance.widgetAlpha,
                0.0f, 1.0f);
            destination.blurAmount = std::clamp(
                source.appearance.glassBlurRadius, 0.0f, 48.0f);
            destination.borderRed = std::clamp(
                source.appearance.widgetBorderR, 0.0f, 1.0f);
            destination.borderGreen = std::clamp(
                source.appearance.widgetBorderG, 0.0f, 1.0f);
            destination.borderBlue = std::clamp(
                source.appearance.widgetBorderB, 0.0f, 1.0f);
            destination.borderAlpha = std::clamp(
                source.appearance.widgetBorderAlpha, 0.0f, 1.0f);
            destination.gradient = snowdesktop::taskbar_hook::EncodeGradient(source.appearance.panelGradient);
            destination.edge.borderWidth = source.appearance.widgetBorderWidth;
            destination.edge.highlightEnabled = source.appearance.widgetEdgeHighlightEnabled;
            destination.edge.highlightWidth = source.appearance.widgetEdgeHighlightWidth;
            destination.edge.highlightStrength = source.appearance.widgetEdgeHighlightStrength;
            destination.edge.light = source.appearance.edgeLight;
        }
        for (std::size_t index = static_cast<std::size_t>(targetCount);
             index < snowdesktop::taskbar_hook::kMaximumTaskbarTargets;
             ++index)
        {
            state_->targets[index] =
                snowdesktop::taskbar_hook::TargetAppearance{};
        }
        MemoryBarrier();
        InterlockedIncrement(&state_->generation); // even: snapshot complete
        snowdesktop::performance::Value("shared.taskbar", "publish", {}, 1);

        const bool watchMinimizeInput = hookEnabled && (suppressTaskbar || std::any_of(targets.begin(), targets.end(), [](const auto& target) {
            return target.protectAutoHideActivation;
        }));
        if (!watchMinimizeInput)
        {
            minimizeInput_.Stop();
            minimizeInputLastAttempt_ = 0;
        }
        else if (!minimizeInput_.Running() && (!minimizeInputLastAttempt_ ||
            GetTickCount64() - minimizeInputLastAttempt_ >= 3000))
        {
            minimizeInputLastAttempt_ = GetTickCount64();
            const DWORD error = minimizeInput_.Start();
            wchar_t diagnostic[160]{};
            swprintf_s(diagnostic, L"[TaskbarMinimizeInput] dedicated observer ready=%d error=%lu",
                error == ERROR_SUCCESS, error);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, diagnostic, error ? DiagnosticLogLevel::Warning : DiagnosticLogLevel::Info);
        }

        const UINT applyMessage = RegisterWindowMessageW(
            snowdesktop::taskbar_hook::kApplyMessageName);
        for (const SystemTaskbarTargetAppearance& target : targets)
        {
            if (target.taskbar && IsWindow(target.taskbar) &&
                std::find(taskbars.begin(), taskbars.end(), target.taskbar) ==
                    taskbars.end())
                taskbars.push_back(target.taskbar);
        }
        // Cached/reparented taskbars may disappear between refreshes, and
        // private test windows can share their class names in another process.
        snowdesktop::taskbar_hook::RemoveStaleTaskbarWindows(taskbars, explorerProcessId);
        for (HWND taskbar : taskbars)
        {
            if (hookEnabled)
            {
                const BOOL posted = PostMessageW(taskbar, applyMessage, 0, 0);
                snowdesktop::performance::Value("shared.taskbar", posted
                    ? "apply.post.success" : "apply.post.failure", {}, 1);
                continue;
            }

            // Process the restore while the shared state and owner process are
            // still alive. The Explorer-side owner watcher remains a crash
            // fallback, but graceful exit must not race an asynchronous post.
            DWORD_PTR ignored = 0;
            const auto sent = applyMessage && SendMessageTimeoutW(taskbar, applyMessage, 0, 0,
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &ignored);
            if (!sent && (!applyMessage || !PostMessageW(taskbar, applyMessage, 0, 0)))
                releaseWindows_.push_back(taskbar);
            snowdesktop::performance::Value("shared.taskbar", sent
                ? "restore.send.success" : "restore.send.failure", {}, 1);
        }

        if (!hookEnabled)
        {
            if (!releaseWindows_.empty())
            {
                releaseExplorer_ = explorerProcessId;
                releaseRetries_ = 2;
                releaseAt_ = GetTickCount64() + 1000;
            }
            if (injectionCancelEvent_)
                SetEvent(injectionCancelEvent_);
            return true;
        }
        if (!primaryTaskbar || !explorerProcessId)
            return false;

        const bool protectActivation = std::any_of(targets.begin(), targets.end(), [](const auto& target) {
            return target.protectAutoHideActivation;
        });
        const bool nativeRequired = suppressTaskbar || protectActivation || !IsWindows11OrGreater();
        const bool nativeMissing = nativeRequired && std::any_of(taskbars.begin(), taskbars.end(), [](HWND window) {
            return !GetPropW(window, snowdesktop::taskbar_hook::native::kAttachedProperty);
        });
        const ULONGLONG now = GetTickCount64();
        // A retained mapping/TAP from an earlier host is not this launch's
        // connection. Inject once per host/Explorer pair to retire that DLL
        // and bind activation observation and native entry points together.
        const bool ownsConnection = injectedExplorerProcessId_ == explorerProcessId &&
            snowdesktop::taskbar_hook::AreTaskbarThreadsConnected(
                taskbars, explorerProcessId, GetCurrentProcessId());
        const bool alreadyInjected = ownsConnection && !nativeMissing;
        const bool retryAppearance = appearanceEnabled &&
            state_->status == snowdesktop::taskbar_hook::kStatusFailed;
        if (alreadyInjected && !retryAppearance)
        {
            snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::Taskbar, 1);
            return true;
        }
        if (injectionInFlight_.load(std::memory_order_acquire))
            return false;
        if ((!alreadyInjected || retryAppearance) &&
            state_->explorerProcessId == explorerProcessId &&
            lastInjectionTaskbar_ == primaryTaskbar &&
            now - lastInjectionAttemptTick_ < injectionRetryDelayMs_)
            return false;

        state_->explorerProcessId = explorerProcessId;
        lastInjectionTaskbar_ = primaryTaskbar;
        lastInjectionAttemptTick_ = now;
        injectionRetryDelayMs_ = 10000;
        // Native reattachment preserves the independent XAML failure/status.
        if (!ownsConnection)
        {
            InterlockedExchange(&state_->status,
                snowdesktop::taskbar_hook::kStatusInjecting);
            InterlockedExchange(&state_->lastError, ERROR_SUCCESS);
        }
        if (injectionCancelEvent_)
            ResetEvent(injectionCancelEvent_);
        snowdesktop::runtime_modules::SetError(snowdesktop::runtime_modules::Module::Taskbar, ERROR_IO_PENDING);
        injectionInFlight_.store(true, std::memory_order_release);
        try
        {
            injectionThread_ = std::thread([this, primaryTaskbar, explorerProcessId,
                    taskbars = std::move(taskbars)] {
                const bool injected = Inject(primaryTaskbar, explorerProcessId, taskbars);
                {
                    std::lock_guard workerLock(mutex_);
                    if (!injected && state_ &&
                        state_->explorerProcessId == explorerProcessId)
                        lastInjectionAttemptTick_ = GetTickCount64();
                }
                injectionInFlight_.store(false, std::memory_order_release);
            });
        }
        catch (...)
        {
            injectionInFlight_.store(false, std::memory_order_release);
            lastInjectionAttemptTick_ = GetTickCount64();
            InterlockedExchange(&state_->lastError, ERROR_NOT_ENOUGH_MEMORY);
            InterlockedExchange(&state_->status,
                snowdesktop::taskbar_hook::kStatusFailed);
            return false;
        }
        return true;
    }

    bool BeginMinimizeProtection(HWND source, bool observed, DWORD deadline)
    {
        using namespace snowdesktop::taskbar_hook;
        std::vector<HWND> taskbars;
        {
            std::lock_guard lock(mutex_);
            Snapshot snapshot;
            if (!source || (deadline && !snowdesktop::dock_minimize::RequestIsCurrent(deadline, GetTickCount())) ||
                !ReadSharedSnapshot(state_, snapshot) ||
                snapshot.ownerProcessId != GetCurrentProcessId() || !HasMinimizeProtection(snapshot)) return false;
            const ULONGLONG now = GetTickCount64();
            for (LONG i = 0; i < snapshot.targetCount; ++i)
                if (snapshot.targets[i].protectAutoHideActivation)
                    taskbars.push_back(reinterpret_cast<HWND>(snapshot.targets[i].taskbar));
            const auto input = minimizeInput_.Read();
            const HWND recipient = input.Recent(static_cast<DWORD>(now)) ? minimizeInput_.Recipient(input) : nullptr;
            const bool taskbarInput = snowdesktop::dock::TaskbarMinimizeInput::BelongsToTaskbar(recipient, taskbars);
            const bool exempt = minimizeExemptions_.Exempts(reinterpret_cast<std::uintptr_t>(source), observed, taskbarInput, now);
            wchar_t diagnostic[320]{};
            swprintf_s(diagnostic,
                L"[TaskbarMinimizeProtection] decision=%s source=%p observed=%d inputReady=%d inputKind=%lu inputTick=%lu inputAge=%lu inputWindow=%p click=%ld,%ld",
                exempt ? L"exempt" : L"protect", source, observed, minimizeInput_.Running(),
                static_cast<DWORD>(input.kind), input.time, static_cast<DWORD>(now) - input.time, recipient,
                input.point.x, input.point.y);
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, diagnostic);
            if (exempt)
            {
                // Also release any earlier request: a missing Explorer input
                // notification must not keep another screen cloaked.
                InterlockedExchange(&state_->minimizeCancelled, snapshot.minimizeSequence);
            }
            else
            {
                // The out-of-context WinEvent follows the synchronous request.
                if (snapshot.minimizeSource == reinterpret_cast<std::uintptr_t>(source) &&
                    (now - snapshot.minimizeStarted < 250 ||
                        (IsIconic(source) && now - snapshot.minimizeStarted < 1500))) return true;
                InterlockedIncrement(&state_->generation);
                state_->minimizeSequence = snapshot.minimizeSequence == LONG_MAX ? 1 : snapshot.minimizeSequence + 1;
                state_->minimizeStarted = now;
                state_->minimizeSource = reinterpret_cast<std::uintptr_t>(source);
                MemoryBarrier();
                InterlockedIncrement(&state_->generation);
            }
        }
        bool applied = !taskbars.empty();
        const UINT message = RegisterWindowMessageW(kApplyMessageName);
        // Leave most of the CBT budget for preparing and presenting the image.
        constexpr DWORD externalProtectionBudgetMs = 32;
        const DWORD started = GetTickCount();
        for (HWND taskbar : taskbars)
        {
            DWORD timeout = 150;
            if (deadline)
            {
                const DWORD elapsed = GetTickCount() - started;
                const DWORD remaining = snowdesktop::dock_minimize::RemainingRequestTime(deadline, GetTickCount());
                if (!remaining || elapsed >= externalProtectionBudgetMs) return false;
                timeout = (std::min)(remaining, externalProtectionBudgetMs - elapsed);
            }
            DWORD_PTR result = 0;
            // Complete the existing native cloak on every taskbar thread before
            // returning to the application's original minimize operation.
            applied &= SendMessageTimeoutW(taskbar, message, 0, 0,
                SMTO_ABORTIFHUNG | SMTO_BLOCK, timeout, &result) != 0 &&
                result == static_cast<DWORD_PTR>(kMinimizeApplyAcknowledged) &&
                GetPropW(taskbar, native::kAttachedProperty) != nullptr;
        }
        return applied;
    }

    bool StartMenuProtection(bool active, bool begin)
    {
        using namespace snowdesktop::taskbar_hook;
        std::vector<HWND> taskbars;
        bool renewal = false;
        {
            std::lock_guard lock(mutex_);
            Snapshot snapshot;
            if (!ReadSharedSnapshot(state_, snapshot) || snapshot.ownerProcessId != GetCurrentProcessId())
                return false;
            if (active && !HasMinimizeProtection(snapshot)) return false;
            renewal = active && !begin && snapshot.dockStartMenuUntil > GetTickCount64();
            for (LONG i = 0; i < snapshot.targetCount; ++i)
                if (snapshot.targets[i].protectAutoHideActivation)
                    taskbars.push_back(reinterpret_cast<HWND>(snapshot.targets[i].taskbar));
            InterlockedIncrement(&state_->generation);
            state_->dockStartMenuUntil = snowdesktop::dock_settings_rules::StartMenuLeaseDeadline(active, GetTickCount64());
            MemoryBarrier();
            InterlockedIncrement(&state_->generation);
        }
        if (renewal && !taskbars.empty() && std::all_of(taskbars.begin(), taskbars.end(), [](HWND taskbar) {
            return IsWindow(taskbar) && GetPropW(taskbar, native::kAttachedProperty) != nullptr;
        })) return true;
        bool applied = !taskbars.empty();
        const UINT message = RegisterWindowMessageW(kApplyMessageName);
        for (HWND taskbar : taskbars)
        {
            DWORD_PTR result = 0;
            applied &= SendMessageTimeoutW(taskbar, message,
                active && !renewal ? GetCurrentProcessId() : 0,
                active && !renewal ? kStartMenuBeginCommand : 0,
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 150, &result) != 0 &&
                result == static_cast<DWORD_PTR>(kMinimizeApplyAcknowledged) &&
                GetPropW(taskbar, native::kAttachedProperty) != nullptr;
        }
        if (active && !applied) StartMenuProtection(false, false);
        return applied;
    }

    SystemTaskbarBackdropRuntimeState RuntimeState()
    {
        std::lock_guard lock(mutex_);
        if (!state_ || !state_->enabled)
            return SystemTaskbarBackdropRuntimeState::Disabled;
        if (state_->status >= snowdesktop::taskbar_hook::kStatusApplied)
            return SystemTaskbarBackdropRuntimeState::Active;
        if (state_->status < snowdesktop::taskbar_hook::kStatusIdle)
            return SystemTaskbarBackdropRuntimeState::Failed;
        return SystemTaskbarBackdropRuntimeState::Loading;
    }

    LONG DrainAutoHideTrace(std::array<snowdesktop::taskbar_hook::AutoHideTraceRecord,
        snowdesktop::taskbar_hook::kAutoHideTraceCapacity>& records, LONG& dropped)
    {
        std::lock_guard lock(mutex_);
        dropped = 0;
        return state_ ? snowdesktop::taskbar_hook::DrainAutoHideTrace(
            state_->autoHideTrace, records, dropped) : 0;
    }

private:
    // Only failed deliveries need another post. Re-enabling the hook
    // cancels the list, and a new Explorer must never inherit old HWNDs.
    void RetryRelease()
    {
        if (releaseWindows_.empty() || GetTickCount64() < releaseAt_) return;
        snowdesktop::taskbar_hook::RemoveStaleTaskbarWindows(releaseWindows_, releaseExplorer_);
        const UINT message = RegisterWindowMessageW(snowdesktop::taskbar_hook::kApplyMessageName);
        std::erase_if(releaseWindows_, [message](HWND window) {
            return !IsTaskbarWindow(window) || (message && PostMessageW(window, message, 0, 0));
        });
        releaseAt_ = GetTickCount64() + 1000;
        if (!--releaseRetries_ && !releaseWindows_.empty())
        {
            WriteDiagnosticLogEntry(L"TaskbarRecovery phase=release-failed", DiagnosticLogLevel::Warning);
            releaseWindows_.clear();
        }
    }

    bool OpenState()
    {
        if (state_)
            return true;
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
            0, sizeof(snowdesktop::taskbar_hook::SharedState),
            snowdesktop::taskbar_hook::kSharedStateName);
        if (!mapping_)
            return false;
        const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
        state_ = static_cast<snowdesktop::taskbar_hook::SharedState*>(
            MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0,
                sizeof(snowdesktop::taskbar_hook::SharedState)));
        if (!state_)
        {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            return false;
        }
        if (created ||
            state_->magic != snowdesktop::taskbar_hook::kSharedStateMagic ||
            state_->version != snowdesktop::taskbar_hook::kSharedStateVersion ||
            state_->size != sizeof(snowdesktop::taskbar_hook::SharedState))
        {
            *state_ = snowdesktop::taskbar_hook::SharedState{};
        }
        return true;
    }

    bool Inject(HWND taskbar, DWORD expectedExplorerProcessId,
        const std::vector<HWND>& taskbars)
    {
        if (!snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar)) return false;
        using snowdesktop::deployment::InjectableRuntimeCache;
        const auto expected = InjectableRuntimeCache::Digest(
            snowdesktop::deployment::GetRuntimeFilePath(L"SnowDesktopTaskbarHook.dll"));
        const auto residentDigest = [&]() -> std::wstring {
            const auto module = GetPropW(taskbar, snowdesktop::taskbar_hook::kHookOwnerProperty);
            if (!module) return {};
            const auto path = snowdesktop::deployment::GetResidentTaskbarHookPath(
                expectedExplorerProcessId, reinterpret_cast<std::uintptr_t>(module));
            return path.empty() ? std::wstring{} : InjectableRuntimeCache::Digest(path);
        };
        const auto previous = residentDigest();
        const auto logRuntime = [&](const wchar_t* action, const std::wstring& actual) {
            const auto id = [](const std::wstring& digest) {
                return digest.empty() ? std::wstring(L"unknown") : digest.substr(0, 16);
            };
            const std::wstring message = std::wstring(L"[TaskbarHookConnection] action=") + action +
                L" explorerPid=" + std::to_wstring(expectedExplorerProcessId) +
                L" primary=" + std::to_wstring(reinterpret_cast<UINT_PTR>(taskbar)) +
                L" protocol=" + std::to_wstring(snowdesktop::taskbar_hook::kSharedStateVersion) +
                L" expectedSha256=" + id(expected) + L" previousSha256=" + id(previous) +
                L" residentSha256=" + id(actual);
            if (message == lastRuntimeLog_) return;
            lastRuntimeLog_ = message;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, message.c_str(),
                !actual.empty() && actual == expected ? DiagnosticLogLevel::Info : DiagnosticLogLevel::Warning);
        };
        // Resume is safe only for the same implementation. On a mismatch the
        // normal connection handshake retires the old owner on its UI thread.
        const bool matching = !expected.empty() && previous == expected;
        const DWORD resumed = matching ? snowdesktop::taskbar_hook::ResumeTaskbarThreads(
            taskbars, expectedExplorerProcessId, GetCurrentProcessId(), injectionCancelEvent_) : ERROR_REVISION_MISMATCH;
        if (resumed == ERROR_SUCCESS)
        {
            const auto actual = residentDigest();
            logRuntime(L"resume", actual);
            if (actual != expected) return Fail(expectedExplorerProcessId, ERROR_REVISION_MISMATCH);
            std::lock_guard lock(mutex_);
            if (!state_ || state_->explorerProcessId != expectedExplorerProcessId) return false;
            snowdesktop::runtime_modules::SetError(snowdesktop::runtime_modules::Module::Taskbar, ERROR_SUCCESS);
            snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::Taskbar,
                state_->enabled && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) ? 1u : 0u);
            injectedExplorerProcessId_ = expectedExplorerProcessId;
            return true;
        }
        if (resumed == ERROR_CANCELLED || resumed == ERROR_TIMEOUT)
            return Fail(expectedExplorerProcessId, resumed);
        if (!matching && GetPropW(taskbar, snowdesktop::taskbar_hook::kHookOwnerProperty))
            logRuntime(L"replace", previous);
        if (selectedHookPath_.empty())
        {
            selectedHookPath_ = snowdesktop::deployment::GetTaskbarHookPath();
            if (selectedHookPath_.empty())
            {
                const DWORD error = GetLastError();
                return Fail(expectedExplorerProcessId, error ? error : ERROR_FILE_NOT_FOUND);
            }
        }
        if (!std::filesystem::is_regular_file(selectedHookPath_))
        {
            return Fail(expectedExplorerProcessId, ERROR_FILE_NOT_FOUND);
        }

        HANDLE explorerProcess = OpenProcess(SYNCHRONIZE, FALSE,
            expectedExplorerProcessId);

        snowdesktop::taskbar_hook::ConnectionStage stage{};
        if (!snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar)) return false;
        const DWORD error = snowdesktop::taskbar_hook::ConnectTaskbarRuntime(taskbar, taskbars,
            expectedExplorerProcessId, GetCurrentProcessId(), selectedHookPath_, explorerProcess,
            injectionCancelEvent_, [this] {
                if (selectedHookPath_ != snowdesktop::deployment::GetTaskbarHookPath())
                { SetLastError(ERROR_SUCCESS); return std::wstring{}; }
                WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, L"[TaskbarHookConnection] instance did not acknowledge; selecting another reusable slot");
                return snowdesktop::deployment::GetIsolatedTaskbarHookPath();
            }, &stage);
        if (explorerProcess)
            CloseHandle(explorerProcess);
        if (error != ERROR_SUCCESS && error != ERROR_CANCELLED)
        {
            const std::wstring message = L"[TaskbarHookConnection] explorerPid=" +
                std::to_wstring(expectedExplorerProcessId) + L" error=" + std::to_wstring(error) +
                L" stage=" + snowdesktop::taskbar_hook::ConnectionStageName(stage) +
                L" runtime=" + selectedHookPath_;
            WriteModuleDiagnosticLogEntry(DiagnosticLogModule::Taskbar, message.c_str(), DiagnosticLogLevel::Warning);
        }

        if (error == ERROR_CANCELLED) return false;
        if (error != ERROR_SUCCESS) return Fail(expectedExplorerProcessId, error);
        const auto actual = residentDigest();
        logRuntime(L"connect", actual);
        if (!actual.empty() && !expected.empty() && actual != expected)
            return Fail(expectedExplorerProcessId, ERROR_REVISION_MISMATCH);

        std::lock_guard lock(mutex_);
        const bool connected = state_ &&
            state_->explorerProcessId == expectedExplorerProcessId &&
            snowdesktop::taskbar_hook::AreTaskbarThreadsConnected(
                taskbars, expectedExplorerProcessId, GetCurrentProcessId());
        if (connected)
        {
            injectedExplorerProcessId_ = expectedExplorerProcessId;
            snowdesktop::runtime_modules::SetActive(snowdesktop::runtime_modules::Module::Taskbar,
                state_->enabled && snowdesktop::runtime_modules::Allowed(snowdesktop::runtime_modules::Module::Taskbar) ? 1u : 0u);
        }
        return connected;
    }

    bool Fail(DWORD expectedExplorerProcessId, DWORD error)
    {
        snowdesktop::runtime_modules::SetError(snowdesktop::runtime_modules::Module::Taskbar, error);
        std::lock_guard lock(mutex_);
        if (state_ && state_->explorerProcessId == expectedExplorerProcessId)
        {
            if (error == ERROR_INVALID_WINDOW_HANDLE || error == ERROR_PROCESS_ABORTED)
            {
                // A destroyed target is a topology change, not a TAP result.
                // Let the next refresh reconnect current windows promptly.
                injectionRetryDelayMs_ = 250;
                InterlockedExchange(&state_->lastError, ERROR_SUCCESS);
                InterlockedExchange(&state_->status, snowdesktop::taskbar_hook::kStatusIdle);
                return false;
            }
            InterlockedExchange(&state_->lastError, static_cast<LONG>(error));
            InterlockedExchange(&state_->status,
                snowdesktop::taskbar_hook::kStatusFailed);
        }
        return false;
    }

    std::mutex mutex_;
    HANDLE mapping_ = nullptr;
    snowdesktop::taskbar_hook::SharedState* state_ = nullptr;
    HANDLE injectionCancelEvent_ = nullptr;
    std::thread injectionThread_;
    std::atomic<bool> injectionInFlight_{ false };
    std::vector<HWND> releaseWindows_;
    DWORD releaseExplorer_ = 0;
    unsigned releaseRetries_ = 0;
    ULONGLONG releaseAt_ = 0;
    ULONGLONG lastInjectionAttemptTick_ = 0;
    ULONGLONG injectionRetryDelayMs_ = 10000;
    DWORD injectedExplorerProcessId_ = 0;
    HWND lastInjectionTaskbar_ = nullptr;
    std::wstring selectedHookPath_;
    std::wstring lastRuntimeLog_;
    bool appearanceFailureReported_ = false;
    DWORD reportedFailureExplorer_ = 0;
    DWORD reportedFailureError_ = 0;
    snowdesktop::taskbar_hook::TaskbarMinimizeExemptions minimizeExemptions_;
    snowdesktop::dock::TaskbarMinimizeInput minimizeInput_;
    ULONGLONG minimizeInputLastAttempt_ = 0;
};

TaskbarBackdropController& GetTaskbarBackdropController()
{
    static TaskbarBackdropController controller;
    return controller;
}
}

std::wstring GetDockSettingsPath()
{
    return GetDataFilePath(L"SnowDesktop.dock.json");
}

SystemTaskbarBottomResult MoveSystemTaskbarToBottomForAutoHide()
{
    using Result = SystemTaskbarBottomResult;
    if (!IsWindows11OrGreater()) return Result::Unchanged;
    constexpr UINT bottomEdge = ABE_BOTTOM;

    // The value is absent on older shells and can be left behind by a rollback.
    const auto location = ReadStoredTaskbarLocation();
    if (!location || *location == bottomEdge) return Result::Unchanged;

    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) return Result::Failed;
    const auto edge = ReadAppliedTaskbarEdge(taskbar);
    if (edge == bottomEdge) return Result::Unchanged;
    if (!edge || *edge != *location) return Result::Failed;

    const DWORD bottom = bottomEdge;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, kTaskbarLocationKey, kTaskbarLocationValue, REG_DWORD,
            &bottom, sizeof(bottom)) != ERROR_SUCCESS)
        return Result::Failed;

    // The Windows Settings app uses this private Explorer message to apply
    // TaskbarLocation live. Read the applied edge independently of its reply.
    constexpr UINT traySettingMessage = 0x05CA;
    constexpr WPARAM taskbarLocationSetting = 6;
    DWORD_PTR ignored = 0;
    if (!SendMessageTimeoutW(taskbar, traySettingMessage, taskbarLocationSetting,
            bottomEdge, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &ignored) ||
        ReadAppliedTaskbarEdge(taskbar) != bottomEdge)
    {
        if (ReadStoredTaskbarLocation() == bottomEdge)
            RegSetKeyValueW(HKEY_CURRENT_USER, kTaskbarLocationKey, kTaskbarLocationValue, REG_DWORD,
                &*location, sizeof(DWORD));
        return Result::Failed;
    }

    // Explorer reloads the settings for secondary taskbars from this notification.
    SendNotifyMessageW(taskbar, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"TraySettings"));
    return Result::Moved;
}

bool IsSystemTaskbarAutoHideEnabled()
{
    if (const auto requested = GetWindowsShellSettingsController().RequestedAutoHide())
        return *requested;
    return ReadSystemTaskbarAutoHideEnabled();
}

void NotifySystemTaskbarLayoutChanged()
{
    GetWindowsShellSettingsController().LayoutChanged();
}

SystemTaskbarAutoHideSample ReconcileSystemTaskbarAutoHide(bool required)
{
    return GetWindowsShellSettingsController().ReconcileAutoHide(required);
}

SystemTaskbarAutoHideStatus GetSystemTaskbarAutoHideStatus()
{
    using Status = SystemTaskbarAutoHideStatus;
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) return Status::Unavailable;
    if (!ReadSystemTaskbarAutoHideEnabled())
    {
        if (IsWindows11OrGreater())
        {
            const auto location = ReadStoredTaskbarLocation();
            if (location && *location != ABE_BOTTOM && ReadAppliedTaskbarEdge(taskbar) == *location)
                return Status::RequiresBottom;
        }
        return Status::Disabled;
    }
    using namespace snowdesktop::taskbar_hook;
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedStateName);
    if (!mapping) return Status::Effective;
    const auto* state = static_cast<const SharedState*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedState)));
    Snapshot snapshot;
    const bool blocked = ReadSharedSnapshot(state, snapshot) && snapshot.enabled && snapshot.suppressTaskbar &&
        std::any_of(snapshot.targets, snapshot.targets + snapshot.targetCount, [](const auto& target) {
            return target.suppressTaskbar && native::ReadAutoHideState(reinterpret_cast<HWND>(target.taskbar)) == native::AutoHideState::Unavailable;
        });
    if (state) UnmapViewOfFile(state);
    CloseHandle(mapping);
    return blocked ? Status::NotEffective : Status::Effective;
}

bool BeginSystemTaskbarMinimizeProtection(HWND source, bool observed, DWORD deadline)
{
    return GetTaskbarBackdropController().BeginMinimizeProtection(source, observed, deadline);
}

bool UpdateSystemTaskbarStartMenuProtection(bool active, bool begin)
{
    return GetTaskbarBackdropController().StartMenuProtection(active, begin);
}

bool RequestSystemTaskbarAutoHideEnabled(bool enabled)
{
    return GetWindowsShellSettingsController().RequestAutoHide(enabled);
}

bool IsSystemTaskbarAlignmentCentered()
{
    if (const auto requested =
            GetWindowsShellSettingsController().RequestedAlignment())
        return *requested;
    return ReadSystemTaskbarAlignmentCentered();
}

bool RequestSystemTaskbarAlignmentCentered(bool centered)
{
    return GetWindowsShellSettingsController().RequestAlignment(centered);
}

bool IsWindowsSystemLightThemeEnabled()
{
    if (const auto requested =
            GetWindowsShellSettingsController().RequestedSystemTheme())
        return *requested;
    return ReadWindowsSystemLightThemeEnabled();
}

bool RequestWindowsSystemLightThemeEnabled(bool enabled)
{
    return GetWindowsShellSettingsController().RequestSystemTheme(enabled);
}

bool RestartWindowsExplorer(DWORD expectedExplorerProcessId, bool clearDesktopLayout)
{
    const DWORD explorerProcessId = snowdesktop::ShellDesktopProcessId();
    if (!explorerProcessId)
        return !clearDesktopLayout && snowdesktop::LaunchWindowsExplorerIfMissing();
    if (explorerProcessId != expectedExplorerProcessId)
        return !clearDesktopLayout;

    const HWND taskbar = snowdesktop::ExplorerTaskbarWindow(explorerProcessId);
    if (!taskbar) return false;

    HANDLE explorerProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
        FALSE, explorerProcessId);
    if (!explorerProcess)
        return false;
    if (!snowdesktop::IsWindowsExplorerProcess(explorerProcess) ||
        snowdesktop::ShellDesktopProcessId() != explorerProcessId)
    {
        CloseHandle(explorerProcess);
        return false;
    }

    DWORD waitResult = WAIT_TIMEOUT;
    if (clearDesktopLayout)
    {
        // The clean exit would write the in-memory icon positions back to this value.
        // Delete only the position cache and stop the old Explorer immediately.
        if (WaitForSingleObject(explorerProcess, 0) != WAIT_TIMEOUT)
        {
            CloseHandle(explorerProcess);
            return false;
        }
        const LSTATUS cleared = RegDeleteKeyValueW(HKEY_CURRENT_USER,
            snowdesktop::windows_desktop_layout::kDesktopLayoutRegistryKey,
            snowdesktop::windows_desktop_layout::kDesktopLayoutRegistryValue);
        if (cleared != ERROR_SUCCESS && cleared != ERROR_FILE_NOT_FOUND)
        {
            CloseHandle(explorerProcess);
            return false;
        }
    }
    else
    {
        // Give in-process taskbar hooks and the XAML visual tree time to unwind.
        // This private exit message can be unavailable on some Windows builds.
        constexpr UINT kExitExplorerMessage = WM_USER + 436;
        DWORD taskbarProcessId = 0;
        if (GetWindowThreadProcessId(taskbar, &taskbarProcessId) &&
            taskbarProcessId == explorerProcessId && PostMessageW(taskbar, kExitExplorerMessage, 0, 0))
            waitResult = WaitForSingleObject(explorerProcess, 5000);
    }
    if (waitResult != WAIT_OBJECT_0)
    {
        if (!TerminateProcess(explorerProcess, 0))
        {
            CloseHandle(explorerProcess);
            return false;
        }
        waitResult = WaitForSingleObject(explorerProcess, 5000);
    }
    CloseHandle(explorerProcess);
    if (waitResult != WAIT_OBJECT_0)
        return false;

    return snowdesktop::LaunchWindowsExplorerIfMissing();
}

SystemTaskbarBackdropRuntimeState GetSystemTaskbarBackdropRuntimeState()
{
    using namespace snowdesktop::taskbar_hook;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedStateName);
    if (!mapping) return SystemTaskbarBackdropRuntimeState::Disabled;
    const auto* state = static_cast<const SharedState*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedState)));
    Snapshot snapshot;
    auto result = SystemTaskbarBackdropRuntimeState::Disabled;
    if (ReadSharedSnapshot(state, snapshot) && snapshot.enabled && snapshot.appearanceEnabled)
        result = state->status < 0 ? SystemTaskbarBackdropRuntimeState::Failed :
            state->status >= kStatusApplied ? SystemTaskbarBackdropRuntimeState::Active : SystemTaskbarBackdropRuntimeState::Loading;
    if (state) UnmapViewOfFile(state);
    CloseHandle(mapping);
    return result;
}

bool IsClassicSystemTaskbar() { return !IsWindows11OrGreater(); }

SystemTaskbarBackdropRuntimeState GetSystemTaskbarSuppressionRuntimeState()
{
    using namespace snowdesktop::taskbar_hook;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, kSharedStateName);
    if (!mapping) return SystemTaskbarBackdropRuntimeState::Disabled;
    const auto* state = static_cast<const SharedState*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedState)));
    Snapshot snapshot;
    auto result = SystemTaskbarBackdropRuntimeState::Disabled;
    if (ReadSharedSnapshot(state, snapshot) && snapshot.enabled && snapshot.suppressTaskbar)
    {
        result = state->suppressionStatus < 0 || state->status < 0 || state->autoHideStatus < 0
            ? SystemTaskbarBackdropRuntimeState::Failed : SystemTaskbarBackdropRuntimeState::Loading;
        const bool allControlled = AreSuppressedTaskbarsControlled(snapshot);
        if (allControlled && state->autoHideStatus >= kStatusApplied)
            result = SystemTaskbarBackdropRuntimeState::Active;
    }
    if (state) UnmapViewOfFile(state);
    CloseHandle(mapping);
    return result;
}

void NotifySystemTaskbarCreated()
{
    GetTaskbarBackdropController().NotifyTaskbarCreated();
}

LONG DrainSystemTaskbarAutoHideTrace(
    std::array<snowdesktop::taskbar_hook::AutoHideTraceRecord,
        snowdesktop::taskbar_hook::kAutoHideTraceCapacity>& records, LONG& dropped)
{
    return GetTaskbarBackdropController().DrainAutoHideTrace(records, dropped);
}

bool ApplySystemTaskbarBackdrop(bool hookEnabled, bool defaultEnabled,
    const PersonalizationSettings& appearance,
    const std::vector<SystemTaskbarTargetAppearance>& targets, bool appearanceEnabled,
    bool suppressTaskbar)
{
    return GetTaskbarBackdropController().Apply(hookEnabled, defaultEnabled,
        appearance, targets, appearanceEnabled, suppressTaskbar);
}

bool LoadDockSettings(const wchar_t* path, DockSettings& settings)
{
    NormalizeDockSettings(settings);
    // Older configuration files do not contain this system setting. Start
    // from the current Windows state so upgrading never changes it silently.
    settings.systemTaskbarAutoHide = IsSystemTaskbarAutoHideEnabled();
    settings.systemTaskbarAlignment = IsSystemTaskbarAlignmentCentered() ? 1 : 0;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream stream;
    stream << file.rdbuf();
    const std::string text = stream.str();
    if (text.empty()) return false;

    JsonValue gradientDocument;
    if (!ParseJson(text, gradientDocument) || !gradientDocument.IsObject()) return false;
    const auto readBaseBool = [&](const char* key, bool& value) {
        const auto* field = gradientDocument.Find(key);
        if (!field || !field->IsBoolean()) return false;
        value = field->boolean;
        return true;
    };

    const auto readBaseNumber = [&](const char* key, double& value) {
        const auto* field = gradientDocument.Find(key);
        if (!field || !field->IsNumber()) return false;
        value = field->number;
        return true;
    };

    settings.desktopStylePresets = {};
    if (const auto* presets = gradientDocument.Find("desktopStylePresets"); presets && presets->IsObject())
    {
        const auto read = [&](const char* key, DesktopStyleOptions& options) {
            const auto* row = presets->Find(key);
            if (!row || !row->IsObject()) return;
            if (const auto* field = row->Find("companionPosition"); field && field->IsNumber() &&
                field->number >= 0 && field->number <= 3 && std::trunc(field->number) == field->number)
                options.companionPosition = static_cast<DockPosition>(static_cast<int>(field->number));
            if (const auto* field = row->Find("companionAttached"); field && field->IsBoolean())
                options.companionAttached = field->boolean;
            const auto readBar = [&](const char* name, PresetBarVisibility& target) {
                const auto* bar = row->Find(name);
                if (!bar || !bar->IsObject()) return;
                if (const auto* v = bar->Find("reserveScreenSpace"); v && v->IsBoolean())
                    target.reserveScreenSpace = v->boolean;
                if (const auto* v = bar->Find("showOnlyWhenSummoned"); v && v->IsBoolean())
                    target.showOnlyWhenSummoned = v->boolean;
            };
            readBar("companion", options.companion);
            readBar("island", options.island);
            readBar("merged", options.merged);
            readBar("side", options.side);
            readBar("islandStatus", options.islandStatus);
            readBar("sideStatus", options.sideStatus);
        };
        read("first", settings.desktopStylePresets.first);
        read("last", settings.desktopStylePresets.last);
        read("other", settings.desktopStylePresets.other);
    }
    double value = 0.0;
    if (const auto* field = gradientDocument.Find("position"); field && field->IsNumber())
        settings.position = static_cast<DockPosition>(static_cast<int>(std::clamp(field->number, 0.0, 3.0)));
    readBaseBool("edgeAttached", settings.edgeAttached);
    readBaseBool("edgeCentered", settings.edgeCentered);
    if (!readBaseBool("singleIsland", settings.singleIsland))
        settings.singleIsland = false;
    readBaseBool("showWindowTitles", settings.showWindowTitles);
    if (!readBaseBool("windowTitlesOnlyMultiple", settings.windowTitlesOnlyMultiple))
        settings.windowTitlesOnlyMultiple = !settings.showWindowTitles; // Preserve the earlier behavior of enabled titles.
    readBaseBool("runningAreaCurrentMonitorOnly", settings.runningAreaCurrentMonitorOnly);
    settings.monitorVisibility = kDefaultBarMonitorVisibility;
    if (readBaseNumber("monitorVisibility", value) && value >= 0 &&
        value <= kAllBarMonitorRoles && std::floor(value) == value)
        settings.monitorVisibility = static_cast<int>(value);
    ReadBoolField(text, "floatingShortcutMode", settings.floatingShortcutMode);
    if (ReadDoubleField(text, "floatingHotkeyModifiers", value))
    {
        constexpr UINT allowedModifiers =
            MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
        settings.floatingHotkeyModifiers =
            static_cast<UINT>(
                std::max(0, static_cast<int>(value))) &
            allowedModifiers;
    }
    if (ReadDoubleField(text, "floatingHotkeyVirtualKey", value) &&
        value > 0.0 && value <= 0xFF)
    {
        settings.floatingHotkeyVirtualKey =
            static_cast<UINT>(value);
    }
    ReadBoolField(text, "floatingEdgeSwipeEnabled",
        settings.floatingEdgeSwipeEnabled);
    ReadBoolField(text, "summonOnAppMinimize", settings.summonOnAppMinimize);
    if (ReadDoubleField(text, "edgeRevealGesture", value))
        settings.edgeRevealGesture = value == 1 ? 1 : 0;
    if (ReadDoubleField(text, "edgeHoverDelayMs", value))
        settings.edgeHoverDelayMs = snowdesktop::dock_settings_rules::NormalizeEdgeHoverDelayMs(value);
    if (ReadDoubleField(text, "monitorScope", value))
    {
        settings.monitorScope = static_cast<DockMonitorScope>(
            std::clamp(static_cast<int>(value), 0, 2));
    }
    else
    {
        // v0.1.21 development builds briefly used a boolean option. Preserve
        // that choice while upgrading to the three-state monitor scope.
        bool showOnAllMonitors = false;
        if (ReadBoolField(text, "showOnAllMonitors", showOnAllMonitors))
        {
            settings.monitorScope = showOnAllMonitors
                ? DockMonitorScope::All : DockMonitorScope::First;
        }
    }
    ReadBoolField(text, "showWindowsButton", settings.showWindowsButton);
    ReadBoolField(text, "startMenuKeepTaskbarHidden", settings.startMenuKeepTaskbarHidden);
    ReadBoolField(text, "startMenuKeepTaskbarHiddenOnWinKey", settings.startMenuKeepTaskbarHiddenOnWinKey);
    ReadBoolField(text, "showQuickSearchButton", settings.showQuickSearchButton);
    ReadBoolField(text, "startIconBorder", settings.startIconBorder);
    ReadBoolField(text, "quickSearchIconBorder", settings.quickSearchIconBorder);
    ReadBoolField(text, "recycleBinIconBorder", settings.recycleBinIconBorder);
    ReadBoolField(text, "showRunningApps", settings.showRunningApps);
    ReadBoolField(text, "showWindowPreviews", settings.showWindowPreviews);
    ReadBoolField(text, "minimizeWindowsIntoApplicationIcon", settings.minimizeWindowsIntoApplicationIcon);
    ReadBoolField(text, "singleClickLaunchItems",
        settings.singleClickLaunchItems);
    ReadBoolField(text, "freeItemOrder", settings.freeItemOrder);
    readBaseBool("showFrequentItems", settings.showFrequentItems);
    readBaseBool("keepWhenDesktopHidden",
        settings.keepWhenDesktopHidden);
    readBaseBool("allowDesktopContentOverlap",
        settings.allowDesktopContentOverlap);
    readBaseBool("reserveScreenSpace", settings.reserveScreenSpace);
    ReadBoolField(text, "blurReservedSpace", settings.blurReservedSpace);
    ReadBoolField(text, "lastMonitorUseHomeSize", settings.lastMonitorUseHomeSize);
    if (ReadDoubleField(text, "mergedBarHeight", value) && std::isfinite(value))
        settings.mergedBarHeight = static_cast<int>(std::clamp(value, 32., 96.));
    if (ReadDoubleField(text, "mergedCenterWidthScalePercent", value) && std::isfinite(value))
        settings.mergedCenterWidthScalePercent = static_cast<int>(std::clamp(std::round(value),
            static_cast<double>(kMergedCenterMinimumWidthScalePercent),
            static_cast<double>(kMergedCenterMaximumWidthScalePercent)));
    bool loadedLegacyAutoHide = false;
    if (!readBaseBool("showOnlyWhenSummoned",
            settings.showOnlyWhenSummoned))
    {
        // Compatibility with development builds that briefly described this
        // summon-only behavior as automatic hiding.
        loadedLegacyAutoHide = ReadBoolField(
            text, "autoHide", settings.showOnlyWhenSummoned);
    }
    bool summonOnlyLinkedPreferencesAreBase = false;
    ReadBoolField(text, "summonOnlyLinkedPreferencesAreBase",
        summonOnlyLinkedPreferencesAreBase);
    // Earlier development builds persisted both linked settings as true after
    // forcing them on. Migrate only that signature; preserve any explicit
    // non-default combination from legacy or externally edited files.
    snowdesktop::dock_settings_rules::
        MigrateSummonOnlyLinkedPreferencesToBase(
            settings.showOnlyWhenSummoned,
            summonOnlyLinkedPreferencesAreBase || loadedLegacyAutoHide,
            settings.allowDesktopContentOverlap,
            settings.floatingEdgeSwipeEnabled);
    if (ReadDoubleField(text, "frequentItemCount", value))
        settings.frequentItemCount = std::clamp(static_cast<int>(value), 1, 8);
    if (const auto* field = gradientDocument.Find("thicknessScale"); field && field->IsNumber())
        settings.thicknessScale = ClampDockScale(static_cast<float>(field->number));
    if (ReadDoubleField(text, "edgeDistanceScale", value))
        settings.edgeDistanceScale = ClampDockEdgeDistanceScale(static_cast<float>(value));
    // Preserve the previous shared scale when opening an older settings file.
    settings.mergedIconScale = ClampMergedDockIconScale(settings.thicknessScale);
    if (ReadDoubleField(text, "mergedIconScale", value))
        settings.mergedIconScale = ClampMergedDockIconScale(static_cast<float>(value));
    if (readBaseNumber("hoverEffect", value) && std::isfinite(value) && value >= 0 && value <= 2 && std::floor(value) == value)
        settings.hoverEffect = static_cast<int>(value);
    if (readBaseNumber("hoverScale", value))
        settings.hoverScale = snowdesktop::animation::NormalizeHoverScale(static_cast<float>(value));
    if (readBaseNumber("launchEffect", value) && std::isfinite(value) && value >= 0 && value <= 2 && std::floor(value) == value)
        settings.launchEffect = static_cast<int>(value);
    if (readBaseNumber("windowEffect", value) && std::isfinite(value) && value >= 0 && value <= 4 && std::floor(value) == value)
        settings.windowEffect = static_cast<int>(value);
    ReadBoolField(text, "systemTaskbarAutoHide", settings.systemTaskbarAutoHide);
    ReadBoolField(text, "suppressSystemTaskbar", settings.suppressSystemTaskbar);
    // A legacy hidden preference always retains its Dock-display scope.
    settings.suppressSystemTaskbarAllMonitors = false;
    ReadBoolField(text, "suppressSystemTaskbarAllMonitors", settings.suppressSystemTaskbarAllMonitors);
    if (ReadDoubleField(text, "systemTaskbarAlignment", value))
        settings.systemTaskbarAlignment = std::clamp(static_cast<int>(value), 0, 1);
    ReadBoolField(text, "systemTaskbarBackdropEnabled",
        settings.systemTaskbarBackdropEnabled);
    ReadBoolField(text, "systemTaskbarFollowPersonalization",
        settings.systemTaskbarFollowPersonalization);
    PersonalizationSettings& taskbarStyle = settings.systemTaskbarAppearance;
    if (ReadDoubleField(text, "taskbarBackgroundR", value))
        taskbarStyle.widgetBgR = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBackgroundG", value)) taskbarStyle.widgetBgG = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBackgroundB", value)) taskbarStyle.widgetBgB = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBorderR", value)) taskbarStyle.widgetBorderR = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBorderG", value)) taskbarStyle.widgetBorderG = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBorderB", value)) taskbarStyle.widgetBorderB = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBackgroundAlpha", value)) taskbarStyle.widgetAlpha = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarBorderAlpha", value)) taskbarStyle.widgetBorderAlpha = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarGlassBlurRadius", value)) taskbarStyle.glassBlurRadius = static_cast<float>(value);
    if (ReadDoubleField(text, "taskbarAppearancePreset", value))
        taskbarStyle.backgroundPreset = NormalizeAppearancePresetId(static_cast<int>(value));
    ReadBoolField(text, "taskbarGlassEnabled", taskbarStyle.glassEnabled);
    ReadBoolField(text, "taskbarAcrylicEnabled", taskbarStyle.acrylicEnabled);
    if (ReadDoubleField(text, "taskbarContentTheme", value)) // legacy name
        settings.systemTaskbarContentTheme = std::clamp(static_cast<int>(value), -1, 1);
    if (ReadDoubleField(text, "systemTaskbarContentTheme", value))
        settings.systemTaskbarContentTheme = std::clamp(static_cast<int>(value), -1, 1);
    if (ReadDoubleField(text, "classicTaskbarSystemTheme", value) &&
        std::isfinite(value) && value >= -1 && value <= 1 && std::floor(value) == value)
        settings.classicTaskbarSystemTheme = static_cast<int>(value);
    ReadDynamicRule(text, "systemTaskbarVisibleWindow",
        settings.systemTaskbarVisibleWindow);
    ReadDynamicRule(text, "systemTaskbarMaximizedWindow",
        settings.systemTaskbarMaximizedWindow);
    ReadDynamicRule(text, "systemTaskbarShellUi",
        settings.systemTaskbarShellUi);
    if (!snowdesktop::ReadTaskbarGradients(gradientDocument, settings)) return false;
    if (!snowdesktop::ReadBarMonitorOverride(gradientDocument, "lastMonitorOverride", settings.lastMonitorOverride) ||
        !snowdesktop::ReadBarMonitorOverride(gradientDocument, "otherMonitorOverride", settings.otherMonitorOverride))
        return false;
    if (!snowdesktop::DecodeBarMonitorThemes(gradientDocument, "lastMonitorThemes", settings.lastMonitorThemes, false) ||
        !snowdesktop::DecodeBarMonitorThemes(gradientDocument, "otherMonitorThemes", settings.otherMonitorThemes, false))
        return false;
    if (!snowdesktop::ReadTaskbarMaterials(gradientDocument, settings)) return false;
    if (taskbarStyle.backgroundPreset == kAppearancePresetTaskbarTransparent)
        taskbarStyle = MakeTransparentTaskbarAppearance();
    else if (taskbarStyle.backgroundPreset != kAppearancePresetCustom)
        ApplyAppearancePreset(taskbarStyle, taskbarStyle.backgroundPreset);
    ReadBoolField(text, "followComponentAppearance", settings.followComponentAppearance);
    if (const auto* follow = gradientDocument.Find("followComponentCornerRadius"); follow && follow->IsBoolean())
        settings.followComponentCornerRadius = follow->boolean;
    if (const auto* radius = gradientDocument.Find("cornerRadius"); radius && radius->IsNumber())
        settings.cornerRadius = static_cast<float>(radius->number);
    settings.attentionDotSizeScale = snowdesktop::dock_attention_dot::kDefaultSizeScale;
    settings.attentionDotOffset = snowdesktop::dock_attention_dot::kDefaultOffset;
    for (const auto& [key, member] : {
        std::pair{"attentionDotSizeScale", &DockSettings::attentionDotSizeScale},
        std::pair{"attentionDotOffset", &DockSettings::attentionDotOffset}})
    {
        if (const auto* field = gradientDocument.Find(key))
        {
            if (!field->IsNumber()) return false;
            settings.*member = static_cast<float>(field->number);
        }
    }
    if (ReadDoubleField(text, "dockAppearancePreset", value))
        settings.appearancePreset = NormalizeAppearancePresetId(static_cast<int>(value));
    if (const auto* appearance = gradientDocument.Find("customAppearance"))
        if (!snowdesktop::DecodePanelAppearance(*appearance, settings.customAppearance)) return false;
    for (const auto& [key, rule] : {std::pair{"maximizedWindow", &settings.maximizedWindow},
            std::pair{"appWindow", &settings.appWindow}})
    {
        *rule = {};
        const auto* entry = gradientDocument.Find(key);
        if (!entry) continue;
        if (!entry->IsObject()) return false;
        if (const auto* enabled = entry->Find("enabled"))
        {
            if (!enabled->IsBoolean()) return false;
            rule->enabled = enabled->boolean;
        }
        if (const auto* preset = entry->Find("appearancePreset"))
        {
            if (!preset->IsNumber() || preset->number < -1 ||
                preset->number > kAppearancePresetGlassTransparent ||
                std::floor(preset->number) != preset->number) return false;
            const int id = static_cast<int>(preset->number);
            if (id != -1 && (NormalizeAppearancePresetId(id) != id || id == kAppearancePresetTaskbarTransparent)) return false;
            rule->appearancePreset = id;
        }
        if (const auto* appearance = entry->Find("appearance"))
            if (!snowdesktop::DecodePanelAppearance(*appearance, rule->appearance, true)) return false;
    }
    settings.maximizedAppExceptions.clear();
    if (const auto* apps = gradientDocument.Find("maximizedAppExceptions"))
    {
        if (!apps->IsArray() || apps->array.size() > 128) return false;
        for (const auto& item : apps->array)
        {
            if (!item.IsString() || item.string.size() > 32767 * 3) return false;
            settings.maximizedAppExceptions.push_back(Utf8ToWide(item.string));
        }
    }
    settings.fullscreenPolicy = snowdesktop::dock_fullscreen::DecodePolicy(gradientDocument);
    if (!snowdesktop::dock_fullscreen::DecodeExceptions(gradientDocument, settings.fullscreenExceptions)) return false;
    if (!snowdesktop::dock_tray::DecodeRules(gradientDocument, settings.trayApplications)) return false;
    NormalizeDockSettings(settings);
    return true;
}

bool SaveDockSettings(const wchar_t* path, const DockSettings& settings)
{
    const auto validPolicy = [](DockFullscreenPolicy policy) {
        const int value = static_cast<int>(policy);
        return value >= 0 && value <= 2;
    };
    if (settings.maximizedAppExceptions.size() > 128) return false;
    for (const auto& executable : settings.maximizedAppExceptions)
        if (snowdesktop::dock_fullscreen::NormalizeExecutable(executable).empty()) return false;
    if (!validPolicy(settings.fullscreenPolicy) || settings.fullscreenExceptions.size() > 128) return false;
    for (const auto& entry : settings.fullscreenExceptions)
        if (!validPolicy(entry.policy) || snowdesktop::dock_fullscreen::NormalizeExecutable(entry.executable).empty())
            return false;
    std::ostringstream gradientFields;
    std::ostringstream trayFields;
    if (!snowdesktop::dock_tray::WriteRules(trayFields, settings.trayApplications)) return false;
    if (!snowdesktop::WriteTaskbarGradients(gradientFields, settings)) return false;
    const auto customAppearance = snowdesktop::EncodePanelAppearance(settings.customAppearance);
    std::ostringstream materialFields;
    if (customAppearance.empty() || !snowdesktop::WriteTaskbarMaterials(materialFields, settings)) return false;
    std::ostringstream file;

    const PersonalizationSettings& taskbarStyle = settings.systemTaskbarAppearance;
    file << "{\n";
    file << trayFields.str();
    const auto writePreset = [&](const char* role, const DesktopStyleOptions& options) {
        file << "    \"" << role << "\": {\"companionPosition\": " << static_cast<int>(options.companionPosition)
             << ", \"companionAttached\": " << (options.companionAttached ? "true" : "false");
        const auto writeBar = [&](const char* name, PresetBarVisibility bar) {
            file << ", \"" << name << "\": {\"reserveScreenSpace\": " << (bar.reserveScreenSpace ? "true" : "false")
                 << ", \"showOnlyWhenSummoned\": " << (bar.showOnlyWhenSummoned ? "true" : "false") << "}";
        };
        writeBar("companion", options.companion);
        writeBar("island", options.island);
        writeBar("merged", options.merged);
        writeBar("side", options.side);
        writeBar("islandStatus", options.islandStatus);
        writeBar("sideStatus", options.sideStatus);
        file << "}";
    };
    file << "  \"desktopStylePresets\": {\n";
    writePreset("first", settings.desktopStylePresets.first);
    file << ",\n";
    writePreset("last", settings.desktopStylePresets.last);
    file << ",\n";
    writePreset("other", settings.desktopStylePresets.other);
    file << "\n  },\n";
    file << "  \"position\": " << static_cast<int>(settings.position) << ",\n";
    file << "  \"edgeAttached\": "
         << (settings.edgeAttached ? "true" : "false") << ",\n";
    file << "  \"edgeCentered\": " << (settings.edgeCentered ? "true" : "false") << ",\n";
    file << "  \"singleIsland\": " << (settings.singleIsland ? "true" : "false") << ",\n";
    file << "  \"showWindowTitles\": " << (settings.showWindowTitles ? "true" : "false") << ",\n";
    file << "  \"windowTitlesOnlyMultiple\": " << (settings.windowTitlesOnlyMultiple ? "true" : "false") << ",\n";
    file << "  \"runningAreaCurrentMonitorOnly\": " << (settings.runningAreaCurrentMonitorOnly ? "true" : "false") << ",\n";
    file << "  \"lastMonitorOverride\": ";
    snowdesktop::WriteBarMonitorOverride(file, settings.lastMonitorOverride);
    file << ",\n  \"otherMonitorOverride\": ";
    snowdesktop::WriteBarMonitorOverride(file, settings.otherMonitorOverride);
    const auto lastMonitorThemes = snowdesktop::EncodeBarMonitorThemes(settings.lastMonitorThemes, false);
    const auto otherMonitorThemes = snowdesktop::EncodeBarMonitorThemes(settings.otherMonitorThemes, false);
    if (lastMonitorThemes.empty() || otherMonitorThemes.empty()) return false;
    file << ",\n  \"lastMonitorThemes\": " << lastMonitorThemes
         << ",\n  \"otherMonitorThemes\": " << otherMonitorThemes << ",\n";
    file << "  \"floatingShortcutMode\": "
         << (settings.floatingShortcutMode ? "true" : "false") << ",\n";
    file << "  \"floatingHotkeyModifiers\": "
         << settings.floatingHotkeyModifiers << ",\n";
    file << "  \"floatingHotkeyVirtualKey\": "
         << settings.floatingHotkeyVirtualKey << ",\n";
    file << "  \"floatingEdgeSwipeEnabled\": "
         << (settings.floatingEdgeSwipeEnabled ? "true" : "false")
         << ",\n";
    file << "  \"summonOnAppMinimize\": "
         << (settings.summonOnAppMinimize ? "true" : "false") << ",\n";
    file << "  \"edgeRevealGesture\": " << settings.edgeRevealGesture << ",\n";
    file << "  \"edgeHoverDelayMs\": "
         << snowdesktop::dock_settings_rules::NormalizeEdgeHoverDelayMs(settings.edgeHoverDelayMs) << ",\n";
    file << "  \"fullscreenPolicy\": " << static_cast<int>(settings.fullscreenPolicy) << ",\n";
    file << "  \"fullscreenExceptions\": [";
    for (size_t i = 0; i < settings.fullscreenExceptions.size(); ++i)
    {
        const auto& entry = settings.fullscreenExceptions[i];
        if (i) file << ',';
        file << "{\"executable\":\"" << JsonEscapeUtf8(entry.executable)
            << "\",\"policy\":" << static_cast<int>(entry.policy) << '}';
    }
    file << "],\n";
    if (!settings.maximizedAppExceptions.empty())
    {
        file << "  \"maximizedAppExceptions\": [";
        for (size_t i = 0; i < settings.maximizedAppExceptions.size(); ++i)
        {
            if (i) file << ',';
            file << '"' << JsonEscapeUtf8(settings.maximizedAppExceptions[i]) << '"';
        }
        file << "],\n";
    }
    // Older builds can still honor the gesture portion of the preference.
    file << "  \"floatingEdgeSwipeBlockFullscreen\": "
         << (settings.fullscreenPolicy != DockFullscreenPolicy::Allow ? "true" : "false")
         << ",\n";
    file << "  \"monitorScope\": "
         << static_cast<int>(settings.monitorScope) << ",\n";
    if (settings.monitorVisibility != kDefaultBarMonitorVisibility)
        file << "  \"monitorVisibility\": " << settings.monitorVisibility << ",\n";
    file << "  \"showWindowsButton\": "
         << (settings.showWindowsButton ? "true" : "false") << ",\n";
    file << "  \"startMenuKeepTaskbarHidden\": "
         << (settings.startMenuKeepTaskbarHidden ? "true" : "false") << ",\n";
    file << "  \"startMenuKeepTaskbarHiddenOnWinKey\": "
         << (settings.startMenuKeepTaskbarHiddenOnWinKey ? "true" : "false") << ",\n";
    file << "  \"showQuickSearchButton\": "
         << (settings.showQuickSearchButton ? "true" : "false") << ",\n";
    file << "  \"startIconBorder\": " << (settings.startIconBorder ? "true" : "false") << ",\n";
    file << "  \"quickSearchIconBorder\": " << (settings.quickSearchIconBorder ? "true" : "false") << ",\n";
    file << "  \"recycleBinIconBorder\": " << (settings.recycleBinIconBorder ? "true" : "false") << ",\n";
    // Preserve the legacy keys for downgrade compatibility while migrating
    // every saved configuration to the unconditional feature behavior.
    file << "  \"showRunningApps\": true,\n";
    file << "  \"showWindowPreviews\": " << (settings.showWindowPreviews ? "true" : "false") << ",\n";
    file << "  \"minimizeWindowsIntoApplicationIcon\": " << (settings.minimizeWindowsIntoApplicationIcon ? "true" : "false") << ",\n";
    file << "  \"singleClickLaunchItems\": "
         << (settings.singleClickLaunchItems ? "true" : "false") << ",\n";
    file << "  \"freeItemOrder\": " << (settings.freeItemOrder ? "true" : "false") << ",\n";
    file << "  \"showFrequentItems\": "
         << (settings.showFrequentItems ? "true" : "false") << ",\n";
    file << "  \"keepWhenDesktopHidden\": "
         << (settings.keepWhenDesktopHidden ? "true" : "false") << ",\n";
    file << "  \"allowDesktopContentOverlap\": "
         << (settings.allowDesktopContentOverlap ? "true" : "false")
         << ",\n";
    file << "  \"showOnlyWhenSummoned\": "
         << (settings.showOnlyWhenSummoned ? "true" : "false") << ",\n";
    file << "  \"reserveScreenSpace\": "
         << (settings.reserveScreenSpace ? "true" : "false") << ",\n";
    file << "  \"blurReservedSpace\": "
         << (settings.blurReservedSpace ? "true" : "false") << ",\n";
    file << "  \"summonOnlyLinkedPreferencesAreBase\": true,\n";
    file << "  \"frequentItemCount\": " << settings.frequentItemCount << ",\n";
    file << "  \"thicknessScale\": " << settings.thicknessScale << ",\n";
    file << "  \"edgeDistanceScale\": " << ClampDockEdgeDistanceScale(settings.edgeDistanceScale) << ",\n";
    file << "  \"mergedIconScale\": " << settings.mergedIconScale << ",\n";
    file << "  \"lastMonitorUseHomeSize\": " << (settings.lastMonitorUseHomeSize ? "true" : "false") << ",\n";
    file << "  \"mergedBarHeight\": " << settings.mergedBarHeight << ",\n";
    file << "  \"mergedCenterWidthScalePercent\": " << settings.mergedCenterWidthScalePercent << ",\n";
    file << "  \"hoverEffect\": " << snowdesktop::animation::NormalizeHoverEffect(settings.hoverEffect) << ",\n";
    file << "  \"hoverScale\": " << snowdesktop::animation::NormalizeHoverScale(settings.hoverScale) << ",\n";
    file << "  \"launchEffect\": " << snowdesktop::animation::NormalizeLaunchEffect(settings.launchEffect) << ",\n";
    file << "  \"windowEffect\": " << snowdesktop::animation::NormalizeWindowEffect(settings.windowEffect) << ",\n";
    file << "  \"suppressSystemTaskbar\": "
         << (settings.suppressSystemTaskbar ? "true" : "false") << ",\n";
    file << "  \"suppressSystemTaskbarAllMonitors\": "
         << (settings.suppressSystemTaskbarAllMonitors ? "true" : "false") << ",\n";
    file << "  \"systemTaskbarAutoHide\": "
         << (settings.systemTaskbarAutoHide ? "true" : "false") << ",\n";
    file << "  \"systemTaskbarAlignment\": " << settings.systemTaskbarAlignment << ",\n";
    file << "  \"systemTaskbarBackdropEnabled\": "
         << (settings.systemTaskbarBackdropEnabled ? "true" : "false") << ",\n";
    file << "  \"systemTaskbarFollowPersonalization\": "
         << (settings.systemTaskbarFollowPersonalization ? "true" : "false") << ",\n";
    file << "  \"taskbarBackgroundR\": " << taskbarStyle.widgetBgR << ",\n";
    file << "  \"taskbarBackgroundG\": " << taskbarStyle.widgetBgG << ",\n";
    file << "  \"taskbarBackgroundB\": " << taskbarStyle.widgetBgB << ",\n";
    file << "  \"taskbarBorderR\": " << taskbarStyle.widgetBorderR << ",\n";
    file << "  \"taskbarBorderG\": " << taskbarStyle.widgetBorderG << ",\n";
    file << "  \"taskbarBorderB\": " << taskbarStyle.widgetBorderB << ",\n";
    file << "  \"taskbarBackgroundAlpha\": " << taskbarStyle.widgetAlpha << ",\n";
    file << "  \"taskbarBorderAlpha\": " << taskbarStyle.widgetBorderAlpha << ",\n";
    file << "  \"taskbarAppearancePreset\": " << taskbarStyle.backgroundPreset << ",\n";
    file << "  \"taskbarGlassEnabled\": "
         << (taskbarStyle.glassEnabled ? "true" : "false") << ",\n";
    file << "  \"taskbarAcrylicEnabled\": "
         << (taskbarStyle.acrylicEnabled ? "true" : "false") << ",\n";
    file << "  \"taskbarGlassBlurRadius\": " << taskbarStyle.glassBlurRadius << ",\n";
    file << "  \"systemTaskbarContentTheme\": "
         << settings.systemTaskbarContentTheme << ",\n";
    file << "  \"classicTaskbarSystemTheme\": "
         << settings.classicTaskbarSystemTheme << ",\n";
    WriteDynamicRule(file, "systemTaskbarVisibleWindow",
        settings.systemTaskbarVisibleWindow);
    WriteDynamicRule(file, "systemTaskbarMaximizedWindow",
        settings.systemTaskbarMaximizedWindow);
    WriteDynamicRule(file, "systemTaskbarShellUi",
        settings.systemTaskbarShellUi);
    file << materialFields.str();
    file << gradientFields.str();
    file << "  \"followComponentAppearance\": " << (settings.followComponentAppearance ? "true" : "false") << ",\n";
    file << "  \"followComponentCornerRadius\": " << (settings.followComponentCornerRadius ? "true" : "false") << ",\n";
    file << "  \"cornerRadius\": " << settings.cornerRadius << ",\n";
    file << "  \"attentionDotSizeScale\": " << snowdesktop::dock_attention_dot::NormalizeSizeScale(settings.attentionDotSizeScale) << ",\n";
    file << "  \"attentionDotOffset\": " << snowdesktop::dock_attention_dot::NormalizeOffset(settings.attentionDotOffset) << ",\n";
    file << "  \"dockAppearancePreset\": " << settings.appearancePreset << ",\n";
    file << "  \"customAppearance\": " << customAppearance << ",\n";
    for (const auto& [key, rule] : {std::pair{"maximizedWindow", &settings.maximizedWindow},
            std::pair{"appWindow", &settings.appWindow}})
    {
        const auto appearance = snowdesktop::EncodePanelAppearance(rule->appearance, true);
        if (appearance.empty()) return false;
        file << "  \"" << key << "\": {\"enabled\":" << (rule->enabled ? "true" : "false")
             << ",\"appearancePreset\":" << rule->appearancePreset << ",\"appearance\":" << appearance << "},\n";
    }
    file << "  \"dynamicTaskbarSchemaVersion\": 1\n";
    file << "}\n";
    return snowdesktop::atomic_file::WriteAll(path, file.str());
}
