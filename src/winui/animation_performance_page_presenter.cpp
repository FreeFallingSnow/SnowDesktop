#include "pch.h"
#include <algorithm>
#include "settings/settings_snapshot.h"
#include "animation_performance_page_presenter.h"
#include "settings_presenter_controls.h"
#include "settings/animation_preferences.h"
#include "common/l10n.h"

#include <array>
#include <chrono>
#include <cmath>
#include <utility>
#include <vector>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
using presenter_controls::SettingRow;

namespace
{
constexpr double kDefaultHoverScalePercent = 128.0;
constexpr std::array kSpeedOverrideText{
    std::pair{L10N_KEY("settings.animation.speed.popup"),
        L10N_KEY("settings.animation.speed.popup.description")},
    std::pair{L10N_KEY("settings.animation.speed.windowTransition"),
        L10N_KEY("settings.animation.speed.windowTransition.description")},
    std::pair{L10N_KEY("settings.animation.speed.contextMenu"),
        L10N_KEY("settings.animation.speed.contextMenu.description")},
};
static_assert(kSpeedOverrideText.size() == animation::kSpeedOverrideMembers.size());

struct Card
{
    muxc::Border root{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::TextBlock title{nullptr};
    void Initialize(const mux::Style& style, const muxc::StackPanel& parent, bool showHeading = true)
    {
        root = muxc::Border{};
        content = muxc::StackPanel{};
        content.Spacing(2);
        if (showHeading)
            title = muxc::TextBlock{};
        presenter_controls::InitializeSettingsGroup(root, title, content, style);
        parent.Children().Append(root);
    }
};

struct Choice
{
    SettingRow row;
    muxc::ComboBox combo{nullptr};
    muxc::Button reset{nullptr};
    std::string key;
    std::string focusId;
    std::vector<std::string> options;
    int defaultIndex = 0;
};

struct Switch
{
    SettingRow row;
    muxc::ToggleSwitch toggle{nullptr};
    muxc::Button reset{nullptr};
    std::string key;
    bool GeneralSettings::* member = nullptr;
    bool defaultValue = false;
};

muxc::Grid EditorWithReset(const mux::UIElement& editor, muxc::Button& reset)
{
    muxc::Grid grid{};
    grid.ColumnSpacing(8);
    muxc::ColumnDefinition main{};
    main.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
    muxc::ColumnDefinition trailing{};
    trailing.Width(mux::GridLengthHelper::Auto());
    grid.ColumnDefinitions().Append(main);
    grid.ColumnDefinitions().Append(trailing);
    grid.Children().Append(editor);
    reset = muxc::Button{};
    reset.IsEnabled(false);
    muxc::Grid::SetColumn(reset, 1);
    grid.Children().Append(reset);
    return grid;
}

}

struct AnimationPerformancePagePresenter::Impl
{
    Impl(LocalizeCallback callback, const mux::Style& style,
        const mux::Style& navigationStyle, NavigateCallback navigate)
        : localize(std::move(callback))
    {
        (void)navigationStyle;
        (void)navigate;
        root = muxc::StackPanel{};
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        modeCard.Initialize(style, root, false);
        speedCard.Initialize(style, root);
        desktopCard.Initialize(style, root);
        widgetCard.Initialize(style, root);
        dockCard.content = muxc::StackPanel{};
        dockCard.content.Spacing(2);
        dockRoot.Children().Append(dockCard.content);
        dockOverview.Initialize(style, root);
        dockOverview.content.Children().Append(dockHost);
        performanceCard.Initialize(style, root);
        AddChoice(mode, modeCard, "mode", "animation.mode", animation::DefaultMode,
            {L10N_KEY("settings.animation.option.followSystem"),
             L10N_KEY("settings.animation.option.alwaysOn"),
             L10N_KEY("settings.animation.option.off")});
        AddChoice(popup, desktopCard, "popup", "animation.popup", 2,
            {L10N_KEY("settings.animation.option.off"),
             L10N_KEY("settings.animation.option.fade"),
             L10N_KEY("settings.animation.option.scale")});
        AddChoice(barPopup, desktopCard, "barPopup", "animation.barPopup", animation::BarSlide,
            {L10N_KEY("settings.animation.option.off"),
             L10N_KEY("settings.animation.option.fade"),
             L10N_KEY("settings.animation.option.scale"),
             L10N_KEY("settings.animation.barPopup.slide")});
        AddChoice(submenuEntrance, desktopCard, "submenuEntrance", "animation.submenuEntrance",
            animation::DefaultSubmenuEffectForCurrentWindows(),
            {L10N_KEY("settings.animation.option.off"),
             L10N_KEY("settings.animation.submenuEntrance.slide"),
             L10N_KEY("settings.animation.submenuEntrance.fade")});
        HookGeneral(submenuEntrance, &GeneralSettings::contextMenuSubmenuEffect);
        AddChoice(widgetHoverExpand, widgetCard, "widgetHoverExpand", "animation.widgetHoverExpand",
            animation::NoEffect, {L10N_KEY("settings.animation.option.none"),
                L10N_KEY("settings.animation.option.roll")});
        AddChoice(widgetHoverVisibility, widgetCard, "widgetHoverVisibility", "animation.widgetHoverVisibility",
            GeneralSettings::kDefaultWidgetHoverVisibilityEffect, {L10N_KEY("settings.animation.option.none"),
                L10N_KEY("settings.animation.option.fade")});
        InitializeChoice(speed, speedCard.content, L10N_KEY("settings.animation.speed.global"), "animation.speed", 1,
                  {L10N_KEY("settings.animation.option.fast"), L10N_KEY("settings.animation.option.standard"),
                   L10N_KEY("settings.animation.option.slow"), L10N_KEY("settings.animation.option.slower"),
                   L10N_KEY("settings.animation.option.verySlow"), L10N_KEY("settings.animation.option.slowest")});
        muxc::StackPanel overrideRows;
        for (std::size_t i = 0; i < speedOverrides.size(); ++i)
        {
            auto& choice = speedOverrides[i];
            InitializeChoice(choice, overrideRows, kSpeedOverrideText[i].first,
                {}, 0, {L10N_KEY("settings.animation.speed.inherit"),
                L10N_KEY("settings.animation.option.fast"), L10N_KEY("settings.animation.option.standard"),
                L10N_KEY("settings.animation.option.slow"), L10N_KEY("settings.animation.option.slower"),
                L10N_KEY("settings.animation.option.verySlow"), L10N_KEY("settings.animation.option.slowest")});
            HookSpeedOverride(choice, animation::kSpeedOverrideMembers[i]);
            presenter_controls::StyleSettingsSubrow(choice.row.root, i == 0, 0);
        }
        speedDisclosure.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        speedDisclosure.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        speedDisclosure.Padding({0.0});
        speedDisclosure.Content(overrideRows);
        speedCard.content.Children().Append(presenter_controls::SettingsDisclosureRow(speedDisclosure));
        HookGeneral(mode, &GeneralSettings::animationMode);
        HookGeneral(popup, &GeneralSettings::popupAnimationEffect);
        HookGeneral(barPopup, &GeneralSettings::barPopupAnimationEffect);
        HookGeneral(widgetHoverExpand, &GeneralSettings::widgetHoverExpandEffect);
        HookGeneral(widgetHoverVisibility, &GeneralSettings::widgetHoverVisibilityEffect);
        HookGeneral(speed, &GeneralSettings::animationSpeed);
        AddChoice(nativeWindowSlide, desktopCard, "nativeWindowSlide", "animation.nativeWindowSlide",
            GeneralSettings::kDefaultNativeWindowSlideAnimationEnabled ? 1 : 0,
            {L10N_KEY("settings.animation.nativeWindowSlide.option.followMinimize"),
             L10N_KEY("settings.animation.nativeWindowSlide.option.slideToEdge")});
        HookGeneral(nativeWindowSlide, &GeneralSettings::nativeWindowSlideAnimationEnabled);

        dockNotice = muxc::TextBlock{};
        dockNotice.TextWrapping(mux::TextWrapping::Wrap);
        dockCard.content.Children().Append(dockNotice);
        AddChoice(hover, dockCard, "hover", "animation.hover", 2,
            {L10N_KEY("settings.animation.option.noMagnification"),
             L10N_KEY("settings.animation.option.singleIcon"),
             L10N_KEY("settings.animation.option.wave")});
        HookDock(hover, &DockSettings::hoverEffect);

        hoverScale = muxc::Slider{};
        hoverScale.Minimum(100);
        hoverScale.Maximum(200);
        hoverScale.StepFrequency(1);
        hoverScale.SmallChange(1);
        hoverScale.LargeChange(10);
        hoverScale.Value(kDefaultHoverScalePercent);
        hoverScaleNumber = muxc::NumberBox{};
        hoverScaleNumber.Minimum(100); hoverScaleNumber.Maximum(200);
        hoverScaleNumber.SmallChange(1); hoverScaleNumber.LargeChange(10);
        hoverScaleNumber.Width(96);
        hoverScaleNumber.SpinButtonPlacementMode(muxc::NumberBoxSpinButtonPlacementMode::Compact);
        presenter_controls::SetNumberBoxValue(hoverScaleNumber, kDefaultHoverScalePercent);
        muxc::Grid scaleEditors;
        scaleEditors.ColumnSpacing(8);
        for (int index = 0; index < 3; ++index)
        {
            muxc::ColumnDefinition column;
            column.Width(index == 0 ? mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star) : mux::GridLengthHelper::Auto());
            scaleEditors.ColumnDefinitions().Append(column);
        }
        muxc::TextBlock unit;
        unit.Text(L"%"); unit.VerticalAlignment(mux::VerticalAlignment::Center);
        scaleEditors.Children().Append(hoverScale);
        muxc::Grid::SetColumn(hoverScaleNumber, 1); scaleEditors.Children().Append(hoverScaleNumber);
        muxc::Grid::SetColumn(unit, 2); scaleEditors.Children().Append(unit);
        scaleRow.Initialize(EditorWithReset(scaleEditors, scaleReset));
        dockCard.content.Children().Append(scaleRow.root);
        scalePreview.Initialize([this](double value) { PublishScale(value, SettingsUpdateMode::Preview); });
        scaleIdle = mux::DispatcherTimer{};
        scaleIdle.Interval(std::chrono::milliseconds(350));
        auto token = scaleIdle.Tick([this](const auto&, const auto&) { CommitScale(); });
        revoke.push_back([timer = scaleIdle, token]() { timer.Tick(token); });
        token = hoverScale.ValueChanged([this](const auto&, const auto&) {
            if (!CanEdit()) return;
            scaleReset.IsEnabled(hoverScale.Value() != kDefaultHoverScalePercent);
            updating = true;
            presenter_controls::SetNumberBoxValue(hoverScaleNumber, hoverScale.Value());
            updating = false;
            scaleDirty = true;
            scalePreview.Queue(hoverScale.Value());
            scaleIdle.Stop();
            scaleIdle.Start();
        });
        revoke.push_back([control = hoverScale, token]() { control.ValueChanged(token); });
        token = hoverScaleNumber.ValueChanged([this](const auto&, const auto&) {
            if (!CanEdit() || !std::isfinite(hoverScaleNumber.Value())) return;
            hoverScale.Value(presenter_controls::QuantizeNumericValue(hoverScaleNumber.Value(), 100, 200, 1));
        });
        revoke.push_back([control = hoverScaleNumber, token]() { control.ValueChanged(token); });
        token = hoverScaleNumber.LostFocus([this](const auto&, const auto&) {
            if (CanEdit())
            {
                updating = true;
                presenter_controls::SetNumberBoxValue(hoverScaleNumber, hoverScale.Value());
                updating = false;
            }
            CommitScale();
        });
        revoke.push_back([control = hoverScaleNumber, token]() { control.LostFocus(token); });
        token = hoverScale.PointerCaptureLost([this](const auto&, const auto&) { CommitScale(); });
        revoke.push_back([control = hoverScale, token]() { control.PointerCaptureLost(token); });
        token = hoverScale.LostFocus([this](const auto&, const auto&) { CommitScale(); });
        revoke.push_back([control = hoverScale, token]() { control.LostFocus(token); });
        token = scaleReset.Click([this](const auto&, const auto&) {
            if (!CanEdit()) return;
            scalePreview.Cancel();
            scaleIdle.Stop();
            scaleDirty = false;
            PublishScale(kDefaultHoverScalePercent, SettingsUpdateMode::PreviewAndCommit);
        });
        revoke.push_back([control = scaleReset, token]() { control.Click(token); });
        AddChoice(launch, dockCard, "launch", "animation.launch", 1,
            {L10N_KEY("settings.animation.option.off"),
             L10N_KEY("settings.animation.option.bounce"),
             L10N_KEY("settings.animation.option.gentleScale")});
        AddChoice(window, dockCard, "window", "animation.window", 1,
            {L10N_KEY("settings.animation.option.systemDefault"),
             L10N_KEY("settings.animation.option.scale"),
             L10N_KEY("settings.animation.option.fade"),
             L10N_KEY("settings.animation.option.genie"),
             L10N_KEY("settings.animation.option.attraction")});
        HookDock(launch, &DockSettings::launchEffect);
        HookDock(window, &DockSettings::windowEffect);
        AddChoice(frameLimit, performanceCard, "frameLimit", "animation.frameLimit", 0,
            {L10N_KEY("settings.animation.option.automatic"),
             L10N_KEY("settings.animation.option.fps30"),
             L10N_KEY("settings.animation.option.fps60"),
             L10N_KEY("settings.animation.option.fps120")});
        HookGeneral(frameLimit, &GeneralSettings::animationFrameLimit, true);
        AddSwitch(energySaver, performanceCard, "energySaver", &GeneralSettings::animationEnergySaver, true);
        AddSwitch(onBattery, performanceCard, "onBattery", &GeneralSettings::animationOnBattery, false);
        for (const auto* choice : {&mode, &popup, &barPopup, &submenuEntrance, &widgetHoverExpand, &widgetHoverVisibility,
            &speed, &nativeWindowSlide, &hover, &launch, &window, &frameLimit})
            presenter_controls::StyleSettingsSubrow(choice->row.root,
                choice == &mode || choice == &speed || choice == &popup ||
                choice == &widgetHoverExpand || choice == &hover || choice == &frameLimit, 0);
        presenter_controls::StyleSettingsSubrow(scaleRow.root, false, 0);
        for (const auto* control : {&energySaver, &onBattery})
            presenter_controls::StyleSettingsSubrow(control->row.root, false, 0);
        RefreshLocalizedText();
    }

