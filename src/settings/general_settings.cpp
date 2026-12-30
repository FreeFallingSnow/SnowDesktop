#include "ui/render/native_tooltip_settings.h"
#include "common/json_value.h"
#include "dock/dock_content_storage.h"
#include "common/utils.h"
#include "dock/dock_fullscreen_policy.h"
#include "diagnostics/diagnostic_log_modules.h"
#include "animation_preferences.h"
#include "shell_extension_settings.h"
#include "theme/surface_theme.h"
#include "system/status_bar/status_bar_settings.h"
#include "data/atomic_file.h"
#include <sstream>
/**
 * @file general_settings.cpp
 * @brief 通用设置的实现
 * @details 提供通用设置 JSON 文件的路径获取、加载、保存。
 */

#include "general_settings.h"
#include "ui/input/touch_simulator.h"
#include "data/data_paths.h"

#include <shlwapi.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>

void NormalizeGameModeSettings(GameModeSettings& settings)
{
    settings.hotkeyModifiers &= MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN;
    if (settings.hotkeyVirtualKey > 254) settings.hotkeyVirtualKey = 0;
    if (!settings.hotkeyVirtualKey) settings.hotkeyModifiers = 0;

    using namespace snowdesktop::dock_fullscreen;
    NormalizeApplications(settings.games, GameModeSettings::MaxApplications);
    NormalizeApplications(settings.fullscreenExclusions, GameModeSettings::MaxApplications);
    std::erase_if(settings.fullscreenExclusions, [&](const auto& path) {
        return std::any_of(settings.games.begin(), settings.games.end(),
            [&](const auto& game) { return SameExecutable(game, path); });
    });
}

void NormalizeGeneralAnimationSettings(GeneralSettings& settings) noexcept
{
    using namespace snowdesktop::animation;
    settings.animationMode = NormalizeMode(settings.animationMode);
    settings.popupAnimationEffect = NormalizePopupEffect(settings.popupAnimationEffect);
    settings.barPopupAnimationEffect = NormalizeBarPopupEffect(settings.barPopupAnimationEffect);
    settings.contextMenuSubmenuEffect = NormalizeSubmenuEffect(settings.contextMenuSubmenuEffect);
    settings.widgetHoverExpandEffect = NormalizeWidgetHoverEffect(settings.widgetHoverExpandEffect);
    settings.widgetHoverVisibilityEffect = NormalizeWidgetHoverEffect(settings.widgetHoverVisibilityEffect);
    settings.animationSpeed = NormalizeSpeed(settings.animationSpeed);
    for (const auto member : kSpeedOverrideMembers)
        settings.animationSpeedOverrides.*member = NormalizeSpeedOverride(settings.animationSpeedOverrides.*member);
    settings.animationFrameLimit = NormalizeFrameLimit(settings.animationFrameLimit);
}


namespace
{
    bool ReadBoolField(const std::string& text, const char* field, bool& out)
    {
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find_first_not_of(" \t\r\n", p + 1);
        if (p == std::string::npos) return false;
        if (text.compare(p, 4, "true") == 0) { out = true; return true; }
        if (text.compare(p, 5, "false") == 0) { out = false; return true; }
        return false;
    }

    bool ReadIntField(const std::string& text, const char* field, int& out)
    {
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find_first_not_of(" \t\r\n", p + 1);
        if (p == std::string::npos) return false;
        try { out = std::stoi(text.substr(p)); return true; }
        catch (...) { return false; }
    }

    bool ReadStringField(const std::string& text, const char* field, char* out, size_t outSize)
    {
        if (!out || outSize == 0) return false;
        std::string marker = "\"" + std::string(field) + "\"";
        size_t p = text.find(marker);
        if (p == std::string::npos) return false;
        p = text.find(':', p);
        if (p == std::string::npos) return false;
        p = text.find('"', p + 1);
        if (p == std::string::npos) return false;
        size_t end = text.find('"', p + 1);
        if (end == std::string::npos) return false;
        std::string value = text.substr(p + 1, end - p - 1);
        const size_t copyLength = std::min(value.size(), outSize - 1);
        std::memcpy(out, value.data(), copyLength);
        out[copyLength] = '\0';
        return true;
    }

}

std::wstring GetGeneralSettingsPath()
{
    return GetDataFilePath(L"SnowDesktop.general.json");
}

