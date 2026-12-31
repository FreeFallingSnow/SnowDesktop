#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace snowdesktop
{

/** Stable destinations understood by every settings presentation backend. */
enum class SettingsPage : std::uint8_t
{
    Home,
    General,
    Personalization,
    Desktop,
    // Retained as a compatibility input. New routes use Dock or Taskbar.
    DockAndTaskbar,
    Widgets,
    WidgetSettings,
    BackupAndData,
    About,
    DeveloperTools,
    Debug,
    // Appended to preserve the numeric values of existing destinations.
    Dock,
    Taskbar,
    DesktopCategories,
    // Appearance leaf destinations. Keep compatibility and existing page
    // values stable by appending every new destination here.
    AppearanceTheme,
    AppearanceWidgets,
    AppearanceDesktopIcons,
    AppearanceIconBeautification,
    // Desktop page ordering and per-page grid settings.
    DesktopPages,
    AnimationPerformance,
    LargeIcon,
    Calendar,
    ContextMenu,
    StatusBar,
    DesktopStyle,
    WidgetBehavior,
    QuickNavigation,
    ThemeManager,
    IconLibrary,
    RuntimeModules,
    AgentOperations,
    ScreenTime,
    GameMode,
    DiagnosticLogs,
    DesktopContentStorage,
};

/**
 * A backend-neutral settings destination.
 *
 * focusId is an internal, stable setting-card identifier.  It lets search
 * results navigate to and focus a setting without encoding control pointers
 * or XAML names in application code.
 */
struct SettingsRoute
{
    SettingsPage page = SettingsPage::General;
    std::wstring widgetInstanceId;
    std::string focusId;
    std::wstring itemKey;
    // Session-only return destination for settings opened from the usage guide.
    std::string guideTopic;
    // Session-only origin of a projected card. Empty keeps automatic routing.
    std::string widgetSurface;

    [[nodiscard]] static SettingsRoute ForPage(
        SettingsPage page,
        std::string focusId = {});
    [[nodiscard]] static SettingsRoute ForWidget(
        std::wstring instanceId,
        std::string focusId = {}, std::string surface = {});

    [[nodiscard]] bool IsValid() const noexcept;

    friend bool operator==(
        const SettingsRoute&,
        const SettingsRoute&) = default;
};

/** Converts legacy compatibility destinations to their canonical pages. */
[[nodiscard]] SettingsRoute CanonicalizeSettingsRoute(SettingsRoute route);

/** Stable, non-localized key suitable for diagnostics and navigation state. */
[[nodiscard]] std::string_view SettingsPageKey(SettingsPage page) noexcept;

} // namespace snowdesktop