    LocalizeCallback localize;
    DockPageActions actions;
    muxc::StackPanel dockRoot;
    muxc::StackPanel root{nullptr};
    Card modeCard, speedCard, desktopCard, widgetCard, dockCard, dockOverview, performanceCard;
    muxc::ContentControl dockHost;
    Choice mode, popup, barPopup, submenuEntrance, widgetHoverExpand, widgetHoverVisibility, speed, nativeWindowSlide, hover, launch, window, frameLimit;
    std::array<Choice, animation::kSpeedOverrideMembers.size()> speedOverrides;
    muxc::Expander speedDisclosure;
    Switch energySaver, onBattery;
    SettingRow scaleRow;
    muxc::Slider hoverScale{nullptr};
    muxc::NumberBox hoverScaleNumber{nullptr};
    muxc::Button scaleReset{nullptr};
    muxc::TextBlock dockNotice{nullptr};
    std::vector<std::function<void()>> revoke;
    presenter_controls::CoalescedPreviewTimer<double> scalePreview;
    mux::DispatcherTimer scaleIdle{nullptr};
    bool dockEnabled = false, scaleDirty = false, updating = false;
    bool windowModuleAllowed = true;
    bool active = false, closed = false, hasSnapshot = false;
    std::uint64_t generation = 0, generalRevision = 0, dockRevision = 0;

