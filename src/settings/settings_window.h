#pragma once

#include "home_about_status.h"
#include "settings_route.h"
#include "winui/settings_window_host_options.h"

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace snowdesktop
{
class SettingsController;
namespace widget_runtime
{
class WidgetSettingsService;
}
}

class WidgetEngine;

/**
 * Application-side facade for the on-demand settings UI process.
 *
 * All public entry points resolve to Open(SettingsRoute). This class owns no
 * configuration state, XAML runtime, graphics device or render loop. Closing
 * settings acknowledges host-owned commits and exits the UI process.
 */
class SettingsWindow final
{
public:
    SettingsWindow();
    ~SettingsWindow();

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;
    SettingsWindow(SettingsWindow&&) = delete;
    SettingsWindow& operator=(SettingsWindow&&) = delete;

    [[nodiscard]] bool Init(
        HINSTANCE instance,
        snowdesktop::SettingsController& controller,
        snowdesktop::widget_runtime::WidgetSettingsService*
            widgetSettingsService,
        snowdesktop::winui::SettingsWindowHostOptions options = {});
    void Shutdown() noexcept;

    using OpenCompleted = std::function<void(bool)>;
    /** Queue initialization/navigation without waiting for the child UI.
     * True means accepted; completion reports actual visibility on the STA. */
    [[nodiscard]] bool Open(const snowdesktop::SettingsRoute& route,
        OpenCompleted completed = {}, bool activate = true);
    [[nodiscard]] bool Show();
    [[nodiscard]] bool ShowDockSettings();
    [[nodiscard]] bool ShowAppearanceSettings();

    void ShowWidgetEditor(
        std::size_t widgetIndex,
        const wchar_t* widgetId,
        const wchar_t* widgetName,
        const wchar_t* scriptPath);
    /** Persist active page/controller edits without hiding the window. */
    [[nodiscard]] bool FlushPendingChanges();
    /** End desktop guidance without closing a settings window the user restored. */
    void CloseIfMinimized();

    void SetWidgetSettingsService(
        snowdesktop::widget_runtime::WidgetSettingsService* service) noexcept;
    void SetWidgetEngine(WidgetEngine* engine);
    void SetWidgetSettingsRecovery(
        std::function<std::optional<snowdesktop::winui::WidgetSettingsRuntimeStatus>(std::wstring_view)> readStatus,
        std::function<bool(std::wstring_view, snowdesktop::widget_runtime::WidgetHostAction)> recover);
    void RefreshWidgetsPage();
    void RefreshGeneralRuntimeState();
    [[nodiscard]] bool PrepareLanguageChange();
    void ApplyLanguageChange(bool widgetRuntimeReloaded);
    [[nodiscard]] bool PublishHomeAboutStatus(
        snowdesktop::settings::HomeAboutStatusPatch patch);

    [[nodiscard]] bool PreTranslateMessage(MSG* message) noexcept;
    [[nodiscard]] bool ProcessTabNavigation(MSG* message) noexcept;
    [[nodiscard]] bool IsVisible() const noexcept;
    /** Return the application-level settings HWND when its lazy host exists. */
    [[nodiscard]] HWND Window() const noexcept;
    [[nodiscard]] bool IsHotkeyCaptureActive() const noexcept;
    void CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey);

    [[nodiscard]] const std::wstring& LastError() const noexcept;
    /** Borrow the application-owned service callbacks; no XAML state is exposed. */
    [[nodiscard]] const snowdesktop::winui::SettingsWindowHostOptions& HostOptions() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
