#include "pch.h"
#include "dock/dock_settings_rules.h"
#include <algorithm>
#include "settings/bar_settings_rules.h"
#include "settings/bar_display_mode.h"
#include "settings/settings_snapshot.h"
#include "desktop_style_page_presenter.h"
#include "bar_monitor_visibility_editor.h"
#include "settings_presenter_controls.h"
#include "desktop/desktop_style_presets.h"
#include "dock/dock_collection_icon_rules.h"
#include "dock/merged_dock_presentation.h"
#include "system/status_bar/status_bar_view.h"
#include "system/status_bar/status_bar_layout.h"

#include <array>
#include <cmath>
#include <shellapi.h>
#include <vector>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace muxmi = winrt::Microsoft::UI::Xaml::Media::Imaging;
using presenter_controls::SettingRow;

namespace
{
constexpr std::array<std::string_view, 5> kPresets{
    "native", "taskbar-dock", "island", "merged", "side"};
constexpr double kPreviewWidth = 960, kPreviewHeight = 540;
constexpr double kPreviewStatusHeight = 32, kPreviewDockHeight = 64;

muxc::Border PreviewSurface()
{
    return mux::Markup::XamlReader::Load(
        LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource SolidBackgroundFillColorSecondaryBrush}" BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}" BorderThickness="1" CornerRadius="8" />)")
        .as<muxc::Border>();
}

bool IsHighContrastEnabled() noexcept
{
    HIGHCONTRASTW state{};
    state.cbSize = sizeof(state);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0) &&
        (state.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

DockPosition NativeTaskbarPosition() noexcept
{
    APPBARDATA taskbar{};
    taskbar.cbSize = sizeof(taskbar);
    if (!SHAppBarMessage(ABM_GETTASKBARPOS, &taskbar)) return DockPosition::Bottom;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromRect(&taskbar.rc, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return DockPosition::Bottom;
    if (taskbar.rc.right - taskbar.rc.left > taskbar.rc.bottom - taskbar.rc.top)
        return std::abs(taskbar.rc.top - monitor.rcMonitor.top) < std::abs(taskbar.rc.bottom - monitor.rcMonitor.bottom)
            ? DockPosition::Top : DockPosition::Bottom;
    return std::abs(taskbar.rc.left - monitor.rcMonitor.left) < std::abs(taskbar.rc.right - monitor.rcMonitor.right)
        ? DockPosition::Left : DockPosition::Right;
}

muxc::FontIcon PreviewGlyph(std::wstring_view glyph, double size)
{
    muxc::FontIcon icon;
    icon.Glyph(winrt::hstring(glyph));
    icon.FontSize(size);
    return icon;
}

// The real Dock draws its Start control as four panes, without a font glyph.
muxc::Grid PreviewStartIcon(double size, bool highContrast)
{
    muxc::Grid icon;
    icon.Width(size); icon.Height(size);
    icon.ColumnSpacing(size * .09); icon.RowSpacing(size * .09);
    for (int i = 0; i != 2; ++i)
    {
        icon.ColumnDefinitions().Append(muxc::ColumnDefinition{});
        icon.RowDefinitions().Append(muxc::RowDefinition{});
    }
    for (int i = 0; i != 4; ++i)
    {
        auto pane = mux::Markup::XamlReader::Load(LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource TextFillColorPrimaryBrush}" />)").as<muxc::Border>();
        if (!highContrast) pane.Background(muxm::SolidColorBrush(winrt::Windows::UI::Color{255, 0, 120, 214}));
        muxc::Grid::SetRow(pane, i / 2); muxc::Grid::SetColumn(pane, i % 2);
        icon.Children().Append(pane);
    }
    return icon;
}

mux::UIElement PreviewAppIcon(std::wstring_view asset, std::wstring_view fallback, bool highContrast, double size = 40)
{
    if (highContrast) return PreviewGlyph(fallback, size * .8);
    muxmi::SvgImageSource source;
    source.UriSource(winrt::Windows::Foundation::Uri(winrt::hstring(asset)));
    muxc::Image image;
    image.Source(source);
    image.Width(size); image.Height(size);
    image.Stretch(muxm::Stretch::Uniform);
    return image;
}

muxc::FontIcon PreviewFluentGlyph(std::wstring_view glyph, double size = 18)
{
    auto icon = PreviewGlyph(glyph, size);
    icon.FontFamily(muxm::FontFamily(L"ms-appx:///Assets/Fonts/FluentSystemIcons-Regular.ttf#FluentSystemIcons-Regular"));
    return icon;
}

muxc::Viewbox FitPreviewContent(const mux::UIElement& child, mux::HorizontalAlignment alignment)
{
    muxc::Viewbox view;
    view.Child(child);
    view.Stretch(muxm::Stretch::Uniform);
    view.StretchDirection(muxc::StretchDirection::DownOnly);
    view.HorizontalAlignment(alignment);
    view.VerticalAlignment(mux::VerticalAlignment::Center);
    return view;
}

void ConfigureText(const muxc::TextBlock& text, bool heading = false)
{
    text.TextWrapping(mux::TextWrapping::Wrap);
    if (heading)
        text.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    else
        text.Opacity(.72);
}
} // namespace

struct DesktopStylePagePresenter::Impl
{
    using ReadToggle = std::function<bool(const GeneralSettings&, const DockSettings&)>;
    using ReadChoice = std::function<int(const GeneralSettings&, const DockSettings&)>;
    struct Toggle
    {
        std::string key, help, focus;
        muxc::ToggleSwitch control;
        SettingRow row;
        ReadToggle read, enabled;
    };
    struct Choice
    {
        std::string key, help, focus;
        std::vector<std::string> options;
        muxc::ComboBox control;
        SettingRow row;
        ReadChoice read;
        ReadToggle enabled;
    };
    struct Section
    {
        std::string key;
        muxc::TextBlock title;
        muxc::StackPanel content;
    };
    struct RelatedLink
    {
        std::string key;
        std::string help;
        std::vector<std::string> focusIds;
        muxc::Button control;
        presenter_controls::SettingRow row;
    };
    // No asynchronous completion retains the presenter or an editor control.
    struct ConfirmationGate
    {
        bool alive = true, active = false, pending = false;
        std::uint64_t generation = 0, serial = 0;
    };

    LocalizeCallback localize;
    ApplyPresetCallback applyPreset;
    std::function<void(SettingsRoute)> navigate;
    DockPageActions actions;
    muxc::StackPanel root;
    muxc::GridView presets;
    muxc::ComboBox presetMonitor;
    BarMonitorRole selectedRole = BarMonitorRole::First;
    muxc::ComboBox presetDockMode, presetStatusMode;
    SettingRow presetMonitorRow, presetDockModeRow, presetStatusModeRow;
    muxc::StackPanel companionOptions;
    muxc::ComboBox companionPosition, companionForm;
    SettingRow companionPositionRow, companionFormRow;
    muxc::TextBlock presetChanges, presetsTitle;
    muxc::Button apply;
    muxc::Expander changes;
    muxc::StackPanel presetDetails;
    struct PresetCard
    {
        muxc::GridViewItem item;
        muxc::Border surface, wallpaper;
        muxc::Grid layout;
        muxc::TextBlock title, description;
    };
    std::array<PresetCard, kPresets.size()> presetCards;
    // This is a layout illustration, not a live desktop view. Query the
    // Windows-owned edge once when the page is created, never per snapshot.
    const DockPosition nativeTaskbarPosition = NativeTaskbarPosition();
    std::vector<std::unique_ptr<Section>> sections;
    std::vector<std::unique_ptr<Toggle>> toggles;
    std::vector<std::unique_ptr<Choice>> choices;
    BarMonitorVisibilityEditor dockMonitors, statusBarMonitors;
    std::vector<RelatedLink> relatedLinks;
    std::vector<std::function<void()>> revoke;
    std::shared_ptr<ConfirmationGate> gate = std::make_shared<ConfirmationGate>();
    GeneralSettings general;
    DockSettings dock;
    SettingsRoute lastRoute;
    int monitorCount = 0;
    std::uint64_t generation = 0, generalRevision = 0, dockRevision = 0, systemTaskbarRevision = 0;
    bool syncing = false, closed = false, active = false, hasSnapshot = false, hasRoute = false;