    std::wstring L(std::string_view key) const { return localize ? localize(key) : std::wstring{}; }
    bool CanEdit() const { return active && hasSnapshot && !updating && !closed; }

    void AddChoice(Choice& choice, Card& card, std::string key, std::string focusId,
        int defaultIndex, std::initializer_list<std::string> options)
    {
        InitializeChoice(choice, card.content, "settings.animation." + key, std::move(focusId), defaultIndex, options);
    }

    void InitializeChoice(Choice& choice, const muxc::StackPanel& rows, std::string key, std::string focusId,
        int defaultIndex, std::initializer_list<std::string> options)
    {
        choice.key = std::move(key);
        choice.focusId = std::move(focusId);
        choice.defaultIndex = defaultIndex;
        choice.options.assign(options);
        choice.combo = muxc::ComboBox{};
        choice.combo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        choice.row.Initialize(EditorWithReset(choice.combo, choice.reset));
        rows.Children().Append(choice.row.root);
    }

    void HookSpeedOverride(Choice& choice, int animation::SpeedOverrides::* member)
    {
        const auto publish = [this, member](int preset) {
            if (!CanEdit() || !actions.updateGeneral) return;
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                [member, preset](GeneralSettings& settings) { settings.animationSpeedOverrides.*member = preset; });
        };
        const auto changed = choice.combo.SelectionChanged([this, &choice, publish](const auto&, const auto&) {
            const int selected = choice.combo.SelectedIndex();
            if (selected < 0 || !CanEdit()) return;
            publish(selected - 1);
            UpdateEnabled();
        });
        revoke.push_back([combo = choice.combo, changed] { combo.SelectionChanged(changed); });
        const auto reset = choice.reset.Click([publish](const auto&, const auto&) { publish(animation::InheritSpeed); });
        revoke.push_back([button = choice.reset, reset] { button.Click(reset); });
    }

    template<class Value>
    void HookGeneral(Choice& choice, Value GeneralSettings::* member, bool frames = false)
    {
        const auto changed = [this, &choice, member, frames]() {
            if (!CanEdit() || choice.combo.SelectedIndex() < 0) return;
            const int index = choice.combo.SelectedIndex();
            const int value = frames ? std::array{0, 30, 60, 120}[index] : index;
            UpdateEnabled();
            if (actions.updateGeneral)
                actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                    [member, value](GeneralSettings& settings) { settings.*member = static_cast<Value>(value); });
        };
        auto token = choice.combo.SelectionChanged([changed](const auto&, const auto&) { changed(); });
        revoke.push_back([control = choice.combo, token]() { control.SelectionChanged(token); });
        token = choice.reset.Click([this, &choice, member, frames](const auto&, const auto&) {
            if (!CanEdit() || !actions.updateGeneral) return;
            const int value = frames ? 0 : choice.defaultIndex;
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                [member, value](GeneralSettings& settings) { settings.*member = static_cast<Value>(value); });
        });
        revoke.push_back([control = choice.reset, token]() { control.Click(token); });
    }

    void HookDock(Choice& choice, int DockSettings::* member)
    {
        auto token = choice.combo.SelectionChanged([this, &choice, member](const auto&, const auto&) {
            if (!CanEdit() || choice.combo.SelectedIndex() < 0 || !actions.updateDock) return;
            const int value = choice.combo.SelectedIndex();
            UpdateEnabled();
            actions.updateDock(generation, SettingsUpdateMode::PreviewAndCommit,
                [member, value](DockSettings& settings) { settings.*member = value; });
        });
        revoke.push_back([control = choice.combo, token]() { control.SelectionChanged(token); });
        token = choice.reset.Click([this, &choice, member](const auto&, const auto&) {
            if (!CanEdit() || !actions.updateDock) return;
            const int value = choice.defaultIndex;
            actions.updateDock(generation, SettingsUpdateMode::PreviewAndCommit,
                [member, value](DockSettings& settings) { settings.*member = value; });
        });
        revoke.push_back([control = choice.reset, token]() { control.Click(token); });
    }

    void AddSwitch(Switch& control, Card& card, std::string key,
        bool GeneralSettings::* member, bool defaultValue)
    {
        control.key = "settings.animation." + key;
        control.member = member;
        control.defaultValue = defaultValue;
        control.toggle = muxc::ToggleSwitch{};
        control.toggle.MinWidth(0);
        control.toggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        control.row.Initialize(EditorWithReset(control.toggle, control.reset));
        control.row.SetCompactEditor();
        control.row.SetControlAlignment(mux::HorizontalAlignment::Right);
        card.content.Children().Append(control.row.root);
        auto token = control.toggle.Toggled([this, &control](const auto&, const auto&) {
            if (!CanEdit() || !actions.updateGeneral) return;
            const bool value = control.toggle.IsOn();
            control.reset.IsEnabled(value != control.defaultValue);
            const auto member = control.member;
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                [value, member](GeneralSettings& settings) { settings.*member = value; });
        });
        revoke.push_back([toggle = control.toggle, token]() { toggle.Toggled(token); });
        token = control.reset.Click([this, &control](const auto&, const auto&) {
            if (!CanEdit() || !actions.updateGeneral) return;
            const bool value = control.defaultValue;
            const auto member = control.member;
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                [value, member](GeneralSettings& settings) { settings.*member = value; });
        });
        revoke.push_back([button = control.reset, token]() { button.Click(token); });
    }

    void PublishScale(double value, SettingsUpdateMode updateMode)
    {
        if (!CanEdit() || !actions.updateDock) return;
        const float scale = static_cast<float>(std::clamp(value, 100.0, 200.0) / 100.0);
        actions.updateDock(generation, updateMode,
            [scale](DockSettings& settings) { settings.hoverScale = scale; });
    }

    void CommitScale()
    {
        scaleIdle.Stop();
        scalePreview.Cancel();
        if (!scaleDirty) return;
        scaleDirty = false;
        PublishScale(hoverScale.Value(), SettingsUpdateMode::PreviewAndCommit);
    }

    void UpdateEnabled()
    {
        for (const auto* choice : {&mode, &popup, &barPopup, &submenuEntrance, &widgetHoverExpand, &widgetHoverVisibility,
            &speed, &nativeWindowSlide, &hover, &launch, &window, &frameLimit})
        {
            const int selected = choice->combo.SelectedIndex();
            choice->reset.IsEnabled(hasSnapshot && selected >= 0 && selected != choice->defaultIndex);
        }
        for (const auto* control : {&energySaver, &onBattery})
            control->reset.IsEnabled(hasSnapshot && control->toggle.IsOn() != control->defaultValue);
        scaleReset.IsEnabled(hasSnapshot && hoverScale.Value() != kDefaultHoverScalePercent);

        const bool enabled = mode.combo.SelectedIndex() != animation::Disabled;
        popup.row.SetEnabled(enabled);
        barPopup.row.SetEnabled(enabled);
        widgetHoverExpand.row.SetEnabled(enabled);
        widgetHoverVisibility.row.SetEnabled(enabled);
        speed.row.SetEnabled(enabled);
        for (auto& choice : speedOverrides)
        {
            choice.row.SetEnabled(enabled);
            choice.reset.IsEnabled(hasSnapshot && choice.combo.SelectedIndex() > 0);
        }
        nativeWindowSlide.row.SetEnabled(enabled && windowModuleAllowed);
        for (auto* choice : {&hover, &launch, &window})
            choice->row.SetEnabled(enabled && dockEnabled && (choice != &window || windowModuleAllowed));
        scaleRow.SetEnabled(enabled && dockEnabled && hover.combo.SelectedIndex() == 2);
        dockNotice.Visibility(dockEnabled ? mux::Visibility::Collapsed : mux::Visibility::Visible);
    }

    void LocalizeChoice(Choice& choice, std::wstring description)
    {
        choice.row.SetText(L(choice.key), std::move(description));
        const int selected = choice.combo.SelectedIndex();
        choice.combo.Items().Clear();
        for (const auto& key : choice.options)
            choice.combo.Items().Append(winrt::box_value(L(key)));
        choice.combo.SelectedIndex(selected >= 0 ? selected : choice.defaultIndex);
        muxa::AutomationProperties::SetName(choice.combo, L(choice.key));
        muxa::AutomationProperties::SetHelpText(choice.combo, choice.row.help.Text());
        presenter_controls::ConfigureRestoreDefaultButton(choice.reset,
            L(choice.key) + L": " + L("settings.animation.restore"));
    }

    void RefreshLocalizedText()
    {
        const bool wasUpdating = updating;
        updating = true;
        speedCard.title.Text(L("settings.animation.speed"));
        speedDisclosure.Header(winrt::box_value(L("settings.animation.speed.overrides")));
        desktopCard.title.Text(L("settings.animation.desktopAndMenus"));
        widgetCard.title.Text(L("settings.animation.widgets"));
        dockOverview.title.Text(L("settings.animation.dock"));
        performanceCard.title.Text(L("settings.animation.performance"));
        for (auto* choice : {&mode, &popup, &barPopup, &submenuEntrance, &widgetHoverExpand, &widgetHoverVisibility,
            &speed, &nativeWindowSlide, &hover, &launch, &window, &frameLimit})
        {
            const bool needsHelp = choice == &speed || choice == &window || choice == &frameLimit ||
                choice == &barPopup || choice == &submenuEntrance || choice == &widgetHoverExpand ||
                choice == &widgetHoverVisibility || choice == &nativeWindowSlide;
            LocalizeChoice(*choice, choice == &speed ? L("settings.animation.speed.description")
                : needsHelp ? L(choice->key + ".description") : std::wstring{});
        }
        for (std::size_t i = 0; i < speedOverrides.size(); ++i)
            LocalizeChoice(speedOverrides[i], L(kSpeedOverrideText[i].second));
        scaleRow.SetText(L("settings.animation.hoverScale"), L("settings.animation.hoverScale.description"));
        muxa::AutomationProperties::SetName(hoverScale, L("settings.animation.hoverScale"));
        muxa::AutomationProperties::SetName(hoverScaleNumber, L("settings.animation.hoverScale"));
        presenter_controls::ConfigureRestoreDefaultButton(scaleReset,
            L("settings.animation.hoverScale") + L": " + L("settings.animation.restore"));
        for (auto* control : {&energySaver, &onBattery})
        {
            control->row.SetText(L(control->key), L(control->key + ".description"));
            muxa::AutomationProperties::SetName(control->toggle, L(control->key));
            presenter_controls::ConfigureRestoreDefaultButton(control->reset,
                L(control->key) + L": " + L("settings.animation.restore"));
        }
        dockNotice.Text(L("settings.animation.dockDisabled"));
        updating = wasUpdating;
        UpdateEnabled();
    }

    void ApplySnapshot(const SettingsSnapshot& snapshot)
    {
        if (closed) return;
        const bool newGeneration = !hasSnapshot || generation != snapshot.generation;
        if (newGeneration)
        {
            scalePreview.Cancel();
            scaleIdle.Stop();
            scaleDirty = false;
        }
        generation = snapshot.generation;
        updating = true;
        if (newGeneration || generalRevision != snapshot.domainRevisions.general)
        {
            const auto& general = snapshot.values.general;
            dockEnabled = general.dockEnabled;
            windowModuleAllowed = general.runtimeModules.Allows(runtime_modules::Module::WindowMinimize);
            mode.combo.SelectedIndex(animation::NormalizeMode(general.animationMode));
            popup.combo.SelectedIndex(animation::NormalizePopupEffect(general.popupAnimationEffect));
            barPopup.combo.SelectedIndex(animation::NormalizeBarPopupEffect(general.barPopupAnimationEffect));
            submenuEntrance.combo.SelectedIndex(animation::NormalizeSubmenuEffect(general.contextMenuSubmenuEffect));
            widgetHoverExpand.combo.SelectedIndex(animation::NormalizeWidgetHoverEffect(general.widgetHoverExpandEffect));
            widgetHoverVisibility.combo.SelectedIndex(animation::NormalizeWidgetHoverEffect(general.widgetHoverVisibilityEffect));
            speed.combo.SelectedIndex(animation::NormalizeSpeed(general.animationSpeed));
            for (std::size_t i = 0; i < speedOverrides.size(); ++i)
            {
                const int preset = general.animationSpeedOverrides.*animation::kSpeedOverrideMembers[i];
                speedOverrides[i].combo.SelectedIndex(animation::NormalizeSpeedOverride(preset) + 1);
            }
            nativeWindowSlide.combo.SelectedIndex(general.nativeWindowSlideAnimationEnabled ? 1 : 0);
            const int frames = animation::NormalizeFrameLimit(general.animationFrameLimit);
            frameLimit.combo.SelectedIndex(frames == 30 ? 1 : frames == 60 ? 2 : frames == 120 ? 3 : 0);
            energySaver.toggle.IsOn(general.animationEnergySaver);
            onBattery.toggle.IsOn(general.animationOnBattery);
            generalRevision = snapshot.domainRevisions.general;
        }
        if (newGeneration || dockRevision != snapshot.domainRevisions.dock)
        {
            const auto& dock = snapshot.values.dock;
            hover.combo.SelectedIndex(animation::NormalizeHoverEffect(dock.hoverEffect));
            if (!scaleDirty)
            {
                hoverScale.Value(std::round(animation::NormalizeHoverScale(dock.hoverScale) * 100.0));
                presenter_controls::SyncNumberBoxValue(hoverScaleNumber, hoverScale.Value());
            }
            launch.combo.SelectedIndex(animation::NormalizeLaunchEffect(dock.launchEffect));
            window.combo.SelectedIndex(animation::NormalizeWindowEffect(dock.windowEffect));
            dockRevision = snapshot.domainRevisions.dock;
        }
        updating = false;
        hasSnapshot = true;
        UpdateEnabled();
    }

    void Deactivate() noexcept
    {
        try { CommitScale(); } catch (...) {}
        active = false;
    }
    void Close() noexcept
    {
        if (closed) return;
        Deactivate();
        closed = true;
        scalePreview.Close();
        for (auto& unhook : revoke) { try { unhook(); } catch (...) {} }
        revoke.clear();
        actions = {};
    }
};