bool LoadGeneralSettings(const wchar_t* path, GeneralSettings& settings)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream ss;
    ss << file.rdbuf();
    std::string text = ss.str();
    if (text.empty()) return false;

    int logModules = 0;
    if (ReadIntField(text, "diagnosticLogModules", logModules) && logModules >= 0)
        settings.diagnosticLogModules = snowdesktop::diagnostics::NormalizeLogModules(
            static_cast<std::uint32_t>(logModules));
    else
        settings.diagnosticLogModules = 0;

    using snowdesktop::diagnostics::Retention;
    auto& retention = settings.diagnosticRetention;
    retention = {};
    ReadBoolField(text, "dumpCleanupEnabled", retention.automatic);
    int retentionValue = 0;
    if (ReadIntField(text, "dumpCount", retentionValue) && retentionValue >= 1 && retentionValue <= Retention::MaxCount)
        retention.dumpCount = static_cast<std::uint16_t>(retentionValue);
    if (ReadIntField(text, "dumpMiB", retentionValue) && retentionValue >= 1 && retentionValue <= Retention::MaxMiB)
        retention.dumpMiB = static_cast<std::uint16_t>(retentionValue);
    if (ReadIntField(text, "dumpDays", retentionValue) && retentionValue >= 0 && retentionValue <= Retention::MaxDays)
        retention.dumpDays = static_cast<std::uint16_t>(retentionValue);
    if (ReadIntField(text, "logMiB", retentionValue) && retentionValue >= 1 && retentionValue <= Retention::MaxLogMiB)
        retention.logMiB = static_cast<std::uint8_t>(retentionValue);

    settings.agentOperationsEnabled = false;
    ReadBoolField(text, "agentOperationsEnabled", settings.agentOperationsEnabled);
    settings.showAgentInputBorder = true;
    ReadBoolField(text, "showAgentInputBorder", settings.showAgentInputBorder);
    settings.steamShowRunningStatus = false;
    ReadBoolField(text, "steamShowRunningStatus", settings.steamShowRunningStatus);
    settings.steamRoomVisible = false;
    ReadBoolField(text, "steamRoomVisible", settings.steamRoomVisible);
    settings.runtimeModules = {};
    for (std::size_t i = 0; i < snowdesktop::runtime_modules::kCount; ++i)
    {
        const std::string key = "moduleAllowed_" + std::string(snowdesktop::runtime_modules::kKeys[i]);
        ReadBoolField(text, key.c_str(), settings.runtimeModules.allowed[i]);
    }
    bool val = false;
    if (ReadBoolField(text, "softwareDesktopEnabled", val))
        settings.softwareDesktopEnabled = val;
    if (ReadBoolField(text, "nativeDesktopArrangeByRows", val))
        settings.nativeDesktopArrangeByRows = val;
    if (ReadBoolField(text, "nativeDesktopArrangeSplitRows", val))
        settings.nativeDesktopArrangeSplitRows = val;
    if (ReadBoolField(text, "nativeDesktopArrangeStartNewLine", val))
        settings.nativeDesktopArrangeStartNewLine = val;
    if (ReadBoolField(text, "softwareDesktopHotkeyEnabled", val))
        settings.softwareDesktopHotkeyEnabled = val;
    if (ReadBoolField(text, "forceRestartHotkeyEnabled", val))
        settings.forceRestartHotkeyEnabled = val;
    ReadBoolField(text, "touchSimulationEnabled", settings.touchSimulationEnabled);
    if (ReadBoolField(text, "demoModeEnabled", val))
        settings.demoModeEnabled = val;
    if (ReadBoolField(text, "doubleClickHideDesktop", val))
        settings.doubleClickHideDesktop = val;
    bool previousRevealEnabled = false;
    bool previousRevealClick = true;
    const bool hasLegacyReveal = ReadBoolField(text, "windowEdgeRevealEnabled", previousRevealEnabled);
    const bool hasLegacyClick = ReadBoolField(text, "windowEdgeRevealOnDesktopClick", previousRevealClick);
    settings.showDesktopOnWallpaperClick = (hasLegacyReveal || hasLegacyClick)
        ? previousRevealEnabled && previousRevealClick
        : GeneralSettings::kDefaultShowDesktopOnWallpaperClick;
    ReadBoolField(text, "showDesktopOnWallpaperClick", settings.showDesktopOnWallpaperClick);
    settings.nativeWindowSlideAnimationEnabled = GeneralSettings::kDefaultNativeWindowSlideAnimationEnabled;
    ReadBoolField(text, "nativeWindowSlideAnimationEnabled", settings.nativeWindowSlideAnimationEnabled);
    settings.desktopIdleHideEnabled = false;
    settings.desktopIdleHideDelaySeconds = snowdesktop::desktop_idle_hide::kDefaultDelaySeconds;
    settings.desktopIdleHideAutoRestore = true;
    settings.desktopIdleHidePauseWithWindows = false;
    ReadBoolField(text, "desktopIdleHideEnabled", settings.desktopIdleHideEnabled);
    ReadIntField(text, "desktopIdleHideDelaySeconds", settings.desktopIdleHideDelaySeconds);
    settings.desktopIdleHideDelaySeconds = snowdesktop::desktop_idle_hide::NormalizeDelay(settings.desktopIdleHideDelaySeconds);
    ReadBoolField(text, "desktopIdleHideAutoRestore", settings.desktopIdleHideAutoRestore);
    ReadBoolField(text, "desktopIdleHidePauseWithWindows", settings.desktopIdleHidePauseWithWindows);
    settings.screenTimeEnabled = true;
    ReadBoolField(text, "screenTimeEnabled", settings.screenTimeEnabled);
    if (ReadBoolField(text, "desktopPassthroughHotkeyEnabled", val))
        settings.desktopPassthroughHotkeyEnabled = val;
    if (ReadBoolField(text, "desktopPassthroughHoldAltEnabled", val))
        settings.desktopPassthroughHoldAltEnabled = val;
    if (ReadBoolField(text, "pageNavigationKeyboardEnabled", val))
        settings.pageNavigationKeyboardEnabled = val;
    ReadBoolField(text, "gridPreviewHotkeyEnabled", settings.gridPreviewHotkeyEnabled);
    if (ReadBoolField(text, "contextMenuExpandQuickActions", val))
        settings.contextMenuExpandQuickActions = val;
    if (ReadBoolField(text, "contextMenuHidePageManagement", val))
        settings.contextMenuHidePageManagement = val;
    if (ReadBoolField(text, "contextMenuHideMoreManagement", val))
        settings.contextMenuHideMoreManagement = val;
    int hotkeyValue = 0;
    if (ReadIntField(text, "touchSimulationModifiers", hotkeyValue))
        settings.touchSimulationModifiers = static_cast<UINT>(hotkeyValue);
    if (ReadIntField(text, "touchSimulationKey", hotkeyValue))
        settings.touchSimulationKey = static_cast<UINT>(hotkeyValue);
    if (!snowdesktop::touch_simulation::ValidBinding(
            settings.touchSimulationModifiers, settings.touchSimulationKey))
    {
        settings.touchSimulationEnabled = false;
        settings.touchSimulationModifiers = 0;
        settings.touchSimulationKey = snowdesktop::touch_simulation::DefaultKey;
    }
    if (!settings.touchSimulationKey) settings.touchSimulationEnabled = false;
    if (ReadIntField(text, "gridPreviewHotkeyModifiers", hotkeyValue))
        settings.gridPreviewHotkeyModifiers = static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    if (ReadIntField(text, "gridPreviewHotkeyVirtualKey", hotkeyValue) &&
        hotkeyValue >= 0 && hotkeyValue <= 0xff)
        settings.gridPreviewHotkeyVirtualKey = static_cast<UINT>(hotkeyValue);
    if (ReadIntField(text, "forceRestartHotkeyModifiers", hotkeyValue))
        settings.forceRestartHotkeyModifiers = static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    if (ReadIntField(text, "forceRestartHotkeyVirtualKey", hotkeyValue) &&
        hotkeyValue >= 0 && hotkeyValue <= 0xff)
        settings.forceRestartHotkeyVirtualKey = static_cast<UINT>(hotkeyValue);
    if (ReadIntField(text, "softwareDesktopHotkeyModifiers", hotkeyValue))
        settings.softwareDesktopHotkeyModifiers = static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    if (ReadIntField(text, "softwareDesktopHotkeyVirtualKey", hotkeyValue) &&
        hotkeyValue >= 0 && hotkeyValue <= 0xff)
        settings.softwareDesktopHotkeyVirtualKey = static_cast<UINT>(hotkeyValue);
    if (ReadIntField(text, "desktopPassthroughHotkeyModifiers",
        hotkeyValue))
    {
        settings.desktopPassthroughHotkeyModifiers =
            static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    }
    if (ReadIntField(text, "desktopPassthroughHotkeyVirtualKey",
        hotkeyValue) &&
        hotkeyValue > 0 && hotkeyValue <= 0xFF)
    {
        settings.desktopPassthroughHotkeyVirtualKey =
            static_cast<UINT>(hotkeyValue);
    }
    if (ReadIntField(text, "pageNavigationPreviousModifiers",
            hotkeyValue))
    {
        settings.pageNavigationPreviousModifiers =
            static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    }
    if (ReadIntField(text, "pageNavigationPreviousVirtualKey",
            hotkeyValue) && hotkeyValue >= 0 && hotkeyValue <= 0xFF)
    {
        settings.pageNavigationPreviousVirtualKey =
            static_cast<UINT>(hotkeyValue);
    }
    if (ReadIntField(text, "pageNavigationNextModifiers",
            hotkeyValue))
    {
        settings.pageNavigationNextModifiers =
            static_cast<UINT>(hotkeyValue) &
            (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    }
    if (ReadIntField(text, "pageNavigationNextVirtualKey",
            hotkeyValue) && hotkeyValue >= 0 && hotkeyValue <= 0xFF)
    {
        settings.pageNavigationNextVirtualKey =
            static_cast<UINT>(hotkeyValue);
    }
    int theme = 0;
    int tooltipFontSize = snowdesktop::kDefaultTooltipFontSize;
    if (ReadIntField(text, "tooltipFontSize", tooltipFontSize))
        settings.tooltipFontSize = snowdesktop::NormalizeTooltipFontSize(tooltipFontSize);
    if (ReadIntField(text, "quickNavTheme", theme))
    {
        if (theme >= 4) theme -= 2;
        settings.quickNavTheme = std::clamp(theme, 0, 3);
    }
    if (ReadIntField(text, "collectionPopupTheme", theme))
        settings.collectionPopupTheme = std::clamp(theme, 0, 3);
    // Preserve the previous conditional override until the user chooses one
    // of the independent surface themes. New installations default to follow.
    settings.quickNavigationAppearance = {};
    settings.collectionPopupAppearance = {};
    settings.globalQuickNavigationAppearance = {};
    settings.globalCollectionPopupAppearance = {};
    settings.tooltipAppearanceOverride = {};
    settings.barPanelAppearanceOverride = {};
    settings.quickNavigationAppearance.mode = -2;
    settings.collectionPopupAppearance.mode = -2;
    JsonValue appearanceDocument;
    if (!ParseJson(text, appearanceDocument)) return false;
    settings.dockContentStorageEnabled = false;
    settings.nativeStorageWidgetsEnabled = false;
    settings.dockContentStorageDirectory.clear();
    if (const auto* value = appearanceDocument.Find("dockContentStorageDirectory"); value && value->IsString())
        settings.dockContentStorageDirectory = Utf8ToWide(value->string);
    if (const auto* value = appearanceDocument.Find("dockContentStorageEnabled"); value && value->IsBoolean())
        settings.dockContentStorageEnabled = value->boolean;
    if (const auto* value = appearanceDocument.Find("nativeStorageWidgetsEnabled"); value && value->IsBoolean())
        settings.nativeStorageWidgetsEnabled = value->boolean;
    if (!snowdesktop::dock_content_storage::ValidDirectory(settings.dockContentStorageDirectory))
    {
        settings.dockContentStorageEnabled = false;
        settings.nativeStorageWidgetsEnabled = false;
        settings.dockContentStorageDirectory.clear();
    }
    settings.gameMode = {};
    if (const auto* gameMode = appearanceDocument.Find("gameMode"); gameMode && gameMode->IsObject())
    {
        const auto boolean = [&](const char* key, bool& field) {
            if (const auto* value = gameMode->Find(key); value && value->IsBoolean())
                field = value->boolean;
        };
        const auto keyCode = [&](const char* key, UINT& field) {
            if (const auto* value = gameMode->Find(key); value && value->IsNumber() &&
                value->number >= 0 && value->number <= 254)
                field = static_cast<UINT>(value->number);
        };
        const auto paths = [&](const char* key, std::vector<std::wstring>& field) {
            if (const auto* value = gameMode->Find(key); value && value->IsArray())
                for (const auto& entry : value->array)
                    if (entry.IsString()) field.push_back(Utf8ToWide(entry.string));
        };
        auto& game = settings.gameMode;
        boolean("automatic", game.automatic);
        boolean("anyFullscreen", game.anyFullscreen);
        boolean("maskDockWidgets", game.maskDockWidgets);
        boolean("maskStatusInformation", game.maskStatusInformation);
        boolean("reclaimResources", game.reclaimResources);
        keyCode("hotkeyModifiers", game.hotkeyModifiers);
        keyCode("hotkeyVirtualKey", game.hotkeyVirtualKey);
        paths("games", game.games);
        paths("fullscreenExclusions", game.fullscreenExclusions);
        NormalizeGameModeSettings(game);
    }
    if (const auto* value = appearanceDocument.Find("quickNavigationAppearance"))
        if (!snowdesktop::DecodeSurfaceTheme(*value, settings.quickNavigationAppearance)) return false;
    if (const auto* value = appearanceDocument.Find("collectionPopupAppearance"))
        if (!snowdesktop::DecodeSurfaceTheme(*value, settings.collectionPopupAppearance)) return false;
    if (const auto* value = appearanceDocument.Find("globalQuickNavigationAppearance"))
        if (!snowdesktop::DecodeSurfaceTheme(*value, settings.globalQuickNavigationAppearance)) return false;
    if (const auto* value = appearanceDocument.Find("globalCollectionPopupAppearance"))
        if (!snowdesktop::DecodeSurfaceTheme(*value, settings.globalCollectionPopupAppearance)) return false;
    if (const auto* value = appearanceDocument.Find("tooltipAppearanceOverride"))
        if (!snowdesktop::DecodePopupAppearanceRule(*value, settings.tooltipAppearanceOverride)) return false;
    if (const auto* value = appearanceDocument.Find("barPanelAppearanceOverride"))
        if (!snowdesktop::DecodePopupAppearanceRule(*value, settings.barPanelAppearanceOverride)) return false;
    if (const auto* value = appearanceDocument.Find("statusBar"))
        if (!snowdesktop::DecodeStatusBarSettings(*value, settings.statusBar)) return false;
    if (const auto* font = appearanceDocument.Find("font"))
    {
        if (!font->IsObject()) return false;
        const auto* package = font->Find("package");
        const auto* family = font->Find("family");
        if (!package || !package->IsString() || !family || !family->IsString()) return false;
        settings.font = {package->string, family->string};
    }
    ReadStringField(text, "language", settings.language, sizeof(settings.language));
    ReadIntField(text, "animationMode", settings.animationMode);
    ReadIntField(text, "popupAnimationEffect", settings.popupAnimationEffect);
    settings.barPopupAnimationEffect = snowdesktop::animation::BarSlide;
    ReadIntField(text, "barPopupAnimationEffect", settings.barPopupAnimationEffect);
    // Legacy profiles opt in through settings. Only fresh profile initialization
    // chooses the Windows-specific value before saving the first general file.
    settings.contextMenuSubmenuEffect = snowdesktop::animation::submenu_effect::Off;
    if (const auto* effect = appearanceDocument.Find("contextMenuSubmenuEffect");
        effect && effect->IsNumber() &&
        (effect->number == snowdesktop::animation::submenu_effect::Slide ||
            effect->number == snowdesktop::animation::submenu_effect::Fade))
        settings.contextMenuSubmenuEffect = static_cast<int>(effect->number);
    settings.widgetHoverExpandEffect = snowdesktop::animation::NoEffect;
    ReadIntField(text, "widgetHoverExpandEffect", settings.widgetHoverExpandEffect);
    // Older saves may contain the former default (None). Adopt Fade on load
    // until a new-format save records the user's choice.
    settings.widgetHoverVisibilityEffect = GeneralSettings::kDefaultWidgetHoverVisibilityEffect;
    if (const auto* migrated = appearanceDocument.Find("widgetHoverVisibilityDefaultMigrated");
        migrated && migrated->IsBoolean() && migrated->boolean)
        ReadIntField(text, "widgetHoverVisibilityEffect", settings.widgetHoverVisibilityEffect);
    ReadIntField(text, "animationSpeed", settings.animationSpeed);
    settings.animationSpeedOverrides = {};
    if (const auto* overrides = appearanceDocument.Find("animationSpeedOverrides"); overrides && overrides->IsObject())
    {
        using namespace snowdesktop::animation;
        for (std::size_t i = 0; i < kSpeedOverrideNames.size(); ++i)
        {
            const auto* value = overrides->Find(kSpeedOverrideNames[i]);
            if (value && value->IsNumber() && value->number >= 0 && value->number <= 5)
            {
                const auto preset = static_cast<int>(value->number);
                if (value->number == preset)
                    settings.animationSpeedOverrides.*kSpeedOverrideMembers[i] = preset;
            }
        }
    }
    ReadIntField(text, "animationFrameLimit", settings.animationFrameLimit);
    ReadBoolField(text, "animationEnergySaver", settings.animationEnergySaver);
    ReadBoolField(text, "animationOnBattery", settings.animationOnBattery);
    if (const auto* v = appearanceDocument.Find("calendarEnabled"); v && v->IsBoolean()) settings.calendarDisplay.enabled = v->boolean;
    if (const auto* v = appearanceDocument.Find("calendarType"); v && v->IsString()) settings.calendarDisplay.calendar = v->string;
    snowdesktop::calendar::Normalize(settings.calendarDisplay);
    settings.shellExtensions = snowdesktop::shell_extensions::ReadPreferences(appearanceDocument.Find("shellExtensions"));
    NormalizeGeneralAnimationSettings(settings);
    return true;
}