    std::wstring L(std::string_view key) const
    {
        return localize ? localize(key) : std::wstring{};
    }
    bool CanEdit() const noexcept
    {
        return !closed && !syncing && active && hasSnapshot && generation != 0;
    }
    static bool DockEnabled(const GeneralSettings& value, const DockSettings&)
    {
        return value.dockEnabled;
    }
    static bool BarEnabled(const GeneralSettings& value, const DockSettings&)
    {
        return value.statusBar.enabled;
    }
    muxc::StackPanel Card(const mux::Style& style)
    {
        muxc::Border border;
        if (style) border.Style(style);
        muxc::StackPanel content;
        content.Spacing(16);
        border.Child(content);
        root.Children().Append(presenter_controls::SettingsSection(presetsTitle, border));
        return content;
    }
    muxc::StackPanel AddSection(const mux::Style& style, const char* key)
    {
        auto section = std::make_unique<Section>();
        section->key = key;
        ConfigureText(section->title, true);
        muxc::Border group;
        const auto surface = presenter_controls::InitializeSettingsGroup(
            group, section->title, section->content, style);
        if (std::string_view(key) == "settings.common.relatedSettings")
            surface.Padding({0, 0, 0, 0});
        root.Children().Append(group);
        const auto content = section->content;
        sections.push_back(std::move(section));
        return content;
    }
    void AddRelatedLink(const muxc::StackPanel& parent, std::string key, std::string help,
        SettingsRoute route, std::vector<std::string> focusIds)
    {
        RelatedLink link;
        link.key = std::move(key);
        link.help = std::move(help);
        link.focusIds = std::move(focusIds);
        link.row.Initialize(link.control, 0.0);
        link.row.SetControlAlignment(mux::HorizontalAlignment::Right);
        presenter_controls::StyleSettingsSubrow(link.row.root, parent.Children().Size() == 0, 0.0);
        const auto control = link.control;
        const auto token = control.Click([this, route = std::move(route)](const auto&, const auto&) {
            if (CanEdit() && navigate) navigate(route);
        });
        revoke.push_back([control, token] { control.Click(token); });
        parent.Children().Append(link.row.root);
        relatedLinks.push_back(std::move(link));
    }
    void EmitGeneral(DockPageActions::GeneralEdit edit)
    {
        if (CanEdit() && actions.updateGeneral)
            actions.updateGeneral(generation, SettingsUpdateMode::PreviewAndCommit, std::move(edit));
    }
    void EmitDock(DockPageActions::DockEdit edit)
    {
        if (CanEdit() && actions.updateDock)
            actions.updateDock(generation, SettingsUpdateMode::PreviewAndCommit, std::move(edit));
    }
    void AddToggle(const muxc::StackPanel& parent, const char* key,
        std::string_view help, const char* focus, ReadToggle read,
        std::function<void(bool)> write, ReadToggle enabled = {})
    {
        auto toggle = std::make_unique<Toggle>();
        toggle->key = key;
        toggle->help = help;
        toggle->focus = focus;
        toggle->read = std::move(read);
        toggle->enabled = std::move(enabled);
        toggle->row.Initialize(toggle->control);
        toggle->row.SetControlAlignment(mux::HorizontalAlignment::Right);
        parent.Children().Append(toggle->row.root);
        const auto control = toggle->control;
        const auto token = control.Toggled([this, control, write = std::move(write)](const auto&, const auto&) {
            if (CanEdit()) write(control.IsOn());
        });
        revoke.push_back([control, token] { control.Toggled(token); });
        toggles.push_back(std::move(toggle));
    }
    void AddChoice(const muxc::StackPanel& parent, const char* key,
        std::string_view help, const char* focus, std::vector<std::string> options,
        ReadChoice read, std::function<void(int)> write, ReadToggle enabled = {})
    {
        auto choice = std::make_unique<Choice>();
        choice->key = key;
        choice->help = help;
        choice->focus = focus;
        choice->options = std::move(options);
        choice->read = std::move(read);
        choice->enabled = std::move(enabled);
        choice->control.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        choice->row.Initialize(choice->control);
        parent.Children().Append(choice->row.root);
        const auto control = choice->control;
        const auto count = static_cast<int>(choice->options.size());
        const auto token = control.SelectionChanged([this, control, count, write = std::move(write)](const auto&, const auto&) {
            const int index = control.SelectedIndex();
            if (CanEdit() && index >= 0 && index < count) write(index);
        });
        revoke.push_back([control, token] { control.SelectionChanged(token); });
        choices.push_back(std::move(choice));
    }
    void ConfirmDisableDock()
    {
        // Restore the switch while the host-owned dialog decides the action.
        Sync();
        if (!CanEdit() || !actions.confirm || !actions.updateGeneral || gate->pending) return;
        gate->pending = true;
        const auto serial = ++gate->serial;
        const auto expectedGeneration = generation;
        const std::weak_ptr<ConfirmationGate> weak = gate;
        const auto update = actions.updateGeneral;
        actions.confirm(generation, L("settings.dock.disableConfirm.title"),
            L("settings.dock.disableConfirm.description"),
            [weak, update, serial, expectedGeneration](bool confirmed) {
                const auto state = weak.lock();
                if (!state || state->serial != serial) return;
                state->pending = false;
                if (!confirmed || !state->alive || !state->active || state->generation != expectedGeneration) return;
                update(expectedGeneration, SettingsUpdateMode::PreviewAndCommit,
                    [](GeneralSettings& settings) { settings.dockEnabled = false; });
            });
    }

