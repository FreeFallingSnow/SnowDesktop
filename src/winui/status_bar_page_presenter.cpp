#include "pch.h"
#include "application_rules_editor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include "theme/surface_theme.h"
#include "settings/settings_snapshot.h"
#include "status_bar_page_presenter.h"
#include "bar_monitor_theme_editor.h"
#include "bar_monitor_overrides_editor.h"
#include "bar_monitor_visibility_editor.h"
#include "settings_presenter_controls.h"
#include "system/status_bar/status_bar_settings_types.h"
#include "system/status_bar/status_bar_shell_shortcut.h"
#include "panel_appearance_editor.h"
#include "theme_library_controls.h"
#include "system/status_bar/status_bar_appearance.h"
#include "merged_bar_settings_editor.h"

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using presenter_controls::SettingRow;
struct StatusBarReadoutPage::Impl
{
    DockPageActions actions;
    const StatusBarReadoutField* field = nullptr;
    muxc::Border card;
    muxc::ComboBox mode;
    std::uint64_t generation = 0;
    winrt::event_token token{};
    bool syncing = true;
    std::unique_ptr<BarMonitorOverridesEditor<StatusBarMonitorOverride, StatusBarMonitorLayout>> screens;

    ~Impl() { if (token.value) mode.SelectionChanged(token); }

    void Update(std::function<void(StatusBarSettings&)> edit) const
    {
        if (!syncing && generation && actions.updateGeneral)
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit,
                [edit = std::move(edit)](GeneralSettings& settings) { edit(settings.statusBar); });
    }
};

StatusBarReadoutPage::StatusBarReadoutPage(std::string_view key, std::function<std::wstring(std::string_view)> localize,
    const mux::Style& style, DockPageActions actions) : impl_(std::make_unique<Impl>())
{
    auto& ui = *impl_;
    const auto* metric = StatusBarMetricForKey(key);
    if (!metric) return;
    ui.field = metric->readout;
    ui.actions = std::move(actions);
    muxc::StackPanel rows;
    muxc::TextBlock title;
    title.Text(localize(ui.field->label));
    presenter_controls::InitializeSettingsGroup(ui.card, title, rows, style);
    SettingRow primary;
    primary.Initialize(ui.mode);
    primary.SetText(localize(kBarMonitorRoleLabels[0]));
    rows.Children().Append(primary.root);
    using Override = StatusBarMonitorOverride;
    using Layout = StatusBarMonitorLayout;
    using Mode = StatusBarReadoutMode;
    const auto* field = ui.field;
    std::vector<std::pair<Mode, const char*>> choices;
    for (int n = 0; n < field->ChoiceCount(); ++n)
    {
        choices.emplace_back(static_cast<Mode>(n), field->ChoiceLabel(n));
        ui.mode.Items().Append(winrt::box_value(localize(field->ChoiceLabel(n))));
    }
    ui.token = ui.mode.SelectionChanged([this, field](const auto&, const auto&) {
        const auto n = impl_->mode.SelectedIndex();
        if (n >= 0 && n < field->ChoiceCount())
            impl_->Update([=](auto& bar) { bar.*(field->member) = static_cast<Mode>(n); });
    });
    ui.screens = std::make_unique<BarMonitorOverridesEditor<Override, Layout>>(
        localize, ui.actions, [this, field](BarMonitorRole role, auto edit) {
            impl_->Update([=](auto& bar) {
                auto& target = role == BarMonitorRole::Last ? bar.lastMonitorOverride : bar.otherMonitorOverride;
                Override scoped;
                scoped.*(field->overrideMember) = target.*(field->overrideMember);
                edit(scoped);
                target.*(field->overrideMember) = scoped.*(field->overrideMember);
            });
        });
    ui.screens->AddChoice<Mode>(field->label, field->overrideMember, field->layoutMember, std::move(choices));
    rows.Children().Append(ui.screens->Content());
    presenter_controls::UpdateSettingsSubrows(rows, 0);
}

StatusBarReadoutPage::~StatusBarReadoutPage() = default;
mux::UIElement StatusBarReadoutPage::Content() const { return impl_->card; }
void StatusBarReadoutPage::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    auto& ui = *impl_;
    if (!ui.field) return;
    ui.syncing = true;
    ui.generation = snapshot.generation;
    const auto& bar = snapshot.values.general.statusBar;
    ui.mode.SelectedIndex(static_cast<int>(bar.*(ui.field->member)));
    const auto member = ui.field->overrideMember;
    StatusBarMonitorOverride last, other;
    last.*member = bar.lastMonitorOverride.*member;
    other.*member = bar.otherMonitorOverride.*member;
    ui.screens->Update(last, other, bar.MonitorLayout(BarMonitorRole::First),
        bar.MonitorLayout(BarMonitorRole::Last), bar.MonitorLayout(BarMonitorRole::Other));
    ui.syncing = false;
}

