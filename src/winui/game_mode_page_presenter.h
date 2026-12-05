#pragma once

#include "dock_page_actions.h"
#include "general_page_actions.h"
#include <winrt/Microsoft.UI.Xaml.h>
#include <memory>

namespace snowdesktop::winui
{
class GameModePagePresenter final
{
public:
    using Localize = std::function<std::wstring(std::string_view)>;
    GameModePagePresenter(Localize localize, const winrt::Microsoft::UI::Xaml::Style& cardStyle);
    ~GameModePagePresenter();
    void SetActions(const DockPageActions& dock, const GeneralPageActions& general);
    void ApplySnapshot(const SettingsSnapshot& snapshot);
    void SetActive(bool active);
    void RefreshText();
    bool IsHotkeyCaptureActive() const noexcept;
    void CaptureRegisteredHotkey(UINT modifiers, UINT virtualKey);
    winrt::Microsoft::UI::Xaml::UIElement Content() const;
    winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget(std::string_view id) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