AnimationPerformancePagePresenter::AnimationPerformancePagePresenter(
    LocalizeCallback localize, const mux::Style& cardStyle,
    const mux::Style& navigationCardStyle, NavigateCallback navigate)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle,
        navigationCardStyle, std::move(navigate))) {}
AnimationPerformancePagePresenter::~AnimationPerformancePagePresenter() { Close(); }
void AnimationPerformancePagePresenter::SetActions(DockPageActions actions) { impl_->actions = std::move(actions); }
mux::UIElement AnimationPerformancePagePresenter::DockContent() const
{
    if (!impl_) return nullptr;
    impl_->dockHost.Content(nullptr);
    return impl_->dockRoot;
}
mux::UIElement AnimationPerformancePagePresenter::Content() const
{
    impl_->dockHost.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
    impl_->dockHost.Content(impl_->dockRoot);
    return impl_->root;
}
void AnimationPerformancePagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot) { impl_->ApplySnapshot(snapshot); }
void AnimationPerformancePagePresenter::RefreshLocalizedText() { impl_->RefreshLocalizedText(); }
void AnimationPerformancePagePresenter::Activate() noexcept
{
    if (impl_->closed) return;
    impl_->active = true;
    try { impl_->UpdateEnabled(); } catch (...) {}
}
void AnimationPerformancePagePresenter::Deactivate() noexcept { impl_->Deactivate(); }
void AnimationPerformancePagePresenter::Close() noexcept { if (impl_) impl_->Close(); }
void AnimationPerformancePagePresenter::RegisterFocusTargets(const FocusRegistrar& registrar) const
{
    for (const auto* choice : {&impl_->mode, &impl_->popup, &impl_->barPopup, &impl_->submenuEntrance, &impl_->speed,
        &impl_->widgetHoverExpand, &impl_->widgetHoverVisibility,
        &impl_->nativeWindowSlide, &impl_->hover, &impl_->launch, &impl_->window, &impl_->frameLimit})
        registrar(choice->focusId, choice->combo);
    registrar("animation.hoverScale", impl_->hoverScale);
    registrar("animation.speedOverrides", impl_->speedDisclosure);
    registrar("animation.energySaver", impl_->energySaver.toggle);
    registrar("animation.onBattery", impl_->onBattery.toggle);
}
}
