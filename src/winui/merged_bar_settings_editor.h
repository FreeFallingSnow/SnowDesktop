#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>
#include "dock_page_actions.h"
#include "settings_focus_feedback.h"
#include <winrt/Microsoft.UI.Xaml.h>
#include <memory>
#include "settings_presenter_controls.h"
#include "settings/bar_settings_rules.h"
#include "settings/settings_snapshot.h"

namespace snowdesktop::winui
{
// Both pages edit the same layout settings. Only settled input crosses
// into AppBar placement, so dragging cannot create a work-area feedback loop.
class MergedBarSettingsEditor
{
    using Localize = std::function<std::wstring(std::string_view)>;
    using Row = presenter_controls::SettingRow;
    Localize localize_;
    DockPageActions actions_;
    Row row_, widthRow_;
    winrt::Microsoft::UI::Xaml::Controls::Slider slider_;
    winrt::Microsoft::UI::Xaml::Controls::NumberBox number_, widthNumber_;
    winrt::Microsoft::UI::Xaml::Controls::Button reset_, widthReset_;
    winrt::Microsoft::UI::Xaml::DispatcherTimer timer_;
    winrt::event_token sliderToken_{}, numberToken_{}, resetToken_{}, timerToken_{};
    winrt::event_token widthNumberToken_{}, widthResetToken_{};
    std::uint64_t generation_ = 0;
    bool syncing_ = false, dirty_ = false, widthDirty_ = false, closed_ = false;
    int value_ = 48;
    int width_ = kMergedCenterDefaultWidthScalePercent;
public:
    explicit MergedBarSettingsEditor(Localize localize) : localize_(std::move(localize))
    {
        namespace x = winrt::Microsoft::UI::Xaml;
        namespace c = x::Controls;
        c::Grid grid; grid.ColumnSpacing(8);
        for (int i = 0; i < 3; ++i)
        { c::ColumnDefinition column; column.Width(i == 0 ? x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star) : x::GridLengthHelper::Auto()); grid.ColumnDefinitions().Append(column); }
        slider_.Minimum(32); slider_.Maximum(96); slider_.StepFrequency(1);
        number_.Minimum(32); number_.Maximum(96); number_.Width(90);
        number_.SpinButtonPlacementMode(c::NumberBoxSpinButtonPlacementMode::Compact);
        c::Grid::SetColumn(number_, 1); c::Grid::SetColumn(reset_, 2);
        grid.Children().Append(slider_); grid.Children().Append(number_); grid.Children().Append(reset_);
        row_.Initialize(grid);
        c::StackPanel widthControls;
        widthControls.Orientation(c::Orientation::Horizontal);
        widthControls.Spacing(8);
        widthNumber_.Minimum(kMergedCenterMinimumWidthScalePercent);
        widthNumber_.Maximum(kMergedCenterMaximumWidthScalePercent);
        widthNumber_.Width(90);
        widthNumber_.SpinButtonPlacementMode(c::NumberBoxSpinButtonPlacementMode::Compact);
        widthControls.Children().Append(widthNumber_);
        widthControls.Children().Append(widthReset_);
        widthRow_.Initialize(widthControls);
        widthRow_.SetControlAlignment(x::HorizontalAlignment::Right);
        widthReset_.IsEnabled(false);
        timer_.Interval(std::chrono::milliseconds(300));
        sliderToken_ = slider_.ValueChanged([this](const auto&, const auto&) { Change(slider_.Value()); });
        numberToken_ = number_.ValueChanged([this](const auto&, const auto&) { Change(number_.Value()); });
        resetToken_ = reset_.Click([this](const auto&, const auto&) { Change(48); Flush(); });
        widthNumberToken_ = widthNumber_.ValueChanged([this](const auto&, const auto&) {
            const double value = widthNumber_.Value();
            if (std::isfinite(value))
                ChangeWidth(static_cast<int>(presenter_controls::QuantizeNumericValue(value,
                    kMergedCenterMinimumWidthScalePercent, kMergedCenterMaximumWidthScalePercent, 1)));
            else if (std::isnan(value))
                ChangeWidth(kMergedCenterDefaultWidthScalePercent);
        });
        widthResetToken_ = widthReset_.Click([this](const auto&, const auto&) {
            ChangeWidth(kMergedCenterDefaultWidthScalePercent);
            Flush();
        });
        timerToken_ = timer_.Tick([this](const auto&, const auto&) { Flush(); });
        RefreshLocalizedText();
    }
    ~MergedBarSettingsEditor() { Close(); }
    auto HeightContent() const { return row_.root; }
    auto WidthContent() const { return widthRow_.root; }
    auto HeightFocusTarget() const { return slider_; }
    auto WidthFocusTarget() const { return widthNumber_; }
    void SetActions(DockPageActions actions) { actions_ = std::move(actions); }
    void RefreshLocalizedText()
    {
        row_.SetText(localize_("settings.bars.height"), localize_("settings.bars.height.description"));
        presenter_controls::ConfigureRestoreDefaultButton(reset_,
            localize_("settings.bars.resetHeight") + L" · " + std::wstring(row_.label.Text()));
        widthRow_.SetText(localize_("settings.bars.centerWidth"), localize_("settings.bars.centerWidth.description"));
        presenter_controls::ConfigureRestoreDefaultButton(widthReset_,
            localize_("settings.bars.resetHeight") + L" · " + std::wstring(widthRow_.label.Text()));
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(slider_, row_.label.Text());
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(number_, row_.label.Text());
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(widthNumber_, widthRow_.label.Text());
    }
    void Update(const SettingsSnapshot& snapshot)
    {
        if (closed_) return;
        if (generation_ != snapshot.generation) { timer_.Stop(); dirty_ = widthDirty_ = false; }
        generation_ = snapshot.generation;
        const auto state = ResolveBarSettingsAvailability(snapshot.values.general.dockEnabled,
            snapshot.values.dock, snapshot.values.general.statusBar, GetSystemMetrics(SM_CMONITORS));
        const auto visibility = state.anyMerged ? winrt::Microsoft::UI::Xaml::Visibility::Visible :
            winrt::Microsoft::UI::Xaml::Visibility::Collapsed;
        row_.root.Visibility(visibility);
        widthRow_.root.Visibility(visibility);
        if (!state.anyMerged) { timer_.Stop(); dirty_ = widthDirty_ = false; }
        if (!dirty_) SetValue(std::clamp(snapshot.values.dock.mergedBarHeight, 32, 96), true);
        if (!widthDirty_) SetWidth(snapshot.values.dock.mergedCenterWidthScalePercent, true);
    }
    void Flush()
    {
        timer_.Stop();
        if ((!dirty_ && !widthDirty_) || closed_ || !generation_ || !actions_.updateDock) return;
        const bool updateHeight = std::exchange(dirty_, false);
        const bool updateWidth = std::exchange(widthDirty_, false);
        actions_.updateDock(generation_, SettingsUpdateMode::PreviewAndCommit,
            [updateHeight, updateWidth, height = value_, width = width_](DockSettings& dock) {
                if (updateHeight) dock.mergedBarHeight = height;
                if (updateWidth) dock.mergedCenterWidthScalePercent = width;
            });
    }
    void Close() noexcept
    {
        if (closed_) return;
        closed_ = true;
        try { timer_.Stop(); timer_.Tick(timerToken_); slider_.ValueChanged(sliderToken_);
            number_.ValueChanged(numberToken_); reset_.Click(resetToken_);
            widthNumber_.ValueChanged(widthNumberToken_); widthReset_.Click(widthResetToken_); } catch (...) {}
    }
private:
    void SetValue(int value, bool fromSnapshot = false)
    {
        syncing_ = true; value_ = value; slider_.Value(value);
        if (fromSnapshot) presenter_controls::SyncNumberBoxValue(number_, value);
        else presenter_controls::SetNumberBoxValue(number_, value);
        reset_.IsEnabled(value != 48); syncing_ = false;
    }
    void Change(double value)
    {
        if (syncing_ || closed_ || !std::isfinite(value)) return;
        const int next = static_cast<int>(std::clamp(std::round(value), 32., 96.));
        if (next == value_) return;
        SetValue(next); dirty_ = true; timer_.Stop(); timer_.Start();
    }
    void SetWidth(int width, bool fromSnapshot = false)
    {
        syncing_ = true;
        width_ = width;
        if (fromSnapshot) presenter_controls::SyncNumberBoxValue(widthNumber_, width);
        else presenter_controls::SetNumberBoxValue(widthNumber_, width);
        widthReset_.IsEnabled(width != kMergedCenterDefaultWidthScalePercent);
        syncing_ = false;
    }
    void ChangeWidth(int width)
    {
        if (syncing_ || closed_) return;
        const bool changed = width != width_;
        SetWidth(width);
        if (!changed) return;
        widthDirty_ = true;
        timer_.Stop();
        timer_.Start();
    }
};
}
