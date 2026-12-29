#pragma once
#include <cmath>
#include <algorithm>
#include "navigation/navigation_settings.h"
#include "settings_presenter_controls.h"
#include "appearance_sections.h"
#include "app/navigation/quick_navigation_theme.h"
#include "navigation/quick_navigation_query.h"
#include <memory>
#include <map>
#include <cstdio>
#include <cstdint>

namespace snowdesktop::winui
{
// Host-internal navigation editors. Edits apply to the latest controller value.
class QuickNavigationOptions final
{
public:
    using Edit = std::function<void(NavigationSettings&)>;
    using Localize = std::function<std::wstring(std::string_view)>;
    QuickNavigationOptions(Localize localize, std::function<void(Edit)> commit, const winrt::Microsoft::UI::Xaml::Style& style,
        bool appearanceOnly = false)
        : localize_(std::move(localize)), commit_(std::move(commit)), appearanceOnly_(appearanceOnly)
    {
        (void)style;
        auto apply = std::move(commit_);
        commit_ = [this, apply = std::move(apply)](Edit edit) {
            auto candidate = values_;
            edit(candidate);
            if (Accept(candidate)) apply(std::move(edit));
        };
        root_.Spacing(8);
        notice_.Severity(winrt::Microsoft::UI::Xaml::Controls::InfoBarSeverity::Error);
        notice_.IsClosable(false); notice_.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(notice_); root_.Children().Append(notice_);
        if (appearanceOnly_)
        {
            winrt::Microsoft::UI::Xaml::Controls::Button resetLayout;
            ConfigureGroupReset(resetLayout,"quickNav.layout");
            BindGroupReset(resetLayout, [](auto& value) { value.layout = QuickNavigationLayout{}; });
            auto layoutHeader = Header("quickNav.layout",resetLayout);
            presenter_controls::StyleSettingsSubrow(layoutHeader, false, 0);
            root_.Children().Append(layoutHeader); focus_.emplace("quickNav.layout",layoutHeader);
            using Layout = QuickNavigationLayout;
            auto panel = LayoutGroup("quickNav.layout.panel", {&Layout::expandedWidth,&Layout::collapsedWidth,&Layout::maximumHeight,&Layout::padding,&Layout::cornerRadius});
            AddNumber(panel, "expandedWidth", &Layout::expandedWidth, 400, 1800);
            AddNumber(panel, "collapsedWidth", &Layout::collapsedWidth, 360, 1400);
            AddNumber(panel, "maximumHeight", &Layout::maximumHeight, 220, 1400);
            AddNumber(panel, "padding", &Layout::padding, 8, 40);
            AddNumber(panel, "cornerRadius", &Layout::cornerRadius, 0, 32);
            auto search = LayoutGroup("quickNav.layout.search", {&Layout::searchHeight,&Layout::searchFontSize,&Layout::searchRadius,&Layout::tabRadius});
            AddNumber(search, "searchHeight", &Layout::searchHeight, 40, 80);
            AddNumber(search, "searchFontSize", &Layout::searchFontSize, 12, 24);
            AddNumber(search, "searchRadius", &Layout::searchRadius, 0, 24);
            AddNumber(search, "tabRadius", &Layout::tabRadius, 0, 20);
            auto results = LayoutGroup("quickNav.layout.results", {&Layout::visibleRows,&Layout::iconSize,&Layout::gridGap,&Layout::rowGap,&Layout::resultRowHeight,&Layout::labelLines,&Layout::itemRadius});
            AddNumber(results, "visibleRows", &Layout::visibleRows, 1, 20);
            AddNumber(results, "iconSize", &Layout::iconSize, 24, 96);
            AddNumber(results, "gridGap", &Layout::gridGap, 4, 48);
            AddNumber(results, "rowGap", &Layout::rowGap, 0, 48);
            AddNumber(results, "resultRowHeight", &Layout::resultRowHeight, 40, 96);
            AddNumber(results, "labelLines", &Layout::labelLines, 1, 3);
            AddNumber(results, "itemRadius", &Layout::itemRadius, 0, 24);
            auto text = LayoutGroup("quickNav.layout.text", {&Layout::fontSize,&Layout::secondaryFontSize});
            AddNumber(text, "fontSize", &Layout::fontSize, 10, 24);
            AddNumber(text, "secondaryFontSize", &Layout::secondaryFontSize, 10, 20);
        }
        if (!appearanceOnly_)
        {
            Panel suggestions;
            suggestions.Spacing(8);
            appSuggestions_.Toggled([this](auto&&, auto&&) {
                if (!sync_) commit_([enabled = appSuggestions_.IsOn()](auto& value) {
                    value.appSuggestionsEnabled = enabled;
                });
            });
            AddRow(suggestions, "quickNav.appSuggestions", appSuggestions_, [](auto& value) {
                value.appSuggestionsEnabled = false;
            });
            presenter_controls::StyleSettingsCard(rowStorage_.back()->root);
            favorites_.Toggled([this](auto&&, auto&&) {
                if (!sync_) commit_([enabled = favorites_.IsOn()](auto& value) {
                    value.favoritesEnabled = enabled;
                });
            });
            AddRow(suggestions, "quickNav.favorites", favorites_, [](auto& value) {
                value.favoritesEnabled = false;
            });
            presenter_controls::StyleSettingsCard(rowStorage_.back()->root);
            root_.Children().Append(suggestions);
            auto prefixes = Group("quickNav.prefixes", [](auto& value) { value.prefixes = NavigationSettings{}.prefixes; }, "quickNav.prefixes.hint");
            constexpr const char* typeKeys[] = {"quickNav.type.app", "quickNav.type.file", "quickNav.type.web", "quickNav.type.settings", "quickNav.type.run", "quickNav.type.calculator"};
            for (size_t i = 0; i < prefixes_.size(); ++i)
            {
                if (i == static_cast<size_t>(QuickNavigationSearchType::File) - 1) continue;
                prefixes_[i].MaxLength(32);
                prefixes_[i].LostFocus([this, i](auto&&, auto&&) {
                    if (sync_) return;
                    const auto prefix = quick_navigation_query::Prefix(prefixes_[i].Text().c_str());
                    auto candidate = values_; candidate.prefixes[i] = prefix;
                    if (Accept(candidate)) commit_([i, prefix](auto& value) {value.prefixes[i] = prefix;});
                });
                AddRow(prefixes, typeKeys[i], prefixes_[i], [i](auto& value) {value.prefixes[i] = NavigationSettings{}.prefixes[i];});
            }
            Panel management; management.Spacing(8); management.Margin({0,16,0,0}); root_.Children().Append(management);
            defaultEngine_.SelectionChanged([this](auto&&, auto&&) {
                const int index = defaultEngine_.SelectedIndex();
                if (!sync_ && index >= 0 && static_cast<size_t>(index) < values_.engines.size())
                    commit_([id = values_.engines[static_cast<size_t>(index)].id](auto& value) {value.defaultEngine = id;});
            });
            AddRow(management, "quickNav.defaultEngine", defaultEngine_, [](auto& value) {if (!value.engines.empty()) value.defaultEngine = std::any_of(value.engines.begin(), value.engines.end(), [](const auto& engine) {return engine.id == "bing";}) ? "bing" : value.engines.front().id;});
            presenter_controls::StyleSettingsSubrow(rowStorage_.back()->root, true, 0);
            management.Children().Append(engineRows_);

            addEngine_.Click([this](auto&&, auto&&) {
                auto candidate = values_;
                unsigned id = 1;
                while (std::any_of(candidate.engines.begin(), candidate.engines.end(), [id](auto& engine) {return engine.id == "custom" + std::to_string(id) || engine.prefix == "web" + std::to_string(id);})) ++id;
                expandedEngine_ = "custom" + std::to_string(id);
                candidate.engines.push_back({"custom" + std::to_string(id), "Bing " + std::to_string(id), "web" + std::to_string(id), "https://www.bing.com/search?q={query}"});
                if (Accept(candidate))
                {
                    commit_([engines = candidate.engines](auto& value) {value.engines = engines;});
                }
            });
            presenter_controls::ConfigureSettingsHeadingLink(addEngine_);
            Panel engineActions; engineActions.Orientation(winrt::Microsoft::UI::Xaml::Controls::Orientation::Horizontal); engineActions.Spacing(8);
            winrt::Microsoft::UI::Xaml::Controls::Button resetEngines;
            ConfigureGroupReset(resetEngines,"quickNav.engines.manage");
            BindGroupReset(resetEngines, [](auto& value) {
                const NavigationSettings defaults;
                value.engines = defaults.engines;
                value.defaultEngine = defaults.defaultEngine;
            });
            engineActions.Children().Append(addEngine_); engineActions.Children().Append(resetEngines);
            auto managementHeading = Header("quickNav.engines.manage", engineActions);
            Panel managementBody;
            managementBody.Spacing(0);
            while (management.Children().Size())
            {
                const auto child = management.Children().GetAt(0);
                management.Children().RemoveAt(0);
                managementBody.Children().Append(child);
            }
            winrt::Microsoft::UI::Xaml::Controls::Border surface;
            presenter_controls::StyleSettingsCard(surface);
            surface.Padding({0}); surface.Child(managementBody);
            management.Children().Append(managementHeading);
            management.Children().Append(surface);
            focus_.emplace("quickNav.engines",management);
            focus_.emplace("quickNav.engines.manage",management);
        }
        if (appearanceOnly_)
        {
            for (const std::string area : {"search", "navigation", "results"})
            {
                const auto key = "quickNav.colors." + area;
                Group(key, [area](auto& value) {
                    std::erase_if(value.colors, [&area](const auto& color) { return ColorArea(color.first) == area; });
                });
                const auto disclosure = focus_.at(key).as<Expander>();
                colorExpanding_.push_back(disclosure.Expanding(winrt::auto_revoke,
                    [this, area](const auto&, const auto&) { EnsureColors(area); }));
            }
        }
        for (const auto& panel : groupPanels_) presenter_controls::UpdateSettingsSubrows(panel, 0.0);
        RefreshText();
    }
    auto Content() const {return root_;}
    void Apply(const NavigationSettings& values, bool light, bool glass = false)
    {
        if (hasValues_ && values == values_ && light == light_ && glass == glass_) return;
        const bool enginesChanged = !hasValues_ || values.engines != values_.engines;
        sync_ = true; values_ = values; light_ = light; glass_ = glass; hasValues_ = true;
        if (!appearanceOnly_)
        {
            appSuggestions_.IsOn(values.appSuggestionsEnabled);
            favorites_.IsOn(values.favoritesEnabled);
            for (size_t i = 0; i < prefixes_.size(); ++i)
                if (prefixes_[i].Text() != winrt::to_hstring(values.prefixes[i])) prefixes_[i].Text(winrt::to_hstring(values.prefixes[i]));
            if (enginesChanged) BuildEngines();
            for (size_t i = 0; i < values.engines.size(); ++i) if (values.engines[i].id == values.defaultEngine) defaultEngine_.SelectedIndex(static_cast<int>(i));
        }
        for (const auto& number : numbers_) presenter_controls::SyncNumberBoxValue(number->box, values.layout.*number->field);
        for (const auto& refresh : refreshResets_) refresh();
        SyncColors();
        sync_ = false;
    }
    void RefreshText()
    {
        sync_ = true;
        for (const auto& [key, label] : labels_) label.Text(L(key));
        for (const auto& [key, button] : groupResets_)
            presenter_controls::ConfigureRestoreDefaultButton(button, L("app.settings.restore_default") + L" · " + L(key));
        for (const auto& [key, row] : rows_) row->SetText(L(key));
        if (!appearanceOnly_)
        {
            addEngine_.Content(winrt::box_value(L("quickNav.engine.add")));
            if (hasValues_) BuildEngines();
        }
        for (const auto& color : colors_) color->editor->SetText(L(std::string("quickNav.color.") + color->key), {}, L("app.settings.cancel"));
        sync_ = false;
    }
    void Register(const std::function<void(std::string, const winrt::Microsoft::UI::Xaml::FrameworkElement&)>& registrar) const
    {for (const auto& [id, target] : focus_) registrar(id, target);}
    winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget(std::string_view id, bool reveal = false) noexcept
    {
        try
        {
            constexpr std::string_view prefix = "quickNav.color.";
            if (appearanceOnly_ && id.starts_with(prefix))
            {
                const auto name = id.substr(prefix.size());
                for (const auto& entry : kQuickNavColorFields)
                    if (entry.first == name) { EnsureColors(ColorArea(name)); break; }
            }
            const auto found = focus_.find(std::string(id));
            if (found == focus_.end()) return nullptr;
            if (reveal) AppearanceSections::RevealWithin(root_, found->second);
            return found->second;
        }
        catch (...) {return nullptr;}
    }
    void Dismiss() { for (const auto& color : colors_) color->editor->Dismiss(); }
    void Close()
    {
        colorExpanding_.clear();
        engineExpanding_.clear();
        for (const auto& color : colors_) color->editor->Close();
    }
private:
    using Panel = winrt::Microsoft::UI::Xaml::Controls::StackPanel;
    using NumberBox = winrt::Microsoft::UI::Xaml::Controls::NumberBox;
    using Button = winrt::Microsoft::UI::Xaml::Controls::Button;
    struct Number {std::string key; int QuickNavigationLayout::*field; NumberBox box;};
    using Expander = winrt::Microsoft::UI::Xaml::Controls::Expander;
    struct Color
    {
        std::string key;
        RgbaColor QuickNavTheme::* field;
        std::unique_ptr<presenter_controls::ColorFlyoutEditor> editor;
        Button restore{nullptr};
    };
    static std::string_view ColorArea(std::string_view name)
    {
        if (name.starts_with("search") || name.starts_with("type")) return "search";
        if (name.starts_with("tab") || name.starts_with("header")) return "navigation";
        return "results";
    }
    void EnsureColors(std::string_view area)
    {
        const auto disclosure = focus_.at("quickNav.colors." + std::string(area)).as<Expander>();
        const auto panel = disclosure.Content().as<Panel>();
        if (panel.Children().Size()) return;
        for (const auto& [key, field] : kQuickNavColorFields)
        {
            if (ColorArea(key) != area) continue;
            const std::string name(key);
            auto color = std::make_unique<Color>(); color->key = name; color->field = field;
            color->editor = std::make_unique<presenter_controls::ColorFlyoutEditor>();
            auto* current = color.get();
            current->editor->Initialize([this, current](auto rgba, SettingsUpdateMode mode) {
                if (sync_ || mode == SettingsUpdateMode::Preview) return;
                commit_([key = current->key, value = EncodeRgbaColor(rgba.R, rgba.G, rgba.B, rgba.A)](auto& settings) {settings.colors[key] = value;});
            });
            current->editor->picker.IsAlphaEnabled(true);
            current->editor->picker.IsAlphaSliderVisible(true);
            current->editor->picker.IsAlphaTextInputVisible(true);
            current->editor->SetText(L(std::string("quickNav.color.") + name), {}, L("app.settings.cancel"));
            current->restore = presenter_controls::AddRestoreDefaultAction(current->editor->row,
                L("app.settings.restore_default"), [this, name] {commit_([name](auto& value) {value.colors.erase(name);});});
            current->restore.IsEnabled(false);
            panel.Children().Append(current->editor->row.root);
            focus_.emplace("quickNav.color." + name,current->editor->row.root);
            colors_.push_back(std::move(color));
        }
        presenter_controls::UpdateSettingsSubrows(panel, 0.0);
        sync_ = true;
        SyncColors();
        sync_ = false;
    }
    void SyncColors()
    {
        if (colors_.empty() || !hasValues_) return;
        const auto theme = ResolveQuickNavTheme(light_, values_, glass_);
        for (const auto& color : colors_)
        {
            color->restore.IsEnabled(values_.colors.contains(color->key));
            const auto value = theme.*(color->field);
            color->editor->SetColor({static_cast<std::uint8_t>(std::lround(value.alpha * 255.f)),
                GetRValue(value.rgb), GetGValue(value.rgb), GetBValue(value.rgb)});
        }
    }
    std::wstring L(std::string_view key) const {return localize_(key);}
    void ConfigureGroupReset(const winrt::Microsoft::UI::Xaml::Controls::Button& button, const std::string& key)
    {
        presenter_controls::ConfigureRestoreDefaultButton(button, L("app.settings.restore_default") + L" · " + L(key));
        button.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
        groupResets_.emplace_back(key, button);
    }
    void TrackReset(const Button& button, Edit reset)
    {
        button.IsEnabled(false);
        refreshResets_.push_back([this, button, reset = std::move(reset)] {
            auto restored = values_;
            reset(restored);
            button.IsEnabled(restored != values_);
        });
    }
    void BindGroupReset(const Button& button, Edit reset)
    {
        button.Click([this, reset](auto&&, auto&&) { commit_(reset); });
        TrackReset(button, std::move(reset));
    }
    bool Accept(const NavigationSettings& candidate)
    {
        const bool valid = ValidateNavigationSearchConfiguration(candidate);
        notice_.Message(L("quickNav.search.invalidConfiguration")); notice_.IsOpen(!valid); return valid;
    }
    template<class Control> void AddRow(Panel panel, std::string key, Control control, Edit reset)
    {
        auto row = std::make_unique<presenter_controls::SettingRow>();
        control.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
        const bool compact = control.template try_as<winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch>() != nullptr;
        control.HorizontalAlignment(compact ? winrt::Microsoft::UI::Xaml::HorizontalAlignment::Right : winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
        const bool number = control.template try_as<NumberBox>() != nullptr;
        row->Initialize(control, number ? presenter_controls::kSettingNumberWidth + 40.0 : presenter_controls::kSettingControlWidth);
        if (number) control.Width(presenter_controls::kSettingNumberWidth);
        row->SetText(L(key));
        if (compact) row->SetControlAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Right);
        const auto button = presenter_controls::AddRestoreDefaultAction(*row,
            L("app.settings.restore_default"), [this, reset] {commit_(reset);});
        TrackReset(button, std::move(reset));
        panel.Children().Append(row->root); focus_.emplace(key, control);
        rows_.emplace_back(key, row.get()); rowStorage_.push_back(std::move(row));
    }
    Panel Group(std::string key, Edit reset, std::string hint = {})
    {
        Panel panel; panel.Padding({0,0,0,8});
        winrt::Microsoft::UI::Xaml::Controls::Button button; ConfigureGroupReset(button,key);
        button.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Right);
        BindGroupReset(button, std::move(reset));
        if (!hint.empty())
        {
            winrt::Microsoft::UI::Xaml::Controls::TextBlock text;
            text.Text(L(hint)); text.TextWrapping(winrt::Microsoft::UI::Xaml::TextWrapping::Wrap); text.Opacity(.68);
            text.Margin({16,8,16,8}); panel.Children().Append(text); labels_.emplace_back(hint, text);
        }
        winrt::Microsoft::UI::Xaml::Controls::Expander expander; expander.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
        expander.Padding({0, 0, 0, 0});
        expander.HorizontalContentAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch); expander.Header(Header(key,button)); expander.Content(panel);
        expander.IsExpanded(false);
        root_.Children().Append(expander);
        groupPanels_.push_back(panel); focus_.emplace(key,expander); return panel;
    }
    Panel LayoutGroup(std::string key, std::initializer_list<int QuickNavigationLayout::*> members)
    {
        return Group(std::move(key), [fields = std::vector<int QuickNavigationLayout::*>(members)](auto& value) {
            const QuickNavigationLayout defaults;
            for (const auto field : fields) value.layout.*field = defaults.*field;
        });
    }
    winrt::Microsoft::UI::Xaml::Controls::Grid Header(const std::string& key,
        const winrt::Microsoft::UI::Xaml::FrameworkElement& action)
    {
        namespace mux = winrt::Microsoft::UI::Xaml;
        namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
        muxc::Grid header; header.ColumnSpacing(16);
        muxc::ColumnDefinition textColumn; textColumn.Width(mux::GridLengthHelper::FromValueAndType(1,mux::GridUnitType::Star));
        muxc::ColumnDefinition actionColumn; actionColumn.Width(mux::GridLengthHelper::Auto());
        header.ColumnDefinitions().Append(textColumn); header.ColumnDefinitions().Append(actionColumn);
        muxc::TextBlock title; title.Text(L(key)); title.TextWrapping(mux::TextWrapping::Wrap);
        title.VerticalAlignment(mux::VerticalAlignment::Center); labels_.emplace_back(key,title);
        header.Children().Append(title); muxc::Grid::SetColumn(action,1); header.Children().Append(action);
        return header;
    }
    void AddNumber(Panel panel, const char* key, int QuickNavigationLayout::* field, int min, int max)
    {
        auto number = std::make_unique<Number>(); number->key = key; number->field = field;
        number->box.Minimum(min); number->box.Maximum(max); number->box.SmallChange(1);
        number->box.SpinButtonPlacementMode(winrt::Microsoft::UI::Xaml::Controls::NumberBoxSpinButtonPlacementMode::Compact);
        number->box.ValueChanged([this, field](auto&&, auto&& args) {if (!sync_ && std::isfinite(args.NewValue())) commit_([field, value = static_cast<int>(std::lround(args.NewValue()))](auto& settings) {settings.layout.*field = value;});});
        AddRow(panel, "quickNav.layout." + std::string(key), number->box, [field](auto& value) {value.layout.*field = QuickNavigationLayout{}.*field;});
        numbers_.push_back(std::move(number));
    }
    void EnsureEngineFields(const Panel& group, const QuickNavigationSearchEngine& engine,
        const QuickNavigationSearchEngine& baseline)
    {
        if (group.Children().Size()) return;
        const auto id = engine.id;
        for (int field = 0; field < 3; ++field)
        {
            winrt::Microsoft::UI::Xaml::Controls::TextBox input;
            input.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
            input.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
            input.Text(winrt::to_hstring(field == 0 ? engine.name : field == 1 ? engine.prefix : engine.url));
            input.MaxLength(field == 2 ? 4096 : field == 0 ? 128 : 32);
            input.LostFocus([this,id,field,input](auto&&, auto&&) {
                if (sync_) return;
                const auto text = field == 1 ? quick_navigation_query::Prefix(input.Text().c_str()) : winrt::to_string(input.Text());
                commit_([id,field,text](auto& value) {for (auto& current : value.engines) if (current.id == id) (field == 0 ? current.name : field == 1 ? current.prefix : current.url) = text;});
            });
            presenter_controls::SettingRow row; row.Initialize(input);
            row.SetText(L(field == 0 ? "quickNav.engine.name" : field == 1 ? "quickNav.engine.prefix" : "quickNav.engine.url"));
            const auto text = field == 0 ? baseline.name : field == 1 ? baseline.prefix : baseline.url;
            const auto restore = presenter_controls::AddRestoreDefaultAction(row, L("app.settings.restore_default"), [this,id,field,text] {
                commit_([id,field,text](auto& value) {for (auto& current : value.engines) if (current.id == id) (field == 0 ? current.name : field == 1 ? current.prefix : current.url) = text;});
            });
            restore.IsEnabled(input.Text() != winrt::to_hstring(text));
            group.Children().Append(row.root);
        }
        winrt::Microsoft::UI::Xaml::Controls::TextBlock inputHint;
        inputHint.Text(L("quickNav.engines.hint"));
        inputHint.FontSize(12);
        inputHint.TextWrapping(winrt::Microsoft::UI::Xaml::TextWrapping::Wrap);
        inputHint.Opacity(.68);
        inputHint.Margin({16, 8, 16, 12});
        group.Children().Append(inputHint);
        presenter_controls::UpdateSettingsSubrows(group, 0.0);
    }
    void BuildEngines()
    {
        std::map<std::string,bool> expanded;
        for (const auto& [id, expander] : engineExpanders_) expanded[id] = expander.IsExpanded();
        engineExpanding_.clear();
        engineExpanders_.clear(); engineRows_.Children().Clear(); defaultEngine_.Items().Clear(); engineRows_.Spacing(0);
        const NavigationSettings defaults;
        for (const auto& engine : values_.engines)
        {
            const auto builtin = std::ranges::find(defaults.engines, engine.id, &QuickNavigationSearchEngine::id);
            const auto& baseline = builtin == defaults.engines.end() ? engine : *builtin;
            defaultEngine_.Items().Append(winrt::box_value(winrt::to_hstring(engine.name)));
            Panel group;
            const auto id = engine.id;
            winrt::Microsoft::UI::Xaml::Controls::Grid heading;
            heading.ColumnSpacing(16);
            winrt::Microsoft::UI::Xaml::Controls::ColumnDefinition labelColumn;
            labelColumn.Width(winrt::Microsoft::UI::Xaml::GridLengthHelper::FromValueAndType(1,winrt::Microsoft::UI::Xaml::GridUnitType::Star));
            winrt::Microsoft::UI::Xaml::Controls::ColumnDefinition actionColumn;
            actionColumn.Width(winrt::Microsoft::UI::Xaml::GridLengthHelper::Auto());
            heading.ColumnDefinitions().Append(labelColumn); heading.ColumnDefinitions().Append(actionColumn);
            winrt::Microsoft::UI::Xaml::Controls::TextBlock title; title.Text(winrt::to_hstring(engine.name + " · " + engine.prefix));
            title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold()); title.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Center);
            title.TextWrapping(winrt::Microsoft::UI::Xaml::TextWrapping::Wrap); heading.Children().Append(title);
            winrt::Microsoft::UI::Xaml::Controls::Button remove; remove.Content(winrt::box_value(L("quickNav.engine.remove")));
            remove.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Right); remove.IsEnabled(values_.engines.size() > 1);
            remove.Click([this,id](auto&&, auto&&) {commit_([id](auto& value) {std::erase_if(value.engines,[&](auto& entry) {return entry.id == id;}); if (value.defaultEngine == id && !value.engines.empty()) value.defaultEngine = value.engines.front().id;});});
            winrt::Microsoft::UI::Xaml::Controls::Grid::SetColumn(remove,1); heading.Children().Append(remove);
            winrt::Microsoft::UI::Xaml::Controls::Expander expander;
            expander.Padding({0, 0, 0, 0});
            expander.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
            expander.HorizontalContentAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Stretch);
            expander.Header(heading);
            expander.Content(group);
            engineExpanding_.push_back(expander.Expanding(winrt::auto_revoke,
                [this, engine, baseline](const Expander& sender, const auto&) {
                    EnsureEngineFields(sender.Content().as<Panel>(), engine, baseline);
                }));
            expander.IsExpanded(expanded[id] || expandedEngine_ == id);
            engineExpanders_.emplace_back(id,expander);
            engineRows_.Children().Append(presenter_controls::SettingsDisclosureRow(expander));
        }
        expandedEngine_.clear();
    }
    Localize localize_; std::function<void(Edit)> commit_; NavigationSettings values_;
    bool appearanceOnly_ = false, sync_ = false, hasValues_ = false, light_ = false, glass_ = false;
    Panel root_, engineRows_;
    std::vector<Panel> groupPanels_;
    winrt::Microsoft::UI::Xaml::Controls::ComboBox defaultEngine_;
    winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch appSuggestions_;
    winrt::Microsoft::UI::Xaml::Controls::ToggleSwitch favorites_;
    winrt::Microsoft::UI::Xaml::Controls::InfoBar notice_;
    winrt::Microsoft::UI::Xaml::Controls::HyperlinkButton addEngine_;
    std::string expandedEngine_;
    std::vector<std::pair<std::string,winrt::Microsoft::UI::Xaml::Controls::Expander>> engineExpanders_;
    std::array<winrt::Microsoft::UI::Xaml::Controls::TextBox, 6> prefixes_;
    std::vector<std::unique_ptr<Number>> numbers_;
    std::vector<std::unique_ptr<Color>> colors_;
    std::vector<Expander::Expanding_revoker> colorExpanding_, engineExpanding_;
    std::vector<std::unique_ptr<presenter_controls::SettingRow>> rowStorage_;
    std::vector<std::pair<std::string,presenter_controls::SettingRow*>> rows_;
    std::vector<std::pair<std::string,winrt::Microsoft::UI::Xaml::Controls::TextBlock>> labels_;
    std::vector<std::pair<std::string,winrt::Microsoft::UI::Xaml::Controls::Button>> groupResets_;
    std::vector<std::function<void()>> refreshResets_;
    std::map<std::string,winrt::Microsoft::UI::Xaml::FrameworkElement> focus_;
};
}