    Impl(LocalizeCallback callback, const mux::Style& style, ApplyPresetCallback applyCallback)
        : localize(std::move(callback)), applyPreset(std::move(applyCallback))
    {
        root.Spacing(presenter_controls::kSettingsSectionSpacing);
        const auto presetCard = Card(style);
        presetMonitor.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        presetMonitorRow.Initialize(presetMonitor);
        presenter_controls::StyleSettingsSubrow(presetMonitorRow.root, true, 0);
        presetCard.Children().Append(presetMonitorRow.root);
        const auto monitorToken = presetMonitor.SelectionChanged([this](const auto&, const auto&) {
            const int index = presetMonitor.SelectedIndex();
            if (!CanEdit() || index < 0 || index >= static_cast<int>(std::size(kBarMonitorRoleLabels))) return;
            const auto role = static_cast<BarMonitorRole>(index);
            if (!AllowRole(role))
            {
                UpdatePreset();
                return;
            }
            selectedRole = role;
            UpdatePreset();
            RefreshPreviews();
        });
        revoke.push_back([control = presetMonitor, monitorToken] { control.SelectionChanged(monitorToken); });
        presets.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        presets.SelectionMode(muxc::ListViewSelectionMode::Single);
        presets.IsTabStop(true);
        presets.Padding({0, 0, 0, 0});
        presets.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        presets.ItemsPanel(mux::Markup::XamlReader::Load(LR"(<ItemsPanelTemplate xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"><Grid ColumnSpacing="8" RowSpacing="8" /></ItemsPanelTemplate>)").as<muxc::ItemsPanelTemplate>());
        muxc::ScrollViewer::SetHorizontalScrollBarVisibility(presets, muxc::ScrollBarVisibility::Disabled);
        muxc::ScrollViewer::SetVerticalScrollBarVisibility(presets, muxc::ScrollBarVisibility::Disabled);
        muxc::ScrollViewer::SetHorizontalScrollMode(presets, muxc::ScrollMode::Disabled);
        muxc::ScrollViewer::SetVerticalScrollMode(presets, muxc::ScrollMode::Disabled);
        BuildPresetCards();
        presetCard.Children().Append(presets);
        companionOptions.Spacing(8);
        companionPosition.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        companionForm.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        companionPositionRow.Initialize(companionPosition);
        companionFormRow.Initialize(companionForm);
        companionOptions.Children().Append(companionPositionRow.root);
        companionOptions.Children().Append(companionFormRow.root);
        const auto addMode = [this](const muxc::ComboBox& control, SettingRow& row, bool status) {
            control.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            row.Initialize(control);
            companionOptions.Children().Append(row.root);
            const auto token = control.SelectionChanged([this, control, status](const auto&, const auto&) {
                const int index = control.SelectedIndex();
                const auto field = ModeField(status);
                if (!CanEdit() || !field || index < 0 || index >= static_cast<int>(kBarDisplayLabels.size())) return;
                PresetBarVisibility flags;
                SetBarDisplayMode(flags, static_cast<BarDisplayMode>(index));
                SaveOption(field, flags);
            });
            revoke.push_back([control, token] { control.SelectionChanged(token); });
        };
        addMode(presetDockMode, presetDockModeRow, false);
        addMode(presetStatusMode, presetStatusModeRow, true);
        presenter_controls::UpdateSettingsSubrows(companionOptions, 0);
        presetCard.Children().Append(companionOptions);
        const auto positionToken = companionPosition.SelectionChanged([this](const auto&, const auto&) {
            const int index = companionPosition.SelectedIndex();
            if (index >= 0 && index <= 3)
                SaveOption(&DesktopStyleOptions::companionPosition, static_cast<DockPosition>(index));
        });
        const auto formToken = companionForm.SelectionChanged([this](const auto&, const auto&) {
            if (companionForm.SelectedIndex() >= 0)
                SaveOption(&DesktopStyleOptions::companionAttached, companionForm.SelectedIndex() == 1);
        });
        revoke.push_back([control = companionPosition, positionToken] { control.SelectionChanged(positionToken); });
        revoke.push_back([control = companionForm, formToken] { control.SelectionChanged(formToken); });
        presetDetails.Spacing(12);
        presetCard.Children().Append(presetDetails);
        ConfigureText(presetChanges);
        presetChanges.FontSize(13);
        changes.Content(presetChanges);
        changes.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        changes.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        presetDetails.Children().Append(changes);
        apply.HorizontalAlignment(mux::HorizontalAlignment::Right);
        apply.UseSystemFocusVisuals(true);
        if (const auto resource = mux::Application::Current().Resources().TryLookup(winrt::box_value(L"AccentButtonStyle")))
            if (const auto accent = resource.try_as<mux::Style>()) apply.Style(accent);
        presetDetails.Children().Append(apply);
        const auto sizeToken = presets.SizeChanged([this](const auto&, const mux::SizeChangedEventArgs& event) {
            if (!closed) ArrangePresets(event.NewSize().Width);
        });
        revoke.push_back([control = presets, sizeToken] { control.SizeChanged(sizeToken); });
        const auto loadedToken = presets.Loaded([this](const auto&, const auto&) {
            if (!closed) ArrangePresets(presets.ActualWidth());
        });
        revoke.push_back([control = presets, loadedToken] { control.Loaded(loadedToken); });
        const auto themeToken = root.ActualThemeChanged([this](const auto&, const auto&) {
            if (!closed) RefreshPreviews();
        });
        revoke.push_back([control = root, themeToken] { control.ActualThemeChanged(themeToken); });
        ArrangePresets(0);
        auto token = presets.SelectionChanged([this](const auto&, const auto&) {
            if (!closed && !syncing) UpdatePreset();
        });
        revoke.push_back([control = presets, token] { control.SelectionChanged(token); });
        token = apply.Click([this](const auto&, const auto&) {
            const int index = presets.SelectedIndex();
            if (!CanEdit() || !applyPreset || index < 0 || index >= static_cast<int>(kPresets.size()) ||
                !AllowRole(selectedRole)) return;
            const auto target = PresetTarget();
            applyPreset(std::string(kPresets[static_cast<std::size_t>(index)]), target,
                DesktopStyleDockVisible(general, dock, target, monitorCount));
        });
        revoke.push_back([control = apply, token] { control.Click(token); });
        const auto dockCard = AddSection(style, "settings.dock.dock");
        AddToggle(dockCard, "app.dock.enable", "", "desktopStyle.dock.enable", DockEnabled,
            [this](bool enabled) {
                if (!enabled && general.dockEnabled) ConfirmDisableDock();
                else EmitGeneral([enabled](auto& settings) { settings.dockEnabled = enabled; });
            });
        const std::vector<std::string> modes(kBarDisplayLabels.begin(), kBarDisplayLabels.end());
        AddChoice(dockCard, "settings.bars.dockMode", "settings.bars.displayMode.description", "desktopStyle.dock.displayMode", modes,
            [](const auto&, const auto& value) { return static_cast<int>(GetBarDisplayMode(value)); },
            [this](int index) { EmitDock([index](auto& value) { SetBarDisplayMode(value, static_cast<BarDisplayMode>(index)); }); }, DockEnabled);
        AddChoice(dockCard, "app.settings.dock_position", "", "desktopStyle.dock.position",
            {"app.dock.bottom", "app.dock.top", "app.dock.left", "app.dock.right"},
            [](const auto&, const auto& value) { return static_cast<int>(value.position); },
            [this](int index) { EmitDock([index](auto& value) { value.position = static_cast<DockPosition>(index); }); }, DockEnabled);
        AddChoice(dockCard, "app.dock.layout", "", "desktopStyle.dock.layout",
            {"app.dock.island", "app.dock.edge"},
            [](const auto&, const auto& value) { return value.edgeAttached ? 1 : 0; },
            [this](int index) { EmitDock([index](auto& value) { value.edgeAttached = index == 1; }); }, DockEnabled);
        dockMonitors.Initialize([this](int selected) {
            if (!CanEdit() || !actions.invokeHost) return;
            if (selected == 0)
                ConfirmDisableDock();
            else
                actions.invokeHost(generation, {.action = SettingsHostActions::Action::SetDockMonitorVisibility,
                    .barMonitorVisibility = selected});
        });
        dockCard.Children().Append(dockMonitors.row.root);

        AddToggle(dockCard, "settings.dock.allowDesktopContentOverlap", "settings.dock.allowDesktopContentOverlap.description",
            "desktopStyle.dock.allowDesktopContentOverlap",
            [](const auto&, const auto& value) {
                return !value.allowDesktopContentOverlap;
            }, [this](bool enabled) {
                EmitDock([enabled](auto& value) {
                    value.allowDesktopContentOverlap = !enabled;
                });
            }, [](const auto& settings, const auto& value) {
                return settings.dockEnabled && !value.showOnlyWhenSummoned;
            });

        const auto barCard = AddSection(style, "settings.nav.statusBar");
        AddToggle(barCard, "statusBar.enabled", "", "desktopStyle.statusBar.enable", BarEnabled,
            [this](bool enabled) { EmitGeneral([enabled](auto& value) { value.statusBar.enabled = enabled; }); });
        AddChoice(barCard, "settings.bars.statusMode", "settings.bars.displayMode.description", "desktopStyle.statusBar.displayMode", modes,
            [](const auto& settings, const auto&) { return static_cast<int>(GetBarDisplayMode(settings.statusBar)); },
            [this](int index) { EmitGeneral([index](auto& value) { SetBarDisplayMode(value.statusBar, static_cast<BarDisplayMode>(index)); }); },
            [](const auto& settings, const auto& value) {
                return settings.statusBar.enabled && !ResolveBarSettingsAvailability(
                    settings.dockEnabled, value, settings.statusBar, GetSystemMetrics(SM_CMONITORS)).allStatusMerged;
            });
        AddChoice(barCard, "statusBar.position", "", "desktopStyle.statusBar.position",
            {"app.dock.bottom", "app.dock.top"},
            [](const auto& value, const auto&) { return static_cast<int>(value.statusBar.position); },
            [this](int index) { EmitGeneral([index](auto& value) { value.statusBar.position = static_cast<DockPosition>(index); }); }, BarEnabled);
        statusBarMonitors.Initialize([this](int selected) {
            if (!CanEdit() || !actions.invokeHost) return;
            actions.invokeHost(generation, {.action = SettingsHostActions::Action::SetStatusBarMonitorVisibility,
                .barMonitorVisibility = selected});
        });
        barCard.Children().Append(statusBarMonitors.row.root);

        const auto taskbarCard = AddSection(style, "settings.nav.taskbar");
        AddChoice(taskbarCard, "settings.bars.taskbarMode", "", "desktopStyle.taskbar.displayMode",
            {"settings.bars.taskbarVisible", "settings.taskbar.autoHide", "settings.dock.suppressTaskbar", "settings.taskbar.suppressAllTaskbars"},
            [](const auto&, const auto& value) { return TaskbarDisplayMode(value); },
            [this](int index) {
                if (!CanSelectTaskbarDisplayMode(index, general.dockEnabled,
                    general.runtimeModules.Allows(runtime_modules::Module::Taskbar)))
                { Sync(); return; }
                EmitDock([index](auto& value) { SetTaskbarDisplayMode(value, index); });
            });

        const auto related = AddSection(style, "settings.common.relatedSettings");
        AddRelatedLink(related, "settings.dock.visibilityAndSummon", "settings.related.dockVisibility",
            SettingsRoute::ForPage(SettingsPage::Dock, "dock.displayMode"),
            {"desktopStyle.dock.showOnlyWhenSummoned", "desktopStyle.dock.edgeSwipe", "desktopStyle.dock.edgeRevealGesture"});
        AddRelatedLink(related, "settings.dock.windowPreviews", "settings.dock.windowPreviews.description",
            SettingsRoute::ForPage(SettingsPage::Dock, "dock.showWindowPreviews"), {"desktopStyle.dock.showWindowPreviews"});
        AddRelatedLink(related, "settings.bars.homeSize", "settings.bars.homeSize.description",
            SettingsRoute::ForPage(SettingsPage::Dock, "dock.lastMonitorUseHomeSize"), {"desktopStyle.dock.lastMonitorUseHomeSize"});
        AddRelatedLink(related, "settings.desktopStyle.taskbarAppearance", "settings.related.taskbarTheme",
            SettingsRoute::ForPage(SettingsPage::Taskbar, "taskbar.theme"), {"desktopStyle.taskbar.appearance"});
        AddRelatedLink(related, "settings.animation.dock", "settings.related.dockAnimation",
            SettingsRoute::ForPage(SettingsPage::Dock, "animation.hover"), {"desktopStyle.animation.hover", "desktopStyle.animation.launch"});
        for (const auto& section : sections)
            presenter_controls::UpdateSettingsSubrows(section->content, 0);
        Localize();
    }

    void BuildPresetCards()
    {
        for (auto& card : presetCards)
        {
            card.surface = PreviewSurface();
            card.surface.Width(kPreviewWidth); card.surface.Height(kPreviewHeight);
            card.surface.BorderThickness({0, 0, 0, 0});
            card.surface.CornerRadius({0, 0, 0, 0});
            card.wallpaper = mux::Markup::XamlReader::Load(LR"(
                <Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Opacity="0.26">
                    <Border.Background>
                        <LinearGradientBrush StartPoint="0,0" EndPoint="1,1">
                            <GradientStop Color="{ThemeResource SystemAccentColorLight2}" Offset="0" />
                            <GradientStop Color="{ThemeResource SystemAccentColor}" Offset="0.5" />
                            <GradientStop Color="{ThemeResource SystemAccentColorDark2}" Offset="1" />
                        </LinearGradientBrush>
                    </Border.Background>
                </Border>)").as<muxc::Border>();
            muxc::Grid scene;
            scene.Children().Append(card.wallpaper);
            scene.Children().Append(card.layout);
            card.surface.Child(scene);
            muxc::Viewbox view;
            view.Child(card.surface); view.Stretch(muxm::Stretch::Uniform);
            view.IsHitTestVisible(false);
            muxa::AutomationProperties::SetAccessibilityView(view, muxa::Peers::AccessibilityView::Raw);
            ConfigureText(card.title, true); card.title.FontSize(14); card.title.Height(36); card.title.MaxLines(2);
            card.title.TextTrimming(mux::TextTrimming::CharacterEllipsis);
            ConfigureText(card.description); card.description.FontSize(12); card.description.Height(32); card.description.MaxLines(2);
            card.description.TextTrimming(mux::TextTrimming::CharacterEllipsis);
            muxc::StackPanel content;
            content.Spacing(6);
            content.Children().Append(view);
            content.Children().Append(card.title);
            content.Children().Append(card.description);
            card.item.Padding({8, 8, 8, 8});
            card.item.Margin({0, 0, 0, 0});
            card.item.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            card.item.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
            card.item.VerticalContentAlignment(mux::VerticalAlignment::Top);
            card.item.Content(content);
            presets.Items().Append(card.item);
        }
        presets.SelectedIndex(0);
    }
    void ArrangePresets(double width)
    {
        if (width <= 0) return;
        // Keep all five previews in the page flow. The outer settings page owns
        // scrolling; narrowing the window changes columns, not preview access.
        // Five compact cards on wide pages; use 3+2 below that breakpoint,
        // instead of leaving the fifth preset alone under four wide cards.
        const int columns = width >= 1000 ? 5 : width >= 660 ? 3 : width >= 440 ? 2 : 1;
        const auto panel = presets.ItemsPanelRoot().try_as<muxc::Grid>();
        if (!panel || panel.ColumnDefinitions().Size() == static_cast<unsigned>(columns)) return;
        // Five non-virtualized choices keep GridView selection/keyboard behavior.
        // Star columns consume the actual presenter width, including its insets,
        // without a second wrapping decision or DPI-rounded item-width overflow.
        panel.ColumnDefinitions().Clear();
        panel.RowDefinitions().Clear();
        for (int column = 0; column < columns; ++column)
            panel.ColumnDefinitions().Append(muxc::ColumnDefinition{});
        const int rows = (static_cast<int>(presetCards.size()) + columns - 1) / columns;
        for (int row = 0; row < rows; ++row)
        {
            muxc::RowDefinition definition;
            definition.Height(mux::GridLengthHelper::Auto());
            panel.RowDefinitions().Append(definition);
        }
        for (int index = 0; index < static_cast<int>(presetCards.size()); ++index)
        {
            muxc::Grid::SetColumn(presetCards[index].item, index % columns);
            muxc::Grid::SetRow(presetCards[index].item, index / columns);
        }
    }
    mux::UIElement PreviewCollection(bool highContrast, int extent = 40)
    {
        auto group = PreviewSurface();
        group.Width(extent); group.Height(extent);
        group.CornerRadius({9, 9, 9, 9});
        muxc::Canvas content;
        const auto layout = dock_collection_icon_rules::CalculateLayout({0, 0, extent, extent});
        const std::array<std::pair<std::wstring_view, std::wstring_view>, 4> icons{{
            {L"browser", L"\xE774"}, {L"mail", L"\xE715"},
            {L"media", L"\xE714"}, {L"terminal", L"\xE756"}}};
        for (std::size_t i = 0; i < icons.size(); ++i)
        {
            const auto cell = dock_collection_icon_rules::CellRect(layout, static_cast<int>(i % 2), static_cast<int>(i / 2));
            const auto asset = L"ms-appx:///Assets/Settings/Icons/preview-" + std::wstring(icons[i].first) + L".svg";
            auto icon = PreviewAppIcon(asset, icons[i].second, highContrast, cell.right - cell.left);
            muxc::Canvas::SetLeft(icon, cell.left);
            muxc::Canvas::SetTop(icon, cell.top);
            content.Children().Append(icon);
        }
        group.Child(content);
        return group;
    }
    muxc::StackPanel PreviewApps(const DockSettings& settings, bool highContrast, bool nativeTaskbar = false, bool merged = false)
    {
        const auto position = nativeTaskbar ? nativeTaskbarPosition : settings.position;
        const bool vertical = position == DockPosition::Left || position == DockPosition::Right;
        muxc::StackPanel items;
        items.Orientation(vertical ? muxc::Orientation::Vertical : muxc::Orientation::Horizontal);
        items.Spacing(3);
        items.HorizontalAlignment(mux::HorizontalAlignment::Center);
        items.VerticalAlignment(mux::VerticalAlignment::Center);
        const float scale = ResolveDockScale(settings, merged);
        const int spacing = static_cast<int>(std::round(12 * scale));
        const int mergedIconSize = static_cast<int>(std::round((settings.mergedBarHeight -
            2 * MergedDockVerticalPadding(settings.mergedBarHeight, spacing)) * scale));
        const double iconExtent = nativeTaskbar ? 30 : merged ? mergedIconSize : 40;
        const double extent = nativeTaskbar ? 40 : merged ? iconExtent + spacing : 48;
        const auto append = [&](const mux::UIElement& icon, bool running = false) {
            muxc::Grid cell;
            cell.Width(extent); cell.Height(merged ? settings.mergedBarHeight : extent);
            cell.Children().Append(icon);
            if (running)
            {
                auto dot = mux::Markup::XamlReader::Load(
                    LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="4" Height="4" CornerRadius="2" Background="{ThemeResource TextFillColorPrimaryBrush}" />)").as<muxc::Border>();
                dot.HorizontalAlignment(position == DockPosition::Left ? mux::HorizontalAlignment::Left :
                    position == DockPosition::Right ? mux::HorizontalAlignment::Right : mux::HorizontalAlignment::Center);
                dot.VerticalAlignment(position == DockPosition::Top ? mux::VerticalAlignment::Top :
                    position == DockPosition::Bottom ? mux::VerticalAlignment::Bottom : mux::VerticalAlignment::Center);
                cell.Children().Append(dot);
            }
            items.Children().Append(cell);
        };
        const auto app = [&](std::wstring_view name, std::wstring_view fallback, bool running = false) {
            const auto asset = L"ms-appx:///Assets/Settings/Icons/preview-" + std::wstring(name) + L".svg";
            append(PreviewAppIcon(asset, fallback, highContrast, iconExtent), running);
        };
        const auto divider = [&] {
            auto line = mux::Markup::XamlReader::Load(
                LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource DividerStrokeColorDefaultBrush}" />)").as<muxc::Border>();
            const double separatorExtent = merged ? std::min(28., iconExtent) : 28.;
            line.Width(vertical ? separatorExtent : 1); line.Height(vertical ? 1 : separatorExtent);
            line.Margin(merged ? (vertical ? mux::Thickness{0, 5, 0, 5} : mux::Thickness{5, 0, 5, 0}) :
                mux::Thickness{5, 5, 5, 5});
            line.HorizontalAlignment(mux::HorizontalAlignment::Center);
            line.VerticalAlignment(mux::VerticalAlignment::Center);
            items.Children().Append(line);
        };
        if (nativeTaskbar || ShowDockWindowsButton(settings))
        {
            append(PreviewStartIcon(nativeTaskbar ? 24 : iconExtent * .7, highContrast));
            if (!nativeTaskbar) divider();
        }
        if (!nativeTaskbar && settings.showQuickSearchButton)
            append(PreviewFluentGlyph(L"\uF68F")); // search_20
        app(L"browser", L"\xE774", true);
        app(nativeTaskbar ? L"mail" : L"terminal", nativeTaskbar ? L"\xE715" : L"\xE756", true);
        if (!nativeTaskbar) { append(PreviewCollection(highContrast, static_cast<int>(iconExtent))); divider(); }
        app(L"folder", L"\xE8B7");
        if (!nativeTaskbar)
        {
            append(PreviewGlyph(L"\xE721", iconExtent * .65));
            app(L"trash", L"\xE74D");
        }
        return items;
    }
    muxc::StackPanel PreviewSystemControls(bool vertical = false)
    {
        muxc::StackPanel status;
        status.Orientation(muxc::Orientation::Horizontal);
        status.Spacing(vertical ? 3 : 8);
        status.VerticalAlignment(mux::VerticalAlignment::Center);
        status.Children().Append(PreviewGlyph(L"\xE702", 13));
        status.Children().Append(PreviewGlyph(L"\xE767", 13));
        status.Children().Append(PreviewGlyph(L"\xE83F", 16));
        return status;
    }
    muxc::Grid PreviewStatusBar(const StatusBarSettings& settings, bool merged,
        const mux::UIElement& dockContent = nullptr, int mergedHeightDip = 48, bool dockQuickSearch = true,
        int mergedCenterWidthScalePercent = kMergedCenterDefaultWidthScalePercent)
    {
        // Demonstrate the controls using the real item builder. Performance
        // metrics clutter the miniature; suppress them only in this local copy.
        auto previewSettings = settings;
        previewSettings.cpu = previewSettings.memory = previewSettings.gpu = previewSettings.traffic = false;
        StatusBarSnapshot data;
        data.clock = L"2026/9/28   09:41";
        data.notifications.unreadCount = 0;
        data.network.emplace(); data.network->available = true;
        data.network->connectivity = "internet"; data.network->transport = "ethernet";
        data.audio.emplace(); data.audio->available = true; data.audio->volume = .45;
        data.power.emplace(); data.power->available = true; data.power->batteryPercent = 76;
        const auto items = BuildStatusBarItems(previewSettings, data);
        const bool centeredAppName = !merged && settings.foregroundAppName && settings.foregroundAppNameCentered;
        muxc::StackPanel left, center, right;
        for (const auto& panel : {left, center, right})
        {
            panel.Orientation(muxc::Orientation::Horizontal);
            panel.VerticalAlignment(mux::VerticalAlignment::Center);
        }
        mux::UIElement clock = nullptr, notification = nullptr;
        for (const auto& item : items)
        {
            if (merged && dockQuickSearch && item.key == "quickSearch") continue;
            muxc::Grid cell;
            const bool twoLineClock = StatusBarUsesTwoLineClock(merged);
            cell.Height(merged && item.key == "clock" ? (std::min)(40, mergedHeightDip) : 32);
            if (item.key == "controlCenter")
            {
                muxc::StackPanel controls;
                controls.Orientation(muxc::Orientation::Horizontal);
                controls.Spacing(10);
                controls.VerticalAlignment(mux::VerticalAlignment::Center);
                controls.HorizontalAlignment(mux::HorizontalAlignment::Center);
                for (const auto& glyph : item.controlGlyphs) controls.Children().Append(PreviewFluentGlyph(glyph));
                cell.Width(92); cell.Children().Append(controls);
            }
            else if (!item.text.empty())
            {
                muxc::TextBlock text;
                text.Text(item.key == "clock" ? StatusBarClockDisplay(item.text, twoLineClock) : item.text);
                text.FontSize(12);
                text.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
                const bool mergedClock = merged && item.key == "clock";
                text.TextAlignment(mergedClock ? mux::TextAlignment::Right : mux::TextAlignment::Center);
                text.VerticalAlignment(mux::VerticalAlignment::Center);
                text.Margin(mergedClock ? mux::Thickness{4, 0, 4, 0} : mux::Thickness{8, 0, 8, 0});
                cell.Children().Append(text);
            }
            else
            {
                auto icon = PreviewFluentGlyph(item.glyph);
                if (item.flipGlyph)
                {
                    muxm::ScaleTransform flip;
                    flip.ScaleY(-1);
                    icon.RenderTransformOrigin({.5f, .5f}); icon.RenderTransform(flip);
                }
                cell.Width(32); cell.Children().Append(icon);
            }
            if (item.key == "clock") clock = cell;
            else if (item.key == "notifications") notification = cell;
            else if (item.key == "foregroundAppName") (centeredAppName ? center : left).Children().Append(cell);
            else (item.left ? left : right).Children().Append(cell);
        }
        if (merged || centeredAppName || settings.timeNotificationRightAligned)
        {
            if (clock) right.Children().Append(clock);
            if (notification) right.Children().Append(notification);
        }
        else
        {
            if (clock && notification) { muxc::Grid balance; balance.Width(32); center.Children().Append(balance); }
            if (clock) center.Children().Append(clock);
            if (notification) center.Children().Append(notification);
        }
        muxc::Grid content;
        content.Padding({10, 0, 10, 0});
        const double centerShare = std::min(.8, (1.5 / 3.5) * mergedCenterWidthScalePercent / 100);
        for (int index = 0; index < 3; ++index)
        {
            muxc::ColumnDefinition column;
            const double weight = index == 1 ? centerShare : (1 - centerShare) / 2;
            column.Width(index == 1 && !merged ? mux::GridLengthHelper::Auto() :
                mux::GridLengthHelper::FromValueAndType(weight, mux::GridUnitType::Star));
            content.ColumnDefinitions().Append(column);
        }
        auto leading = FitPreviewContent(left, mux::HorizontalAlignment::Left);
        auto middle = FitPreviewContent(merged ? dockContent : center.as<mux::UIElement>(), mux::HorizontalAlignment::Center);
        auto trailing = FitPreviewContent(right, mux::HorizontalAlignment::Right);
        muxc::Grid::SetColumn(middle, 1); muxc::Grid::SetColumn(trailing, 2);
        content.Children().Append(leading); content.Children().Append(middle); content.Children().Append(trailing);
        return content;
    }
    void AddPreviewBar(const muxc::Grid& layout, const GeneralSettings& values, const DockSettings& settings,
        bool dockBar, bool highContrast, bool merged = false)
    {
        const auto position = dockBar ? settings.position : values.statusBar.position;
        const bool island = dockBar && !settings.edgeAttached;
        const bool vertical = position == DockPosition::Left || position == DockPosition::Right;
        auto bar = PreviewSurface();
        // Edge bars are flush and square. Only the island has an inset/radius.
        bar.BorderThickness({0, 0, 0, 0});
        bar.CornerRadius(island ? mux::CornerRadius{14, 14, 14, 14} : mux::CornerRadius{0, 0, 0, 0});
        const double thickness = merged ? settings.mergedBarHeight : (dockBar ? kPreviewDockHeight : kPreviewStatusHeight);
        bar.HorizontalAlignment(vertical
            ? (position == DockPosition::Left ? mux::HorizontalAlignment::Left : mux::HorizontalAlignment::Right)
            : mux::HorizontalAlignment::Stretch);
        bar.VerticalAlignment(vertical ? mux::VerticalAlignment::Stretch
            : (position == DockPosition::Top ? mux::VerticalAlignment::Top : mux::VerticalAlignment::Bottom));
        if (vertical) bar.Width(thickness); else bar.Height(thickness);
        mux::Thickness inset{};
        if (island) inset = {12, 12, 12, 12};
        if (dockBar && !merged && values.statusBar.enabled)
        {
            if (values.statusBar.position == DockPosition::Top) inset.Top += kPreviewStatusHeight;
            else inset.Bottom += kPreviewStatusHeight;
        }
        bar.Margin(inset);
        if (dockBar)
        {
            const auto apps = PreviewApps(settings, highContrast, false, merged);
            if (island)
            {
                apps.Measure({2000, 2000});
                if (vertical) { bar.Height(apps.DesiredSize().Height + 20); bar.VerticalAlignment(mux::VerticalAlignment::Center); }
                else { bar.Width(apps.DesiredSize().Width + 20); bar.HorizontalAlignment(mux::HorizontalAlignment::Center); }
            }
            bar.Child(merged ? PreviewStatusBar(values.statusBar, true, apps, settings.mergedBarHeight,
                settings.showQuickSearchButton, settings.mergedCenterWidthScalePercent).as<mux::UIElement>() :
                FitPreviewContent(apps, mux::HorizontalAlignment::Center).as<mux::UIElement>());
        }
        else bar.Child(PreviewStatusBar(values.statusBar, false));
        layout.Children().Append(bar);
    }
    muxc::Grid PreviewTaskbarContent(const DockSettings& settings, bool highContrast, bool vertical)
    {
        muxc::Grid content;
        const bool centered = !vertical && settings.systemTaskbarAlignment != 0;
        for (int index = 0; index < (centered ? 3 : 2); ++index)
        {
            const auto length = index == 1 ? mux::GridLengthHelper::Auto() :
                mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star);
            if (vertical) { muxc::RowDefinition row; row.Height(length); content.RowDefinitions().Append(row); }
            else { muxc::ColumnDefinition column; column.Width(length); content.ColumnDefinitions().Append(column); }
        }
        auto apps = FitPreviewContent(PreviewApps(settings, highContrast, true),
            !vertical && settings.systemTaskbarAlignment == 0 ? mux::HorizontalAlignment::Left : mux::HorizontalAlignment::Center);
        apps.Margin({8, 4, 8, 4});
        if (centered) muxc::Grid::SetColumn(apps, 1);
        content.Children().Append(apps);
        muxc::StackPanel info;
        info.Orientation(vertical ? muxc::Orientation::Vertical : muxc::Orientation::Horizontal);
        info.Spacing(vertical ? 5 : 10);
        info.VerticalAlignment(vertical ? mux::VerticalAlignment::Bottom : mux::VerticalAlignment::Center);
        info.HorizontalAlignment(vertical ? mux::HorizontalAlignment::Center : mux::HorizontalAlignment::Right);
        info.Margin(vertical ? mux::Thickness{3, 8, 3, 8} : mux::Thickness{12, 0, 10, 0});
        info.Children().Append(PreviewGlyph(nativeTaskbarPosition == DockPosition::Top ? L"\xE70D" : L"\xE70E", 10));
        info.Children().Append(PreviewSystemControls(vertical));
        muxc::TextBlock clock;
        clock.Text(L"09:41\n2026/9/28"); clock.FontSize(10);
        clock.TextAlignment(vertical ? mux::TextAlignment::Center : mux::TextAlignment::Right);
        clock.VerticalAlignment(mux::VerticalAlignment::Center);
        info.Children().Append(clock);
        info.Children().Append(PreviewGlyph(L"\xE7F4", 13));
        if (vertical) muxc::Grid::SetRow(info, 1); else muxc::Grid::SetColumn(info, centered ? 2 : 1);
        content.Children().Append(info);
        return content;
    }
    bool AllowRole(BarMonitorRole role) const
    {
        if (role == BarMonitorRole::First) return true;
        const auto access = actions.advancedFeatureStatus ? actions.advancedFeatureStatus() : GeneralAdvancedFeatureStatus{};
        if (access.bridgeAvailable && access.registered) return true;
        if (access.bridgeAvailable && actions.openAdvancedFeatureUnlock) actions.openAdvancedFeatureUnlock();
        return false;
    }
    std::optional<BarMonitorRole> PresetTarget() const
    {
        if (selectedRole != BarMonitorRole::First) return selectedRole;
        const auto access = actions.advancedFeatureStatus ? actions.advancedFeatureStatus() : GeneralAdvancedFeatureStatus{};
        if (monitorCount > 1 && access.bridgeAvailable && access.registered) return selectedRole;
        return DesktopStyleMonitorTarget(general, dock, std::nullopt);
    }
    auto ModeField(bool status) const -> PresetBarVisibility DesktopStyleOptions::*
    {
        const int index = presets.SelectedIndex();
        if (index < 0 || index >= static_cast<int>(kPresets.size())) return nullptr;
        const auto key = kPresets[static_cast<std::size_t>(index)];
        return DesktopStyleBarField(std::wstring(key.begin(), key.end()), status);
    }
    template<class T>
    void SaveOption(T DesktopStyleOptions::* member, T value)
    {
        if (!CanEdit() || !actions.updateDock || !AllowRole(selectedRole)) return;
        auto& options = dock.desktopStylePresets.For(selectedRole);
        if (options.*member == value) return;
        options.*member = value;
        UpdatePreset();
        RefreshPreviews();
        actions.updateDock(generation, SettingsUpdateMode::Commit,
            [role = selectedRole, member, value](DockSettings& current) {
                current.desktopStylePresets.For(role).*member = value;
            });
    }
    void UpdatePreset()
    {
        const int index = presets.SelectedIndex();
        if (index < 0 || index >= static_cast<int>(kPresets.size())) return;
        const std::string key(kPresets[static_cast<std::size_t>(index)]);
        const std::string prefix = "settings.desktopStyle." + key;
        const bool previous = syncing;
        syncing = true;
        const auto access = actions.advancedFeatureStatus ? actions.advancedFeatureStatus() : GeneralAdvancedFeatureStatus{};
        if (!access.bridgeAvailable || !access.registered) selectedRole = BarMonitorRole::First;
        presetMonitorRow.root.Visibility(access.bridgeAvailable ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        presetMonitor.SelectedIndex(static_cast<int>(selectedRole));
        presetMonitorRow.SetEnabled(hasSnapshot);
        const auto& options = dock.desktopStylePresets.For(selectedRole);
        const auto companion = key == "taskbar-dock" ? mux::Visibility::Visible : mux::Visibility::Collapsed;
        companionPositionRow.root.Visibility(companion);
        companionFormRow.root.Visibility(companion);
        companionPosition.SelectedIndex(static_cast<int>(options.companionPosition));
        companionForm.SelectedIndex(options.companionAttached ? 1 : 0);
        companionOptions.Visibility(ModeField(false) ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        auto detail = PresetTarget() ? L("settings.desktopStyle.scoped") + L"\n" + L(prefix + ".title")
                                     : L(prefix + ".changes");
        const auto syncMode = [&](const muxc::ComboBox& control, SettingRow& row, bool status, const char* label) {
            const auto field = ModeField(status);
            row.root.Visibility(field ? mux::Visibility::Visible : mux::Visibility::Collapsed);
            if (!field) return;
            row.SetText(L(label), status ? L"" : L("settings.desktopStyle.savedOptions"));
            muxa::AutomationProperties::SetName(control, row.label.Text());
            muxa::AutomationProperties::SetHelpText(control, row.help.Text());
            const auto mode = GetBarDisplayMode(options.*field);
            control.SelectedIndex(static_cast<int>(mode));
            detail += L"\n" + L(label) + L"  " + L(kBarDisplayLabels[static_cast<std::size_t>(mode)]);
        };
        syncMode(presetDockMode, presetDockModeRow, false, key == "merged" ? "settings.bars.mergedMode" : "settings.bars.dockMode");
        syncMode(presetStatusMode, presetStatusModeRow, true, "settings.bars.statusMode");
        presenter_controls::UpdateSettingsSubrows(companionOptions, 0);
        presetChanges.Text(detail);
        syncing = previous;
        muxa::AutomationProperties::SetName(apply, L(prefix + ".title") + L": " + L("settings.desktopStyle.applyLayout"));
    }
    void RefreshPreviews()
    {
        const bool highContrast = IsHighContrastEnabled();
        for (std::size_t i = 0; i < presetCards.size(); ++i)
            RenderPreview(presetCards[i], kPresets[i], highContrast);
    }
    void RenderPreview(PresetCard& card, std::string_view key, bool highContrast)
    {
        card.layout.Children().Clear();
        card.wallpaper.Visibility(highContrast ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        auto previewGeneral = general;
        auto previewDock = dock;
        static_cast<DockLayoutSettings&>(previewDock) = dock.MonitorLayout(selectedRole);
        ApplyDesktopStylePreset(std::wstring(key.begin(), key.end()), previewGeneral, previewDock,
            dock.desktopStylePresets.For(selectedRole));
        const bool merged = previewGeneral.dockEnabled && previewGeneral.statusBar.enabled && previewDock.edgeAttached &&
            previewDock.position == previewGeneral.statusBar.position;
        if (previewGeneral.statusBar.enabled && !merged)
            AddPreviewBar(card.layout, previewGeneral, previewDock, false, highContrast);
        if (previewGeneral.dockEnabled)
            AddPreviewBar(card.layout, previewGeneral, previewDock, true, highContrast, merged);
        if (!previewDock.suppressSystemTaskbar)
        {
            // The native taskbar is illustrative: this preset preserves its
            // Windows-owned position; Dock follows the preset's draft choices.
            auto taskbar = PreviewSurface();
            const bool vertical = nativeTaskbarPosition == DockPosition::Left || nativeTaskbarPosition == DockPosition::Right;
            const double thickness = previewDock.systemTaskbarAutoHide ? 3.0 : (vertical ? 64.0 : 48.0);
            if (vertical) taskbar.Width(thickness); else taskbar.Height(thickness);
            taskbar.CornerRadius({0, 0, 0, 0});
            taskbar.BorderThickness({0, 0, 0, 0});
            taskbar.HorizontalAlignment(vertical
                ? (nativeTaskbarPosition == DockPosition::Left ? mux::HorizontalAlignment::Left : mux::HorizontalAlignment::Right)
                : mux::HorizontalAlignment::Stretch);
            taskbar.VerticalAlignment(vertical ? mux::VerticalAlignment::Stretch
                : (nativeTaskbarPosition == DockPosition::Top ? mux::VerticalAlignment::Top : mux::VerticalAlignment::Bottom));
            if (!previewDock.systemTaskbarAutoHide) taskbar.Child(PreviewTaskbarContent(previewDock, highContrast, vertical));
            card.layout.Children().Append(taskbar);
        }
    }
    bool SelectPresetForFocus(std::string_view focusId)
    {
        if (closed) return false;
        constexpr std::string_view prefix = "desktopStyle.";
        if (!focusId.starts_with(prefix)) return false;
        const auto preset = focusId.substr(prefix.size());
        const auto found = std::find(kPresets.begin(), kPresets.end(), preset);
        if (found == kPresets.end()) return false;
        const bool previous = syncing;
        syncing = true;
        presets.SelectedIndex(static_cast<int>(found - kPresets.begin()));
        syncing = previous;
        UpdatePreset();
        return true;
    }
    void Sync()
    {
        if (closed) return;
        const bool previous = syncing;
        syncing = true;
        for (const auto& toggle : toggles)
        {
            toggle->control.IsOn(toggle->read(general, dock));
            toggle->row.SetEnabled(hasSnapshot && (!toggle->enabled || toggle->enabled(general, dock)));
        }
        for (const auto& choice : choices)
        {
            choice->control.PlaceholderText(L("app.settings.custom"));
            choice->control.SelectedIndex(choice->read(general, dock));
            if (choice->focus == "desktopStyle.taskbar.displayMode" && choice->control.Items().Size() == 4)
            {
                const bool taskbarAllowed = general.runtimeModules.Allows(runtime_modules::Module::Taskbar);
                choice->control.Items().GetAt(2).as<muxc::ComboBoxItem>().IsEnabled(CanSelectTaskbarDisplayMode(2, general.dockEnabled, taskbarAllowed));
                choice->control.Items().GetAt(3).as<muxc::ComboBoxItem>().IsEnabled(CanSelectTaskbarDisplayMode(3, general.dockEnabled, taskbarAllowed));
            }
            choice->row.SetEnabled(hasSnapshot && (!choice->enabled || choice->enabled(general, dock)));
        }
        apply.IsEnabled(hasSnapshot);
        dockMonitors.row.SetEnabled(hasSnapshot);
        statusBarMonitors.row.SetEnabled(hasSnapshot);
        dockMonitors.SetSelection(general.dockEnabled ? BarMonitorVisibility(dock.monitorScope, dock.monitorVisibility) : 0);
        const auto& bar = general.statusBar;
        statusBarMonitors.SetSelection(bar.enabled ? BarMonitorVisibility(bar.monitorScope, bar.monitorVisibility) : 0);
        syncing = previous;
        UpdatePreset();
        RefreshPreviews();
    }
    void Localize()
    {
        if (closed) return;
        const bool previous = syncing;
        syncing = true;
        dockMonitors.RefreshLocalizedText(localize);
        statusBarMonitors.RefreshLocalizedText(localize);
        for (std::size_t i = 0; i < presetCards.size(); ++i)
        {
            auto& card = presetCards[i];
            const auto prefix = "settings.desktopStyle." + std::string(kPresets[i]);
            card.title.Text(L(prefix + ".title"));
            card.description.Text(L(prefix + ".description"));
            muxa::AutomationProperties::SetName(card.item, card.title.Text());
            muxa::AutomationProperties::SetHelpText(card.item, card.description.Text());
            muxc::ToolTipService::SetToolTip(card.item, winrt::box_value(card.title.Text()));
        }
        muxa::AutomationProperties::SetName(presets, L("settings.desktopStyle.presets"));
        const auto localizeDraft = [this](const muxc::ComboBox& control, SettingRow& row,
            std::string_view label, std::initializer_list<std::string_view> options) {
            const int selectedIndex = control.SelectedIndex();
            row.SetText(L(label), {});
            muxa::AutomationProperties::SetName(control, row.label.Text());
            control.Items().Clear();
            for (const auto option : options) control.Items().Append(winrt::box_value(L(option)));
            control.SelectedIndex(selectedIndex >= 0 ? selectedIndex : 0);
        };
        localizeDraft(presetMonitor, presetMonitorRow, "settings.desktopStyle.target",
            {kBarMonitorRoleLabels[0], kBarMonitorRoleLabels[1], kBarMonitorRoleLabels[2]});
        for (const auto& control : {presetDockMode, presetStatusMode})
        {
            control.Items().Clear();
            for (const auto key : kBarDisplayLabels) control.Items().Append(winrt::box_value(L(key)));
        }
        localizeDraft(companionPosition, companionPositionRow, "app.settings.dock_position",
            {"app.dock.bottom", "app.dock.top", "app.dock.left", "app.dock.right"});
        localizeDraft(companionForm, companionFormRow, "app.dock.layout", {"app.dock.island", "app.dock.edge"});
        apply.Content(winrt::box_value(L("settings.desktopStyle.applyLayout")));
        changes.Header(winrt::box_value(L("settings.desktopStyle.changes")));
        presetsTitle.Text(L("settings.desktopStyle.presets"));
        for (const auto& section : sections) section->title.Text(L(section->key));
        for (auto& link : relatedLinks)
        {
            link.row.SetText(L(link.key), L(link.help));
            link.control.Content(winrt::box_value(L("start.openSettings")));
            muxa::AutomationProperties::SetName(link.control, L(link.key));
        }
        for (const auto& toggle : toggles)
        {
            toggle->row.SetText(L(toggle->key), toggle->help.empty() ? std::wstring{} : L(toggle->help));
            muxa::AutomationProperties::SetName(toggle->control, toggle->row.label.Text());
            muxa::AutomationProperties::SetHelpText(toggle->control, toggle->row.help.Text());
        }
        for (const auto& choice : choices)
        {
            choice->row.SetText(L(choice->key), choice->help.empty() ? std::wstring{} : L(choice->help));
            muxa::AutomationProperties::SetName(choice->control, choice->row.label.Text());
            muxa::AutomationProperties::SetHelpText(choice->control, choice->row.help.Text());
            choice->control.Items().Clear();
            for (const auto& option : choice->options) {
                muxc::ComboBoxItem item; item.Content(winrt::box_value(L(option))); choice->control.Items().Append(item);
            }
        }
        syncing = previous;
        Sync();
    }
    void Close() noexcept
    {
        if (closed) return;
        closed = true;
        active = false;
        gate->alive = false;
        gate->active = false;
        ++gate->serial;
        dockMonitors.Close();
        statusBarMonitors.Close();
        for (const auto& remove : revoke)
        {
            try { remove(); } catch (...) {}
        }
        revoke.clear();
        actions = {};
        applyPreset = {};
    }
};

DesktopStylePagePresenter::DesktopStylePagePresenter(LocalizeCallback localize,
    const mux::Style& cardStyle, ApplyPresetCallback applyPreset)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle, std::move(applyPreset))) {}
