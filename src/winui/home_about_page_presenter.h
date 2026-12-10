#pragma once

#include "home_about_page_actions.h"
#include "settings/home_about_status.h"
#include "settings/settings_route.h"
#include "home_about_page_model.h"

#include <winrt/Microsoft.UI.Xaml.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace snowdesktop::winui
{

/**
 * Cached native WinUI presentation for the About, Debug and Detailed Logs routes.
 *
 * The presenter performs no file, network or shell work. The shell host owns the save dialog and file export, and returns the result to the presenter.
 */
class HomeAboutPagePresenter final
{
public:
    using LocalizeCallback =
        std::function<std::wstring(std::string_view key)>;

    HomeAboutPagePresenter(
        LocalizeCallback localize,
        const winrt::Microsoft::UI::Xaml::Style& cardStyle,
        const winrt::Microsoft::UI::Xaml::Style& navigationCardStyle);
    ~HomeAboutPagePresenter();

    HomeAboutPagePresenter(const HomeAboutPagePresenter&) = delete;
    HomeAboutPagePresenter& operator=(
        const HomeAboutPagePresenter&) = delete;

    void SetActions(HomeAboutPageActions actions);

    [[nodiscard]] winrt::Microsoft::UI::Xaml::UIElement
        AboutContent() const noexcept;
    [[nodiscard]] winrt::Microsoft::UI::Xaml::UIElement
        DebugContent() const noexcept;
    [[nodiscard]] winrt::Microsoft::UI::Xaml::UIElement
        DiagnosticLogsContent() const noexcept;

    void ApplySnapshot(const SettingsSnapshot& snapshot);
    /** Returns false for a stale generation or non-newer status patch. */
    [[nodiscard]] bool ApplyStatusPatch(
        const settings::HomeAboutStatusPatch& patch);
    void RefreshLocalizedText();

    void Activate(SettingsPage page) noexcept;
    void Deactivate() noexcept;
    [[nodiscard]] winrt::Microsoft::UI::Xaml::FrameworkElement
        FocusTarget(
            SettingsPage page,
            std::string_view focusId) const noexcept;
    [[nodiscard]] bool IsHotkeyCaptureActive() const noexcept;
    void CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey);
    void Close() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace snowdesktop::winui
