#pragma once
#include <cmath>
#include <algorithm>
#include "appearance_sections.h"
#include "edge_light_editor.h"
#include "panel_gradient_editor.h"
#include "theme/personalization.h"
#include <unordered_map>

namespace snowdesktop::winui
{
// Value-only background editor for independent surfaces. Geometry and window
// behavior remain owned by the surface, so only supported appearance is shown.
class PanelAppearanceEditor : public std::enable_shared_from_this<PanelAppearanceEditor>
{
    using Panel = winrt::Microsoft::UI::Xaml::Controls::StackPanel;
    using Element = winrt::Microsoft::UI::Xaml::UIElement;
    using Edit = std::function<void(PersonalizationSettings&)>;
    using Condition = std::function<bool(const PersonalizationSettings&)>;
public:
    using Localize = PanelGradientEditor::Localize;
    using Change = std::function<void(const PersonalizationSettings&, bool)>;
    static std::shared_ptr<PanelAppearanceEditor> Create(Localize localize, Change change,
        bool borderOnly = false, bool inlineSurface = false)
    {
        auto result = std::make_shared<PanelAppearanceEditor>();
        result->localize_ = std::move(localize); result->change_ = std::move(change);
        result->borderOnly_ = borderOnly;
        result->inlineSurface_ = inlineSurface;
        std::weak_ptr<PanelAppearanceEditor> weak = result;
        result->preview_.Initialize([weak](auto const& value) {
            if (auto self = weak.lock(); self && self->change_) self->change_(value, false);
        });
        result->InitializeSections();
        return result;
    }
    ~PanelAppearanceEditor() { Close(); }
    Panel Content() const { return root_; }
    // Taskbar borders share the outer editor's disclosure.
    void AttachBorder(const AppearanceSections& host)
    {
        host.border.Children().Append(root_);
        for (const auto& disclosure : host.disclosures)
            if (disclosure.Content() == host.border) BindDisclosure(disclosure);
    }
    winrt::Microsoft::UI::Xaml::FrameworkElement FocusTarget(const char* key)
    {
        // Search resolves the control before revealing its parent disclosure.
        if (borderOnly_) EnsureSection(sections_.border);
        const auto found = targets_.find(key);
        return found == targets_.end() ? nullptr : found->second;
    }
    void SetValue(const PersonalizationSettings& value, bool force = false)
    {
        if (dirty_ && !force && value != value_) return;
        if (force || value != value_) { preview_.Cancel(); dirty_ = false; }
        if (value.backgroundPreset == kAppearancePresetCustom && value_.backgroundPreset != kAppearancePresetCustom)
            sections_.CollapseAll();
        value_ = value;
        if (force)
        {
            // Rebuild picker lifetimes on session replacement so a late close
            // or Escape cannot commit the previous session's original color.
            ResetSections();
            return;
        }
        Sync();
    }
    void Flush()
    {
        if (syncing_ || closed_) return;
        for (auto& editor : colors_) editor->Dismiss();
        if (gradient_) gradient_->Flush();
        if (edge_) edge_->Flush();
        if (!dirty_) return;
        preview_.Cancel(); dirty_ = false;
        if (change_) change_(value_, true);
    }
    void Close() noexcept
    {
        closed_ = true; preview_.Close();
        if (gradient_) gradient_->Close();
        if (edge_) edge_->Close();
        for (auto& editor : colors_) editor->Close();
        change_ = {}; localize_ = {};
    }
    void RefreshLocalizedText()
    {
        Flush();
        if (!borderOnly_) sections_.RefreshLocalizedText(localize_);
        ResetSections();
    }
private:
    Panel root_;
    AppearanceSections sections_;
    PersonalizationSettings value_;
    Localize localize_; Change change_;
    std::shared_ptr<PanelGradientEditor> gradient_;
    std::shared_ptr<EdgeLightEditor> edge_;
    std::vector<std::unique_ptr<presenter_controls::ColorFlyoutEditor>> colors_;
    std::vector<std::function<void()>> sync_;
    std::unordered_map<std::string, winrt::Microsoft::UI::Xaml::FrameworkElement> targets_;
    presenter_controls::CoalescedPreviewTimer<PersonalizationSettings> preview_;
    bool syncing_ = false, dirty_ = false, closed_ = false;
    bool borderOnly_ = false;
    bool inlineSurface_ = false;
    std::wstring L(const char* key) const { return localize_ ? localize_(key) : std::wstring{}; }
    void Sync()
    {
        if (sync_.empty()) return;
        syncing_ = true;
        if (gradient_) gradient_->SetValue(value_.panelGradient);
        if (edge_) edge_->SetValue(value_.edgeLight);
        for (auto const& sync : sync_) sync();
        sections_.UpdateRows();
        syncing_ = false;
    }
    void Apply(Edit edit, bool commit)
    {
        if (syncing_ || closed_) return;
        edit(value_); value_.backgroundPreset = kAppearancePresetCustom;
        dirty_ = !commit;
        if (commit) { preview_.Cancel(); if (change_) change_(value_, true); }
        else preview_.Queue(value_);
        Sync();
    }
    void Row(Panel parent, const char* key, Element control, Edit reset, Condition visible = {})
    {
        namespace x = winrt::Microsoft::UI::Xaml; namespace c = x::Controls;
        if (auto toggle = control.try_as<c::ToggleSwitch>()) toggle.MinWidth(0);
        c::Grid group; group.ColumnSpacing(presenter_controls::kSettingControlGap);
        c::ColumnDefinition main; main.Width(x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star));
        c::ColumnDefinition tail; tail.Width(x::GridLengthHelper::Auto());
        group.ColumnDefinitions().Append(main); group.ColumnDefinitions().Append(tail);
        group.Children().Append(control);
        c::Button restore; presenter_controls::ConfigureRestoreDefaultButton(restore, L("app.settings.restore_default") + L" · " + L(key));
        c::Grid::SetColumn(restore, 1); group.Children().Append(restore);
        std::weak_ptr<PanelAppearanceEditor> weak = shared_from_this();
        restore.Click([weak, reset](auto const&, auto const&) { if (auto self = weak.lock()) self->Apply(reset, true); });
        sync_.push_back([this, restore, reset] {
            auto restored = value_;
            reset(restored);
            restore.IsEnabled(restored != value_);
        });
        presenter_controls::SettingRow row; row.Initialize(group);
        row.SetCompactEditor(control.try_as<c::ToggleSwitch>() || control.try_as<c::Button>());
        if (control.try_as<c::ToggleSwitch>() || control.try_as<c::Button>())
            row.SetControlAlignment(x::HorizontalAlignment::Right);
        row.SetText(L(key)); row.root.MinHeight(44); parent.Children().Append(row.root);
        x::Automation::AutomationProperties::SetName(control, L(key));
        targets_.insert_or_assign(key, control.as<x::FrameworkElement>());
        if (visible) sync_.push_back([this, visible, root = row.root] { root.Visibility(visible(value_) ? x::Visibility::Visible : x::Visibility::Collapsed); });
    }
    void Number(Panel parent, const char* key, float PersonalizationSettings::* field,
        double minimum, double maximum, double step, double scale, const wchar_t* unit, Condition visible = {})
    {
        namespace x = winrt::Microsoft::UI::Xaml; namespace c = x::Controls;
        c::Grid pair; pair.ColumnSpacing(8);
        for (int i = 0; i < 3; ++i)
        {
            c::ColumnDefinition column;
            column.Width(i == 0 ? x::GridLengthHelper::FromValueAndType(1, x::GridUnitType::Star) : i == 1 ? x::GridLengthHelper::FromValueAndType(presenter_controls::kSettingNumberWidth, x::GridUnitType::Pixel) : x::GridLengthHelper::Auto());
            pair.ColumnDefinitions().Append(column);
        }
        c::Slider slider; slider.Minimum(minimum); slider.Maximum(maximum); slider.StepFrequency(step); slider.VerticalAlignment(x::VerticalAlignment::Center);
        c::NumberBox number; number.Minimum(minimum); number.Maximum(maximum); number.SmallChange(step); number.SpinButtonPlacementMode(c::NumberBoxSpinButtonPlacementMode::Hidden);
        c::TextBlock suffix; suffix.Text(unit); suffix.VerticalAlignment(x::VerticalAlignment::Center);
        c::Grid::SetColumn(number, 1); c::Grid::SetColumn(suffix, 2);
        pair.Children().Append(slider); pair.Children().Append(number); pair.Children().Append(suffix);
        x::Automation::AutomationProperties::SetName(slider, L(key)); x::Automation::AutomationProperties::SetName(number, L(key));
        std::weak_ptr<PanelAppearanceEditor> weak = shared_from_this();
        const auto changed = [weak, field, scale, minimum, maximum, step](auto const&, auto const& args) {
            if (auto self = weak.lock(); self && std::isfinite(args.NewValue()))
                self->Apply([=](auto& value) { value.*field = static_cast<float>(presenter_controls::QuantizeNumericValue(args.NewValue(), minimum, maximum, step) / scale); }, false);
        };
        slider.ValueChanged(changed); number.ValueChanged(changed);
        const auto flush = [weak](auto const&, auto const&) { if (auto self = weak.lock()) self->Flush(); };
        slider.PointerReleased(flush); slider.PointerCaptureLost(flush); slider.KeyUp(flush); slider.LostFocus(flush); number.KeyUp(flush); number.LostFocus(flush);
        sync_.push_back([this, field, scale, step, minimum, maximum, slider, number] {
            const auto value = presenter_controls::QuantizeNumericValue(value_.*field * scale, minimum, maximum, step);
            slider.Value(value); presenter_controls::SyncNumberBoxValue(number, value);
        });
        Row(parent, key, pair, [field](auto& value) { value.*field = PersonalizationSettings{}.*field; }, visible);
        targets_.insert_or_assign(key, slider);
    }
    void Color(Panel parent, const char* key, float PersonalizationSettings::* red,
        float PersonalizationSettings::* green, float PersonalizationSettings::* blue, Condition visible = {})
    {
        namespace x = winrt::Microsoft::UI::Xaml;
        auto owned = std::make_unique<presenter_controls::ColorFlyoutEditor>(); auto* editor = owned.get();
        std::weak_ptr<PanelAppearanceEditor> weak = shared_from_this();
        editor->Initialize([weak, red, green, blue](auto color, SettingsUpdateMode mode) {
            if (auto self = weak.lock()) self->Apply([=](auto& value) { value.*red = color.R / 255.f; value.*green = color.G / 255.f; value.*blue = color.B / 255.f; }, mode == SettingsUpdateMode::PreviewAndCommit);
        });
        editor->SetText(L(key), {}, L("app.settings.cancel"));
        // Reuse the flyout's button in the common reset row.
        editor->row.controlHost.Content(nullptr);
        Row(parent, key, editor->button, [=](auto& value) { const PersonalizationSettings defaults; value.*red = defaults.*red; value.*green = defaults.*green; value.*blue = defaults.*blue; }, visible);
        sync_.push_back([this, editor, red, green, blue] {
            const auto byte = [](float n) { return static_cast<uint8_t>(std::lround(std::clamp(n, 0.f, 1.f) * 255)); };
            editor->SetColor({255, byte(value_.*red), byte(value_.*green), byte(value_.*blue)});
        });
        colors_.push_back(std::move(owned));
    }
    void BindDisclosure(const winrt::Microsoft::UI::Xaml::Controls::Expander& disclosure)
    {
        disclosure.Expanding([weak = weak_from_this()](
            const winrt::Microsoft::UI::Xaml::Controls::Expander& sender, const auto&) {
            if (auto self = weak.lock())
                self->EnsureSection(self->borderOnly_ ? self->root_ : sender.Content().as<Panel>());
        });
    }
    void InitializeSections()
    {
        root_.Spacing(inlineSurface_ ? 0 : 8);
        if (borderOnly_)
        {
            sections_.border = root_;
            return;
        }
        sections_.Initialize(root_);
        sections_.RefreshLocalizedText(localize_);
        for (const auto& disclosure : sections_.disclosures) BindDisclosure(disclosure);
        if (inlineSurface_) presenter_controls::JoinSettingsSections(root_);
    }
    void ResetSections()
    {
        if (sync_.empty()) return;
        syncing_ = true;
        sections_.CollapseAll();
        for (auto& editor : colors_) editor->Close();
        if (gradient_) gradient_->Close();
        if (edge_) edge_->Close();
        for (const auto& panel : {sections_.colors, sections_.material, sections_.text, sections_.border})
            if (panel) panel.Children().Clear();
        sync_.clear();
        targets_.clear();
        colors_.clear();
        gradient_.reset();
        edge_.reset();
        syncing_ = false;
        // The externally owned taskbar disclosure may still be open.
        if (borderOnly_) EnsureSection(root_);
    }
    void EnsureSection(const Panel& panel)
    {
        if (closed_ || syncing_ || panel.Children().Size()) return;
        syncing_ = true;
        if (panel == sections_.colors) BuildColors();
        else if (panel == sections_.material) BuildMaterial();
        else if (panel == sections_.text) BuildText();
        else if (panel == sections_.border) BuildBorder();
        Sync();
    }
    void BuildColors()
    {
        const auto weak = weak_from_this();
        gradient_ = PanelGradientEditor::Create(localize_, [weak](auto const& value, bool commit) {
            if (auto self = weak.lock()) self->Apply([&](auto& appearance) { appearance.panelGradient = value; }, commit);
        }, false, {}, true);
        sections_.colors.Children().Append(gradient_->Content());
        const auto solid = [](auto const& value) { return !value.panelGradient.enabled; };
        Color(sections_.colors, "app.settings.bg_color", &PersonalizationSettings::widgetBgR, &PersonalizationSettings::widgetBgG, &PersonalizationSettings::widgetBgB, solid);
        Number(sections_.colors, "app.settings.bg_opacity", &PersonalizationSettings::widgetAlpha, 0, 100, 1, 100, L"%", solid);
    }
    void BuildMaterial()
    {
        namespace x = winrt::Microsoft::UI::Xaml; namespace c = x::Controls;
        const auto weak = weak_from_this();
        c::ToggleSwitch glass; glass.HorizontalAlignment(x::HorizontalAlignment::Right);
        glass.Toggled([weak, glass](auto const&, auto const&) {
            if (auto self = weak.lock()) self->Apply([&](auto& value) { value.glassEnabled = glass.IsOn(); }, true);
        });
        sync_.push_back([this, glass] { glass.IsOn(value_.glassEnabled); });
        Row(sections_.material, "app.settings.glass_enabled", glass, [](auto& value) { value.glassEnabled = false; });
        c::ToggleSwitch acrylic; acrylic.HorizontalAlignment(x::HorizontalAlignment::Right);
        acrylic.Toggled([weak, acrylic](auto const&, auto const&) {
            if (auto self = weak.lock()) self->Apply([&](auto& value) { value.acrylicEnabled = acrylic.IsOn(); }, true);
        });
        sync_.push_back([this, acrylic] { acrylic.IsOn(value_.acrylicEnabled); });
        Row(sections_.material, "app.settings.acrylic_noise", acrylic, [](auto& value) { value.acrylicEnabled = false; }, [](auto const& value) { return value.glassEnabled; });
        Number(sections_.material, "app.settings.blur_radius", &PersonalizationSettings::glassBlurRadius, 4, 48, 1, 1, L"px", [](auto const& value) { return value.glassEnabled; });
    }
    void BuildText()
    {
        namespace x = winrt::Microsoft::UI::Xaml; namespace c = x::Controls;
        const auto weak = weak_from_this();
        c::ComboBox theme; theme.HorizontalAlignment(x::HorizontalAlignment::Right);
        theme.Items().Append(winrt::box_value(L("app.settings.light"))); theme.Items().Append(winrt::box_value(L("app.settings.dark")));
        theme.SelectionChanged([weak, theme](auto const&, auto const&) { if (auto self = weak.lock()) self->Apply([&](auto& value) { value.contentTheme = std::clamp(theme.SelectedIndex(), 0, 1); }, true); });
        sync_.push_back([this, theme] { theme.SelectedIndex(value_.contentTheme); });
        Row(sections_.text, "app.settings.text_color", theme, [](auto& value) { value.contentTheme = 0; });
    }
    void BuildBorder()
    {
        namespace x = winrt::Microsoft::UI::Xaml; namespace c = x::Controls;
        const auto weak = weak_from_this();
        Color(sections_.border, "app.settings.border_color", &PersonalizationSettings::widgetBorderR, &PersonalizationSettings::widgetBorderG, &PersonalizationSettings::widgetBorderB);
        Number(sections_.border, "largeIcon.borderOpacity", &PersonalizationSettings::widgetBorderAlpha, 0, 100, 1, 100, L"%");
        Number(sections_.border, "largeIcon.borderWidth", &PersonalizationSettings::widgetBorderWidth, .5, 4, .05, 1, L"px");
        c::ToggleSwitch highlight; highlight.HorizontalAlignment(x::HorizontalAlignment::Right);
        highlight.Toggled([weak, highlight](auto const&, auto const&) { if (auto self = weak.lock()) self->Apply([&](auto& value) { value.widgetEdgeHighlightEnabled = highlight.IsOn(); }, true); });
        sync_.push_back([this, highlight] { highlight.IsOn(value_.widgetEdgeHighlightEnabled); });
        Row(sections_.border, "largeIcon.edgeHighlight", highlight, [](auto& value) { value.widgetEdgeHighlightEnabled = PersonalizationSettings{}.widgetEdgeHighlightEnabled; });
        const auto edge = [](auto const& value) { return value.widgetEdgeHighlightEnabled; };
        Number(sections_.border, "largeIcon.edgeWidth", &PersonalizationSettings::widgetEdgeHighlightWidth, .5, 4, .05, 1, L"px", edge);
        Number(sections_.border, "largeIcon.edgeStrength", &PersonalizationSettings::widgetEdgeHighlightStrength, 0, 100, 1, 100, L"%", edge);
        edge_ = EdgeLightEditor::Create(localize_, [weak](auto const& light, bool commit) {
            if (auto self = weak.lock()) self->Apply([&](auto& value) { value.edgeLight = light; }, commit);
        });
        sections_.border.Children().Append(edge_->Content());
        sync_.push_back([this] { edge_->Content().Visibility(value_.widgetEdgeHighlightEnabled ? x::Visibility::Visible : x::Visibility::Collapsed); });
    }
};
}