bool SaveGeneralSettings(const wchar_t* path, const GeneralSettings& settings)
{
    const auto quickAppearance = snowdesktop::EncodeSurfaceTheme(settings.quickNavigationAppearance);
    const auto popupAppearance = snowdesktop::EncodeSurfaceTheme(settings.collectionPopupAppearance);
    const auto globalQuickAppearance = snowdesktop::EncodeSurfaceTheme(settings.globalQuickNavigationAppearance);
    const auto globalPopupAppearance = snowdesktop::EncodeSurfaceTheme(settings.globalCollectionPopupAppearance);
    const auto tooltipOverride = snowdesktop::EncodePopupAppearanceRule(settings.tooltipAppearanceOverride);
    const auto barPanelOverride = snowdesktop::EncodePopupAppearanceRule(settings.barPanelAppearanceOverride);
    const auto statusBar = snowdesktop::EncodeStatusBarSettings(settings.statusBar);
    if (quickAppearance.empty() || popupAppearance.empty() || globalQuickAppearance.empty() ||
        globalPopupAppearance.empty() || tooltipOverride.empty() || barPanelOverride.empty() || statusBar.empty()) return false;
    std::ostringstream file;
    auto calendar = settings.calendarDisplay;
    snowdesktop::calendar::Normalize(calendar);
    const auto quote = [](std::string_view text) {
        std::string result = "\"";
        constexpr char hex[] = "0123456789abcdef";
        for (const unsigned char c : text)
        {
            if (c == '"' || c == '\\') { result += '\\'; result += static_cast<char>(c); }
            else if (c < 0x20) { result += "\\u00"; result += hex[c >> 4]; result += hex[c & 15]; }
            else result += static_cast<char>(c);
        }
        return result + '"';
    };
    file << "{\n";
    file << "  \"dockContentStorageEnabled\": " << (settings.dockContentStorageEnabled ? "true" : "false") << ",\n";
    file << "  \"nativeStorageWidgetsEnabled\": " << (settings.nativeStorageWidgetsEnabled ? "true" : "false") << ",\n";
    file << "  \"dockContentStorageDirectory\": " << quote(WideToUtf8(settings.dockContentStorageDirectory)) << ",\n";
    file << "  \"font\": {\"package\":" << quote(settings.font.package)
         << ",\"family\":" << quote(settings.font.family) << "},\n";
    file << "  \"statusBar\": " << statusBar << ",\n";
    const auto writePaths = [&](const std::vector<std::wstring>& paths) {
        file << '[';
        const char* separator = "";
        for (const auto& path : paths)
        {
            file << separator << quote(WideToUtf8(path));
            separator = ",";
        }
        file << ']';
    };
    const auto& game = settings.gameMode;
    file << "  \"gameMode\": {\"hotkeyModifiers\":" << game.hotkeyModifiers
         << ",\"hotkeyVirtualKey\":" << game.hotkeyVirtualKey
         << ",\"automatic\":" << (game.automatic ? "true" : "false")
         << ",\"anyFullscreen\":" << (game.anyFullscreen ? "true" : "false")
         << ",\"maskDockWidgets\":" << (game.maskDockWidgets ? "true" : "false")
         << ",\"maskStatusInformation\":" << (game.maskStatusInformation ? "true" : "false")
         << ",\"reclaimResources\":" << (game.reclaimResources ? "true" : "false")
         << ",\"games\":";
    writePaths(game.games);
    file << ",\"fullscreenExclusions\":";
    writePaths(game.fullscreenExclusions);
    file << "},\n";
    file << "  \"shellExtensions\": " << snowdesktop::shell_extensions::WritePreferences(settings.shellExtensions) << ",\n";
    file << "  \"contextMenuExpandQuickActions\": "
         << (settings.contextMenuExpandQuickActions ? "true" : "false") << ",\n";
    file << "  \"contextMenuHidePageManagement\": "
         << (settings.contextMenuHidePageManagement ? "true" : "false") << ",\n";
    file << "  \"contextMenuHideMoreManagement\": "
         << (settings.contextMenuHideMoreManagement ? "true" : "false") << ",\n";
    file << "  \"calendarEnabled\": " << (calendar.enabled ? "true" : "false") << ",\n";
    file << "  \"calendarType\": \"" << calendar.calendar << "\",\n";
    file << "  \"quickNavigationAppearance\": " << quickAppearance << ",\n";
    file << "  \"collectionPopupAppearance\": " << popupAppearance << ",\n";
    file << "  \"globalQuickNavigationAppearance\": " << globalQuickAppearance << ",\n";
    file << "  \"globalCollectionPopupAppearance\": " << globalPopupAppearance << ",\n";
    file << "  \"tooltipAppearanceOverride\": " << tooltipOverride << ",\n";
    file << "  \"barPanelAppearanceOverride\": " << barPanelOverride << ",\n";
    file << "  \"animationMode\": " << snowdesktop::animation::NormalizeMode(settings.animationMode) << ",\n";
    file << "  \"popupAnimationEffect\": " << snowdesktop::animation::NormalizePopupEffect(settings.popupAnimationEffect) << ",\n";
    file << "  \"barPopupAnimationEffect\": " << snowdesktop::animation::NormalizeBarPopupEffect(settings.barPopupAnimationEffect) << ",\n";
    file << "  \"contextMenuSubmenuEffect\": "
         << snowdesktop::animation::NormalizeSubmenuEffect(settings.contextMenuSubmenuEffect) << ",\n";
    file << "  \"widgetHoverExpandEffect\": " << snowdesktop::animation::NormalizeWidgetHoverEffect(settings.widgetHoverExpandEffect) << ",\n";
    file << "  \"widgetHoverVisibilityEffect\": " << snowdesktop::animation::NormalizeWidgetHoverEffect(settings.widgetHoverVisibilityEffect) << ",\n";
    file << "  \"widgetHoverVisibilityDefaultMigrated\": true,\n";
    file << "  \"animationSpeed\": " << snowdesktop::animation::NormalizeSpeed(settings.animationSpeed) << ",\n";
    file << "  \"animationSpeedOverrides\": {";
    for (std::size_t i = 0; i < snowdesktop::animation::kSpeedOverrideNames.size(); ++i)
    {
        using namespace snowdesktop::animation;
        if (i != 0) file << ", ";
        file << '"' << kSpeedOverrideNames[i] << "\": "
             << NormalizeSpeedOverride(settings.animationSpeedOverrides.*kSpeedOverrideMembers[i]);
    }
    file << "},\n";
    file << "  \"animationFrameLimit\": " << snowdesktop::animation::NormalizeFrameLimit(settings.animationFrameLimit) << ",\n";
    file << "  \"animationEnergySaver\": " << (settings.animationEnergySaver ? "true" : "false") << ",\n";
    file << "  \"animationOnBattery\": " << (settings.animationOnBattery ? "true" : "false") << ",\n";
    file << "  \"softwareDesktopEnabled\": "
         << (settings.softwareDesktopEnabled ? "true" : "false") << ",\n";
    file << "  \"nativeDesktopArrangeByRows\": "
         << (settings.nativeDesktopArrangeByRows ? "true" : "false") << ",\n";
    file << "  \"nativeDesktopArrangeSplitRows\": "
         << (settings.nativeDesktopArrangeSplitRows ? "true" : "false") << ",\n";
    file << "  \"nativeDesktopArrangeStartNewLine\": "
         << (settings.nativeDesktopArrangeStartNewLine ? "true" : "false") << ",\n";
    file << "  \"forceRestartHotkeyEnabled\": "
         << (settings.forceRestartHotkeyEnabled ? "true" : "false") << ",\n";
    file << "  \"forceRestartHotkeyModifiers\": "
         << settings.forceRestartHotkeyModifiers << ",\n";
    file << "  \"forceRestartHotkeyVirtualKey\": "
         << settings.forceRestartHotkeyVirtualKey << ",\n";
    file << "  \"touchSimulationEnabled\": "
         << (settings.touchSimulationEnabled ? "true" : "false") << ",\n";
    file << "  \"touchSimulationModifiers\": " << settings.touchSimulationModifiers << ",\n";
    file << "  \"touchSimulationKey\": " << settings.touchSimulationKey << ",\n";
    file << "  \"softwareDesktopHotkeyEnabled\": "
         << (settings.softwareDesktopHotkeyEnabled ? "true" : "false") << ",\n";
    file << "  \"softwareDesktopHotkeyModifiers\": "
         << settings.softwareDesktopHotkeyModifiers << ",\n";
    file << "  \"softwareDesktopHotkeyVirtualKey\": "
         << settings.softwareDesktopHotkeyVirtualKey << ",\n";
    file << "  \"demoModeEnabled\": "
         << (settings.demoModeEnabled ? "true" : "false") << ",\n";
    file << "  \"doubleClickHideDesktop\": " << (settings.doubleClickHideDesktop ? "true" : "false") << ",\n";
    file << "  \"showDesktopOnWallpaperClick\": " << (settings.showDesktopOnWallpaperClick ? "true" : "false") << ",\n";
    file << "  \"nativeWindowSlideAnimationEnabled\": " << (settings.nativeWindowSlideAnimationEnabled ? "true" : "false") << ",\n";
    file << "  \"desktopIdleHideEnabled\": " << (settings.desktopIdleHideEnabled ? "true" : "false") << ",\n";
    file << "  \"desktopIdleHideDelaySeconds\": " << snowdesktop::desktop_idle_hide::NormalizeDelay(settings.desktopIdleHideDelaySeconds) << ",\n";
    file << "  \"desktopIdleHideAutoRestore\": " << (settings.desktopIdleHideAutoRestore ? "true" : "false") << ",\n";
    file << "  \"desktopIdleHidePauseWithWindows\": " << (settings.desktopIdleHidePauseWithWindows ? "true" : "false") << ",\n";
    file << "  \"screenTimeEnabled\": " << (settings.screenTimeEnabled ? "true" : "false") << ",\n";
    file << "  \"desktopPassthroughHotkeyEnabled\": "
         << (settings.desktopPassthroughHotkeyEnabled ? "true" : "false")
         << ",\n";
    file << "  \"desktopPassthroughHotkeyModifiers\": "
         << settings.desktopPassthroughHotkeyModifiers << ",\n";
    file << "  \"desktopPassthroughHotkeyVirtualKey\": "
         << settings.desktopPassthroughHotkeyVirtualKey << ",\n";
    file << "  \"desktopPassthroughHoldAltEnabled\": "
         << (settings.desktopPassthroughHoldAltEnabled ? "true" : "false") << ",\n";
    file << "  \"pageNavigationKeyboardEnabled\": "
         << (settings.pageNavigationKeyboardEnabled ? "true" : "false")
         << ",\n";
    file << "  \"pageNavigationPreviousModifiers\": "
         << settings.pageNavigationPreviousModifiers << ",\n";
    file << "  \"pageNavigationPreviousVirtualKey\": "
         << settings.pageNavigationPreviousVirtualKey << ",\n";
    file << "  \"pageNavigationNextModifiers\": "
         << settings.pageNavigationNextModifiers << ",\n";
    file << "  \"pageNavigationNextVirtualKey\": "
         << settings.pageNavigationNextVirtualKey << ",\n";
    file << "  \"gridPreviewHotkeyEnabled\": "
         << (settings.gridPreviewHotkeyEnabled ? "true" : "false") << ",\n";
    file << "  \"gridPreviewHotkeyModifiers\": "
         << settings.gridPreviewHotkeyModifiers << ",\n";
    file << "  \"gridPreviewHotkeyVirtualKey\": "
         << settings.gridPreviewHotkeyVirtualKey << ",\n";
    file << "  \"quickNavTheme\": " << settings.quickNavTheme << ",\n";
    file << "  \"tooltipFontSize\": " << snowdesktop::NormalizeTooltipFontSize(settings.tooltipFontSize) << ",\n";
    file << "  \"collectionPopupTheme\": "
         << settings.collectionPopupTheme << ",\n";
    const auto& retention = settings.diagnosticRetention;
    file << "  \"dumpCleanupEnabled\": " << (retention.automatic ? "true" : "false") << ",\n";
    file << "  \"dumpCount\": " << retention.dumpCount << ",\n";
    file << "  \"dumpMiB\": " << retention.dumpMiB << ",\n";
    file << "  \"dumpDays\": " << retention.dumpDays << ",\n";
    file << "  \"logMiB\": " << static_cast<unsigned>(retention.logMiB) << ",\n";
    file << "  \"diagnosticLogModules\": "
         << snowdesktop::diagnostics::NormalizeLogModules(settings.diagnosticLogModules) << ",\n";
    file << "  \"agentOperationsEnabled\": " << (settings.agentOperationsEnabled ? "true" : "false") << ",\n";
    file << "  \"showAgentInputBorder\": " << (settings.showAgentInputBorder ? "true" : "false") << ",\n";
    file << "  \"steamShowRunningStatus\": " << (settings.steamShowRunningStatus ? "true" : "false") << ",\n";
    file << "  \"steamRoomVisible\": " << (settings.steamRoomVisible ? "true" : "false") << ",\n";
    for (std::size_t i = 0; i < snowdesktop::runtime_modules::kCount; ++i)
        file << "  \"moduleAllowed_" << snowdesktop::runtime_modules::kKeys[i] << "\": "
             << (settings.runtimeModules.allowed[i] ? "true" : "false") << ",\n";
    file << "  \"language\": \"" << settings.language << "\"\n";
    file << "}\n";
    return snowdesktop::atomic_file::WriteAll(path, file.str());
}
