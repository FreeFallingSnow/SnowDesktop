#pragma once

#include "dock/dock_layout_settings.h"
#include "settings_presenter_controls.h"

#include <array>
#include <functional>
#include <string_view>

namespace snowdesktop::winui
{

// Keeps the same setting row, tab order and accessible names on all bar pages.
class BarMonitorVisibilityEditor
{
public:
    presenter_controls::SettingRow row;

    void Initialize(std::function<void(int)> edit)
    {
        presenter_controls::muxc::StackPanel panel;
        panel.Orientation(presenter_controls::muxc::Orientation::Horizontal);
        panel.Spacing(14);
        panel.HorizontalAlignment(presenter_controls::mux::HorizontalAlignment::Right);
        row.Initialize(panel, 400);
        row.SetControlAlignment(presenter_controls::mux::HorizontalAlignment::Right);
        for (std::size_t index = 0; index < checks_.size(); ++index)
        {
            auto& check = checks_[index];
            check.MinWidth(0);
            panel.Children().Append(check);
            tokens_[index] = check.Click([this, index, edit](const auto&, const auto&) {
                const int selected = selection_ ^ BarMonitorRoleBit(static_cast<BarMonitorRole>(index));
                // A canceled confirmation or rejected edit leaves the published value visible.
                SetSelection(selection_);
                edit(selected);
            });
        }
    }

    void SetSelection(int selection)
    {
        selection_ = selection;
        for (std::size_t index = 0; index < checks_.size(); ++index)
            checks_[index].IsChecked((selection & BarMonitorRoleBit(static_cast<BarMonitorRole>(index))) != 0);
    }

    void RefreshLocalizedText(const std::function<std::wstring(std::string_view)>& localize)
    {
        if (!localize) return;
        row.SetText(localize("settings.dock.monitor"));
        for (std::size_t index = 0; index < checks_.size(); ++index)
            checks_[index].Content(winrt::box_value(localize(kBarMonitorRoleLabels[index])));
    }

    presenter_controls::mux::FrameworkElement FocusTarget(BarMonitorRole role = BarMonitorRole::First) const
    {
        return checks_[static_cast<std::size_t>(role)];
    }

    void Close() noexcept
    {
        for (std::size_t index = 0; index < checks_.size(); ++index)
            checks_[index].Click(tokens_[index]);
    }

private:
    std::array<presenter_controls::muxc::CheckBox, std::size(kBarMonitorRoleLabels)> checks_;
    std::array<winrt::event_token, std::size(kBarMonitorRoleLabels)> tokens_{};
    int selection_ = 0;
};

} // namespace snowdesktop::winui
