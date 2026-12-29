#pragma once

#include "general_advanced_feature_status.h"
#include "theme_library_controls.h"
#include "panel_appearance_editor.h"
#include "settings_presenter_controls.h"
#include "settings/settings_snapshot.h"
#include "theme/theme_library_settings.h"
#include <algorithm>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace snowdesktop::winui
{
class BarMonitorThemeEditor
{
public:
    using Localize = ThemeLibraryControls::Localize;
    using Select = std::function<void(const themes::BarMonitorThemeTarget&, std::optional<BarMonitorTheme>, bool)>;

    BarMonitorThemeEditor(Localize localize, bool statusBar, Select select)
        : localize_(std::move(localize)), select_(std::move(select)), statusBar_(statusBar)
    {
        using namespace presenter_controls;
        section_.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        section_.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        section_.Padding({0});
        section_.Header(heading_);
        section_.Content(rows_);
        root_ = SettingsDisclosureRow(section_);
        root_.Visibility(mux::Visibility::Collapsed);

        expanding_ = section_.Expanding([this](const auto&, const auto&) {
            const auto access = Access();
            if (!access.registered && !hasOverrides_)
            {
                section_.IsExpanded(false);
                if (access.bridgeAvailable && unlock_) unlock_();
                return;
            }
            if (choices_.empty()) InitializeChoices();
            Refresh(true);
        });
        LocalizeText();
    }

    ~BarMonitorThemeEditor()
    {
        section_.Expanding(expanding_);
        for (auto& row : choices_)
        {
            row.combo.SelectionChanged(row.changed);
            row.library->Close();
            row.editor->Close();
        }
    }

    [[nodiscard]] auto Content() const { return root_; }

    void SetActions(ThemeLibraryAction action, ThemeLibraryAsyncAction async,
        std::function<GeneralAdvancedFeatureStatus()> access, std::function<void()> unlock,
        std::function<bool()> flush, std::function<void()> changed)
    {
        action_ = std::move(action);
        async_ = std::move(async);
        flush_ = std::move(flush);
        changed_ = std::move(changed);
        access_ = std::move(access);
        unlock_ = std::move(unlock);
        BindActions();
        UpdateAccess();
    }

    void Update(const SettingsSnapshot& snapshot)
    {
        generationChanged_ = generationChanged_ || generation_ != snapshot.generation;
        generation_ = snapshot.generation;
        values_ = snapshot.values;
        hasOverrides_ = std::any_of(themes::BarMonitorThemeTargets.begin(), themes::BarMonitorThemeTargets.end(),
            [this](const auto& target) {
                return target.statusBar == statusBar_ && themes::BarMonitorThemeSelection(*values_, target).has_value();
            });
        UpdateAccess();
        if (section_.IsExpanded()) Refresh();
    }

    void Refresh(bool opening = false)
    {
        UpdateAccess();
        if (!values_ || !generation_ || (!opening && !section_.IsExpanded())) return;
        const auto result = action_ ? action_(generation_, {}) : ThemeLibraryResult{};
        Synchronize(result);
    }

    void Flush()
    {
        for (auto& row : choices_) row.editor->Flush();
    }

    void LocalizeText()
    {
        using namespace presenter_controls;
        heading_.Text(localize_("settings.bar.monitorOverrides"));
        muxa::AutomationProperties::SetName(section_, heading_.Text());
        LocalizeChoices();
        if (section_.IsExpanded()) Refresh();
    }

private:
    void InitializeChoices()
    {
        for (const auto& target : themes::BarMonitorThemeTargets)
        {
            if (target.statusBar != statusBar_) continue;
            auto& row = choices_.emplace_back();
            row.target = &target;
            if (target.scene == BarThemeScene::Default)
            {
                row.monitorHeading.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
                row.monitorHeading.Margin({16,12,16,4});
                rows_.Children().Append(row.monitorHeading);
            }
            Initialize(row);
        }
        BindActions();
        LocalizeChoices();
    }

    void BindActions()
    {
        for (auto& row : choices_)
        {
            row.library->SetActions([this](auto generation, const auto& request) {
                if (!action_ || (request.command == ThemeLibraryCommand::Apply && !CanEdit()))
                    return ThemeLibraryResult{};
                return action_(generation, request);
            }, async_, flush_);
            row.library->SetChanged(changed_);
        }
    }

    void LocalizeChoices()
    {
        using namespace presenter_controls;
        syncing_ = true;
        for (auto& row : choices_)
        {
            const auto screen = localize_(row.target->role == BarMonitorRole::Last ?
                "settings.bar.monitorOverrides.last" : "settings.bar.monitorOverrides.other");
            row.monitorHeading.Text(screen);
            const auto label = localize_(Label(row.target->scene));
            row.setting.SetText(label);
            muxa::AutomationProperties::SetName(row.combo, screen + L" / " + label);
            row.combo.Items().Clear();
            for (const auto& [preset, key] : row.options)
                row.combo.Items().Append(winrt::box_value(localize_(key)));
            row.editor->RefreshLocalizedText();
            row.library->LocalizeText();
        }
        syncing_ = false;
        UpdateSettingsSubrows(rows_);
    }

    using Controls = winrt::Microsoft::UI::Xaml::Controls::ComboBox;
    using Stack = winrt::Microsoft::UI::Xaml::Controls::StackPanel;
    using LabelText = winrt::Microsoft::UI::Xaml::Controls::TextBlock;

    struct Choice
    {
        const themes::BarMonitorThemeTarget* target = nullptr;
        Controls combo;
        LabelText monitorHeading;
        presenter_controls::SettingRow setting;
        std::vector<std::pair<std::optional<int>, const char*>> options;
        std::shared_ptr<PanelAppearanceEditor> editor;
        std::unique_ptr<ThemeLibraryControls> library;
        winrt::event_token changed{};
    };

    static const char* Label(BarThemeScene scene)
    {
        switch (scene)
        {
        case BarThemeScene::AppWindow: return "app.settings.taskbar_dynamic_visible_window";
        case BarThemeScene::MaximizedWindow: return "app.settings.taskbar_dynamic_maximized_window";
        default: return "app.settings.theme";
        }
    }

    void Initialize(Choice& row)
    {
        using namespace presenter_controls;
        row.options.emplace_back(std::nullopt, "settings.bar.monitorOverrides.follow");
        if (row.target->scene != BarThemeScene::Default)
            row.options.emplace_back(kBarThemeUseScreenDefault, "settings.bar.monitorOverrides.useDefaultTheme");
        row.options.insert(row.options.end(), {
            {kBarThemeFollowGlobal, "app.settings.taskbar_follow_global"}, {kAppearancePresetDark, "app.settings.dark"},
            {kAppearancePresetLight, "app.settings.light"}, {kAppearancePresetGlassDark, "app.settings.dark_glass"},
            {kAppearancePresetGlassLight, "app.settings.light_glass"}});
        row.options.emplace_back(kAppearancePresetGlassTransparent, "app.settings.transparent_glass");
        row.options.emplace_back(kAppearancePresetAcrylicDark, "app.settings.dark_acrylic");
        row.options.emplace_back(kAppearancePresetAcrylicLight, "app.settings.light_acrylic");
        if (statusBar_)
        {
            row.options.emplace_back(kBarThemeTransparentDarkText, "statusBar.transparentDarkText");
            row.options.emplace_back(kBarThemeTransparentLightText, "statusBar.transparentLightText");
        }
        row.options.emplace_back(kAppearancePresetCustom, "app.settings.custom");

        row.combo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        row.combo.MaxWidth(520);
        const int count = static_cast<int>(row.options.size());
        row.library = std::make_unique<ThemeLibraryControls>(localize_, std::string(row.target->id),
            false, row.combo, count, count - 1);
        row.library->SetInlineSurface();
        row.setting.Initialize(row.library->SelectionContent());
        StyleSettingsSubrow(row.setting.root, row.target->scene == BarThemeScene::Default, 0);
        rows_.Children().Append(row.setting.root);
        rows_.Children().Append(row.library->Content());
        row.editor = PanelAppearanceEditor::Create(localize_,
            [this, target = row.target](const auto& appearance, bool commit) {
                if (!syncing_ && CanEdit())
                    select_(*target, BarMonitorTheme{kAppearancePresetCustom, appearance}, commit);
            }, false, true);
        rows_.Children().Append(row.editor->Content());
        rows_.Children().Append(row.library->SaveContent());
        row.library->SetCustomContent({row.editor->Content()});

        row.changed = row.combo.SelectionChanged([this, &row](const auto&, const auto&) {
            if (syncing_ || !values_ || row.library->Synchronizing()) return;
            const int index = row.combo.SelectedIndex();
            if (index < 0) return;
            if (index != 0 && !CanEdit())
            {
                Refresh();
                if (Access().bridgeAvailable && unlock_) unlock_();
                return;
            }
            if (row.library->ApplySelection() || index >= static_cast<int>(row.options.size())) return;
            row.editor->Flush();
            const auto preset = row.options[static_cast<std::size_t>(index)].first;
            if (!preset) { select_(*row.target, std::nullopt, true); return; }

            BarMonitorTheme theme;
            theme.preset = *preset;
            if (*preset == kAppearancePresetCustom)
            {
                theme.appearance = themes::CaptureTarget(row.target->id, *values_).appearance;
                theme.appearance.backgroundPreset = kAppearancePresetCustom;
            }
            select_(*row.target, theme, true);
        });
    }

    GeneralAdvancedFeatureStatus Access() const { return access_ ? access_() : GeneralAdvancedFeatureStatus{}; }
    bool CanEdit() const
    {
        const auto access = Access();
        return access.bridgeAvailable && access.registered;
    }

    void UpdateAccess()
    {
        using namespace presenter_controls;
        const auto access = Access();
        root_.Visibility(access.bridgeAvailable || hasOverrides_ ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        for (auto& row : choices_) row.library->SetAuthoringEnabled(access.bridgeAvailable && access.registered);
    }

    void Synchronize(const ThemeLibraryResult& library)
    {
        syncing_ = true;
        for (auto& row : choices_)
        {
            row.library->SetGeneration(generation_);
            const auto& current = themes::BarMonitorThemeSelection(*values_, *row.target);
            const auto preset = current ? std::optional<int>{current->preset} : std::nullopt;
            const auto choice = std::find_if(row.options.begin(), row.options.end(),
                [preset](const auto& entry) { return entry.first == preset; });
            row.library->SyncSelection(choice == row.options.end() ? 0 : static_cast<int>(choice - row.options.begin()),
                *values_, library);
            if (current && current->preset == kAppearancePresetCustom)
                row.editor->SetValue(current->appearance, generationChanged_);
        }
        generationChanged_ = false;
        syncing_ = false;
    }

    Localize localize_;
    Select select_;
    bool statusBar_;
    // Selection handlers retain references to rows as more targets are added.
    std::deque<Choice> choices_;
    winrt::Microsoft::UI::Xaml::Controls::Expander section_;
    winrt::Microsoft::UI::Xaml::Controls::Border root_{nullptr};
    Stack rows_;
    LabelText heading_;
    winrt::event_token expanding_{};
    ThemeLibraryAction action_;
    ThemeLibraryAsyncAction async_;
    std::function<bool()> flush_;
    std::function<void()> changed_;
    std::function<GeneralAdvancedFeatureStatus()> access_;
    std::function<void()> unlock_;
    std::optional<SettingsValues> values_;
    std::uint64_t generation_ = 0;
    bool hasOverrides_ = false;
    bool generationChanged_ = false;
    bool syncing_ = false;
};
}