DesktopStylePagePresenter::~DesktopStylePagePresenter() { Close(); }
void DesktopStylePagePresenter::SetActions(DockPageActions actions) { impl_->actions = std::move(actions); }
bool DesktopStylePagePresenter::NeedsRecommendedAnimations(std::string_view preset, BarMonitorRole role) const
{
    return !impl_->closed && impl_->hasSnapshot &&
        NeedsDesktopStyleAnimations(std::wstring(preset.begin(), preset.end()), impl_->dock, role);
}
mux::UIElement DesktopStylePagePresenter::Content() const { return impl_->root; }
void DesktopStylePagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    if (impl_->closed) return;
    const bool newSession = !impl_->hasSnapshot || impl_->generation != snapshot.generation;
    const int monitorCount = GetSystemMetrics(SM_CMONITORS);
    // Route transitions can publish without changing either settings domain.
    // Only a real transition selects the requested preview; normal snapshot
    // echoes must preserve any preset the user subsequently chose by hand.
    const bool routeChanged = newSession || !impl_->hasRoute ||
        impl_->lastRoute.page != snapshot.route.page || impl_->lastRoute.focusId != snapshot.route.focusId;
    impl_->lastRoute = snapshot.route;
    impl_->hasRoute = true;
    const bool presetNavigation = routeChanged && snapshot.route.page == SettingsPage::DesktopStyle;
    if (!newSession && impl_->generalRevision == snapshot.domainRevisions.general &&
        impl_->dockRevision == snapshot.domainRevisions.dock && impl_->systemTaskbarRevision == snapshot.domainRevisions.systemTaskbar &&
        impl_->monitorCount == monitorCount)
    {
        if (presetNavigation) impl_->SelectPresetForFocus(snapshot.route.focusId);
        return;
    }
    impl_->monitorCount = monitorCount;
    impl_->generation = snapshot.generation;
    impl_->gate->generation = snapshot.generation;
    if (newSession)
    {
        impl_->gate->pending = false;
        ++impl_->gate->serial;
    }
    impl_->general = snapshot.values.general;
    impl_->dock = snapshot.values.dock;
    if (!impl_->hasSnapshot)
    {
        const auto& general = impl_->general;
        const auto& dock = impl_->dock;
        int selected = 0;
        if (general.dockEnabled)
        {
            if (!general.statusBar.enabled) selected = 1;
            else if (dock.position == DockPosition::Left || dock.position == DockPosition::Right) selected = 4;
            else if (dock.edgeAttached && dock.position == general.statusBar.position) selected = 3;
            else selected = 2;
        }
        impl_->syncing = true;
        impl_->presets.SelectedIndex(selected);
        impl_->syncing = false;
    }
    impl_->hasSnapshot = true;
    impl_->generalRevision = snapshot.domainRevisions.general;
    impl_->dockRevision = snapshot.domainRevisions.dock;
    impl_->systemTaskbarRevision = snapshot.domainRevisions.systemTaskbar;
    impl_->Sync();
    if (presetNavigation) impl_->SelectPresetForFocus(snapshot.route.focusId);
}
void DesktopStylePagePresenter::RefreshLocalizedText() { impl_->Localize(); }
void DesktopStylePagePresenter::SetNavigateCallback(std::function<void(SettingsRoute)> navigate)
{
    impl_->navigate = std::move(navigate);
}
void DesktopStylePagePresenter::Activate(std::string_view focusId)
{
    if (impl_->closed) return;
    impl_->active = true;
    impl_->gate->active = true;
    impl_->UpdatePreset();
    impl_->SelectPresetForFocus(focusId);
}
void DesktopStylePagePresenter::Deactivate()
{
    impl_->active = false;
    impl_->gate->active = false;
    impl_->gate->pending = false;
    ++impl_->gate->serial;
}
void DesktopStylePagePresenter::Close() noexcept { if (impl_) impl_->Close(); }
void DesktopStylePagePresenter::RegisterFocusTargets(const std::function<void(std::string, const mux::FrameworkElement&)>& target) const
{
    if (!target || impl_->closed) return;
    target("desktopStyle", impl_->presets);
    for (const auto preset : kPresets) target("desktopStyle." + std::string(preset), impl_->presets);
    for (const auto& toggle : impl_->toggles) target(toggle->focus, toggle->control);
    for (const auto& choice : impl_->choices) target(choice->focus, choice->control);
    target("desktopStyle.dock.monitor", impl_->dockMonitors.FocusTarget());
    target("desktopStyle.statusBar.monitor", impl_->statusBarMonitors.FocusTarget());
    for (const auto& link : impl_->relatedLinks)
        for (const auto& id : link.focusIds) target(id, link.control);
}

} // namespace snowdesktop::winui