struct StatusBarPagePresenter::Impl
{
    std::function<std::wstring(std::string_view)> localize;
    DockPageActions actions;
    std::function<void(SettingsRoute)> navigate;
    std::unique_ptr<MergedBarSettingsEditor> mergedSettings;
    std::unique_ptr<ApplicationRulesEditor> maximizedApps;
    muxc::Expander maximizedAppsSection{nullptr};
    std::unique_ptr<BarMonitorOverridesEditor<StatusBarMonitorOverride, StatusBarMonitorLayout>> monitorOverrides;
    std::unique_ptr<BarMonitorThemeEditor> monitorThemes;
    BarSettingsAvailability availability;
    int monitorCount = 0;
    muxc::TextBlock relatedTitle;
    muxc::Button dockAppearanceLink;
    muxc::Border relatedAppearance;
    muxc::StackPanel relatedContent;
    muxc::Button calendarLink;
    SettingRow calendarLinkRow;
    SettingRow relatedAppearanceRow;
    muxc::Border independentAppearance;
    muxc::ContentControl independentHost;
    muxc::StackPanel independentBody;
    muxc::StackPanel root, basic, leftItems, infoItems, appearanceRoot;
    bool centralizedAppearance = false;
    muxc::Expander mergedSection, leftSection, infoSection, controlCenterSection, itemMonitorSection, rulesSection;
    muxc::TextBlock basicTitle, layoutTitle, mergedTitle, clickTitle, visibilityTitle;
    muxc::ComboBox edge, clockPanel, controlPanel, inputPanel, timeNotificationPosition, controlDisplay, edgeRevealGesture;
    BarMonitorVisibilityEditor monitors;
    std::array<BarMonitorVisibilityEditor, std::size(kStatusBarItemMonitorVisibilityFields)> itemMonitors;
    muxc::ComboBox foregroundAppNamePosition;
    SettingRow foregroundAppNamePositionRow;
    SettingRow edgeRevealGestureRow;
    muxc::Slider scale;
    muxc::NumberBox scaleNumber;
    muxc::Button scaleReset;
    SettingRow edgeRow, scaleRow, clockPanelRow, controlPanelRow, inputPanelRow, timeNotificationPositionRow, controlDisplayRow;
    muxc::TextBlock defaultThemeTitle, rulesTitle, rulesHint;
    const bool systemQuickSettings = StatusBarSupportsSystemQuickSettings();
    struct ThemeControl
    {
        muxc::StackPanel root;
        muxc::ComboBox combo;
        SettingRow row;
        std::shared_ptr<PanelAppearanceEditor> editor;
        std::unique_ptr<ThemeLibraryControls> themes;
        bool scene = false;
    };
    struct RuleControl
    {
        std::string key, focus;
        StatusBarAppearanceRule StatusBarSettings::* member;
        ThemeControl theme;
    };
    ThemeControl defaultTheme;
    std::vector<std::unique_ptr<RuleControl>> rules;
    PersonalizationSettings globalAppearance;
    struct Toggle
    {
        std::string key, focus;
        bool StatusBarSettings::* member;
        muxc::ToggleSwitch control;
        SettingRow row;
        bool showStateText = true;
    };
    struct ReadoutModeControl
    {
        const StatusBarReadoutField& field;
        muxc::ComboBox combo;
    };
    std::array<ReadoutModeControl, 6> readoutModes{{
        {kStatusBarCpuReadout, {}},
        {kStatusBarMemoryReadout, {}},
        {kStatusBarGpuReadout, {}},
        {kStatusBarTrafficReadout, {}},
        {kStatusBarPowerReadout, {}},
        {kStatusBarDiskIoReadout, {}},
    }};
    std::vector<std::unique_ptr<Toggle>> toggles;
    std::vector<std::function<void()>> revoke;
    StatusBarSettings value;
    std::uint64_t generation = 0, generalRevision = 0, personalizationRevision = 0, dockRevision = 0;
    bool syncing = false, closed = false, active = false, scaleDirty = false, hasSnapshot = false;
    presenter_controls::CoalescedPreviewTimer<double> scalePreview;
    std::wstring L(std::string_view key) const { return localize ? localize(key) : std::wstring{}; }
    muxc::StackPanel Card(const mux::Style& style, mux::FrameworkElement heading = nullptr,
        const muxc::StackPanel& parent = nullptr)
    {
        muxc::Border border;
        muxc::StackPanel panel;
        presenter_controls::InitializeSettingsGroup(border, heading, panel, style);
        (parent ? parent : root).Children().Append(border);
        return panel;
    }
    void Emit(std::function<void(StatusBarSettings&)> edit, bool commit = true)
    {
        if (syncing || closed || !active || !generation || !actions.updateGeneral) return;
        edit(value);
        actions.updateGeneral(generation, commit ? SettingsUpdateMode::PreviewAndCommit : SettingsUpdateMode::Preview,
            [edit = std::move(edit)](GeneralSettings& settings) { edit(settings.statusBar); });
    }
    static SurfaceTheme& Theme(StatusBarSettings& settings,
        StatusBarAppearanceRule StatusBarSettings::* member)
    {
        return member ? (settings.*member).theme : settings.theme;
    }
    void InitializeTheme(ThemeControl& control, muxc::StackPanel parent,
        StatusBarAppearanceRule StatusBarSettings::* member = nullptr, bool first = true)
    {
        control.scene = member != nullptr;
        control.root.Spacing(0);
        control.combo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        control.combo.MaxWidth(520);
        control.editor = PanelAppearanceEditor::Create(localize,
            [this, member](const auto& appearance, bool commit) {
                Emit([member, appearance](auto& settings) {
                    auto& theme = Theme(settings, member);
                    theme.appearance = appearance;
                    theme.customized = true;
                }, commit);
            }, false, true);
        const std::string target = member == &StatusBarSettings::appWindow ? "statusBar/appWindow" :
            member == &StatusBarSettings::maximizedWindow ? "statusBar/maximizedWindow" : "statusBar";
        control.themes = std::make_unique<ThemeLibraryControls>(localize, target, false, control.combo,
            static_cast<int>(kStatusBarThemeChoices.size()) + control.scene, StatusBarThemeSelection(4) + control.scene);
        if (member)
        {
            control.themes->SetInlineSurface();
            control.themes->SetNoOverrideChoice(0);
        }
        control.row.Initialize(control.themes->SelectionContent());
        presenter_controls::StyleSettingsSubrow(control.row.root, first, 0);
        control.root.Children().Append(control.row.root);
        control.root.Children().Append(control.themes->Content());
        control.root.Children().Append(control.editor->Content());
        control.root.Children().Append(control.themes->SaveContent());
        presenter_controls::JoinSettingsSections(control.root);
        control.themes->SetCustomContent({control.editor->Content()});
        parent.Children().Append(control.root);
        const auto combo = control.combo;
        const auto editor = control.editor;
        const auto token = combo.SelectionChanged([this, member, combo, editor, themes = control.themes.get()](const auto&, const auto&) {
            if (syncing || closed || !active) return;
            if (themes->ApplySelection()) return;
            const int index = combo.SelectedIndex();
            const int themeIndex = index - (member != nullptr);
            if (index < 0 || themeIndex >= static_cast<int>(kStatusBarThemeChoices.size())) return;
            editor->Flush();
            const auto global = globalAppearance;
            Emit([member, themeIndex, global](auto& settings) {
                if (member) (settings.*member).enabled = themeIndex >= 0;
                if (themeIndex < 0) return;
                auto& theme = Theme(settings, member);
                const int mode = kStatusBarThemeChoices[static_cast<std::size_t>(themeIndex)].mode;
                SelectSurfaceThemeMode(theme, mode, ResolveStatusBarAppearance(theme, global));
            });
        });
        revoke.push_back([combo, token] { combo.SelectionChanged(token); });
    }
    static void Title(muxc::TextBlock title)
    {
        presenter_controls::StyleSettingsSectionHeading(title);
    }
    void InitializeRule(muxc::StackPanel parent, const char* key, const char* focus,
        StatusBarAppearanceRule StatusBarSettings::* member)
    {
        auto rule = std::make_unique<RuleControl>();
        rule->key = key; rule->focus = focus; rule->member = member;
        InitializeTheme(rule->theme, parent, member, rules.empty());
        rules.push_back(std::move(rule));
    }
    SettingRow& ToggleRow(muxc::StackPanel panel, const char* key, const char* focus,
        bool StatusBarSettings::* member, const muxc::ComboBox& readout = nullptr)
    {
        auto toggle = std::make_unique<Toggle>();
        toggle->key = key; toggle->focus = focus; toggle->member = member;
        toggle->control.MinWidth(0);
        if (readout)
        {
            toggle->showStateText = false;
            toggle->control.OnContent(nullptr);
            toggle->control.OffContent(nullptr);
            muxc::StackPanel controls;
            controls.Orientation(muxc::Orientation::Horizontal);
            controls.Spacing(8);
            readout.Width(176);
            readout.VerticalAlignment(mux::VerticalAlignment::Center);
            toggle->control.VerticalAlignment(mux::VerticalAlignment::Center);
            controls.Children().Append(readout);
            controls.Children().Append(toggle->control);
            toggle->row.Initialize(controls, 236);
        }
        else toggle->row.Initialize(toggle->control);
        toggle->row.SetControlAlignment(mux::HorizontalAlignment::Right);
        panel.Children().Append(toggle->row.root);
        auto control = toggle->control;
        const auto token = control.Toggled([this, control, member](const auto&, const auto&) {
            const bool on = control.IsOn(); Emit([member, on](auto& settings) { settings.*member = on; });
        });
        revoke.push_back([control, token] { control.Toggled(token); });
        toggles.push_back(std::move(toggle));
        return toggles.back()->row;
    }
    void BindReadoutMode(ReadoutModeControl& mode)
    {
        const auto combo = mode.combo;
        const auto member = mode.field.member;
        const int count = mode.field.ChoiceCount();
        const auto token = combo.SelectionChanged([this, combo, member, count](const auto&, const auto&) {
            const int index = combo.SelectedIndex();
            if (index >= 0 && index < count)
                Emit([member, index](auto& settings) { settings.*member = static_cast<StatusBarReadoutMode>(index); });
        });
        revoke.push_back([combo, token] { combo.SelectionChanged(token); });
    }
    void ScaleChanged(double percent)
    {
        if (syncing || closed || !active || !std::isfinite(percent)) return;
        percent = presenter_controls::QuantizeNumericValue(percent, 75, 300, 5);
        syncing = true; scale.Value(percent); presenter_controls::SetNumberBoxValue(scaleNumber, percent); syncing = false;
        scaleReset.IsEnabled(percent != 100); scaleDirty = true; scalePreview.Queue(percent);
    }
    Impl(std::function<std::wstring(std::string_view)> callback, const mux::Style& style,
        std::function<void(SettingsRoute)> navigateCallback)
        : localize(std::move(callback)), navigate(std::move(navigateCallback))
    {
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        appearanceRoot.Spacing(presenter_controls::kSettingsSectionSpacing);
        basic = Card(style, basicTitle);
        ToggleRow(basic, "statusBar.enabled", "statusBar.enable", &StatusBarSettings::enabled);
        monitors.Initialize([this](int selected) {
            if (syncing || closed || !active || !generation || !actions.invokeHost) return;
            actions.invokeHost(generation, {.action = SettingsHostActions::Action::SetStatusBarMonitorVisibility,
                .barMonitorVisibility = selected});
        });
        basic.Children().Append(monitors.row.root);
        Title(layoutTitle);
        muxc::StackPanel layoutCards;
        layoutCards.Spacing(presenter_controls::kSettingsHeadingGap);
        root.Children().Append(layoutCards);
        auto layout = Card(style, layoutTitle, layoutCards);
        edgeRow.Initialize(edge);
        edge.Width(200);
        edgeRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        muxc::Grid editor; editor.ColumnSpacing(8);
        for (int index = 0; index < 4; ++index)
        {
            muxc::ColumnDefinition column;
            column.Width(index == 0 ? mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star) : mux::GridLengthHelper::Auto());
            editor.ColumnDefinitions().Append(column);
        }
        scale.Minimum(75); scale.Maximum(300); scale.StepFrequency(5);
        scale.VerticalAlignment(mux::VerticalAlignment::Center);
        scaleNumber.Minimum(75); scaleNumber.Maximum(300); scaleNumber.SmallChange(5); scaleNumber.LargeChange(25);
        scaleNumber.Width(presenter_controls::kSettingNumberWidth); scaleNumber.SpinButtonPlacementMode(muxc::NumberBoxSpinButtonPlacementMode::Compact);
        muxc::TextBlock unit; unit.Text(L"%"); unit.VerticalAlignment(mux::VerticalAlignment::Center); unit.Opacity(.72);
        scaleReset.VerticalAlignment(mux::VerticalAlignment::Center);
        editor.Children().Append(scale);
        muxc::Grid::SetColumn(scaleNumber, 1); editor.Children().Append(scaleNumber);
        muxc::Grid::SetColumn(unit, 2); editor.Children().Append(unit);
        muxc::Grid::SetColumn(scaleReset, 3); editor.Children().Append(scaleReset);
        scaleRow.Initialize(editor);
        for (auto row : {edgeRow.root, scaleRow.root}) layout.Children().Append(row);
        monitorOverrides = std::make_unique<BarMonitorOverridesEditor<StatusBarMonitorOverride, StatusBarMonitorLayout>>(
            localize, actions, [this](BarMonitorRole role, auto edit) {
                Emit([role, edit = std::move(edit)](StatusBarSettings& settings) {
                    edit(role == BarMonitorRole::Last ? settings.lastMonitorOverride : settings.otherMonitorOverride);
                });
            });
        using Override = StatusBarMonitorOverride;
        using Layout = StatusBarMonitorLayout;
        monitorOverrides->AddChoice<DockPosition>("statusBar.position", &Override::position, &Layout::position,
            {{DockPosition::Top, "app.dock.top"}, {DockPosition::Bottom, "app.dock.bottom"}});
        monitorOverrides->AddPercentage("statusBar.scale", &Override::scale, &Layout::scale, 75, 300, 5, 100);
        monitorOverrides->AddToggle("statusBar.reserveScreenSpace", &Override::reserveScreenSpace, &Layout::reserveScreenSpace);
        monitorOverrides->AddToggle("settings.dock.showOnlyWhenSummoned", &Override::showOnlyWhenSummoned, &Layout::showOnlyWhenSummoned);
        monitorOverrides->AddChoice<int>("settings.dock.edgeRevealGesture", &Override::edgeRevealGesture, &Layout::edgeRevealGesture,
            {{0, "settings.dock.gestureSwipe"}, {1, "settings.dock.gestureHover"}});
        monitorOverrides->AddChoice<bool>("statusBar.controlCenterDisplay",
            &Override::controlCenterSingleIcon, &Layout::controlCenterSingleIcon,
            {{false, "app.interact.shown"}, {true, "statusBar.controlCenterSingleIcon"}});
        for (const auto& mode : readoutModes)
        {
            const auto& field = mode.field;
            std::vector<std::pair<StatusBarReadoutMode, const char*>> choices;
            for (int index = 0; index < field.ChoiceCount(); ++index)
                choices.emplace_back(static_cast<StatusBarReadoutMode>(index), field.ChoiceLabel(index));
            monitorOverrides->AddChoice<StatusBarReadoutMode>(field.label, field.overrideMember,
                field.layoutMember, std::move(choices));
        }
        basic.Children().Append(monitorOverrides->Content());
        mergedSettings = std::make_unique<MergedBarSettingsEditor>(localize);
        muxc::StackPanel mergedContent;
        mergedContent.Children().Append(mergedSettings->HeightContent());
        mergedContent.Children().Append(mergedSettings->WidthContent());
        mergedTitle.FontWeight(winrt::Windows::UI::Text::FontWeights::Normal());
        mergedTitle.TextWrapping(mux::TextWrapping::Wrap);
        mergedSection.Header(mergedTitle);
        mergedSection.Content(mergedContent);
        mergedSection.Visibility(mux::Visibility::Collapsed);
        layoutCards.Children().Append(mergedSection);
        Title(visibilityTitle);
        muxc::StackPanel visibilitySection;
        visibilitySection.Spacing(presenter_controls::kSettingsHeadingGap);
        root.Children().Append(visibilitySection);
        auto visibility = Card(style, visibilityTitle, visibilitySection);
        ToggleRow(visibility, "settings.dock.showOnlyWhenSummoned", "statusBar.showOnlyWhenSummoned",
            &StatusBarSettings::showOnlyWhenSummoned);
        ToggleRow(visibility, "statusBar.reserveScreenSpace", "statusBar.reserveScreenSpace",
            &StatusBarSettings::reserveScreenSpace);
        maximizedApps = std::make_unique<ApplicationRulesEditor>(
            ApplicationRulesEditor::Kind::StatusBarMaximized, localize,
            [this] {
                // Enumerate task windows even when the Dock is disabled.
                if (!actions.invokeHost) return std::vector<DockFullscreenApplication>{};
                SettingsHostActions::Request request;
                request.action = SettingsHostActions::Action::GetGameModeRunningApplications;
                auto result = actions.invokeHost(generation, request);
                return result.Succeeded() ? std::move(result.dockApplications) : std::vector<DockFullscreenApplication>{};
            },
            [this](const std::wstring& path, std::optional<DockFullscreenPolicy> policy) {
                Emit([path, adding = policy.has_value()](StatusBarSettings& settings) {
                    ApplicationRulesEditor::SetPath(settings.summonOnlyWhenMaximizedApps, path, adding);
                });
            });
        maximizedAppsSection = maximizedApps->AppendTo(visibility);
        edgeRevealGesture.Width(200);
        edgeRevealGestureRow.Initialize(edgeRevealGesture);
        edgeRevealGestureRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        visibility.Children().Append(edgeRevealGestureRow.root);
        const auto revealSelection = edgeRevealGesture.SelectionChanged([this](const auto&, const auto&) {
            const int selected = edgeRevealGesture.SelectedIndex();
            if (selected >= 0 && selected <= 1) Emit([selected](auto& settings) { settings.edgeRevealGesture = selected; });
        });
        revoke.push_back([control = edgeRevealGesture, revealSelection] { control.SelectionChanged(revealSelection); });
        for (auto section : {mergedSection, leftSection, infoSection, controlCenterSection, itemMonitorSection})
        {
            presenter_controls::StyleSettingsExpanderHeader(section);
            section.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            section.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
            section.Padding({0, 0, 0, 0});
            section.IsExpanded(false);
        }
        visibilitySection.Children().Append(leftSection);
        Title(clickTitle);
        muxc::StackPanel itemSettings;
        itemSettings.Spacing(presenter_controls::kSettingsHeadingGap);
        root.Children().Append(itemSettings);
        auto clickBehavior = Card(style, clickTitle, itemSettings);
        itemSettings.Children().Append(controlCenterSection);
        itemSettings.Children().Append(infoSection);
        muxc::StackPanel itemMonitorRows;
        itemMonitorSection.Content(itemMonitorRows);
        for (std::size_t index = 0; index < itemMonitors.size(); ++index)
        {
            auto& visibilityEditor = itemMonitors[index];
            const auto member = kStatusBarItemMonitorVisibilityFields[index].member;
            visibilityEditor.Initialize([this, member](int requested) {
                const int current = value.itemMonitorVisibility.*member;
                const int available = AvailableBarMonitorRoles(value.monitorScope, value.monitorVisibility,
                    static_cast<std::size_t>(monitorCount));
                if (CanChangeBarItemMonitorVisibility(current, requested, available))
                    Emit([member, requested](auto& settings) { settings.itemMonitorVisibility.*member = requested; });
            });
            itemMonitorRows.Children().Append(visibilityEditor.row.root);
        }
        presenter_controls::UpdateSettingsSubrows(itemMonitorRows, 0);
        itemSettings.Children().Append(itemMonitorSection);
        root.Children().Append(appearanceRoot);
        Title(relatedTitle);
        presenter_controls::InitializeSettingsGroup(relatedAppearance, relatedTitle, relatedContent, style);
        relatedAppearanceRow.Initialize(dockAppearanceLink, 0.0);
        relatedAppearanceRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        relatedContent.Children().Append(relatedAppearanceRow.root);
        presenter_controls::UpdateSettingsSubrows(relatedContent, 0.0);
        appearanceRoot.Children().Append(independentAppearance);
        leftItems.Spacing(2); infoItems.Spacing(2);
        leftSection.Content(leftItems); infoSection.Content(infoItems);
        ToggleRow(leftItems, "statusBar.menu", "statusBar.menu", &StatusBarSettings::menu);
        ToggleRow(leftItems, "statusBar.quickSearch", "statusBar.quickSearch", &StatusBarSettings::quickSearch);
        ToggleRow(leftItems, "statusBar.taskView", "statusBar.taskView", &StatusBarSettings::taskView);
        ToggleRow(leftItems, "statusBar.foregroundAppName", "statusBar.foregroundAppName", &StatusBarSettings::foregroundAppName);
        foregroundAppNamePosition.Width(200);
        foregroundAppNamePositionRow.Initialize(foregroundAppNamePosition);
        foregroundAppNamePositionRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        leftItems.Children().Append(foregroundAppNamePositionRow.root);
        const auto foregroundPositionSelection = foregroundAppNamePosition.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = foregroundAppNamePosition.SelectedIndex();
            if (selected >= 0 && !availability.allStatusMerged)
                Emit([selected](auto& settings) { settings.foregroundAppNameCentered = selected == 1; });
        });
        revoke.push_back([control = foregroundAppNamePosition, foregroundPositionSelection] {
            control.SelectionChanged(foregroundPositionSelection);
        });
        ToggleRow(infoItems, "statusBar.cpu", "statusBar.cpu", &StatusBarSettings::cpu, readoutModes[0].combo);
        ToggleRow(infoItems, "statusBar.gpu", "statusBar.gpu", &StatusBarSettings::gpu, readoutModes[2].combo);
        ToggleRow(infoItems, "statusBar.memoryAndVram", "statusBar.memory", &StatusBarSettings::memory, readoutModes[1].combo);
        ToggleRow(infoItems, "statusBar.processorPower", "statusBar.processorPower", &StatusBarSettings::processorPower, readoutModes[4].combo);
        ToggleRow(infoItems, "statusBar.traffic", "statusBar.traffic", &StatusBarSettings::traffic, readoutModes[3].combo);
        ToggleRow(infoItems, "statusBar.diskIo", "statusBar.diskIo", &StatusBarSettings::diskIo, readoutModes[5].combo);
        for (auto& mode : readoutModes) BindReadoutMode(mode);
        auto timeNotification = leftItems;
        muxc::StackPanel controlCenter; controlCenter.Spacing(2);
        controlCenterSection.Content(controlCenter);
        ToggleRow(leftItems, "statusBar.inputMethod", "statusBar.inputMethod", &StatusBarSettings::inputMethod);
        ToggleRow(leftItems, "statusBar.clock", "statusBar.clock", &StatusBarSettings::clock);
        ToggleRow(leftItems, "statusBar.notifications", "statusBar.notifications", &StatusBarSettings::notifications);
        controlDisplay.Width(200);
        controlDisplayRow.Initialize(controlDisplay);
        controlDisplayRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        leftItems.Children().Append(controlDisplayRow.root);
        ToggleRow(leftItems, "statusBar.batteryPercentage", "statusBar.batteryPercentage", &StatusBarSettings::batteryPercentage);
        inputPanel.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        inputPanelRow.Initialize(inputPanel);
        ToggleRow(controlCenter, "statusBar.audioControls", "statusBar.audioControls", &StatusBarSettings::audioControls);
        ToggleRow(controlCenter, "statusBar.brightnessControls", "statusBar.brightnessControls", &StatusBarSettings::brightnessControls);
        ToggleRow(controlCenter, "statusBar.wifiControls", "statusBar.wifiControls", &StatusBarSettings::wifiControls);
        ToggleRow(controlCenter, "statusBar.bluetoothControls", "statusBar.bluetoothControls", &StatusBarSettings::bluetoothControls);
        ToggleRow(controlCenter, "statusBar.mediaControls", "statusBar.mediaControls", &StatusBarSettings::mediaControls);
        ToggleRow(controlCenter, "statusBar.powerControls", "statusBar.powerControls", &StatusBarSettings::powerControls);
        timeNotificationPosition.Width(200);
        timeNotificationPositionRow.Initialize(timeNotificationPosition);
        timeNotificationPositionRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        timeNotification.Children().Append(timeNotificationPositionRow.root);
        ToggleRow(timeNotification, "statusBar.clockShowSeconds", "statusBar.clockShowSeconds", &StatusBarSettings::clockShowSeconds);
        clockPanel.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        controlPanel.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        clockPanelRow.Initialize(clockPanel); controlPanelRow.Initialize(controlPanel);
        ToggleRow(clickBehavior, "statusBar.showDesktop", "statusBar.showDesktop", &StatusBarSettings::showDesktop);
        clickBehavior.Children().Append(clockPanelRow.root);
        clickBehavior.Children().Append(inputPanelRow.root);
        if (systemQuickSettings) clickBehavior.Children().Append(controlPanelRow.root);
        const auto positionSelection = timeNotificationPosition.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = timeNotificationPosition.SelectedIndex();
            if (selected < 0 || selected > 1) return;
            Emit([selected](auto& settings) { settings.timeNotificationRightAligned = selected == 1; });
        });
        revoke.push_back([control = timeNotificationPosition, positionSelection] { control.SelectionChanged(positionSelection); });
        const auto clockSelection = clockPanel.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = clockPanel.SelectedIndex();
            if (selected >= 0 && selected <= 1) Emit([selected](auto& settings) { settings.clockSystemPanel = selected == 1; });
            SyncBehaviorHint();
        });
        revoke.push_back([control = clockPanel, clockSelection] { control.SelectionChanged(clockSelection); });
        const auto controlSelection = controlPanel.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = controlPanel.SelectedIndex();
            if (systemQuickSettings && selected >= 0 && selected <= 1)
                Emit([selected](auto& settings) { settings.controlCenterSystemPanel = selected == 1; });
            SyncBehaviorHint();
        });
        revoke.push_back([control = controlPanel, controlSelection] { control.SelectionChanged(controlSelection); });
        const auto displaySelection = controlDisplay.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = controlDisplay.SelectedIndex();
            if (selected < 0 || selected > 2) return;
            Emit([selected](auto& settings) {
                settings.controlCenter = selected != 2;
                settings.controlCenterSingleIcon = selected == 1;
            });
        });
        revoke.push_back([control = controlDisplay, displaySelection] { control.SelectionChanged(displaySelection); });
        const auto inputSelection = inputPanel.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = inputPanel.SelectedIndex();
            if (selected >= 0 && selected <= 1)
                Emit([selected](auto& settings) { settings.inputMethodSystemPanel = selected == 1; });
        });
        revoke.push_back([control = inputPanel, inputSelection] { control.SelectionChanged(inputSelection); });
        independentAppearance.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        independentBody.Spacing(0);
        const auto appearanceLinkToken = dockAppearanceLink.Click([this](const auto&, const auto&) {
            if (active && navigate) navigate(SettingsRoute::ForPage(SettingsPage::Dock, "personalization.dockAppearance"));
        });
        revoke.push_back([control = dockAppearanceLink, appearanceLinkToken] { control.Click(appearanceLinkToken); });
        independentHost.Content(independentBody);
        independentHost.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        independentAppearance.Child(independentHost);
        muxc::StackPanel appearance;
        appearance.Spacing(0);
        muxc::Border appearanceGroup;
        Title(defaultThemeTitle);
        presenter_controls::InitializeSettingsGroup(appearanceGroup, defaultThemeTitle, appearance, style);
        independentBody.Children().Append(appearanceGroup);
        InitializeTheme(defaultTheme, appearance);

        muxc::StackPanel scenarios;
        scenarios.Spacing(0);
        Title(rulesTitle);
        rulesSection.Header(rulesTitle);
        rulesSection.Content(scenarios);
        rulesSection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        rulesSection.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        rulesSection.Padding({0, 0, 0, 0});
        rulesSection.IsExpanded(false);
        appearance.Children().Append(presenter_controls::SettingsDisclosureRow(rulesSection));
        monitorThemes = std::make_unique<BarMonitorThemeEditor>(localize, true,
            [this](const auto& target, auto theme, bool commit) {
                Emit([target, theme = std::move(theme)](auto& settings) {
                    auto& profile = target.role == BarMonitorRole::Last ?
                        settings.lastMonitorThemes : settings.otherMonitorThemes;
                    profile.At(target.scene) = theme;
                }, commit);
            });
        appearance.Children().Append(monitorThemes->Content());
        rulesHint.TextWrapping(mux::TextWrapping::Wrap); rulesHint.Opacity(.72); rulesHint.FontSize(12);
        InitializeRule(scenarios, "app.settings.taskbar_dynamic_maximized_window", "statusBar.maximizedWindow", &StatusBarSettings::maximizedWindow);
        rules.front()->theme.row.text.Children().Append(rulesHint);
        InitializeRule(scenarios, "app.settings.taskbar_dynamic_visible_window", "statusBar.appWindow", &StatusBarSettings::appWindow);
        calendarLinkRow.Initialize(calendarLink);
        relatedContent.Children().Append(calendarLinkRow.root);
        presenter_controls::UpdateSettingsSubrows(relatedContent, 0);
        root.Children().Append(relatedAppearance);
        const auto calendarToken = calendarLink.Click([this](const auto&, const auto&) {
            if (active && navigate) navigate(SettingsRoute::ForPage(SettingsPage::Calendar, "calendar.events"));
        });
        revoke.push_back([control = calendarLink, calendarToken] { control.Click(calendarToken); });
        for (const auto panel : {basic, layout, mergedContent, visibility, leftItems, infoItems, controlCenter, clickBehavior})
            presenter_controls::UpdateSettingsSubrows(panel, 0);
        auto token = edge.SelectionChanged([this](const auto&, const auto&) {
            const auto selected = edge.SelectedIndex();
            if (selected >= 0) Emit([selected](auto& settings) { settings.position = static_cast<DockPosition>(selected); });
        });
        revoke.push_back([control = edge, token] { control.SelectionChanged(token); });
        scalePreview.Initialize([this](double percent) {
            Emit([percent](auto& settings) { settings.scale = static_cast<float>(percent / 100.); }, false);
        });
        token = scale.ValueChanged([this](const auto&, const auto&) { ScaleChanged(scale.Value()); });
        revoke.push_back([control = scale, token] { control.ValueChanged(token); });
        token = scaleNumber.ValueChanged([this](const auto&, const auto&) { ScaleChanged(scaleNumber.Value()); });
        revoke.push_back([control = scaleNumber, token] { control.ValueChanged(token); });
        token = scaleReset.Click([this](const auto&, const auto&) { ScaleChanged(100); Flush(); });
        revoke.push_back([control = scaleReset, token] { control.Click(token); });
        for (mux::UIElement control : {scale.as<mux::UIElement>(), scaleNumber.as<mux::UIElement>()})
        {
            const auto pointer = control.PointerReleased([this](const auto&, const auto&) { Flush(); });
            revoke.push_back([control, pointer] { control.PointerReleased(pointer); });
            const auto focus = control.LostFocus([this](const auto&, const auto&) { Flush(); });
            revoke.push_back([control, focus] { control.LostFocus(focus); });
            const auto key = control.KeyUp([this](const auto&, const auto&) { Flush(); });
            revoke.push_back([control, key] { control.KeyUp(key); });
        }
        Localize();
    }
    void Flush()
    {
        defaultTheme.editor->Flush();
        for (auto& rule : rules) rule->theme.editor->Flush();
        monitorThemes->Flush();
        if (!scaleDirty) return;
        scalePreview.Cancel(); scaleDirty = false;
        const auto percent = scale.Value();
        Emit([percent](auto& settings) { settings.scale = static_cast<float>(percent / 100.); });
    }
    void RefreshThemes()
    {
        ThemeLibraryControls::RefreshBatch batch;
        defaultTheme.themes->Refresh(batch);
        for (auto& rule : rules) rule->theme.themes->Refresh(batch);
    }

    void SyncTheme(ThemeControl& control, const SurfaceTheme& theme, bool force, bool enabled = true)
    {
        control.combo.SelectedIndex(enabled ? StatusBarThemeSelection(theme.mode) + control.scene : 0);
        control.editor->SetValue(ResolveStatusBarAppearance(theme, globalAppearance), force);
        const auto editorVisibility = enabled && theme.mode == 4 ? mux::Visibility::Visible : mux::Visibility::Collapsed;
        control.editor->Content().Visibility(editorVisibility);
        control.themes->SaveContent().Visibility(editorVisibility);
    }
    void SyncBehaviorHint()
    {
        const auto placement = L("statusBar.systemPanelPlacement");
        clockPanelRow.SetText(L("statusBar.clockPanel"), value.clockSystemPanel ? placement : L"");
        controlPanelRow.SetText(L("statusBar.controlCenterPanel"),
            systemQuickSettings && value.controlCenterSystemPanel && !value.clockSystemPanel ? placement : L"");
        mux::Automation::AutomationProperties::SetHelpText(clockPanel, clockPanelRow.help.Text());
        mux::Automation::AutomationProperties::SetHelpText(controlPanel,
            systemQuickSettings && value.controlCenterSystemPanel ? placement : L"");
    }
    void SyncAppearanceContext()
    {
        const bool showStandaloneNotice = availability.anyMerged && !centralizedAppearance;
        const bool showCalendar = value.clock && !value.clockSystemPanel;
        relatedAppearanceRow.root.Visibility(showStandaloneNotice ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        calendarLinkRow.root.Visibility(showCalendar ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        relatedAppearance.Visibility(showStandaloneNotice || showCalendar ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        presenter_controls::UpdateSettingsSubrows(relatedContent, 0);
        relatedAppearanceRow.SetText(L("settings.bars.openDockAppearance"), L("statusBar.theme.mergedHint"));
        defaultTheme.row.SetText(L("app.settings.theme"), centralizedAppearance && availability.anyMerged
            ? L("statusBar.theme.mergedHint") : L"");
        mux::Automation::AutomationProperties::SetHelpText(defaultTheme.combo, defaultTheme.row.help.Text());
    }
    void SyncMaximizedApps()
    {
        const bool show = availability.statusExceptions == BarExceptionAccess::Available;
        maximizedAppsSection.Visibility(show ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        maximizedApps->SetAvailability(active && !closed, value.enabled && show);
    }
    void Sync(bool force = false)
    {
        syncing = true;
        for (auto& toggle : toggles) toggle->control.IsOn(value.*(toggle->member));
        edge.SelectedIndex(static_cast<int>(value.position));
        for (auto& mode : readoutModes)
            mode.combo.SelectedIndex(static_cast<int>(value.*(mode.field.member)));
        monitors.SetSelection(value.enabled ? BarMonitorVisibility(value.monitorScope, value.monitorVisibility) : 0);
        for (std::size_t index = 0; index < itemMonitors.size(); ++index)
        {
            auto& editor = itemMonitors[index];
            editor.SetSelection(value.itemMonitorVisibility.*(kStatusBarItemMonitorVisibilityFields[index].member));
            editor.row.SetEnabled(value.enabled);
        }
        maximizedApps->Apply(value.summonOnlyWhenMaximizedApps);
        SyncMaximizedApps();
        edgeRevealGesture.SelectedIndex(value.edgeRevealGesture);
        clockPanel.SelectedIndex(value.clockSystemPanel ? 1 : 0);
        controlPanel.SelectedIndex(systemQuickSettings && value.controlCenterSystemPanel ? 1 : 0);
        controlDisplay.SelectedIndex(!value.controlCenter ? 2 : value.controlCenterSingleIcon ? 1 : 0);
        inputPanel.SelectedIndex(value.inputMethodSystemPanel ? 1 : 0);
        const bool centeredAppName = value.foregroundAppName && value.foregroundAppNameCentered && !availability.allStatusMerged;
        foregroundAppNamePosition.SelectedIndex(!availability.allStatusMerged && value.foregroundAppNameCentered ? 1 : 0);
        timeNotificationPosition.SelectedIndex(value.timeNotificationRightAligned || centeredAppName ? 1 : 0);
        SyncBehaviorHint();
        if (!scaleDirty)
        {
            const double percent = presenter_controls::QuantizeNumericValue(value.scale * 100., 75, 300, 5);
            scale.Value(percent); presenter_controls::SyncNumberBoxValue(scaleNumber, percent); scaleReset.IsEnabled(percent != 100);
        }
        SyncTheme(defaultTheme, value.theme, force);
        for (auto& rule : rules)
        {
            const auto& current = value.*(rule->member);
            SyncTheme(rule->theme, current.theme, force, current.enabled);
        }
        edgeRow.SetEnabled(value.enabled);
        scaleRow.SetEnabled(value.enabled);
        edgeRevealGestureRow.SetEnabled(value.enabled);
        clockPanelRow.SetEnabled(value.enabled); controlPanelRow.SetEnabled(value.enabled);
        inputPanelRow.SetEnabled(value.enabled && value.inputMethod);
        foregroundAppNamePositionRow.SetEnabled(value.enabled && value.foregroundAppName && !availability.allStatusMerged);
        timeNotificationPositionRow.SetEnabled(value.enabled && !centeredAppName);
        controlDisplayRow.SetEnabled(value.enabled);
        for (auto& toggle : toggles)
            toggle->row.SetEnabled(toggle->member == &StatusBarSettings::enabled || (value.enabled &&
                (toggle->member != &StatusBarSettings::reserveScreenSpace ||
                    (!value.showOnlyWhenSummoned && !availability.allStatusMerged))));
        independentHost.IsEnabled(value.enabled);
        independentHost.Opacity(value.enabled ? 1.0 : .62);
        SyncAppearanceContext();

        syncing = false;
    }
    void LocalizeTheme(ThemeControl& control, const char* labelKey = "app.settings.theme")
    {
        control.row.SetText(L(labelKey));
        mux::Automation::AutomationProperties::SetName(control.combo, control.row.label.Text());
        control.combo.Items().Clear();
        if (control.scene) control.combo.Items().Append(winrt::box_value(L("appearance.scene.noOverride")));
        for (const auto& theme : kStatusBarThemeChoices)
            control.combo.Items().Append(winrt::box_value(L(theme.label)));
        control.editor->RefreshLocalizedText();
    }
    void Localize()
    {
        Flush();
        syncing = true;
        const auto on = winrt::box_value(L("app.interact.on"));
        const auto off = winrt::box_value(L("app.interact.off"));
        for (auto& toggle : toggles)
        {
            toggle->row.SetText(L(toggle->key), toggle->member == &StatusBarSettings::showOnlyWhenSummoned
                ? L("statusBar.showOnlyWhenSummoned.description") : toggle->member == &StatusBarSettings::reserveScreenSpace
                ? L("statusBar.reserveScreenSpace.description") : L"");
            if (toggle->showStateText)
            {
                toggle->control.OnContent(on);
                toggle->control.OffContent(off);
            }
            mux::Automation::AutomationProperties::SetName(toggle->control, toggle->row.label.Text());
            mux::Automation::AutomationProperties::SetHelpText(toggle->control, toggle->row.help.Text());
        }
        for (auto& mode : readoutModes)
        {
            const auto& field = mode.field;
            mux::Automation::AutomationProperties::SetName(mode.combo, L(field.label));
            mode.combo.Items().Clear();
            for (int index = 0; index < field.ChoiceCount(); ++index)
                mode.combo.Items().Append(winrt::box_value(L(field.ChoiceLabel(index))));
        }
        basicTitle.Text(L("settings.common.enableAndDisplays"));
        layoutTitle.Text(L("statusBar.layout"));
        maximizedApps->RefreshText();
        mergedTitle.Text(L("settings.bars.mergedSettings"));
        mux::Automation::AutomationProperties::SetName(mergedSection, mergedTitle.Text());
        visibilityTitle.Text(L("settings.dock.visibilityAndSummon"));
        edgeRevealGestureRow.SetText(L("settings.dock.edgeRevealGesture"));
        mux::Automation::AutomationProperties::SetName(edgeRevealGesture, edgeRevealGestureRow.label.Text());
        edgeRevealGesture.Items().Clear();
        for (const auto key : {"settings.dock.gestureSwipe", "settings.dock.gestureHover"})
            edgeRevealGesture.Items().Append(winrt::box_value(L(key)));
        clickTitle.Text(L("statusBar.clickBehavior"));
        leftSection.Header(winrt::box_value(L("statusBar.barItems")));
        infoSection.Header(winrt::box_value(L("statusBar.information")));
        controlCenterSection.Header(winrt::box_value(L("statusBar.controlCenterContent")));
        controlDisplayRow.SetText(L("statusBar.controlCenterDisplay"));
        mux::Automation::AutomationProperties::SetName(controlDisplay, controlDisplayRow.label.Text());
        controlDisplay.Items().Clear();
        for (const auto key : {"app.interact.shown", "statusBar.controlCenterSingleIcon", "app.interact.hidden"})
            controlDisplay.Items().Append(winrt::box_value(L(key)));
        timeNotificationPositionRow.SetText(L("statusBar.timeNotificationPosition"));
        mux::Automation::AutomationProperties::SetName(timeNotificationPosition, timeNotificationPositionRow.label.Text());
        timeNotificationPosition.Items().Clear();
        timeNotificationPosition.Items().Append(winrt::box_value(L("app.settings.taskbar_center")));
        timeNotificationPosition.Items().Append(winrt::box_value(L("app.dock.right")));
        foregroundAppNamePositionRow.SetText(L("statusBar.foregroundAppNamePosition"), L("statusBar.foregroundAppNamePositionHint"));
        mux::Automation::AutomationProperties::SetName(foregroundAppNamePosition, foregroundAppNamePositionRow.label.Text());
        mux::Automation::AutomationProperties::SetHelpText(foregroundAppNamePosition, foregroundAppNamePositionRow.help.Text());
        foregroundAppNamePosition.Items().Clear();
        foregroundAppNamePosition.Items().Append(winrt::box_value(L("statusBar.foregroundAppNameHead")));
        foregroundAppNamePosition.Items().Append(winrt::box_value(L("app.settings.taskbar_center")));
        clockPanelRow.SetText(L("statusBar.clockPanel")); controlPanelRow.SetText(L("statusBar.controlCenterPanel"));
        inputPanelRow.SetText(L("statusBar.inputMethodPanel"));
        mux::Automation::AutomationProperties::SetName(inputPanel, inputPanelRow.label.Text());
        inputPanel.Items().Clear();
        inputPanel.Items().Append(winrt::box_value(L("statusBar.panelCustom")));
        inputPanel.Items().Append(winrt::box_value(L("statusBar.panelSystemInput")));
        mux::Automation::AutomationProperties::SetName(clockPanel, clockPanelRow.label.Text());
        mux::Automation::AutomationProperties::SetName(controlPanel, controlPanelRow.label.Text());
        clockPanel.Items().Clear(); controlPanel.Items().Clear();
        clockPanel.Items().Append(winrt::box_value(L("statusBar.panelCustom")));
        clockPanel.Items().Append(winrt::box_value(L(systemQuickSettings ? "statusBar.panelSystemCalendar" : "statusBar.panelSystemDateTime")));
        controlPanel.Items().Append(winrt::box_value(L("statusBar.panelCustom")));
        if (systemQuickSettings) controlPanel.Items().Append(winrt::box_value(L("statusBar.panelSystemControls")));
        presenter_controls::ConfigureRestoreDefaultButton(scaleReset, L("app.settings.restore_default"));
        mux::Automation::AutomationProperties::SetName(scale, L("statusBar.scale"));
        mux::Automation::AutomationProperties::SetName(scaleNumber, L("statusBar.scale"));
        edgeRow.SetText(L("statusBar.position"));
        monitors.RefreshLocalizedText(localize);
        itemMonitorSection.Header(winrt::box_value(L("settings.dock.monitor")));
        for (std::size_t index = 0; index < itemMonitors.size(); ++index)
        {
            auto& editor = itemMonitors[index];
            const auto label = L(kStatusBarItemMonitorVisibilityFields[index].label);
            editor.RefreshLocalizedText(localize);
            editor.row.SetText(label);
            for (std::size_t role = 0; role < std::size(kBarMonitorRoleLabels); ++role)
                mux::Automation::AutomationProperties::SetName(editor.FocusTarget(static_cast<BarMonitorRole>(role)),
                    label + L" / " + L(kBarMonitorRoleLabels[role]));
        }
        scaleRow.SetText(L("statusBar.scale"));
        relatedTitle.Text(L("settings.common.relatedSettings"));
        calendarLinkRow.SetText(L("settings.calendar.page"), L("settings.related.calendar"));
        calendarLink.Content(winrt::box_value(L("start.openSettings")));
        dockAppearanceLink.Content(winrt::box_value(L("start.openSettings")));
        mergedSettings->RefreshLocalizedText();
        defaultThemeTitle.Text(L(centralizedAppearance ? "settings.nav.statusBar" : "statusBar.defaultAppearance"));
        rulesTitle.Text(L("settings.taskbar.scenarioOverrides"));
        mux::Automation::AutomationProperties::SetName(rulesSection, rulesTitle.Text());
        rulesHint.Text(L("statusBar.scenarioOverrides.description"));
        monitorThemes->LocalizeText();
        LocalizeTheme(defaultTheme);
        mux::Automation::AutomationProperties::SetName(defaultTheme.combo, defaultThemeTitle.Text());
        for (auto& rule : rules)
        {
            LocalizeTheme(rule->theme, rule->key.c_str());
            mux::Automation::AutomationProperties::SetHelpText(rule->theme.combo, rulesHint.Text());
        }
        edge.Items().Clear();
        for (auto key : {"app.dock.bottom", "app.dock.top"}) edge.Items().Append(winrt::box_value(L(key)));
        syncing = false; Sync();
    }
    void Close()
    {
        if (closed) return;
        mergedSettings->Flush(); mergedSettings->Close();
        Flush(); closed = true;
        SyncMaximizedApps();
        monitorThemes.reset();
        monitors.Close();
        for (auto& editor : itemMonitors) editor.Close();
        scalePreview.Close();
        defaultTheme.themes->Close();
        for (auto& rule : rules) rule->theme.themes->Close();
        defaultTheme.editor->Close();
        for (auto& rule : rules) rule->theme.editor->Close();
        for (auto& remove : revoke) remove(); revoke.clear();
        actions = {};
    }
};
StatusBarPagePresenter::StatusBarPagePresenter(std::function<std::wstring(std::string_view)> localize, const mux::Style& style,
    std::function<void(SettingsRoute)> navigate)
    : impl_(std::make_unique<Impl>(std::move(localize), style, std::move(navigate))) {}
StatusBarPagePresenter::~StatusBarPagePresenter() { Close(); }
void StatusBarPagePresenter::SetActions(DockPageActions actions)
{
    impl_->mergedSettings->SetActions(actions); impl_->actions = std::move(actions);
    const auto flush = [state = impl_.get()] {
        if (!state->active || state->closed || !state->hasSnapshot) return false;
        state->Flush();
        return true;
    };
    const auto changed = [state = impl_.get()] {
        state->RefreshThemes();
        state->monitorThemes->Refresh();
    };
    const auto configure = [&](ThemeLibraryControls& themes) {
        themes.SetChanged(changed);
        themes.SetActions(impl_->actions.themeLibrary, impl_->actions.themeAsync, flush);
    };
    configure(*impl_->defaultTheme.themes);
    for (auto& rule : impl_->rules) configure(*rule->theme.themes);
    impl_->monitorThemes->SetActions(impl_->actions.themeLibrary, impl_->actions.themeAsync,
        impl_->actions.advancedFeatureStatus, impl_->actions.openAdvancedFeatureUnlock, flush, changed);
}
mux::UIElement StatusBarPagePresenter::Content() const
{
    impl_->centralizedAppearance = false;
    impl_->defaultThemeTitle.Text(impl_->L("statusBar.defaultAppearance"));
    impl_->SyncAppearanceContext();
    uint32_t index = 0;
    if (!impl_->root.Children().IndexOf(impl_->appearanceRoot, index))
    {
        impl_->root.Children().IndexOf(impl_->relatedAppearance, index);
        impl_->root.Children().InsertAt(index, impl_->appearanceRoot);
    }
    return impl_->root;
}
mux::UIElement StatusBarPagePresenter::AppearanceContent() const
{
    impl_->centralizedAppearance = true;
    impl_->defaultThemeTitle.Text(impl_->L("settings.nav.statusBar"));
    impl_->SyncAppearanceContext();
    uint32_t index = 0;
    if (impl_->root.Children().IndexOf(impl_->appearanceRoot, index))
        impl_->root.Children().RemoveAt(index);
    return impl_->appearanceRoot;
}
void StatusBarPagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    if (impl_->closed) return;
    const bool replaceSession = !impl_->hasSnapshot || impl_->generation != snapshot.generation;
    const int monitorCount = GetSystemMetrics(SM_CMONITORS);
    if (!replaceSession && impl_->generalRevision == snapshot.domainRevisions.general &&
        impl_->personalizationRevision == snapshot.domainRevisions.personalization && impl_->dockRevision == snapshot.domainRevisions.dock &&
        impl_->monitorCount == monitorCount) return;
    if (replaceSession)
    { impl_->scalePreview.Cancel(); impl_->scaleDirty = false; }
    impl_->generation = snapshot.generation;
    impl_->defaultTheme.themes->SetGeneration(snapshot.generation);
    for (auto& rule : impl_->rules) rule->theme.themes->SetGeneration(snapshot.generation);
    impl_->value = snapshot.values.general.statusBar;
    const auto& bar = impl_->value;
    impl_->monitorOverrides->Update(bar.lastMonitorOverride, bar.otherMonitorOverride, bar.MonitorLayout(BarMonitorRole::First),
        bar.MonitorLayout(BarMonitorRole::Last), bar.MonitorLayout(BarMonitorRole::Other));
    impl_->availability = ResolveBarSettingsAvailability(snapshot.values.general.dockEnabled, snapshot.values.dock,
        snapshot.values.general.statusBar, monitorCount);
    impl_->monitorCount = monitorCount;
    impl_->mergedSettings->Update(snapshot);
    impl_->mergedSection.Visibility(impl_->availability.anyMerged
        ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    impl_->dockRevision = snapshot.domainRevisions.dock;
    impl_->globalAppearance = snapshot.values.personalization;
    impl_->monitorThemes->Update(snapshot);
    impl_->Sync(replaceSession);
    impl_->syncing = true;
    ThemeLibraryControls::RefreshBatch batch;
    impl_->defaultTheme.themes->SyncSelection(StatusBarThemeSelection(impl_->value.theme.mode), snapshot.values, batch);
    for (auto& rule : impl_->rules)
    {
        const auto& current = impl_->value.*rule->member;
        rule->theme.themes->SyncSelection(current.enabled ? StatusBarThemeSelection(current.theme.mode) + 1 : 0, snapshot.values, batch);
    }
    impl_->syncing = false;
    impl_->generalRevision = snapshot.domainRevisions.general;
    impl_->personalizationRevision = snapshot.domainRevisions.personalization;
    impl_->hasSnapshot = true;
}
void StatusBarPagePresenter::RefreshLocalizedText()
{
    impl_->Localize(); impl_->monitorOverrides->Refresh(); impl_->defaultTheme.themes->LocalizeText();
    for (auto& rule : impl_->rules) rule->theme.themes->LocalizeText();
}
void StatusBarPagePresenter::Activate(std::string_view focusId)
{
    impl_->active = true;
    impl_->SyncMaximizedApps();
    impl_->monitorThemes->Refresh();
    impl_->monitorOverrides->Refresh();
    impl_->RefreshThemes();
    if (focusId == "statusBar.cpu" || focusId == "statusBar.gpu" ||
        focusId == "statusBar.memory" || focusId == "statusBar.traffic" ||
        focusId == "statusBar.processorPower" || focusId == "statusBar.diskIo")
        impl_->infoSection.IsExpanded(true);
    for (const auto& mode : impl_->readoutModes)
        if (mode.field.label == focusId) impl_->infoSection.IsExpanded(true);
}
void StatusBarPagePresenter::Deactivate()
{
    impl_->mergedSettings->Flush(); impl_->Flush(); impl_->active = false;
    impl_->SyncMaximizedApps();
}
void StatusBarPagePresenter::Close() { impl_->Close(); }
mux::FrameworkElement StatusBarPagePresenter::FocusTarget(
    std::string_view focusId, SettingsFocusPrerequisite* prerequisite) const
{
    if (prerequisite) *prerequisite = {};
    mux::FrameworkElement result{nullptr};
    RegisterFocusTargets([&](std::string id, const mux::FrameworkElement& target) {
        if (id == focusId) result = target;
    });
    if (!result) return nullptr;
    const auto enablingTarget = [&](bool StatusBarSettings::* member) -> mux::FrameworkElement {
        for (const auto& toggle : impl_->toggles)
        {
            if (toggle->member != member) continue;
            if (prerequisite)
            {
                prerequisite->messageKey = "settings.search.prerequisite.enable";
                prerequisite->controlName = toggle->row.label.Text().c_str();
            }
            // The centralized editor does not mount the behavior-page switch.
            // Keep prerequisite navigation on a visible card in this page.
            return impl_->centralizedAppearance ? impl_->defaultTheme.row.root.as<mux::FrameworkElement>()
                : toggle->control.as<mux::FrameworkElement>();
        }
        return result;
    };
    // Sync disables these rows through their ContentControl hosts. Inspect the
    // same model prerequisites, rather than IsEnabled on the non-Control row.
    if (focusId != "statusBar.enable" && focusId != "statusBar.monitor" && !impl_->value.enabled)
        return enablingTarget(&StatusBarSettings::enabled);
    if (focusId == "statusBar.summonOnlyWhenMaximizedApps" || focusId == "statusBar.reserveScreenSpace")
    {
        if (focusId == "statusBar.summonOnlyWhenMaximizedApps")
        {
            if (impl_->availability.statusExceptions == BarExceptionAccess::Available)
                return impl_->maximizedApps->FocusTarget(false);
            if (impl_->availability.statusExceptions == BarExceptionAccess::MonitorOverride)
            {
                if (prerequisite)
                {
                    prerequisite->messageKey = "settings.search.prerequisite.dependency";
                    prerequisite->controlName = impl_->L("settings.bar.monitorOverrides");
                }
                return impl_->monitorOverrides->Content();
            }
        }
        if (impl_->value.showOnlyWhenSummoned)
        {
            auto toggle = enablingTarget(&StatusBarSettings::showOnlyWhenSummoned);
            if (prerequisite) prerequisite->messageKey = "settings.search.prerequisite.disable";
            return toggle;
        }
        if (impl_->availability.allStatusMerged)
        {
            if (prerequisite)
            {
                prerequisite->messageKey = "settings.search.prerequisite.dependency";
                prerequisite->controlName = impl_->edgeRow.label.Text().c_str();
            }
            return impl_->edge;
        }
        if (focusId == "statusBar.summonOnlyWhenMaximizedApps")
            return enablingTarget(&StatusBarSettings::reserveScreenSpace);
    }
    if (focusId == "statusBar.inputMethodPanel" && !impl_->value.inputMethod)
        return enablingTarget(&StatusBarSettings::inputMethod);
    if (focusId == "statusBar.foregroundAppNamePosition" && !impl_->value.foregroundAppName)
        return enablingTarget(&StatusBarSettings::foregroundAppName);
    if (result && (focusId == "statusBar.mergedBarHeight" || focusId == "statusBar.mergedCenterWidthScalePercent") &&
        !impl_->availability.anyMerged && prerequisite)
    {
        // A merged bar depends on both bars' current layout, not just an
        // on/off choice. Keep the existing position target and explain that
        // dependency only when navigation actually requests this setting.
        prerequisite->messageKey = "settings.search.prerequisite.dependency";
        prerequisite->controlName = impl_->edgeRow.label.Text().c_str();
    }
    return result;
}
void StatusBarPagePresenter::RegisterFocusTargets(const std::function<void(std::string, const mux::FrameworkElement&)>& target) const
{
    target("statusBar.position", impl_->edgeRow.root); target("statusBar.monitor", impl_->monitors.FocusTarget());
    target("statusBar.scale", impl_->scaleRow.root);
    target("statusBar.summonOnlyWhenMaximizedApps", impl_->maximizedAppsSection);
    target("statusBar.edgeRevealGesture", impl_->edgeRevealGestureRow.root);
    target("statusBar.mergedBarHeight", impl_->availability.anyMerged
        ? impl_->mergedSettings->HeightFocusTarget().as<mux::FrameworkElement>() : impl_->edgeRow.root);
    target("statusBar.mergedCenterWidthScalePercent", impl_->availability.anyMerged
        ? impl_->mergedSettings->WidthFocusTarget().as<mux::FrameworkElement>() : impl_->edgeRow.root);
    target("statusBar.clockPanel", impl_->clockPanelRow.root);
    target("statusBar.inputMethodPanel", impl_->inputPanelRow.root);
    target("statusBar.timeNotificationPosition", impl_->timeNotificationPositionRow.root);
    target("statusBar.foregroundAppNamePosition", impl_->foregroundAppNamePositionRow.root);
    target("statusBar.controlCenterDisplay", impl_->controlDisplayRow.root);
    if (impl_->systemQuickSettings) target("statusBar.controlCenterPanel", impl_->controlPanelRow.root);
    target("statusBar.theme", impl_->defaultTheme.row.root);
    for (auto& rule : impl_->rules) target(rule->focus, rule->theme.combo);
    for (auto& toggle : impl_->toggles) target(toggle->focus, toggle->row.root);
    for (auto& mode : impl_->readoutModes) target(mode.field.label, mode.combo);
}
}
