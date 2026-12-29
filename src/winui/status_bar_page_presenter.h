#pragma once
#include "dock_page_actions.h"
#include "settings_focus_feedback.h"
#include <winrt/Microsoft.UI.Xaml.h>
#include <memory>

namespace snowdesktop::winui
{
class StatusBarReadoutPage
{
public:
    StatusBarReadoutPage(std::string_view key, std::function<std::wstring(std::string_view)> localize,
        const winrt::Microsoft::UI::Xaml::Style& style, DockPageActions actions);
    ~StatusBarReadoutPage();
    winrt::Microsoft::UI::Xaml::UIElement Content() const;
    void ApplySnapshot(const SettingsSnapshot&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class StatusBarPagePresenter
{
public:
    StatusBarPagePresenter(std::function<std::wstring(std::string_view)> localize,
        const winrt::Microsoft::UI::Xaml::Style& cardStyle,
        std::function<void(SettingsRoute)> navigate = {});
    ~StatusBarPagePresenter();
    void SetActions(DockPageActions actions);
    winrt::Microsoft::UI::Xaml::UIElement Content() const;
    // Mount the same default theme and collapsed scenario rules on the
    // centralized page; merged-bar guidance stays within the default theme row.
    winrt::Microsoft::UI::Xaml::UIElement AppearanceContent() const;
    void ApplySnapshot(const SettingsSnapshot& snapshot);
    void RefreshLocalizedText();
    void Activate(std::string_view focusId = {});
    void Deactivate();
    void Close();
    void RegisterFocusTargets(const std::function<void(std::string,
        const winrt::Microsoft::UI::Xaml::FrameworkElement&)>& registerTarget) const;
    [[nodiscard]] winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget(
        std::string_view focusId, SettingsFocusPrerequisite* prerequisite = nullptr) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
