#include "pch.h"
#include "settings/category_settings.h"
#include "settings/settings_snapshot.h"

#include "desktop_page_presenter.h"
#include "edge_light_editor.h"
#include "panel_gradient_editor.h"
#include "appearance_sections.h"
#include "settings_presenter_controls.h"
#include "theme_library_controls.h"

#include "common/constants.h"
#include "ui/render/font_weight_rules.h"
#include "layout/item_layout_rules.h"
#include "layout/layout_spacing_rules.h"
#include "settings/category_rule_creation.h"
#include "category_creation_acknowledgement.h"
#include "icons/icon_beautify.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.System.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxi = winrt::Microsoft::UI::Xaml::Input;
using presenter_controls::ColorFlyoutEditor;
using presenter_controls::CoalescedPreviewTimer;
using presenter_controls::QuantizeNumericValue;
using presenter_controls::SettingRow;

namespace
{

// The legacy ImGui editor displayed this scale as 100%, while persistence and
// layout use 1.0.  Keep both sides explicit so the reset cannot drift when the
// presentation unit changes.
constexpr double kDefaultIconSpacingScale = 1.0;

struct SettingsCard
{
    muxc::Border root{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::TextBlock title{nullptr};
};

void InitializeContinuousCard(SettingsCard& card, const mux::Style& style, const muxc::StackPanel& page)
{
    card.root = muxc::Border{};
    card.title = muxc::TextBlock{};
    card.content = muxc::StackPanel{};
    presenter_controls::InitializeSettingsGroup(card.root, card.title, card.content, style);
    page.Children().Append(card.root);
}

void StyleContinuousRows(const SettingsCard& card)
{
    card.content.Spacing(0.0);
    for (const auto& child : card.content.Children())
        presenter_controls::StyleSettingsSubrow(child.as<muxc::Grid>(), true, 0.0);
}

void InitializeCard(
    SettingsCard& card,
    const mux::Style& style,
    const muxc::StackPanel& page)
{
    card.root = muxc::Border{};
    // SettingsRow and Expander own their surfaces; the task group only
    // supplies a heading, rather than adding another bordered card.
    (void)style;
    card.root.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
    card.content = muxc::StackPanel{};
    card.content.Spacing(presenter_controls::kSettingsHeadingGap);
    card.title = muxc::TextBlock{};
    presenter_controls::StyleSettingsSectionHeading(card.title);
    card.content.Children().Append(card.title);
    card.root.Child(card.content);
    page.Children().Append(card.root);
}

void SetHeader(
    const muxc::TextBlock& label,
    const mux::FrameworkElement& control,
    std::wstring text)
{
    label.Text(std::move(text));
    label.TextWrapping(mux::TextWrapping::Wrap);
    muxa::AutomationProperties::SetName(control, label.Text());
}

void InitializeCategoryTextRow(SettingRow& row, const mux::UIElement& control)
{
    row.Initialize(control, presenter_controls::kSettingControlWidth);
    presenter_controls::StyleSettingsCard(row.root);
}

void SetDependentVisibility(const mux::FrameworkElement& element, bool visible,
    const mux::FrameworkElement& parent)
{
    if (!visible && element.XamlRoot())
    {
        auto focused = muxi::FocusManager::GetFocusedElement(element.XamlRoot())
            .try_as<mux::DependencyObject>();
        while (focused)
        {
            if (focused == element)
            {
                if (const auto control = parent.try_as<muxc::Control>())
                    control.Focus(mux::FocusState::Programmatic);
                break;
            }
            focused = mux::Media::VisualTreeHelper::GetParent(focused);
        }
    }
    element.Visibility(visible ? mux::Visibility::Visible : mux::Visibility::Collapsed);
}

void SetComboItems(
    const muxc::ComboBox& combo,
    const std::vector<std::wstring>& labels,
    int selection)
{
    combo.Items().Clear();
    for (const auto& label : labels)
        combo.Items().Append(winrt::box_value(label));
    combo.SelectedIndex(selection);
}

std::wstring Trim(std::wstring value)
{
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos)
        return {};
    const auto last = value.find_last_not_of(L" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::uint8_t ColorByte(float value) noexcept
{
    return static_cast<std::uint8_t>(std::lround(
        std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

float ColorFloat(std::uint8_t value) noexcept
{
    return static_cast<float>(value) / 255.0f;
}

winrt::Windows::UI::Color MakeColor(float red, float green, float blue)
{
    winrt::Windows::UI::Color color{};
    color.A = 255;
    color.R = ColorByte(red);
    color.G = ColorByte(green);
    color.B = ColorByte(blue);
    return color;
}

bool SameColor(
    const winrt::Windows::UI::Color& left,
    const winrt::Windows::UI::Color& right) noexcept
{
    return left.A == right.A && left.R == right.R &&
        left.G == right.G && left.B == right.B;
}

constexpr std::array<IconBeautifyPreset, 6> kBeautifyPresets = {
    IconBeautifyPreset::None,
    IconBeautifyPreset::DefaultBeautify,
    IconBeautifyPreset::FrostedGlass,
    IconBeautifyPreset::FrostedGlassDark,
    IconBeautifyPreset::FrostedGlassLight,
    IconBeautifyPreset::Custom,
};

constexpr std::array<IconBeautifyShape, 5> kBeautifyShapes = {
    IconBeautifyShape::LegacyRounded,
    IconBeautifyShape::ContinuousRounded,
    IconBeautifyShape::SoftRounded,
    IconBeautifyShape::Circle,
    IconBeautifyShape::Pebble,
};

template <typename T, std::size_t Size>
int IndexOf(const std::array<T, Size>& values, T value) noexcept
{
    const auto found = std::find(values.begin(), values.end(), value);
    return found == values.end()
        ? 0
        : static_cast<int>(std::distance(values.begin(), found));
}

struct NumericEditor
{
    using ChangedCallback =
        std::function<void(double value, SettingsUpdateMode mode)>;

    SettingRow settingRow;
    muxc::Grid root{nullptr};
    muxc::TextBlock label{nullptr};
    muxc::Grid editors{nullptr};
    muxc::Slider slider{nullptr};
    muxc::StackPanel numberHost{nullptr};
    muxc::NumberBox number{nullptr};
    muxc::TextBlock unit{nullptr};
    muxc::Button reset{nullptr};
    CoalescedPreviewTimer<double> preview;
    ChangedCallback changed;
    double defaultValue = std::numeric_limits<double>::quiet_NaN();
    double step = 1.0;
    bool updating = false;
    bool pendingCommit = false;
    bool interactionActive = false;
    bool closed = false;
    mux::DispatcherTimer idleCommitTimer{nullptr};

    winrt::event_token sliderValueToken{};
    winrt::event_token numberValueToken{};
    winrt::event_token sliderPointerToken{};
    winrt::event_token numberPointerToken{};
    winrt::event_token sliderLostFocusToken{};
    winrt::event_token numberLostFocusToken{};
    winrt::event_token sliderKeyToken{};
    winrt::event_token numberKeyToken{};
    winrt::event_token resetToken{};
    winrt::event_token idleCommitToken{};

    NumericEditor(
        double minimum,
        double maximum,
        double step,
        int fractionalDigits,
        ChangedCallback callback,
        double resetValue = std::numeric_limits<double>::quiet_NaN())
        : changed(std::move(callback)), defaultValue(resetValue), step(step)
    {
        editors = muxc::Grid{};
        editors.ColumnSpacing(8.0);
        muxc::ColumnDefinition sliderColumn{};
        sliderColumn.Width(mux::GridLengthHelper::FromValueAndType(
            1.0, mux::GridUnitType::Star));
        muxc::ColumnDefinition numberColumn{};
        numberColumn.Width(mux::GridLengthHelper::Auto());
        editors.ColumnDefinitions().Append(sliderColumn);
        editors.ColumnDefinitions().Append(numberColumn);
        if (std::isfinite(defaultValue))
        {
            muxc::ColumnDefinition resetColumn{};
            resetColumn.Width(mux::GridLengthHelper::Auto());
            editors.ColumnDefinitions().Append(resetColumn);
        }

        slider = muxc::Slider{};
        slider.Minimum(minimum);
        slider.Maximum(maximum);
        slider.StepFrequency(step);
        slider.SmallChange(step);
        slider.LargeChange(std::max(step, (maximum - minimum) / 10.0));
        slider.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        slider.VerticalAlignment(mux::VerticalAlignment::Center);

        number = muxc::NumberBox{};
        number.Minimum(minimum);
        number.Maximum(maximum);
        number.SmallChange(step);
        number.LargeChange(std::max(step, (maximum - minimum) / 10.0));
        number.SpinButtonPlacementMode(
            muxc::NumberBoxSpinButtonPlacementMode::Compact);
        number.ValidationMode(
            muxc::NumberBoxValidationMode::InvalidInputOverwritten);
        number.Width(presenter_controls::kSettingNumberWidth);
        if (fractionalDigits == 0)
            number.AcceptsExpression(false);

        numberHost = muxc::StackPanel{};
        numberHost.Orientation(muxc::Orientation::Horizontal);
        numberHost.Spacing(6.0);
        numberHost.VerticalAlignment(mux::VerticalAlignment::Center);
        unit = muxc::TextBlock{};
        unit.VerticalAlignment(mux::VerticalAlignment::Center);
        unit.Opacity(0.72);
        unit.Visibility(mux::Visibility::Collapsed);
        numberHost.Children().Append(number);
        numberHost.Children().Append(unit);

        editors.Children().Append(slider);
        muxc::Grid::SetColumn(numberHost, 1);
        editors.Children().Append(numberHost);
        if (std::isfinite(defaultValue))
        {
            reset = muxc::Button{};
            reset.VerticalAlignment(mux::VerticalAlignment::Center);
            reset.VerticalContentAlignment(mux::VerticalAlignment::Center);
            reset.HorizontalContentAlignment(
                mux::HorizontalAlignment::Center);
            reset.MinHeight(32.0);
            muxc::Grid::SetColumn(reset, 2);
            editors.Children().Append(reset);
            reset.IsEnabled(slider.Value() != Normalize(defaultValue));
        }
        settingRow.Initialize(editors);
        presenter_controls::StyleSettingsCard(settingRow.root);
        root = settingRow.root;
        label = settingRow.label;

        idleCommitTimer = mux::DispatcherTimer{};
        idleCommitTimer.Interval(std::chrono::milliseconds(650));
        idleCommitToken = idleCommitTimer.Tick(
            [this](const auto&, const auto&) {
                idleCommitTimer.Stop();
                CommitPending();
            });
        preview.Initialize([this](const double& value) {
            if (changed)
                changed(value, SettingsUpdateMode::Preview);
        });

        sliderValueToken = slider.ValueChanged(
            [this](const auto&, const auto&) {
                if (updating || closed) return;
                const double value = Normalize(slider.Value());
                updating = true;
                presenter_controls::SetNumberBoxValue(number, value);
                updating = false;
                PublishPreview(value);
            });
        numberValueToken = number.ValueChanged(
            [this](const auto&, const auto&) {
                if (updating || closed || std::isnan(number.Value())) return;
                const double value = Normalize(number.Value());
                updating = true;
                slider.Value(value);
                presenter_controls::SetNumberBoxValue(number, value);
                updating = false;
                PublishPreview(value);
            });

        const auto pointerReleased = [this](const auto&, const auto&) {
            CommitPending();
        };
        const auto lostFocus = [this](const auto&, const auto&) {
            CommitPending();
            interactionActive = false;
        };
        const auto keyDown = [this](const auto&, const muxi::KeyRoutedEventArgs& args) {
            if (args.Key() == winrt::Windows::System::VirtualKey::Enter)
                CommitPending();
        };
        sliderPointerToken = slider.PointerReleased(pointerReleased);
        numberPointerToken = number.PointerReleased(pointerReleased);
        sliderLostFocusToken = slider.LostFocus(lostFocus);
        numberLostFocusToken = number.LostFocus(lostFocus);
        sliderKeyToken = slider.KeyDown(keyDown);
        numberKeyToken = number.KeyDown(keyDown);
        if (reset)
        {
            resetToken = reset.Click([this](const auto&, const auto&) {
                idleCommitTimer.Stop();
                preview.Cancel();
                pendingCommit = false;
                if (changed)
                    changed(defaultValue,
                        SettingsUpdateMode::PreviewAndCommit);
            });
        }
    }

    void PublishPreview(double value)
    {
        if (reset) reset.IsEnabled(value != Normalize(defaultValue));
        interactionActive = true;
        pendingCommit = true;
        idleCommitTimer.Stop();
        idleCommitTimer.Start();
        preview.Queue(value);
    }

    void CommitPending()
    {
        if (idleCommitTimer)
            idleCommitTimer.Stop();
        if (!pendingCommit || closed) return;
        preview.Cancel();
        pendingCommit = false;
        if (changed)
            changed(Normalize(slider.Value()),
                SettingsUpdateMode::PreviewAndCommit);
    }

    void CancelPending() noexcept
    {
        if (idleCommitTimer)
            idleCommitTimer.Stop();
        preview.Cancel();
        pendingCommit = false;
        interactionActive = false;
    }

    void SetValue(double value)
    {
        if (closed) return;
        // A controller preview publishes an immutable snapshot back to this
        // presenter on the next DispatcherQueue turn. Reassigning Slider.Value
        // during the interaction makes WinUI release the thumb's pointer
        // capture after its first movement. The editor already owns the newest
        // local value, so leave it untouched until focus exits the edit.
        if (interactionActive) return;
        value = Normalize(value);
        const bool wasUpdating = updating;
        updating = true;
        slider.Value(value);
        presenter_controls::SyncNumberBoxValue(number, value);
        if (reset) reset.IsEnabled(value != Normalize(defaultValue));
        updating = wasUpdating;
    }

    [[nodiscard]] double Normalize(double value) const noexcept
    {
        return QuantizeNumericValue(
            value, slider.Minimum(), slider.Maximum(), step);
    }

    [[nodiscard]] bool IsEditing() const noexcept
    {
        return interactionActive;
    }

    void SetLabel(std::wstring text, std::wstring help = {})
    {
        settingRow.SetText(std::move(text), std::move(help));
        muxa::AutomationProperties::SetName(slider, label.Text());
        muxa::AutomationProperties::SetName(number, label.Text());
    }

    void SetResetText(std::wstring text)
    {
        if (!reset) return;
        presenter_controls::ConfigureRestoreDefaultButton(reset, text);
    }

    void SetUnit(std::wstring text)
    {
        unit.Text(std::move(text));
        unit.Visibility(unit.Text().empty()
                ? mux::Visibility::Collapsed
                : mux::Visibility::Visible);
    }

    void SetEnabled(bool enabled)
    {
        settingRow.SetEnabled(enabled);
    }

    void Close() noexcept
    {
        if (closed) return;
        closed = true;
        try
        {
            idleCommitTimer.Stop();
            idleCommitTimer.Tick(idleCommitToken);
            preview.Close();
            slider.ValueChanged(sliderValueToken);
            number.ValueChanged(numberValueToken);
            slider.PointerReleased(sliderPointerToken);
            number.PointerReleased(numberPointerToken);
            slider.LostFocus(sliderLostFocusToken);
            number.LostFocus(numberLostFocusToken);
            slider.KeyDown(sliderKeyToken);
            number.KeyDown(numberKeyToken);
            if (reset)
                reset.Click(resetToken);
        }
        catch (...)
        {
        }
        changed = {};
    }
};

struct ColorEditor
{
    using ChangedCallback = std::function<void(
        const winrt::Windows::UI::Color& color,
        SettingsUpdateMode mode)>;

    ColorFlyoutEditor editor;
    muxc::Grid root{nullptr};

    explicit ColorEditor(ChangedCallback callback)
    {
        editor.Initialize(std::move(callback));
        root = editor.row.root;
        presenter_controls::StyleSettingsCard(root);
    }

    void CommitPending()
    {
    }

    void CancelPending() noexcept
    {
    }

    void SetColor(const winrt::Windows::UI::Color& value)
    {
        editor.SetColor(value);
    }

    [[nodiscard]] bool IsEditing() const noexcept
    {
        return editor.IsOpen();
    }

    void SetLabel(
        std::wstring text,
        std::wstring cancelText)
    {
        editor.SetText(
            std::move(text), {}, std::move(cancelText));
    }

    void SetEnabled(bool enabled)
    {
        editor.SetEnabled(enabled);
    }

    void Dismiss() noexcept
    {
        editor.Dismiss();
    }

    void Close() noexcept
    {
        editor.Close();
    }
};

struct RuleRow
{
    std::wstring id;
    std::wstring customLabel;
    muxc::Border root{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::Grid nameActions{nullptr};
    muxc::Expander section{nullptr};
    muxc::TextBlock heading{nullptr};
    SettingRow labelRow;
    SettingRow extensionsRow;
    muxc::TextBox label{nullptr};
    muxc::TextBox extensions{nullptr};
    muxc::Button remove{nullptr};
    muxc::Button enabled{nullptr};
    bool enabledValue = true;
    muxc::Button restoreName{nullptr};
    muxc::Button restoreExtensions{nullptr};
    winrt::event_token labelToken{};
    winrt::event_token extensionsToken{};
    winrt::event_token removeToken{};
    winrt::event_token enabledToken{};
    winrt::event_token restoreNameToken{};
    winrt::event_token restoreExtensionsToken{};
    bool closed = false;

    void Close() noexcept
    {
        if (closed) return;
        closed = true;
        try
        {
            label.TextChanged(labelToken);
            extensions.TextChanged(extensionsToken);
            remove.Click(removeToken);
            enabled.Click(enabledToken);
            restoreName.Click(restoreNameToken);
            restoreExtensions.Click(restoreExtensionsToken);
        }
        catch (...)
        {
        }
    }
};

} // namespace

struct DesktopPagePresenter::Impl
{
    explicit Impl(LocalizeCallback callback, const mux::Style& style, std::function<void(SettingsRoute)> navigateCallback)
        : localize(std::move(callback)), navigate(std::move(navigateCallback)), cardStyle(style)
    {
        BuildControls();
        HookEvents();
        RefreshLocalizedText();
    }

    LocalizeCallback localize;
    std::function<void(SettingsRoute)> navigate;
    DesktopPageActions actions;
    mux::Style cardStyle{nullptr};
    muxc::StackPanel root{nullptr};
    muxc::StackPanel desktopIconsRoot{nullptr};
    muxc::StackPanel iconBeautificationRoot{nullptr};
    muxc::StackPanel categoryRoot{nullptr};

    SettingsCard displayCard;
    SettingsCard titleCard;
    SettingsCard categoryLayoutCard;
    SettingsCard beautifyCard;
    SettingsCard categoryRulesCard;

    std::unique_ptr<NumericEditor> iconSpacing;
    std::unique_ptr<NumericEditor> scrollingIconSpacingY;
    std::unique_ptr<NumericEditor> listRowSpacing;
    std::unique_ptr<NumericEditor> iconSize;
    std::unique_ptr<NumericEditor> iconOpacity;
    std::unique_ptr<NumericEditor> exposedWidgetIconOpacity;
    std::unique_ptr<NumericEditor> titleOpacity;
    std::unique_ptr<NumericEditor> titleShadowStrength;
    std::unique_ptr<NumericEditor> exposedWidgetTitleOpacity;
    std::unique_ptr<NumericEditor> exposedWidgetTitleShadowStrength;
    std::unique_ptr<NumericEditor> itemFontSize;
    std::unique_ptr<NumericEditor> listFontSize;
    std::unique_ptr<NumericEditor> fanTitleFontSize;
    std::unique_ptr<NumericEditor> itemFontWeight;
    muxc::TextBlock shortcutArrowLabel{nullptr};
    muxc::ComboBox shortcutArrow{nullptr};
    SettingRow shortcutArrowRow;
    muxc::ToggleSwitch groupComponentBadges{nullptr};
    SettingRow groupComponentBadgesRow;
    std::array<muxc::ComboBox, 3> titleLineCombos;
    std::array<SettingRow, 3> titleLineRows;
    std::array<winrt::event_token, 3> titleLineTokens{};
    muxc::ComboBox titleOverflow{nullptr};
    SettingRow titleOverflowRow;
    winrt::event_token titleOverflowToken{};

    muxc::ToggleSwitch showCategoryTabCounts{nullptr};
    SettingRow showCategoryTabCountsRow;
    muxc::ToggleSwitch collectPrograms{nullptr};
    SettingRow collectProgramsRow;

    muxc::TextBlock beautifyPresetLabel{nullptr};
    muxc::ComboBox beautifyPreset{nullptr};
    SettingRow beautifyPresetRow;
    std::unique_ptr<ThemeLibraryControls> iconThemes;
    muxc::StackPanel beautifyAdvanced{nullptr};
    muxc::TextBlock beautifyModeLabel{nullptr};
    muxc::ComboBox beautifyMode{nullptr};
    SettingRow beautifyModeRow;
    muxc::ToggleSwitch beautifyFileThumbnails{nullptr};
    SettingRow beautifyFileThumbnailsRow;
    muxc::Expander iconShadowCard{nullptr};
    struct ShadowOption
    {
        bool IconShadowSettings::* field;
        int IconShadowSettings::* strengthField;
        const char* labelKey;
        const wchar_t* fallback;
        muxc::CheckBox check{nullptr};
        muxc::TextBlock label{nullptr};
        muxc::Slider slider{nullptr};
        muxc::TextBlock value{nullptr};
        muxc::Button reset{nullptr};
        presenter_controls::CoalescedPreviewTimer<int> strengthUpdate;
        winrt::event_token clicked{}, changed{}, resetClicked{};
    };
    std::array<ShadowOption, 8> shadowOptions{{
        {&IconShadowSettings::fan, &IconShadowSettings::fanStrength,
            "app.settings.icon_shadow_fan", L"Icons in fan view"},
        {&IconShadowSettings::dock, &IconShadowSettings::dockStrength,
            "app.settings.icon_shadow_dock", L"Dock icons"},
        {&IconShadowSettings::dockThumbnailBadge, &IconShadowSettings::dockThumbnailBadgeStrength,
            "app.settings.icon_shadow_dock_thumbnail_badge", L"Dock thumbnail badges"},
        {&IconShadowSettings::exposedWidget, &IconShadowSettings::exposedWidgetStrength,
            "app.settings.icon_shadow_exposed_widget", L"Exposed widget icons"},
        {&IconShadowSettings::desktop, &IconShadowSettings::desktopStrength,
            "app.settings.icon_shadow_desktop", L"Desktop icons"},
        {&IconShadowSettings::popup, &IconShadowSettings::popupStrength,
            "app.settings.icon_shadow_popup", L"Icons in pop-ups"},
        {&IconShadowSettings::quickNavigation, &IconShadowSettings::quickNavigationStrength,
            "app.settings.icon_shadow_quick_navigation", L"Icons in Quick Navigation"},
        {&IconShadowSettings::subject, &IconShadowSettings::subjectStrength,
            "app.settings.icon_shadow_subject", L"Beautified icon subject shadow"},
    }};
    std::unique_ptr<ColorEditor> backgroundStart;
    std::unique_ptr<NumericEditor> backgroundOpacity;
    std::shared_ptr<EdgeLightEditor> edgeLightEditor;
    AppearanceSections beautifySections;
    muxc::StackPanel beautifyFinish{nullptr};
    muxc::TextBlock geometryTitle, finishTitle;
    muxc::ToggleSwitch glassEnabled{nullptr}, edgeReflection{nullptr};
    SettingRow glassEnabledRow, edgeReflectionRow;
    winrt::event_token glassEnabledToken{}, edgeReflectionToken{};
    std::unique_ptr<NumericEditor> glassBlurRadius, reflectionWidth, reflectionStrength;
    std::shared_ptr<PanelGradientEditor> gradientEditor;
    muxc::ComboBox backgroundSource{nullptr}, filterMode{nullptr};
    SettingRow backgroundSourceRow, filterModeRow;
    muxc::TextBlock shapeLabel{nullptr};
    muxc::ComboBox shape{nullptr};
    SettingRow shapeRow;
    std::unique_ptr<NumericEditor> contentScale;
    std::unique_ptr<NumericEditor> highlightStrength;
    std::unique_ptr<NumericEditor> highlightSize;
    std::unique_ptr<NumericEditor> highlightAngle;
    std::unique_ptr<NumericEditor> shadeStrength;
    std::unique_ptr<NumericEditor> edgeHighlight;
    muxc::ToggleSwitch filterEnabled{nullptr};
    SettingRow filterEnabledRow;
    muxc::StackPanel filterDetails{nullptr};
    std::unique_ptr<ColorEditor> filterTint;
    std::unique_ptr<NumericEditor> filterStrength;
    std::unique_ptr<NumericEditor> shadowStrength;
    muxc::ToggleSwitch outlineEnabled{nullptr};
    SettingRow outlineEnabledRow;
    muxc::StackPanel outlineDetails{nullptr};
    std::unique_ptr<NumericEditor> outlineWidth;
    std::unique_ptr<NumericEditor> outlineOpacity;
    std::unique_ptr<ColorEditor> outlineColor;

    muxc::TextBlock addCategoryHeading{nullptr};
    muxc::Expander addCategorySection{nullptr};
    muxc::StackPanel categoryRulePanel{nullptr};
    std::vector<std::unique_ptr<RuleRow>> ruleRows;
    std::wstring pendingCategoryId;
    std::wstring pendingCategoryLabel;
    std::wstring pendingCategoryExtensions;
    std::uint64_t pendingCategoryGeneration = 0;
    muxc::TextBox newCategoryLabel{nullptr};
    muxc::TextBox newCategoryExtensions{nullptr};
    muxc::Button addCategory{nullptr};
    muxc::HyperlinkButton revealAddCategory{nullptr};
    muxc::Grid newCategoryNameActions{nullptr};
    SettingRow newCategoryLabelRow;
    SettingRow newCategoryExtensionsRow;

    std::uint64_t generation = 0;
    std::uint64_t desktopRevision = 0;
    std::uint64_t categoryRevision = 0;
    std::uint64_t personalizationRevision = 0;
    bool hasSnapshot = false;
    bool beautifyEnabled = false;
    bool iconEditorMode = false, followGlobalIconTheme = false;
    bool updatingControls = false;
    bool active = false;
    bool categoryPageActive = false;
    bool closed = false;

    winrt::event_token shortcutArrowToken{};
    winrt::event_token groupComponentBadgesToken{};
    winrt::event_token showCountsToken{};
    winrt::event_token collectProgramsToken{};
    winrt::event_token beautifyPresetToken{};
    winrt::event_token beautifyModeToken{};
    winrt::event_token beautifyFileThumbnailsToken{};
    winrt::event_token backgroundSourceToken{}, filterModeToken{};
    winrt::event_token shapeToken{};
    winrt::event_token filterEnabledToken{};
    winrt::event_token outlineEnabledToken{};
    winrt::event_token addCategoryToken{};
    winrt::event_token revealAddCategoryToken{};

    [[nodiscard]] std::wstring L(
        std::string_view key,
        std::wstring_view fallback = {}) const
    {
        std::wstring value = localize ? localize(key) : std::wstring{};
        if (value.empty() || value == std::wstring(key.begin(), key.end()))
            value.assign(fallback);
        return value;
    }

    std::unique_ptr<NumericEditor> MakeDesktopNumber(
        double minimum,
        double maximum,
        double step,
        int digits,
        std::function<void(DesktopDisplaySettings&, double)> edit,
        double defaultValue = std::numeric_limits<double>::quiet_NaN())
    {
        return std::make_unique<NumericEditor>(minimum, maximum, step, digits,
            [this, edit = std::move(edit)](
                double value, SettingsUpdateMode mode) {
                UpdateDesktop(mode,
                    [edit, value](DesktopDisplaySettings& settings) {
                        edit(settings, value);
                    });
            }, defaultValue);
    }

    std::unique_ptr<NumericEditor> MakeBeautifyNumber(
        double minimum,
        double maximum,
        double step,
        int digits,
        std::function<void(IconBeautifySettings&, double)> edit)
    {
        return std::make_unique<NumericEditor>(minimum, maximum, step, digits,
            [this, edit = std::move(edit)](
                double value, SettingsUpdateMode mode) {
                UpdateBeautify(mode,
                    [edit, value](IconBeautifySettings& settings) {
                        edit(settings, value);
                    });
            });
    }

    std::unique_ptr<ColorEditor> MakeBeautifyColor(
        std::function<void(
            IconBeautifySettings&,
            const winrt::Windows::UI::Color&)> edit)
    {
        return std::make_unique<ColorEditor>(
            [this, edit = std::move(edit)](
                const winrt::Windows::UI::Color& value,
                SettingsUpdateMode mode) {
                UpdateBeautify(mode,
                    [edit, value](IconBeautifySettings& settings) {
                        edit(settings, value);
                    });
            });
    }

    void AppendCombo(
        const SettingsCard& card,
        SettingRow& row,
        muxc::ComboBox& combo)
    {
        combo = muxc::ComboBox{};
        combo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        combo.MaxWidth(560.0);
        row.Initialize(combo);
        presenter_controls::StyleSettingsCard(row.root);
        card.content.Children().Append(row.root);
    }

    void AppendAdvancedCombo(
        SettingRow& row,
        muxc::ComboBox& combo)
    {
        combo = muxc::ComboBox{};
        combo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        combo.MaxWidth(560.0);
        row.Initialize(combo);
        presenter_controls::StyleSettingsCard(row.root);
        beautifyAdvanced.Children().Append(row.root);
    }

    void BuildControls()
    {
        desktopIconsRoot = muxc::StackPanel{};
        desktopIconsRoot.Spacing(presenter_controls::kSettingsSectionSpacing);
        iconBeautificationRoot = muxc::StackPanel{};
        iconBeautificationRoot.Spacing(presenter_controls::kSettingsSectionSpacing);
        categoryRoot = muxc::StackPanel{};
        categoryRoot.Spacing(presenter_controls::kSettingsSectionSpacing);
        root = categoryRoot;

        InitializeContinuousCard(displayCard, cardStyle, desktopIconsRoot);
        iconSpacing = MakeDesktopNumber(
            layout_spacing_rules::kMinimumScale * 100.0f,
            layout_spacing_rules::kMaximumScale * 100.0f, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.iconSpacingScale =
                    static_cast<float>(value / 100.0);
            }, kDefaultIconSpacingScale * 100.0);
        scrollingIconSpacingY = MakeDesktopNumber(
            layout_spacing_rules::kMinimumScale * 100.0f,
            layout_spacing_rules::kMaximumRowSpacingScale * 100.0f, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.scrollingIconSpacingYScale = static_cast<float>(value / 100.0);
            }, 100.0);
        scrollingIconSpacingY->SetUnit(L"%");
        listRowSpacing = MakeDesktopNumber(
            layout_spacing_rules::kMinimumScale * 100.0f,
            layout_spacing_rules::kMaximumRowSpacingScale * 100.0f, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.listRowSpacingScale = static_cast<float>(value / 100.0);
            }, 100.0);
        listRowSpacing->SetUnit(L"%");
        iconSize = MakeDesktopNumber(
            kMinimumItemIconSizePercent,
            kMaximumItemIconSizePercent, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.itemIconSizeScale =
                    static_cast<float>(value / 100.0);
            }, kDefaultItemIconSizeScale * 100.0);
        iconOpacity = MakeDesktopNumber(10.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.iconOpacity = static_cast<float>(value / 100.0);
            }, 100.0);
        exposedWidgetIconOpacity = MakeDesktopNumber(10.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.exposedWidgetIconOpacity = static_cast<float>(value / 100.0);
            }, 100.0);
        titleOpacity = MakeDesktopNumber(10.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.titleOpacity = static_cast<float>(value / 100.0);
            }, 100.0);
        titleShadowStrength = MakeDesktopNumber(0.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.titleShadowStrength = static_cast<float>(value / 100.0);
            }, 100.0);
        exposedWidgetTitleOpacity = MakeDesktopNumber(10.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.exposedWidgetTitleOpacity = static_cast<float>(value / 100.0);
            }, 100.0);
        exposedWidgetTitleShadowStrength = MakeDesktopNumber(0.0, 100.0, 1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.exposedWidgetTitleShadowStrength = static_cast<float>(value / 100.0);
            }, 100.0);
        itemFontSize = MakeDesktopNumber(
            kMinimumItemFontSizeCu, kMaximumItemFontSizeCu, 0.5, 1,
            [](DesktopDisplaySettings& settings, double value) {
                settings.itemFontSizeCu = static_cast<float>(value);
            }, 16.0);
        listFontSize = MakeDesktopNumber(
            kMinimumItemFontSizeCu, kMaximumItemFontSizeCu, 0.5, 1,
            [](DesktopDisplaySettings& settings, double value) {
                settings.listItemFontSizeCu = static_cast<float>(value);
            }, 16.0);
        fanTitleFontSize = MakeDesktopNumber(
            kMinimumItemFontSizeCu, kMaximumItemFontSizeCu, 0.5, 1,
            [](DesktopDisplaySettings& settings, double value) {
                settings.fanTitleFontSizeCu = static_cast<float>(value);
            }, kDefaultItemFontSizeCu);
        itemFontWeight = MakeDesktopNumber(
            font_weight_rules::DisplayPercent(font_weight_rules::kMinimumWeight),
            font_weight_rules::DisplayPercent(font_weight_rules::kMaximumWeight),
            1.0, 0,
            [](DesktopDisplaySettings& settings, double value) {
                settings.itemFontWeight = font_weight_rules::FromPercent(value);
            }, 100.0);
        itemFontWeight->slider.LargeChange(10.0);
        itemFontWeight->number.LargeChange(10.0);
        iconSpacing->SetUnit(L"%");
        iconSize->SetUnit(L"%");
        iconOpacity->SetUnit(L"%");
        exposedWidgetIconOpacity->SetUnit(L"%");
        titleOpacity->SetUnit(L"%");
        titleShadowStrength->SetUnit(L"%");
        exposedWidgetTitleOpacity->SetUnit(L"%");
        exposedWidgetTitleShadowStrength->SetUnit(L"%");
        itemFontSize->SetUnit(L"cu");
        listFontSize->SetUnit(L"cu");
        fanTitleFontSize->SetUnit(L"cu");
        itemFontWeight->SetUnit(L"%");
        displayCard.content.Children().Append(iconSize->root);
        displayCard.content.Children().Append(iconOpacity->root);
        displayCard.content.Children().Append(exposedWidgetIconOpacity->root);
        AppendCombo(displayCard, shortcutArrowRow, shortcutArrow);
        groupComponentBadges = muxc::ToggleSwitch{};
        groupComponentBadges.HorizontalAlignment(mux::HorizontalAlignment::Right);
        groupComponentBadgesRow.Initialize(groupComponentBadges);
        presenter_controls::StyleSettingsCard(groupComponentBadgesRow.root);
        groupComponentBadgesRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        displayCard.content.Children().Append(groupComponentBadgesRow.root);
        InitializeContinuousCard(titleCard, cardStyle, desktopIconsRoot);
        for (const auto* editor : {
                 titleOpacity.get(), titleShadowStrength.get(),
                 exposedWidgetTitleOpacity.get(), exposedWidgetTitleShadowStrength.get(),
                 itemFontSize.get(), listFontSize.get(), fanTitleFontSize.get(), itemFontWeight.get()})
        {
            titleCard.content.Children().Append(editor->root);
        }
        for (std::size_t i = 0; i < titleLineCombos.size(); ++i) AppendCombo(titleCard, titleLineRows[i], titleLineCombos[i]);
        AppendCombo(titleCard, titleOverflowRow, titleOverflow);
        StyleContinuousRows(displayCard);
        StyleContinuousRows(titleCard);

        InitializeCard(categoryLayoutCard, cardStyle, categoryRoot);
        collectPrograms = muxc::ToggleSwitch{};
        collectPrograms.HorizontalAlignment(mux::HorizontalAlignment::Right);
        collectProgramsRow.Initialize(collectPrograms);
        presenter_controls::StyleSettingsCard(collectProgramsRow.root);
        collectProgramsRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        categoryLayoutCard.content.Children().Append(collectProgramsRow.root);
        showCategoryTabCounts = muxc::ToggleSwitch{};
        showCategoryTabCounts.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        showCategoryTabCountsRow.Initialize(showCategoryTabCounts);
        presenter_controls::StyleSettingsCard(showCategoryTabCountsRow.root);
        showCategoryTabCountsRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        categoryLayoutCard.content.Children().Append(
            showCategoryTabCountsRow.root);

        muxc::StackPanel beautifyRows;
        beautifyCard.root = muxc::Border{};
        beautifyCard.title = muxc::TextBlock{};
        beautifyCard.content = beautifyRows;
        presenter_controls::InitializeSettingsGroup(
            beautifyCard.root, beautifyCard.title, beautifyRows, cardStyle);
        iconBeautificationRoot.Children().Append(beautifyCard.root);
        AppendCombo(beautifyCard, beautifyPresetRow, beautifyPreset);
        AppendCombo(beautifyCard, beautifyModeRow, beautifyMode);
        beautifyFileThumbnails = muxc::ToggleSwitch{};
        // The native template reserves 10 DIPs above and below its 20-DIP
        // track. Fit that internal layout to the adjacent 32-DIP editors too.
        beautifyFileThumbnails.Resources().Insert(
            winrt::box_value(L"ToggleSwitchPreContentMargin"), winrt::box_value(6.0));
        beautifyFileThumbnails.Resources().Insert(
            winrt::box_value(L"ToggleSwitchPostContentMargin"), winrt::box_value(6.0));
        beautifyFileThumbnails.MinHeight(0.0);
        beautifyFileThumbnails.Height(32.0);
        beautifyFileThumbnails.VerticalAlignment(mux::VerticalAlignment::Center);
        beautifyFileThumbnails.VerticalContentAlignment(mux::VerticalAlignment::Center);
        beautifyFileThumbnails.HorizontalAlignment(mux::HorizontalAlignment::Right);
        beautifyFileThumbnailsRow.Initialize(beautifyFileThumbnails);
        presenter_controls::StyleSettingsCard(beautifyFileThumbnailsRow.root);
        beautifyFileThumbnailsRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        beautifyCard.content.Children().Append(beautifyFileThumbnailsRow.root);
        iconThemes = std::make_unique<ThemeLibraryControls>(localize, "icon", false, beautifyPreset, 6, 5, cardStyle);
        beautifyPresetRow.controlHost.Content(nullptr);
        beautifyPresetRow.controlHost.Content(iconThemes->SelectionContent());
        iconBeautificationRoot.Children().Append(iconThemes->Content());
        beautifyAdvanced = muxc::StackPanel{};
        beautifyAdvanced.Spacing(8.0);
        iconBeautificationRoot.Children().Append(beautifyAdvanced);
        iconBeautificationRoot.Children().Append(iconThemes->SaveContent());
        iconThemes->SetCustomContent({beautifyAdvanced});

        iconShadowCard = muxc::Expander{};
        iconShadowCard.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        iconShadowCard.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        iconShadowCard.Padding({0});
        muxc::StackPanel shadowRows;
        for (auto& option : shadowOptions)
        {
            option.check = muxc::CheckBox{};
            option.check.MinWidth(0);
            option.label = muxc::TextBlock{};
            option.label.TextWrapping(mux::TextWrapping::Wrap);
            option.check.Content(option.label);

            option.slider = muxc::Slider{};
            option.slider.Minimum(kMinIconShadowStrength);
            option.slider.Maximum(kMaxIconShadowStrength);
            option.slider.StepFrequency(1);
            option.slider.SmallChange(1);
            option.slider.LargeChange(10);
            option.slider.VerticalAlignment(mux::VerticalAlignment::Center);
            option.value = muxc::TextBlock{};
            option.value.MinWidth(42);
            option.value.TextAlignment(mux::TextAlignment::Right);
            option.value.VerticalAlignment(mux::VerticalAlignment::Center);
            option.reset = muxc::Button{};

            muxc::Grid editors;
            editors.ColumnSpacing(8);
            muxc::ColumnDefinition sliderColumn;
            sliderColumn.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
            editors.ColumnDefinitions().Append(sliderColumn);
            for (int index = 0; index < 2; ++index)
            {
                muxc::ColumnDefinition column;
                column.Width(mux::GridLengthHelper::Auto());
                editors.ColumnDefinitions().Append(column);
            }
            editors.Children().Append(option.slider);
            muxc::Grid::SetColumn(option.value, 1);
            editors.Children().Append(option.value);
            muxc::Grid::SetColumn(option.reset, 2);
            editors.Children().Append(option.reset);

            SettingRow row;
            row.Initialize(editors, 228);
            row.text.Children().Clear();
            row.text.Children().Append(option.check);
            presenter_controls::StyleSettingsSubrow(row.root, &option == &shadowOptions.front(), 0);
            shadowRows.Children().Append(row.root);
        }
        iconShadowCard.Content(shadowRows);
        beautifyRows.Children().Append(presenter_controls::SettingsDisclosureRow(iconShadowCard));
        presenter_controls::UpdateSettingsSubrows(beautifyRows, 0.0);

        backgroundStart = MakeBeautifyColor(
            [](IconBeautifySettings& settings,
               const winrt::Windows::UI::Color& color) {
                settings.backgroundStartR = ColorFloat(color.R);
                settings.backgroundStartG = ColorFloat(color.G);
                settings.backgroundStartB = ColorFloat(color.B);
            });
        backgroundOpacity = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.backgroundOpacity =
                    static_cast<float>(value / 100.0);
            });
        backgroundOpacity->SetUnit(L"%");
        AppendAdvancedCombo(backgroundSourceRow, backgroundSource);
        gradientEditor = PanelGradientEditor::Create([this](auto key) { return L(key); },
            [this](const PanelGradient& gradient, bool commit) {
                UpdateBeautify(commit ? SettingsUpdateMode::PreviewAndCommit : SettingsUpdateMode::Preview,
                    [gradient](auto& settings) { settings.backgroundGradient = gradient; settings.gradientEnabled = false; });
                UpdateConditionalStates();
            });
        beautifyAdvanced.Children().Append(backgroundStart->root);
        beautifyAdvanced.Children().Append(backgroundOpacity->root);
        beautifyAdvanced.Children().Append(gradientEditor->Content());
        AppendAdvancedCombo(shapeRow, shape);

        glassEnabled = muxc::ToggleSwitch{};
        glassEnabled.HorizontalAlignment(mux::HorizontalAlignment::Right);
        glassEnabledRow.Initialize(glassEnabled);
        glassEnabledRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        edgeReflection = muxc::ToggleSwitch{};
        edgeReflection.HorizontalAlignment(mux::HorizontalAlignment::Right);
        edgeReflectionRow.Initialize(edgeReflection);
        edgeReflectionRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        glassBlurRadius = MakeBeautifyNumber(4.0, 48.0, 1.0, 0,
            [](auto& settings, double v) { settings.glassBlurRadius = static_cast<float>(v); });
        reflectionWidth = MakeBeautifyNumber(0.5, 4.0, 0.05, 2,
            [](auto& settings, double v) { settings.edgeHighlightWidth = static_cast<float>(v); });
        reflectionStrength = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](auto& settings, double v) { settings.edgeHighlightStrength = static_cast<float>(v / 100.0); });
        glassBlurRadius->SetUnit(L"px"); reflectionWidth->SetUnit(L"px"); reflectionStrength->SetUnit(L"%");
        beautifyAdvanced.Children().Append(glassEnabledRow.root);
        beautifyAdvanced.Children().Append(glassBlurRadius->root);
        beautifyAdvanced.Children().Append(edgeReflectionRow.root);
        beautifyAdvanced.Children().Append(reflectionWidth->root);
        beautifyAdvanced.Children().Append(reflectionStrength->root);
        edgeLightEditor = EdgeLightEditor::Create([this](auto key) { return L(key, L""); }, [this](auto const& light, bool commit) {
            UpdateBeautify(commit ? SettingsUpdateMode::PreviewAndCommit : SettingsUpdateMode::Preview, [light](auto& settings) { settings.edgeLight = light; });
        });
        beautifyAdvanced.Children().Append(edgeLightEditor->Content());
        contentScale = MakeBeautifyNumber(50.0, 90.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.contentScale = static_cast<float>(value / 100.0);
            });
        highlightStrength = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.textureHighlightStrength =
                    static_cast<float>(value / 100.0);
            });
        highlightSize = MakeBeautifyNumber(10.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.textureHighlightSize =
                    static_cast<float>(value / 100.0);
            });
        highlightAngle = MakeBeautifyNumber(-45.0, 45.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.textureHighlightAngle =
                    static_cast<float>(value / 45.0);
            });
        shadeStrength = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.textureShadeStrength =
                    static_cast<float>(value / 100.0);
            });
        edgeHighlight = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.textureEdgeHighlight =
                    static_cast<float>(value / 100.0);
            });
        contentScale->SetUnit(L"%");
        highlightStrength->SetUnit(L"%");
        highlightSize->SetUnit(L"%");
        highlightAngle->SetUnit(L"°");
        shadeStrength->SetUnit(L"%");
        edgeHighlight->SetUnit(L"%");
        for (const auto* editor : {contentScale.get(), highlightStrength.get(),
                 highlightSize.get(), highlightAngle.get(),
                 shadeStrength.get(), edgeHighlight.get()})
        {
            beautifyAdvanced.Children().Append(editor->root);
        }

        filterEnabled = muxc::ToggleSwitch{};
        filterEnabled.HorizontalAlignment(mux::HorizontalAlignment::Right);
        filterEnabledRow.Initialize(filterEnabled);
        filterEnabledRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        filterDetails = muxc::StackPanel{};
        filterDetails.Spacing(12.0);
        filterTint = MakeBeautifyColor(
            [](IconBeautifySettings& settings,
               const winrt::Windows::UI::Color& color) {
                settings.filterTintR = ColorFloat(color.R);
                settings.filterTintG = ColorFloat(color.G);
                settings.filterTintB = ColorFloat(color.B);
            });
        filterStrength = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.filterStrength =
                    static_cast<float>(value / 100.0);
            });
        shadowStrength = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.shadowStrength =
                    static_cast<float>(value / 100.0);
            });
        outlineEnabled = muxc::ToggleSwitch{};
        outlineEnabled.HorizontalAlignment(mux::HorizontalAlignment::Right);
        outlineEnabledRow.Initialize(outlineEnabled);
        outlineEnabledRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        outlineDetails = muxc::StackPanel{};
        outlineDetails.Spacing(12.0);
        outlineWidth = MakeBeautifyNumber(0.0, 4.0, 0.1, 1,
            [](IconBeautifySettings& settings, double value) {
                settings.outlineWidth = static_cast<float>(value);
            });
        outlineOpacity = MakeBeautifyNumber(0.0, 100.0, 1.0, 0,
            [](IconBeautifySettings& settings, double value) {
                settings.outlineOpacity =
                    static_cast<float>(value / 100.0);
            });
        filterStrength->SetUnit(L"%");
        shadowStrength->SetUnit(L"%");
        outlineWidth->SetUnit(L"px");
        outlineOpacity->SetUnit(L"%");
        outlineColor = MakeBeautifyColor(
            [](IconBeautifySettings& settings,
               const winrt::Windows::UI::Color& color) {
                settings.outlineR = ColorFloat(color.R);
                settings.outlineG = ColorFloat(color.G);
                settings.outlineB = ColorFloat(color.B);
            });
        beautifyAdvanced.Children().Append(filterEnabledRow.root);
        filterMode = muxc::ComboBox{};
        filterModeRow.Initialize(filterMode);
        filterDetails.Children().Append(filterModeRow.root);
        filterDetails.Children().Append(filterTint->root);
        filterDetails.Children().Append(filterStrength->root);
        beautifyAdvanced.Children().Append(filterDetails);
        beautifyAdvanced.Children().Append(shadowStrength->root);
        beautifyAdvanced.Children().Append(outlineEnabledRow.root);
        outlineDetails.Children().Append(outlineWidth->root);
        outlineDetails.Children().Append(outlineOpacity->root);
        outlineDetails.Children().Append(outlineColor->root);
        beautifyAdvanced.Children().Append(outlineDetails);

        beautifyAdvanced.Children().Clear();
        // The common custom controls remain directly visible. Only the
        // longer material/finish sections need disclosure.
        geometryTitle = muxc::TextBlock{};
        presenter_controls::StyleSettingsSectionHeading(geometryTitle);
        beautifyAdvanced.Children().Append(geometryTitle);
        muxc::StackPanel geometry;
        geometry.Spacing(8);
        beautifyAdvanced.Children().Append(geometry);
        geometry.Children().Append(shapeRow.root);
        geometry.Children().Append(contentScale->root);
        beautifySections.Initialize(beautifyAdvanced, true, false, false);
        for (auto const& control : std::array<mux::UIElement, 4>{backgroundSourceRow.root, backgroundStart->root, backgroundOpacity->root, gradientEditor->Content()})
            beautifySections.colors.Children().Append(control);
        beautifySections.material.Children().Append(glassEnabledRow.root); beautifySections.material.Children().Append(glassBlurRadius->root);
        beautifySections.border.Children().Append(outlineEnabledRow.root); beautifySections.border.Children().Append(outlineDetails);
        beautifySections.border.Children().Append(edgeReflectionRow.root); beautifySections.border.Children().Append(reflectionWidth->root);
        beautifySections.border.Children().Append(reflectionStrength->root); beautifySections.border.Children().Append(edgeLightEditor->Content());
        beautifyFinish = AppearanceSections::Section(beautifyAdvanced, finishTitle, &beautifySections.disclosures);
        for (auto const* editor : {highlightStrength.get(), highlightSize.get(), highlightAngle.get(), shadeStrength.get(), edgeHighlight.get(), shadowStrength.get()}) beautifyFinish.Children().Append(editor->root);
        beautifyFinish.Children().Append(filterEnabledRow.root); beautifyFinish.Children().Append(filterDetails);
        presenter_controls::UpdateSettingsSubrows(beautifyFinish, 0);

        InitializeCard(categoryRulesCard, cardStyle, categoryRoot);
        muxc::Grid categoryHeader;
        categoryHeader.ColumnSpacing(12);
        muxc::ColumnDefinition titleColumn;
        titleColumn.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
        muxc::ColumnDefinition actionColumn;
        actionColumn.Width(mux::GridLengthHelper::Auto());
        categoryHeader.ColumnDefinitions().Append(titleColumn);
        categoryHeader.ColumnDefinitions().Append(actionColumn);
        categoryRulesCard.content.Children().RemoveAt(0);
        categoryRulesCard.title.VerticalAlignment(mux::VerticalAlignment::Center);
        categoryHeader.Children().Append(categoryRulesCard.title);
        revealAddCategory = muxc::HyperlinkButton{};
        presenter_controls::ConfigureSettingsHeadingLink(revealAddCategory);
        muxc::Grid::SetColumn(revealAddCategory, 1);
        categoryHeader.Children().Append(revealAddCategory);
        categoryRulesCard.content.Children().InsertAt(0, categoryHeader);
        const auto makeSubsectionHeading = [] {
            muxc::TextBlock heading{};
            heading.FontWeight(
                winrt::Windows::UI::Text::FontWeights::SemiBold());
            heading.TextWrapping(mux::TextWrapping::Wrap);
            return heading;
        };
        addCategoryHeading = makeSubsectionHeading();
        categoryRulePanel = muxc::StackPanel{};
        categoryRulePanel.Spacing(0.0);
        muxc::Border categorySurface;
        presenter_controls::StyleSettingsCard(categorySurface);
        categorySurface.Padding({0});
        categorySurface.Child(categoryRulePanel);
        categoryRulesCard.content.Children().Append(categorySurface);
        addCategorySection = muxc::Expander{};
        addCategorySection.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        addCategorySection.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        addCategorySection.IsExpanded(false);
        addCategorySection.Visibility(mux::Visibility::Collapsed);
        addCategorySection.Header(addCategoryHeading);
        muxc::StackPanel addCategoryBody;
        addCategoryBody.Spacing(12);
        addCategorySection.Content(addCategoryBody);
        categoryRoot.Children().Append(addCategorySection);
        newCategoryLabel = muxc::TextBox{};
        newCategoryExtensions = muxc::TextBox{};
        addCategory = muxc::Button{};
        newCategoryNameActions = muxc::Grid{};
        newCategoryNameActions.ColumnSpacing(8.0);
        muxc::ColumnDefinition newNameColumn{};
        newNameColumn.Width(mux::GridLengthHelper::FromValueAndType(
            1.0, mux::GridUnitType::Star));
        muxc::ColumnDefinition newAddColumn{};
        newAddColumn.Width(mux::GridLengthHelper::Auto());
        newCategoryNameActions.ColumnDefinitions().Append(newNameColumn);
        newCategoryNameActions.ColumnDefinitions().Append(newAddColumn);
        newCategoryNameActions.Children().Append(newCategoryLabel);
        muxc::Grid::SetColumn(addCategory, 1);
        newCategoryNameActions.Children().Append(addCategory);
        InitializeCategoryTextRow(newCategoryLabelRow, newCategoryNameActions);
        InitializeCategoryTextRow(newCategoryExtensionsRow, newCategoryExtensions);
        addCategoryBody.Children().Append(newCategoryLabelRow.root);
        addCategoryBody.Children().Append(
            newCategoryExtensionsRow.root);
        presenter_controls::UpdateSettingsSubrows(addCategoryBody, 0);
    }

    template <typename Edit>
    void UpdateDesktop(SettingsUpdateMode mode, Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.updateDesktop)
        {
            actions.updateDesktop(generation, mode,
                DesktopPageActions::DesktopEdit(std::move(edit)));
        }
    }

    template <typename Edit>
    void UpdatePersonalization(SettingsUpdateMode mode, Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.updatePersonalization)
        {
            actions.updatePersonalization(generation, mode,
                DesktopPageActions::PersonalizationEdit(std::move(edit)));
        }
    }

    template <typename Edit>
    void UpdateCategory(SettingsUpdateMode mode, Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.updateCategory)
        {
            actions.updateCategory(generation, mode,
                DesktopPageActions::CategoryEdit(std::move(edit)));
        }
    }

    template <typename Edit>
    void UpdateBeautify(SettingsUpdateMode mode, Edit edit)
    {
        UpdateDesktop(mode,
            [edit = std::move(edit)](DesktopDisplaySettings& desktop) mutable {
                edit(desktop.iconBeautify);
                desktop.iconBeautify.enabled = true;
                desktop.iconBeautify.preset = IconBeautifyPreset::Custom;
            });
    }

    void HookEvents()
    {
        for (std::size_t i = 0; i < titleLineCombos.size(); ++i)
            titleLineTokens[i] = titleLineCombos[i].SelectionChanged([this, i](const auto&, const auto&) {
                const int lines = titleLineCombos[i].SelectedIndex() + 1;
                if (lines < 1 || lines > 2) return;
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit, [i, lines](DesktopDisplaySettings& s) {
                    const std::array<int DesktopDisplaySettings::*, 3> fields{&DesktopDisplaySettings::desktopTitleLines, &DesktopDisplaySettings::largeFolderTitleLines, &DesktopDisplaySettings::scrollingTitleLines};
                    s.*fields[i] = lines;
                });
            });
        titleOverflowToken = titleOverflow.SelectionChanged(
            [this](const auto&, const auto&) {
                const int selection = titleOverflow.SelectedIndex();
                if (selection < 0 || selection > 1) return;
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                    [selection](DesktopDisplaySettings& settings) {
                        settings.titleEllipsis = selection == 0;
                    });
            });
        shortcutArrowToken = shortcutArrow.SelectionChanged(
            [this](const auto&, const auto&) {
                const int selection = shortcutArrow.SelectedIndex();
                if (selection < 0) return;
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                    [selection](DesktopDisplaySettings& settings) {
                        settings.shortcutArrowMode = selection;
                    });
            });
        groupComponentBadgesToken = groupComponentBadges.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = groupComponentBadges.IsOn();
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                    [enabled](DesktopDisplaySettings& settings) {
                        settings.groupComponentBadges = enabled;
                    });
            });
        showCountsToken = showCategoryTabCounts.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = showCategoryTabCounts.IsOn();
                UpdatePersonalization(SettingsUpdateMode::PreviewAndCommit,
                    [enabled](PersonalizationSettings& settings) {
                        settings.showCategoryTabCounts = enabled;
                    });
            });
        collectProgramsToken = collectPrograms.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = collectPrograms.IsOn();
                UpdateCategory(SettingsUpdateMode::PreviewAndCommit,
                    [enabled](CategorySettings& settings) {
                        settings.collectProgramsEnabled = enabled;
                    });
                if (!closed && active && hasSnapshot && !updatingControls &&
                    actions.commitCategory)
                    actions.commitCategory(generation);
            });
        beautifyPresetToken = beautifyPreset.SelectionChanged(
            [this](const auto&, const auto&) {
                if (updatingControls || !active || !hasSnapshot || iconThemes->Synchronizing()) return;
                const int selection = beautifyPreset.SelectedIndex();
                if (iconEditorMode && selection == 6)
                {
                    if (actions.iconThemeInheritanceChanged) actions.iconThemeInheritanceChanged(true);
                    UpdateConditionalStates(); return;
                }
                if (iconEditorMode && actions.iconThemeInheritanceChanged) actions.iconThemeInheritanceChanged(false);
                if (iconThemes->ApplySelection()) { UpdateConditionalStates(); return; }
                if (selection < 0 ||
                    static_cast<std::size_t>(selection) >=
                        kBeautifyPresets.size())
                    return;
                if (!updatingControls && active && hasSnapshot)
                { edgeLightEditor->Cancel(); gradientEditor->Cancel(); }
                const IconBeautifyPreset preset =
                    kBeautifyPresets[static_cast<std::size_t>(selection)];
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                    [preset](DesktopDisplaySettings& desktop) {
                        if (preset == IconBeautifyPreset::Custom)
                        {
                            desktop.iconBeautify.preset = preset;
                            desktop.iconBeautify.enabled = true;
                        }
                        else
                        {
                            const int strategy = desktop.iconBeautify.mode;
                            desktop.iconBeautify = icon_beautify::MakePreset(preset);
                            desktop.iconBeautify.mode = strategy;
                        }
                    });
                UpdateConditionalStates();
            });
        beautifyModeToken = beautifyMode.SelectionChanged(
            [this](const auto&, const auto&) {
                const int selection = beautifyMode.SelectedIndex();
                if (selection < 0) return;
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                    [selection](DesktopDisplaySettings& settings) { settings.iconBeautify.mode = selection; });
            });
        beautifyFileThumbnailsToken = beautifyFileThumbnails.Toggled([this](auto const&, auto const&) {
            if (iconEditorMode) return;
            const bool enabled = beautifyFileThumbnails.IsOn();
            UpdateDesktop(SettingsUpdateMode::PreviewAndCommit,
                [enabled](DesktopDisplaySettings& settings) { settings.beautifyFileThumbnails = enabled; });
        });
        for (auto& option : shadowOptions)
        {
            option.clicked = option.check.Click([this, field = option.field](const auto& sender, const auto&) {
                const bool enabled = sender.template as<muxc::CheckBox>().IsChecked().Value();
                UpdateDesktop(SettingsUpdateMode::Commit, [field, enabled](DesktopDisplaySettings& settings) {
                    settings.iconShadows.*field = enabled;
                });
            });
            option.strengthUpdate.Initialize([this, field = option.strengthField](int strength) {
                UpdateDesktop(SettingsUpdateMode::PreviewAndCommit, [field, strength](DesktopDisplaySettings& settings) {
                    settings.iconShadows.*field = strength;
                });
            });
            option.changed = option.slider.ValueChanged([this, &option](const auto&, const auto& args) {
                const int strength = static_cast<int>(std::lround(args.NewValue()));
                option.value.Text(std::to_wstring(strength) + L"%");
                option.reset.IsEnabled(strength != kDefaultIconShadowStrength);
                if (!updatingControls && !closed && active && !iconEditorMode)
                    option.strengthUpdate.Queue(strength);
            });
            option.resetClicked = option.reset.Click([this, &option](const auto&, const auto&) {
                if (closed || !active || iconEditorMode) return;
                option.slider.Value(kDefaultIconShadowStrength);
                option.strengthUpdate.Queue(kDefaultIconShadowStrength);
                option.strengthUpdate.Flush();
            });
        }
        glassEnabledToken = glassEnabled.Toggled([this](auto const&, auto const&) {
            const bool v = glassEnabled.IsOn();
            UpdateBeautify(SettingsUpdateMode::PreviewAndCommit, [v](auto& settings) { settings.glassEnabled = v; });
        });
        edgeReflectionToken = edgeReflection.Toggled([this](auto const&, auto const&) {
            UpdateConditionalStates();
            const bool v = edgeReflection.IsOn();
            UpdateBeautify(SettingsUpdateMode::PreviewAndCommit, [v](auto& settings) { settings.edgeHighlightEnabled = v; });
        });
        backgroundSourceToken = backgroundSource.SelectionChanged([this](auto const&, auto const&) {
            const int source = backgroundSource.SelectedIndex(); if (source < 0) return;
            UpdateBeautify(SettingsUpdateMode::PreviewAndCommit, [source](auto& settings) { settings.backgroundSource = source; });
            UpdateConditionalStates();
        });
        filterModeToken = filterMode.SelectionChanged([this](auto const&, auto const&) {
            const int mode = filterMode.SelectedIndex(); if (mode < 0) return;
            UpdateBeautify(SettingsUpdateMode::PreviewAndCommit, [mode](auto& settings) { settings.filterMode = mode; });
        });
        shapeToken = shape.SelectionChanged(
            [this](const auto&, const auto&) {
                const int selection = shape.SelectedIndex();
                if (selection < 0 ||
                    static_cast<std::size_t>(selection) >=
                        kBeautifyShapes.size())
                    return;
                const auto value =
                    kBeautifyShapes[static_cast<std::size_t>(selection)];
                UpdateBeautify(SettingsUpdateMode::PreviewAndCommit,
                    [value](IconBeautifySettings& settings) {
                        settings.shape = value;
                    });
            });
        filterEnabledToken = filterEnabled.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = filterEnabled.IsOn();
                UpdateBeautify(SettingsUpdateMode::PreviewAndCommit,
                    [enabled](IconBeautifySettings& settings) {
                        if (enabled && !settings.filterEnabled && settings.filterMode == 0)
                        { settings.filterMode = 1; settings.filterStrength = .35f; }
                        settings.filterEnabled = enabled;
                    });
                UpdateConditionalStates();
            });
        outlineEnabledToken = outlineEnabled.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = outlineEnabled.IsOn();
                UpdateBeautify(SettingsUpdateMode::PreviewAndCommit,
                    [enabled](IconBeautifySettings& settings) {
                        settings.outlineEnabled = enabled;
                    });
                UpdateConditionalStates();
            });
        addCategoryToken = addCategory.Click(
            [this](const auto&, const auto&) { AddCategoryRule(); });
        revealAddCategoryToken = revealAddCategory.Click([this](const auto&, const auto&) {
            if (closed || !active) return;
            RevealAddCategoryEditor();
            if (navigate) navigate(SettingsRoute::ForPage(SettingsPage::DesktopCategories, "desktop.category.add"));
        });
    }

    void RevealAddCategoryEditor() const noexcept
    {
        if (closed) return;
        addCategorySection.Visibility(mux::Visibility::Visible);
        addCategorySection.IsExpanded(true);
    }

    void SetCategoryPageActive(bool value) noexcept
    {
        if (closed || categoryPageActive == value) return;
        categoryPageActive = value;
        // A page visit controls disclosure only. Keep the unsaved form and
        // pending host acknowledgement intact when leaving this page.
        addCategorySection.IsExpanded(false);
        addCategorySection.Visibility(mux::Visibility::Collapsed);
    }

    std::wstring RuleLabel(const CategoryRule& rule) const
    {
        if (rule.id == L"programs")
            return L("widget.categories.default_program", L"Programs");
        if (!rule.customLabel.empty())
            return rule.customLabel;
        if (rule.id == L"folders")
            return L("widget.categories.folder", L"Folders");
        if (rule.id == L"videos")
            return L("widget.categories.default_video", L"Videos");
        if (rule.id == L"images")
            return L("widget.categories.default_image", L"Images");
        if (rule.id == L"documents")
            return L("widget.categories.default_document", L"Documents");
        if (rule.id == L"archives")
            return L("widget.categories.default_archive", L"Archives");
        if (rule.id == L"audio")
            return L("widget.categories.default_audio", L"Audio");
        return L("widget.categories.unnamed", L"Unnamed");
    }

    void AddCategoryRule()
    {
        if (closed || !active || !hasSnapshot || updatingControls || !actions.updateCategory)
            return;
        std::wstring label = Trim(newCategoryLabel.Text().c_str());
        if (label.empty())
            label = L("app.settings.new_category", L"New category");
        const std::wstring extensions = newCategoryExtensions.Text().c_str();
        pendingCategoryId.clear();
        pendingCategoryLabel = newCategoryLabel.Text().c_str();
        pendingCategoryExtensions = extensions;
        pendingCategoryGeneration = generation;
        // EditCategory applies this edit before publishing the updated snapshot.
        UpdateCategory(SettingsUpdateMode::PreviewAndCommit,
            [this, label = std::move(label), extensions](
                CategorySettings& settings) mutable {
                if (auto id = AppendCustomCategoryRule(settings, std::move(label), extensions))
                    pendingCategoryId = std::move(*id);
            });
    }

    void RemoveCategoryRule(std::wstring id)
    {
        if (IsBuiltinCategoryRuleId(id)) return;
        UpdateCategory(SettingsUpdateMode::PreviewAndCommit,
            [id = std::move(id)](CategorySettings& settings) {
                settings.rules.erase(
                    std::remove_if(
                        settings.rules.begin(), settings.rules.end(),
                        [&id](const CategoryRule& rule) {
                            return rule.id == id;
                        }),
                    settings.rules.end());
            });
    }

    void EditCategoryLabel(const std::wstring& id, std::wstring label)
    {
        UpdateCategory(SettingsUpdateMode::PreviewAndCommit,
            [id, label = std::move(label)](CategorySettings& settings) {
                const auto found = std::find_if(
                    settings.rules.begin(), settings.rules.end(),
                    [&id](const CategoryRule& rule) {
                        return rule.id == id;
                    });
                if (found != settings.rules.end())
                    found->customLabel = label;
            });
    }

    void EditCategoryExtensions(
        const std::wstring& id,
        std::wstring extensions)
    {
        UpdateCategory(SettingsUpdateMode::PreviewAndCommit,
            [id, extensions = std::move(extensions)](
                CategorySettings& settings) {
                const auto found = std::find_if(
                    settings.rules.begin(), settings.rules.end(),
                    [&id](const CategoryRule& rule) {
                        return rule.id == id;
                    });
                if (found != settings.rules.end())
                    found->extensions = extensions;
            });
    }

    void RestoreCategoryField(const std::wstring& id, bool extensions)
    {
        UpdateCategory(SettingsUpdateMode::PreviewAndCommit, [id, extensions](CategorySettings& settings) {
            const auto* builtin = BuiltinCategoryRule(id);
            if (!builtin) return;
            for (auto& rule : settings.rules)
            {
                if (rule.id != id) continue;
                if (extensions) rule.extensions = builtin->extensions;
                else rule.customLabel.clear();
            }
        });
    }

    static const CategoryRule* BuiltinCategoryRule(const std::wstring& id)
    {
        static const auto defaults = CategorySettings::Defaults();
        const auto builtin = std::ranges::find(defaults.rules, id, &CategoryRule::id);
        return builtin == defaults.rules.end() ? nullptr : &*builtin;
    }

    void CloseRuleRows() noexcept
    {
        for (auto& row : ruleRows)
            row->Close();
        ruleRows.clear();
    }

    void BuildRuleRows(const CategorySettings& settings)
    {
        std::unordered_map<std::wstring, bool> expanded;
        for (const auto& row : ruleRows)
            expanded.emplace(row->id, row->section.IsExpanded());
        CloseRuleRows();
        categoryRulePanel.Children().Clear();
        ruleRows.reserve(settings.rules.size());
        for (const CategoryRule& rule : settings.rules)
        {
            auto row = std::make_unique<RuleRow>();
            row->id = rule.id;
            row->customLabel = rule.customLabel;
            row->root = muxc::Border{};
            row->content = muxc::StackPanel{};
            row->content.Spacing(2.0);
            row->label = muxc::TextBox{};
            row->extensions = muxc::TextBox{};
            row->remove = muxc::Button{};
            row->enabled = muxc::Button{};
            row->restoreName = muxc::Button{};
            row->restoreExtensions = muxc::Button{};
            row->enabledValue = rule.enabled;
            row->enabled.MinWidth(88.0);
            row->remove.MinWidth(88.0);
            row->remove.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
            row->enabled.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
            row->enabled.HorizontalAlignment(mux::HorizontalAlignment::Right);
            row->enabled.VerticalAlignment(mux::VerticalAlignment::Center);
            row->nameActions = muxc::Grid{};
            row->nameActions.ColumnSpacing(8.0);
            muxc::ColumnDefinition labelColumn{};
            labelColumn.Width(mux::GridLengthHelper::FromValueAndType(
                1.0, mux::GridUnitType::Star));
            row->nameActions.ColumnDefinitions().Append(labelColumn);
            muxc::ColumnDefinition restoreColumn{};
            restoreColumn.Width(mux::GridLengthHelper::Auto());
            row->nameActions.ColumnDefinitions().Append(restoreColumn);
            row->label.Text(RuleLabel(rule));
            if (rule.id == L"programs")
            {
                row->label.IsReadOnly(true);
                row->remove.Visibility(mux::Visibility::Collapsed);
            }
            row->extensions.Text(rule.extensions);
            row->nameActions.Children().Append(row->label);
            if (IsBuiltinCategoryRuleId(rule.id))
            {
                row->remove.Visibility(mux::Visibility::Collapsed);
                muxc::Grid::SetColumn(row->restoreName, 1);
                row->nameActions.Children().Append(row->restoreName);
            }
            InitializeCategoryTextRow(row->labelRow, row->nameActions);
            muxc::Grid extensionActions{};
            extensionActions.ColumnSpacing(8.0);
            muxc::ColumnDefinition extensionColumn{};
            extensionColumn.Width(mux::GridLengthHelper::FromValueAndType(1.0, mux::GridUnitType::Star));
            muxc::ColumnDefinition restoreExtensionColumn{};
            restoreExtensionColumn.Width(mux::GridLengthHelper::Auto());
            extensionActions.ColumnDefinitions().Append(extensionColumn);
            extensionActions.ColumnDefinitions().Append(restoreExtensionColumn);
            extensionActions.Children().Append(row->extensions);
            if (IsBuiltinCategoryRuleId(rule.id))
            {
                muxc::Grid::SetColumn(row->restoreExtensions, 1);
                extensionActions.Children().Append(row->restoreExtensions);
            }
            InitializeCategoryTextRow(row->extensionsRow, extensionActions);
            row->content.Children().Append(row->labelRow.root);
            row->content.Children().Append(row->extensionsRow.root);
            presenter_controls::UpdateSettingsSubrows(row->content, 0);
            row->section = muxc::Expander{};
            row->section.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
            row->section.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
            row->section.IsExpanded(expanded.contains(rule.id) && expanded.at(rule.id));
            muxc::Grid ruleHeader;
            ruleHeader.ColumnSpacing(12);
            muxc::ColumnDefinition headingColumn, commandColumn;
            headingColumn.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
            commandColumn.Width(mux::GridLengthHelper::Auto());
            ruleHeader.ColumnDefinitions().Append(headingColumn);
            ruleHeader.ColumnDefinitions().Append(commandColumn);
            row->heading = muxc::TextBlock{};
            row->heading.TextWrapping(mux::TextWrapping::Wrap);
            row->heading.VerticalAlignment(mux::VerticalAlignment::Center);
            ruleHeader.Children().Append(row->heading);
            const muxc::Button command = IsBuiltinCategoryRuleId(rule.id) ? row->enabled : row->remove;
            muxc::Grid::SetColumn(command, 1);
            ruleHeader.Children().Append(command);
            row->section.Header(ruleHeader);
            const auto weakHeader = winrt::make_weak(ruleHeader);
            row->section.SizeChanged([weakHeader](const auto&, const mux::SizeChangedEventArgs& args) {
                if (const auto header = weakHeader.get())
                    header.Width(std::max(0.0, args.NewSize().Width - 80.0));
            });
            row->section.Content(row->content);
            row->section.Padding({0});
            row->root = presenter_controls::SettingsDisclosureRow(row->section, ruleRows.empty());
            categoryRulePanel.Children().Append(row->root);

            RuleRow* const raw = row.get();
            row->restoreNameToken = row->restoreName.Click([this, raw](const auto&, const auto&) {
                if (!raw->closed) RestoreCategoryField(raw->id, false);
            });
            row->restoreExtensionsToken = row->restoreExtensions.Click([this, raw](const auto&, const auto&) {
                if (!raw->closed) RestoreCategoryField(raw->id, true);
            });
            row->enabledToken = row->enabled.Click([this, raw](const auto&, const auto&) {
                if (updatingControls || raw->closed) return;
                const bool enabled = !raw->enabledValue;
                raw->enabledValue = enabled;
                LocalizeCategoryEnabledButton(*raw);
                const auto id = raw->id;
                UpdateCategory(SettingsUpdateMode::PreviewAndCommit, [id, enabled](CategorySettings& settings) {
                    for (auto& rule : settings.rules) if (rule.id == id) rule.enabled = enabled;
                });
            });
            const auto* builtin = BuiltinCategoryRule(rule.id);
            row->restoreName.IsEnabled(builtin && !rule.customLabel.empty());
            row->restoreExtensions.IsEnabled(builtin && rule.extensions != builtin->extensions);
            row->labelToken = row->label.TextChanged(
                [this, raw, builtin](const auto&, const auto&) {
                    if (updatingControls || raw->closed) return;
                    raw->customLabel = raw->label.Text().c_str();
                    raw->restoreName.IsEnabled(builtin && !raw->customLabel.empty());
                    raw->heading.Text(raw->label.Text());
                    EditCategoryLabel(raw->id, raw->label.Text().c_str());
                });
            row->extensionsToken = row->extensions.TextChanged(
                [this, raw, builtin](const auto&, const auto&) {
                    if (updatingControls || raw->closed) return;
                    raw->restoreExtensions.IsEnabled(builtin && raw->extensions.Text() != builtin->extensions);
                    EditCategoryExtensions(
                        raw->id, raw->extensions.Text().c_str());
                });
            row->removeToken = row->remove.Click(
                [this, raw](const auto&, const auto&) {
                    if (!raw->closed)
                        RemoveCategoryRule(raw->id);
                });
            ruleRows.push_back(std::move(row));
        }
        LocalizeRuleRows();
    }

    bool RuleTopologyMatches(const CategorySettings& settings) const
    {
        if (ruleRows.size() != settings.rules.size())
            return false;
        for (std::size_t index = 0; index < ruleRows.size(); ++index)
            if (ruleRows[index]->id != settings.rules[index].id)
                return false;
        return true;
    }

    void PatchRuleRows(const CategorySettings& settings)
    {
        if (!RuleTopologyMatches(settings))
        {
            BuildRuleRows(settings);
            return;
        }
        for (std::size_t index = 0; index < ruleRows.size(); ++index)
        {
            const CategoryRule& rule = settings.rules[index];
            RuleRow& row = *ruleRows[index];
            row.customLabel = rule.customLabel;
            row.enabledValue = rule.enabled;
            if (row.label.FocusState() == mux::FocusState::Unfocused)
                row.label.Text(RuleLabel(rule));
            if (row.extensions.FocusState() == mux::FocusState::Unfocused)
                row.extensions.Text(rule.extensions);
            const auto* builtin = BuiltinCategoryRule(rule.id);
            row.restoreName.IsEnabled(builtin && !rule.customLabel.empty());
            row.restoreExtensions.IsEnabled(builtin && rule.extensions != builtin->extensions);
        }
        LocalizeRuleRows();
    }

    void LocalizeCategoryEnabledButton(RuleRow& row)
    {
        const auto action = row.enabledValue
            ? L("app.settings.widgets_disable", L"Disable")
            : L("app.settings.widgets_enable", L"Enable");
        row.enabled.Content(winrt::box_value(action));
        muxa::AutomationProperties::SetName(row.enabled, action + L" " + row.label.Text());
    }

    void SetCategoryExtensionHelp(const muxc::TextBox& extensions)
    {
        const auto help = L("app.settings.category_format_hint",
            L"Separate extensions with spaces, commas or semicolons, for example .jpg .png.") +
            L"\n" + L("app.settings.category_hint",
                L".TYPE:FOLDER matches folders themselves. If several rules match, the first enabled match "
                L"wins. Standard extensions also match shortcut file targets. .LNK:FOLDER matches folder "
                L"shortcuts, .LNK:.PDF matches PDF shortcuts, and .LNK:APP matches application shortcuts. "
                L".URL:STEAM and .URL:EPIC match Steam and Epic Games launch links, respectively.");
        muxc::ToolTipService::SetToolTip(extensions, winrt::box_value(help));
        muxa::AutomationProperties::SetHelpText(extensions, help);
    }

    void LocalizeRuleRows()
    {
        for (const auto& row : ruleRows)
        {
            // Language changes do not change the category domain revision.
            // Refresh default names with the captions, without turning their
            // translated display text into a persisted custom name.
            if ((row->id == L"programs" ||
                    (row->customLabel.empty() && IsBuiltinCategoryRuleId(row->id))) &&
                (row->id == L"programs" || row->label.FocusState() == mux::FocusState::Unfocused))
                row->label.Text(RuleLabel(CategoryRule{row->id, row->customLabel, L""}));
            row->labelRow.SetText(
                L("app.settings.category_name", L"Category name"));
            row->extensionsRow.SetText(
                L("app.settings.category_extensions", L"Extensions"));
            row->heading.Text(row->label.Text());
            muxa::AutomationProperties::SetName(row->section, row->label.Text());
            row->extensions.PlaceholderText(L".jpg .png");
            SetCategoryExtensionHelp(row->extensions);
            row->remove.Content(winrt::box_value(
                L("app.settings.delete", L"Delete")));
            const auto restore = L("app.settings.restore_default", L"Restore default");
            presenter_controls::ConfigureRestoreDefaultButton(row->restoreName,
                std::wstring((restore + L" · " + L("app.settings.category_name", L"Category name") + L" · " + row->label.Text()).c_str()));
            presenter_controls::ConfigureRestoreDefaultButton(row->restoreExtensions,
                std::wstring((restore + L" · " + L("app.settings.category_extensions", L"Extensions") + L" · " + row->label.Text()).c_str()));
            LocalizeCategoryEnabledButton(*row);
            muxa::AutomationProperties::SetName(row->remove,
                L("app.settings.delete", L"Delete") + L" " +
                    row->label.Text());
        }
    }

    void UpdateConditionalStates()
    {
        SetDependentVisibility(beautifyModeRow.root, beautifyEnabled || iconEditorMode, beautifyPreset);
        SetDependentVisibility(beautifyFileThumbnailsRow.root, beautifyEnabled && !iconEditorMode, beautifyPreset);
        iconShadowCard.Visibility(iconEditorMode ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        SetDependentVisibility(edgeLightEditor->Content(), edgeReflection.IsOn(), edgeReflection);
        SetDependentVisibility(glassBlurRadius->root, glassEnabled.IsOn(), glassEnabled);
        SetDependentVisibility(reflectionWidth->root, edgeReflection.IsOn(), edgeReflection);
        SetDependentVisibility(reflectionStrength->root, edgeReflection.IsOn(), edgeReflection);
        const bool customSolid = backgroundSource.SelectedIndex() == 0 && !gradientEditor->Value().enabled;
        SetDependentVisibility(backgroundStart->root, customSolid, backgroundSource);
        backgroundStart->SetEnabled(customSolid);
        gradientEditor->SetAutomaticColors(backgroundSource.SelectedIndex() != 0);
        SetDependentVisibility(filterDetails, filterEnabled.IsOn(), filterEnabled);
        SetDependentVisibility(outlineDetails, outlineEnabled.IsOn(), outlineEnabled);
        beautifySections.UpdateRows();
        if (iconEditorMode && followGlobalIconTheme) beautifyAdvanced.Visibility(mux::Visibility::Collapsed);
        presenter_controls::UpdateSettingsSubrows(beautifyFinish, 0);
        presenter_controls::UpdateSettingsSubrows(filterDetails, 16);
        presenter_controls::UpdateSettingsSubrows(outlineDetails, 16);
        for (const auto& child : {glassBlurRadius->root, reflectionWidth->root, reflectionStrength->root})
            presenter_controls::StyleSettingsSubrow(child, false, 16);
    }

    void PatchDesktop(const DesktopDisplaySettings& settings)
    {
        const std::array<int, 3> lines{settings.desktopTitleLines, settings.largeFolderTitleLines, settings.scrollingTitleLines};
        for (std::size_t i = 0; i < lines.size(); ++i) titleLineCombos[i].SelectedIndex(std::clamp(lines[i], 1, 2) - 1);
        titleOverflow.SelectedIndex(settings.titleEllipsis ? 0 : 1);
        iconSpacing->SetValue(settings.iconSpacingScale * 100.0);
        scrollingIconSpacingY->SetValue(settings.scrollingIconSpacingYScale * 100.0);
        listRowSpacing->SetValue(settings.listRowSpacingScale * 100.0);
        iconSize->SetValue(item_layout_rules::IconSizePercent(settings.itemIconSizeScale));
        iconOpacity->SetValue(settings.iconOpacity * 100.0);
        exposedWidgetIconOpacity->SetValue(settings.exposedWidgetIconOpacity * 100.0);
        titleOpacity->SetValue(settings.titleOpacity * 100.0);
        titleShadowStrength->SetValue(settings.titleShadowStrength * 100.0);
        exposedWidgetTitleOpacity->SetValue(settings.exposedWidgetTitleOpacity * 100.0);
        exposedWidgetTitleShadowStrength->SetValue(settings.exposedWidgetTitleShadowStrength * 100.0);
        itemFontSize->SetValue(settings.itemFontSizeCu);
        listFontSize->SetValue(settings.listItemFontSizeCu);
        fanTitleFontSize->SetValue(settings.fanTitleFontSizeCu);
        itemFontWeight->SetValue(font_weight_rules::DisplayPercent(settings.itemFontWeight));
        // A legacy weight can round to 100% without being the default weight.
        if (!itemFontWeight->IsEditing())
            itemFontWeight->reset.IsEnabled(settings.itemFontWeight != font_weight_rules::kDefaultWeight);
        shortcutArrow.SelectedIndex(
            std::clamp(settings.shortcutArrowMode, 0, 2));
        groupComponentBadges.IsOn(settings.groupComponentBadges);
        beautifyFileThumbnails.IsOn(settings.beautifyFileThumbnails);
        for (const auto& option : shadowOptions)
        {
            option.check.IsChecked(settings.iconShadows.*(option.field));
            if (!option.strengthUpdate.pending)
            {
                const int strength = settings.iconShadows.*(option.strengthField);
                option.slider.Value(strength);
                option.value.Text(std::to_wstring(strength) + L"%");
                option.reset.IsEnabled(strength != kDefaultIconShadowStrength);
            }
        }

        const IconBeautifySettings& value = settings.iconBeautify;
        beautifyEnabled = value.enabled;
        beautifyPreset.SelectedIndex(iconEditorMode && followGlobalIconTheme ? 6 : IndexOf(kBeautifyPresets, value.preset));
        beautifyMode.SelectedIndex(std::clamp(value.mode, 0, iconEditorMode ? 2 : 1));
        backgroundStart->SetColor(MakeColor(
            value.backgroundStartR,
            value.backgroundStartG,
            value.backgroundStartB));
        backgroundOpacity->SetValue(value.backgroundOpacity * 100.0);
        glassEnabled.IsOn(value.glassEnabled); edgeReflection.IsOn(value.edgeHighlightEnabled);
        glassBlurRadius->SetValue(value.glassBlurRadius);
        edgeLightEditor->SetValue(value.edgeLight);
        reflectionWidth->SetValue(value.edgeHighlightWidth);
        reflectionStrength->SetValue(value.edgeHighlightStrength * 100.0);
        backgroundSource.SelectedIndex(value.backgroundSource);
        gradientEditor->SetValue(icon_beautify::BackgroundGradient(value));
        gradientEditor->SetAutomaticColors(value.backgroundSource != 0);
        shape.SelectedIndex(IndexOf(kBeautifyShapes, value.shape));
        contentScale->SetValue(value.contentScale * 100.0);
        highlightStrength->SetValue(
            value.textureHighlightStrength * 100.0);
        highlightSize->SetValue(value.textureHighlightSize * 100.0);
        highlightAngle->SetValue(value.textureHighlightAngle * 45.0);
        shadeStrength->SetValue(value.textureShadeStrength * 100.0);
        edgeHighlight->SetValue(value.textureEdgeHighlight * 100.0);
        filterEnabled.IsOn(value.filterEnabled);
        filterMode.SelectedIndex(value.filterMode);
        filterTint->SetColor(MakeColor(
            value.filterTintR, value.filterTintG, value.filterTintB));
        filterStrength->SetValue(value.filterStrength * 100.0);
        shadowStrength->SetValue(value.shadowStrength * 100.0);
        outlineEnabled.IsOn(value.outlineEnabled);
        outlineWidth->SetValue(value.outlineWidth);
        outlineOpacity->SetValue(value.outlineOpacity * 100.0);
        outlineColor->SetColor(MakeColor(
            value.outlineR, value.outlineG, value.outlineB));
    }

    [[nodiscard]] bool HasActiveDesktopEdit() const noexcept
    {
        for (const NumericEditor* editor : {
                 iconSpacing.get(),
                 scrollingIconSpacingY.get(), listRowSpacing.get(),
                 iconSize.get(), iconOpacity.get(), exposedWidgetIconOpacity.get(),
                 titleOpacity.get(), titleShadowStrength.get(),
                 exposedWidgetTitleOpacity.get(), exposedWidgetTitleShadowStrength.get(), itemFontSize.get(),
                 listFontSize.get(), fanTitleFontSize.get(), itemFontWeight.get(),
                 backgroundOpacity.get(), glassBlurRadius.get(), reflectionWidth.get(), reflectionStrength.get(), contentScale.get(),
                 highlightStrength.get(), highlightSize.get(),
                 highlightAngle.get(), shadeStrength.get(),
                 edgeHighlight.get(), filterStrength.get(),
                 shadowStrength.get(), outlineWidth.get(),
                 outlineOpacity.get()})
        {
            if (editor->IsEditing()) return true;
        }
        for (const ColorEditor* editor : {
                 backgroundStart.get(),
                 filterTint.get(), outlineColor.get()})
        {
            if (editor->IsEditing()) return true;
        }
        return false;
    }

    void PatchCategory(const CategorySettings& settings)
    {
        collectPrograms.IsOn(settings.collectProgramsEnabled);
        PatchRuleRows(settings);
    }

    void AcknowledgeCategoryCreation(const SettingsSnapshot& snapshot)
    {
        if (!CanAcknowledgeCategoryCreation(snapshot, pendingCategoryId, pendingCategoryGeneration))
            return;
        // A saved rule acknowledges the form only if the user has not changed
        // that form while persistence was pending or waiting for a retry.
        for (const auto& row : ruleRows)
        {
            if (pendingCategoryId.empty() || row->id != pendingCategoryId) continue;
            pendingCategoryId.clear();
            pendingCategoryGeneration = 0;
            if (newCategoryLabel.Text() == pendingCategoryLabel &&
                newCategoryExtensions.Text() == pendingCategoryExtensions)
            {
                newCategoryLabel.Text(L"");
                newCategoryExtensions.Text(L"");
            }
            row->section.IsExpanded(true);
            const auto weakLabel = winrt::make_weak(row->label);
            row->label.DispatcherQueue().TryEnqueue([weakLabel] {
                if (const auto label = weakLabel.get(); label && label.IsLoaded())
                {
                    label.StartBringIntoView();
                    label.Focus(mux::FocusState::Programmatic);
                }
            });
            break;
        }
    }

    void PatchPersonalization(const PersonalizationSettings& settings)
    {
        showCategoryTabCounts.IsOn(settings.showCategoryTabCounts);
    }

    std::vector<NumericEditor*> ContinuousNumbers() const
    {
        return {
            iconSpacing.get(),
            scrollingIconSpacingY.get(), listRowSpacing.get(),
            iconSize.get(), iconOpacity.get(), exposedWidgetIconOpacity.get(),
            titleOpacity.get(), titleShadowStrength.get(),
            exposedWidgetTitleOpacity.get(), exposedWidgetTitleShadowStrength.get(), itemFontSize.get(),
            listFontSize.get(), fanTitleFontSize.get(), itemFontWeight.get(),
            backgroundOpacity.get(), glassBlurRadius.get(), reflectionWidth.get(), reflectionStrength.get(), contentScale.get(),
            highlightStrength.get(), highlightSize.get(),
            highlightAngle.get(), shadeStrength.get(), edgeHighlight.get(),
            filterStrength.get(), shadowStrength.get(), outlineWidth.get(),
            outlineOpacity.get(),
        };
    }

    std::vector<ColorEditor*> ContinuousColors() const
    {
        return {
            backgroundStart.get(), filterTint.get(),
            outlineColor.get(),
        };
    }

    void CommitContinuousEdits()
    {
        for (auto& option : shadowOptions)
            option.strengthUpdate.Flush();
        if (edgeLightEditor) edgeLightEditor->Flush();
        if (gradientEditor) gradientEditor->Flush();
        for (NumericEditor* editor : ContinuousNumbers())
            editor->CommitPending();
        for (ColorEditor* editor : ContinuousColors())
            editor->CommitPending();
    }

    void CancelContinuousEdits() noexcept
    {
        if (edgeLightEditor) edgeLightEditor->Cancel();
        if (gradientEditor) gradientEditor->Cancel();
        for (NumericEditor* editor : ContinuousNumbers())
            editor->CancelPending();
        for (ColorEditor* editor : ContinuousColors())
            editor->CancelPending();
    }

    void ApplySnapshot(const SettingsSnapshot& snapshot)
    {
        if (closed) return;
        const bool newGeneration =
            !hasSnapshot || snapshot.generation != generation;
        if (newGeneration)
        {
            CancelContinuousEdits();
        }
        generation = snapshot.generation;
        const bool desktopEditActive = HasActiveDesktopEdit();
        const bool wasUpdating = updatingControls;
        updatingControls = true;

        if (newGeneration ||
            snapshot.domainRevisions.desktop != desktopRevision)
        {
            // A local continuous edit already owns the authoritative display
            // value. Do not patch any sibling control in the same XAML tree
            // until release/focus/idle commit publishes the next revision.
            if (newGeneration || !desktopEditActive)
            {
                PatchDesktop(snapshot.values.desktop);
                iconThemes->SetGeneration(generation);
                iconThemes->SyncSelection(iconEditorMode && followGlobalIconTheme ? 6 : IndexOf(kBeautifyPresets, snapshot.values.desktop.iconBeautify.preset), snapshot.values);
                desktopRevision = snapshot.domainRevisions.desktop;
            }
        }
        if (newGeneration ||
            snapshot.domainRevisions.category != categoryRevision)
        {
            PatchCategory(snapshot.values.category);
            categoryRevision = snapshot.domainRevisions.category;
        }
        // Saving clears pending/dirty flags without changing the category
        // domain revision, so confirmation must observe every snapshot.
        AcknowledgeCategoryCreation(snapshot);
        if (newGeneration ||
            snapshot.domainRevisions.personalization !=
                personalizationRevision)
        {
            PatchPersonalization(snapshot.values.personalization);
            personalizationRevision =
                snapshot.domainRevisions.personalization;
        }
        hasSnapshot = true;
        if (!desktopEditActive)
            UpdateConditionalStates();
        updatingControls = wasUpdating;
    }

    void SetCardText(
        SettingsCard& card,
        std::string_view key,
        std::wstring_view fallback)
    {
        card.title.Text(L(key, fallback));
        muxa::AutomationProperties::SetName(card.root, card.title.Text());
    }

    void RefreshLocalizedText()
    {
        if (closed) return;
        const bool wasUpdating = updatingControls;
        updatingControls = true;

        SetCardText(displayCard, "app.settings.desktop_icons",
            L"Desktop Icons");
        SetCardText(titleCard, "settings.desktop.titleText", L"Title text");
        SetCardText(categoryLayoutCard, "settings.desktop.categoryLayout",
            L"Category tab layout");
        SetCardText(beautifyCard, "app.settings.icon_beautify",
            L"Icon beautification");
        SetCardText(categoryRulesCard, "app.settings.category_rules",
            L"Category rules");

        iconSpacing->SetLabel(L(
            "app.settings.layout_spacing", L"Layout spacing"), L(
            "app.settings.layout_spacing_hint"));
        scrollingIconSpacingY->SetLabel(L("app.settings.scrolling_icon_spacing_y",
            L"Scrolling icon vertical spacing"),
            L("settings.globalAppearance.hint.gridSpacing"));
        listRowSpacing->SetLabel(L("app.settings.list_row_spacing", L"List row spacing"),
            L("settings.globalAppearance.hint.listSpacing"));
        iconSize->SetLabel(L("app.settings.icon_size", L"Icon size"), L(
            "app.settings.icon_size_hint"));
        iconOpacity->SetLabel(L("settings.desktop.iconOpacity", L"Icon opacity"),
            L("settings.desktop.iconOpacity.description"));
        exposedWidgetIconOpacity->SetLabel(L("settings.desktop.exposedWidgetIconOpacity", L"Exposed widget icon opacity"),
            L("settings.desktop.exposedWidgetIconOpacity.description"));
        titleOpacity->SetLabel(L("settings.desktop.titleOpacity"),
            L("settings.desktop.desktopTitleScope"));
        titleShadowStrength->SetLabel(L("settings.desktop.titleShadowStrength"),
            L("settings.globalAppearance.hint.shadow"));
        exposedWidgetTitleOpacity->SetLabel(L("settings.desktop.exposedWidgetTitleOpacity"),
            L("settings.desktop.widgetTitleScope"));
        exposedWidgetTitleShadowStrength->SetLabel(L("settings.desktop.exposedWidgetTitleShadowStrength"),
            L("settings.globalAppearance.hint.shadow"));
        itemFontSize->SetLabel(L(
            "app.settings.title_font_size", L"Title font size"),
            L("settings.globalAppearance.hint.gridFont"));
        listFontSize->SetLabel(L(
            "app.settings.list_font_size", L"List title font size"),
            L("settings.globalAppearance.hint.listFont"));
        fanTitleFontSize->SetLabel(L(
            "app.settings.fan_title_font_size", L"Fan expansion title font size"),
            L("settings.globalAppearance.hint.fanFont"));
        const std::array<const char*, 3> lineHints{"titleLines.hint",
            "settings.globalAppearance.hint.fixedLines", "settings.globalAppearance.hint.scrollLines"};
        const std::array<const char*, 3> lineKeys{"titleLines.desktop", "titleLines.largeFolder", "titleLines.scrolling"};
        for (std::size_t i = 0; i < titleLineCombos.size(); ++i)
        {
            const int selected = titleLineCombos[i].SelectedIndex();
            titleLineRows[i].SetText(L(lineKeys[i]), L(lineHints[i]));
            SetComboItems(titleLineCombos[i], {L("titleLines.one"), L("titleLines.two")}, selected);
            titleLineCombos[i].SelectedIndex(selected);
            muxa::AutomationProperties::SetName(titleLineCombos[i], titleLineRows[i].label.Text());
        }
        const int overflowSelected = titleOverflow.SelectedIndex();
        titleOverflowRow.SetText(L("titleOverflow.title"), L("titleOverflow.hint"));
        SetComboItems(titleOverflow, {L("titleOverflow.ellipsis"), L("titleOverflow.clip")}, overflowSelected);
        titleOverflow.SelectedIndex(overflowSelected);
        muxa::AutomationProperties::SetName(titleOverflow, titleOverflowRow.label.Text());
        itemFontWeight->SetLabel(L(
            "app.settings.title_font_weight", L"Title font weight"),
            L("settings.globalAppearance.hint.weight"));
        for (NumericEditor* editor : {iconSpacing.get(),
                 scrollingIconSpacingY.get(), listRowSpacing.get(), iconSize.get(), iconOpacity.get(), exposedWidgetIconOpacity.get(),
                 titleOpacity.get(), titleShadowStrength.get(),
                 exposedWidgetTitleOpacity.get(), exposedWidgetTitleShadowStrength.get(),
                 itemFontSize.get(), listFontSize.get(), fanTitleFontSize.get(),
                 itemFontWeight.get()})
        {
            editor->SetResetText(
                L("app.settings.restore_default", L"Restore Default"));
        }
        groupComponentBadgesRow.SetText(
            L("app.settings.group_component_badges", L"Group component badges"),
            L("settings.globalAppearance.hint.badge"));
        muxa::AutomationProperties::SetName(groupComponentBadges, groupComponentBadgesRow.label.Text());
        muxa::AutomationProperties::SetAutomationId(groupComponentBadges, L"GroupComponentBadges");
        shortcutArrowRow.SetText(
            L("app.settings.shortcut_arrow", L"Shortcut arrow"),
            L("settings.globalAppearance.hint.arrow"));
        muxa::AutomationProperties::SetName(
            shortcutArrow, shortcutArrowRow.label.Text());
        SetComboItems(shortcutArrow, {
            L("app.settings.arrow_default", L"System default"),
            L("app.settings.arrow_hide_all", L"Hide all"),
            L("app.settings.arrow_show_all", L"Show all"),
        }, std::max(0, shortcutArrow.SelectedIndex()));

        showCategoryTabCountsRow.SetText(L(
            "app.settings.category_show_count", L"Show item counts"));
        muxa::AutomationProperties::SetName(showCategoryTabCounts,
            showCategoryTabCountsRow.label.Text());

        beautifyPresetRow.SetText(
            L("app.settings.icon_beautify", L"Icon beautification"));
        muxa::AutomationProperties::SetName(
            beautifyPreset, beautifyPresetRow.label.Text());
        if (iconEditorMode)
        {
            SetComboItems(beautifyPreset, {
                L("app.settings.beautify_preset_none", L"None"),
                L("app.settings.beautify_preset_default", L"Default"),
                L("app.settings.transparent_glass", L"Transparent glass"),
                L("app.settings.dark_glass", L"Dark glass"),
                L("app.settings.light_glass", L"Light glass"),
                L("app.settings.custom", L"Custom"),
                L("iconAppearance.follow", L"Follow global"),
            }, std::clamp(iconThemes->NativeSelection(), 0, 6));
        }
        else
        {
            SetComboItems(beautifyPreset, {
                L("app.settings.beautify_preset_none", L"None"),
                L("app.settings.beautify_preset_default", L"Default"),
                L("app.settings.transparent_glass", L"Transparent glass"),
                L("app.settings.dark_glass", L"Dark glass"),
                L("app.settings.light_glass", L"Light glass"),
                L("app.settings.custom", L"Custom"),
            }, std::clamp(iconThemes->NativeSelection(), 0, 5));
        }
        iconThemes->LocalizeText();
        beautifyFileThumbnailsRow.SetText(L("app.settings.beautify_file_thumbnails", L"Beautify file thumbnails"));
        muxa::AutomationProperties::SetName(beautifyFileThumbnails, beautifyFileThumbnailsRow.label.Text());
        const auto shadowTitle = L("app.settings.icon_shadows", L"Icon shadows");
        iconShadowCard.Header(winrt::box_value(shadowTitle));
        muxa::AutomationProperties::SetName(iconShadowCard, shadowTitle);
        const auto strengthLabel = L("app.settings.beautify_shadow_strength", L"Shadow strength");
        const auto resetLabel = L("app.settings.restore_default", L"Restore default");
        for (const auto& option : shadowOptions)
        {
            const auto label = L(option.labelKey, option.fallback);
            option.label.Text(label);
            muxa::AutomationProperties::SetName(option.check, label);
            muxa::AutomationProperties::SetName(option.slider, strengthLabel + L" (" + label + L")");
            presenter_controls::ConfigureRestoreDefaultButton(option.reset,
                resetLabel + L" (" + strengthLabel + L", " + label + L")");
        }
        beautifyModeRow.SetText(
            L("iconStyle.strategy", L"Icon processing"));
        muxa::AutomationProperties::SetName(
            beautifyMode, beautifyModeRow.label.Text());
        if (iconEditorMode)
            SetComboItems(beautifyMode, {L("iconStyle.smart", L"Smart beautification"),
                L("iconStyle.shrinkAll", L"Add theme background and shrink icon"),
                L("iconStyle.noUpscale", L"Add theme background")}, std::clamp(beautifyMode.SelectedIndex(), 0, 2));
        else
            SetComboItems(beautifyMode, {L("iconStyle.smart", L"Smart beautification"),
                L("iconStyle.shrinkAll", L"Add theme background and shrink icon")}, std::clamp(beautifyMode.SelectedIndex(), 0, 1));
        backgroundStart->SetLabel(
            L("app.settings.default_bg", L"Background color"),
            L("app.settings.cancel", L"Cancel"));
        backgroundOpacity->SetLabel(
            L("app.settings.bg_opacity_val", L"Background opacity"));
        backgroundSourceRow.SetText(L("iconStyle.backgroundSource"));
        muxa::AutomationProperties::SetName(backgroundSource, backgroundSourceRow.label.Text());
        SetComboItems(backgroundSource, {L("app.settings.custom"), L("iconStyle.iconBackground"), L("iconStyle.iconAccent")}, std::max(0, backgroundSource.SelectedIndex()));
        filterModeRow.SetText(L("iconStyle.coloring"));
        muxa::AutomationProperties::SetName(filterMode, filterModeRow.label.Text());
        SetComboItems(filterMode, {L("iconStyle.legacyTint"), L("iconStyle.tonalTint"), L("iconStyle.duotone")}, std::max(0, filterMode.SelectedIndex()));
        gradientEditor->RefreshLocalizedText();
        shapeRow.SetText(L("app.settings.beautify_shape", L"Shape"));
        muxa::AutomationProperties::SetName(shape, shapeRow.label.Text());
        SetComboItems(shape, {
            L("app.settings.beautify_shape_legacy", L"Rounded"),
            L("app.settings.beautify_shape_continuous_rounded",
                L"Continuous rounded"),
            L("app.settings.beautify_shape_soft_rounded", L"Soft rounded"),
            L("app.settings.beautify_shape_circle", L"Circle"),
            L("app.settings.beautify_shape_pebble", L"Pebble"),
        }, std::max(0, shape.SelectedIndex()));
        geometryTitle.Text(L("appearance.iconGeometry")); finishTitle.Text(L("appearance.iconFinish"));
        beautifySections.RefreshLocalizedText([this](auto key) { return L(key); });
        edgeLightEditor->RefreshLocalizedText();
        glassEnabledRow.SetText(L("app.settings.glass_enabled", L"Frosted glass background"));
        edgeReflectionRow.SetText(L("app.settings.edge_highlight", L"Edge highlight"));
        muxa::AutomationProperties::SetName(glassEnabled, glassEnabledRow.label.Text());
        muxa::AutomationProperties::SetName(edgeReflection, edgeReflectionRow.label.Text());
        glassBlurRadius->SetLabel(L("app.settings.blur_radius", L"Blur radius"));
        reflectionWidth->SetLabel(L("app.settings.edge_highlight_width", L"Edge highlight width"));
        reflectionStrength->SetLabel(L("app.settings.edge_highlight_strength", L"Edge highlight strength"));
        contentScale->SetLabel(L(
            "app.settings.beautify_content_scale", L"Content scale"));
        highlightStrength->SetLabel(L(
            "app.settings.beautify_texture_highlight",
            L"Texture highlight"));
        highlightSize->SetLabel(L(
            "app.settings.beautify_texture_highlight_size",
            L"Highlight size"));
        highlightAngle->SetLabel(L(
            "app.settings.beautify_texture_highlight_angle",
            L"Highlight angle"));
        shadeStrength->SetLabel(L(
            "app.settings.beautify_texture_shade", L"Texture shade"));
        edgeHighlight->SetLabel(L(
            "app.settings.beautify_texture_edge", L"Edge highlight"));
        filterEnabledRow.SetText(
            L("app.settings.beautify_filter", L"Enable color filter"));
        muxa::AutomationProperties::SetName(filterEnabled,
            filterEnabledRow.label.Text());
        filterTint->SetLabel(L(
            "app.settings.beautify_filter_color", L"Filter color"),
            L("app.settings.cancel", L"Cancel"));
        filterStrength->SetLabel(L(
            "app.settings.beautify_filter_strength", L"Filter strength"));
        shadowStrength->SetLabel(L(
            "app.settings.beautify_shadow_strength", L"Shadow strength"));
        outlineEnabledRow.SetText(
            L("app.settings.beautify_outline", L"Enable outline"));
        muxa::AutomationProperties::SetName(outlineEnabled,
            outlineEnabledRow.label.Text());
        outlineWidth->SetLabel(L(
            "app.settings.beautify_outline_width", L"Outline width"));
        outlineOpacity->SetLabel(L(
            "app.settings.beautify_outline_opacity", L"Outline opacity"));
        outlineColor->SetLabel(L(
            "app.settings.beautify_outline_color", L"Outline color"),
            L("app.settings.cancel", L"Cancel"));

        collectProgramsRow.SetText(
            L("app.settings.collect_programs", L"Collect programs"));
        muxa::AutomationProperties::SetName(collectPrograms, collectProgramsRow.label.Text());
        addCategoryHeading.Text(
            L("app.settings.add_category", L"Add category type"));
        muxa::AutomationProperties::SetName(revealAddCategory, L("app.settings.add_category", L"Add category"));
        revealAddCategory.Content(winrt::box_value(L("app.settings.add_category", L"Add category")));
        muxc::ToolTipService::SetToolTip(revealAddCategory, winrt::box_value(L("app.settings.add_category", L"Add category")));
        newCategoryLabelRow.SetText(
            L("app.settings.category_name", L"Category name"));
        newCategoryExtensionsRow.SetText(
            L("app.settings.category_extensions", L"Extensions"));
        newCategoryExtensions.PlaceholderText(L".jpg .png");
        SetCategoryExtensionHelp(newCategoryExtensions);
        addCategory.Content(winrt::box_value(
            L("app.settings.add", L"Add")));
        muxa::AutomationProperties::SetName(addCategory,
            L("app.settings.add_category", L"Add category"));
        LocalizeRuleRows();
        UpdateConditionalStates();
        updatingControls = wasUpdating;
    }

    mux::FrameworkElement FocusTarget(std::string_view id, bool reveal,
        SettingsFocusPrerequisite* prerequisite) const noexcept
    {
        if (prerequisite) *prerequisite = {};
        const auto prerequisiteTarget = [prerequisite](mux::FrameworkElement target,
            std::string_view message, std::wstring_view name) {
            if (prerequisite)
            {
                prerequisite->messageKey = "settings.search.prerequisite." + std::string(message);
                prerequisite->controlName.assign(name);
            }
            return target;
        };
        const auto appearanceTarget = [this, reveal, &prerequisiteTarget](mux::FrameworkElement target) {
            if (beautifyPreset.SelectedIndex() != IndexOf(kBeautifyPresets, IconBeautifyPreset::Custom))
                return prerequisiteTarget(beautifyPreset, "customAppearance", beautifyPresetRow.label.Text().c_str());
            if (reveal) beautifySections.Reveal(target);
            return target;
        };
        const auto dependentTarget = [&](bool available, mux::FrameworkElement target,
            mux::FrameworkElement parent) {
            return appearanceTarget(available ? target : prerequisiteTarget(parent, "enable",
                muxa::AutomationProperties::GetName(parent).c_str()));
        };
        if (id == "desktop.spacing" || id == "desktop.iconSpacing")
            return iconSpacing->slider;
        if (id == "desktop.scrollingIconSpacingY") return scrollingIconSpacingY->slider;
        if (id == "desktop.listRowSpacing") return listRowSpacing->slider;
        if (id == "desktop.iconSize") return iconSize->slider;
        if (id == "desktop.iconOpacity") return iconOpacity->slider;
        if (id == "desktop.exposedWidgetIconOpacity") return exposedWidgetIconOpacity->slider;
        if (id == "desktop.titleOpacity") return titleOpacity->slider;
        if (id == "desktop.titleShadowStrength") return titleShadowStrength->slider;
        if (id == "desktop.exposedWidgetTitleOpacity") return exposedWidgetTitleOpacity->slider;
        if (id == "desktop.exposedWidgetTitleShadowStrength") return exposedWidgetTitleShadowStrength->slider;
        if (id == "desktop.itemFontSize") return itemFontSize->number;
        if (id == "desktop.listFontSize") return listFontSize->number;
        if (id == "desktop.fanTitleFontSize") return fanTitleFontSize->number;
        if (id == "desktop.titleLines") return titleLineCombos[0];
        if (id == "desktop.largeFolderTitleLines") return titleLineCombos[1];
        if (id == "desktop.scrollingTitleLines") return titleLineCombos[2];
        if (id == "desktop.titleOverflow") return titleOverflow;
        if (id == "desktop.fontWeight") return itemFontWeight->number;
        if (id == "desktop.shortcutArrow") return shortcutArrow;
        if (id == "desktop.groupComponentBadges") return groupComponentBadges;
        if (id == "desktop.iconShadows") return iconShadowCard;
        if (id == "desktop.categoryCounts") return showCategoryTabCounts;
        if (id == "desktop.collectPrograms") return collectPrograms;
        if (id == "desktop.iconBeautify" ||
            id == "desktop.iconBeautify.preset")
            return beautifyPreset;
        if (id == "desktop.iconBeautify.mode")
        {
            if (!beautifyEnabled)
                return prerequisiteTarget(beautifyPreset, "enable", beautifyPresetRow.label.Text().c_str());
            return beautifyMode;
        }
        if (id == "desktop.iconBeautify.fileThumbnails")
        {
            if (iconEditorMode) return nullptr;
            if (!beautifyEnabled)
                return prerequisiteTarget(beautifyPreset, "enable", beautifyPresetRow.label.Text().c_str());
            return beautifyFileThumbnails;
        }
        if (id == "desktop.iconBeautify.backgroundSource") return appearanceTarget(backgroundSource);
        if (id == "desktop.iconBeautify.filterMode") return dependentTarget(filterEnabled.IsOn(), filterMode, filterEnabled);
        if (id == "desktop.iconBeautify.backgroundColor")
        {
            if (backgroundSource.SelectedIndex() != 0) return appearanceTarget(backgroundSource);
            if (gradientEditor->Value().enabled) return appearanceTarget(gradientEditor->FocusTarget());
            return appearanceTarget(backgroundStart->editor.button);
        }
        if (id == "desktop.iconBeautify.glass") return appearanceTarget(glassEnabled);
        if (id == "desktop.iconBeautify.blurRadius") return dependentTarget(glassEnabled.IsOn(), glassBlurRadius->slider, glassEnabled);
        if (id == "desktop.iconBeautify.edgeReflection") return appearanceTarget(edgeReflection);
        if (id == "desktop.iconBeautify.reflectionWidth") return dependentTarget(edgeReflection.IsOn(), reflectionWidth->slider, edgeReflection);
        if (id == "desktop.iconBeautify.reflectionStrength") return dependentTarget(edgeReflection.IsOn(), reflectionStrength->slider, edgeReflection);
        if (id == "desktop.iconBeautify.backgroundOpacity")
            return appearanceTarget(backgroundOpacity->slider);
        if (id == "desktop.iconBeautify.gradient" || id == "desktop.iconBeautify.gradientEndColor" || id == "desktop.iconBeautify.gradientDirection")
            return appearanceTarget(gradientEditor->FocusTarget());
        if (id == "desktop.iconBeautify.shape") return appearanceTarget(shape);
        if (id == "desktop.iconBeautify.contentScale")
            return appearanceTarget(contentScale->slider);
        if (id == "desktop.iconBeautify.highlightStrength")
            return appearanceTarget(highlightStrength->slider);
        if (id == "desktop.iconBeautify.highlightSize")
            return appearanceTarget(highlightSize->slider);
        if (id == "desktop.iconBeautify.highlightAngle")
            return appearanceTarget(highlightAngle->slider);
        if (id == "desktop.iconBeautify.shadeStrength")
            return appearanceTarget(shadeStrength->slider);
        if (id == "desktop.iconBeautify.edgeHighlight")
            return appearanceTarget(edgeHighlight->slider);
        if (id == "desktop.iconBeautify.filter") return appearanceTarget(filterEnabled);
        if (id == "desktop.iconBeautify.filterColor")
            return dependentTarget(filterEnabled.IsOn(), filterTint->editor.button, filterEnabled);
        if (id == "desktop.iconBeautify.filterStrength")
            return dependentTarget(filterEnabled.IsOn(), filterStrength->slider, filterEnabled);
        if (id == "desktop.iconBeautify.shadowStrength")
            return appearanceTarget(shadowStrength->slider);
        if (id == "desktop.iconBeautify.outline") return appearanceTarget(outlineEnabled);
        if (id == "desktop.iconBeautify.outlineWidth")
            return dependentTarget(outlineEnabled.IsOn(), outlineWidth->slider, outlineEnabled);
        if (id == "desktop.iconBeautify.outlineOpacity")
            return dependentTarget(outlineEnabled.IsOn(), outlineOpacity->slider, outlineEnabled);
        if (id == "desktop.iconBeautify.outlineColor")
            return dependentTarget(outlineEnabled.IsOn(), outlineColor->editor.button, outlineEnabled);
        if (id == "desktop.categories" || id == "desktop.categoryRules")
            return ruleRows.empty() ? mux::FrameworkElement{revealAddCategory}
                                    : mux::FrameworkElement{ruleRows.front()->section};
        if (id == "desktop.category.add")
        {
            if (reveal) RevealAddCategoryEditor();
            return newCategoryLabel;
        }
        return nullptr;
    }

    void CloseEditors() noexcept
    {
        if (edgeLightEditor) edgeLightEditor->Close();
        if (gradientEditor) gradientEditor->Close();
        iconSpacing->Close();
        scrollingIconSpacingY->Close();
        listRowSpacing->Close();
        iconSize->Close();
        iconOpacity->Close();
        exposedWidgetIconOpacity->Close();
        titleOpacity->Close();
        titleShadowStrength->Close();
        exposedWidgetTitleOpacity->Close();
        exposedWidgetTitleShadowStrength->Close();
        itemFontSize->Close();
        listFontSize->Close();
        fanTitleFontSize->Close();
        itemFontWeight->Close();
        for (std::size_t i = 0; i < titleLineCombos.size(); ++i) titleLineCombos[i].SelectionChanged(titleLineTokens[i]);
        titleOverflow.SelectionChanged(titleOverflowToken);
        backgroundStart->Close();
        backgroundOpacity->Close();
        glassBlurRadius->Close(); reflectionWidth->Close(); reflectionStrength->Close();
        contentScale->Close();
        highlightStrength->Close();
        highlightSize->Close();
        highlightAngle->Close();
        shadeStrength->Close();
        edgeHighlight->Close();
        filterTint->Close();
        filterStrength->Close();
        shadowStrength->Close();
        outlineWidth->Close();
        outlineOpacity->Close();
        outlineColor->Close();
    }

    void CommitOpenColorEditors() noexcept
    {
        backgroundStart->Dismiss();
        filterTint->Dismiss();
        outlineColor->Dismiss();
    }

    void Close() noexcept
    {
        if (closed) return;
        CommitOpenColorEditors();
        if (active)
            CommitContinuousEdits();
        active = false;
        closed = true;
        if (iconThemes) iconThemes->Close();
        CloseRuleRows();
        CloseEditors();
        try
        {
            shortcutArrow.SelectionChanged(shortcutArrowToken);
            groupComponentBadges.Toggled(groupComponentBadgesToken);
            showCategoryTabCounts.Toggled(showCountsToken);
            collectPrograms.Toggled(collectProgramsToken);
            beautifyPreset.SelectionChanged(beautifyPresetToken);
            beautifyMode.SelectionChanged(beautifyModeToken);
            beautifyFileThumbnails.Toggled(beautifyFileThumbnailsToken);
            for (auto& option : shadowOptions)
            {
                option.strengthUpdate.Close();
                option.check.Click(option.clicked);
                option.slider.ValueChanged(option.changed);
                option.reset.Click(option.resetClicked);
            }
            backgroundSource.SelectionChanged(backgroundSourceToken);
            filterMode.SelectionChanged(filterModeToken);
            glassEnabled.Toggled(glassEnabledToken); edgeReflection.Toggled(edgeReflectionToken);
            shape.SelectionChanged(shapeToken);
            filterEnabled.Toggled(filterEnabledToken);
            outlineEnabled.Toggled(outlineEnabledToken);
            addCategory.Click(addCategoryToken);
            revealAddCategory.Click(revealAddCategoryToken);
        }
        catch (...)
        {
        }
        actions = {};
        navigate = {};
        localize = {};
    }
};

DesktopPagePresenter::DesktopPagePresenter(
    LocalizeCallback localize,
    const mux::Style& cardStyle,
    std::function<void(SettingsRoute)> navigate)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle, std::move(navigate)))
{
}

DesktopPagePresenter::~DesktopPagePresenter()
{
    Close();
}

void DesktopPagePresenter::SetIconEditorMode()
{
    if (impl_ && !impl_->closed)
    {
        if (!impl_->iconEditorMode)
        {
            impl_->iconEditorMode = true;
            impl_->iconThemes->SetNativeChoiceCount(7);
            impl_->RefreshLocalizedText();
        }
        impl_->iconThemes->SetAuthoringEnabled(false);
        // The shared setting row keeps its label beside a compact dialog editor.
        impl_->beautifyPresetRow.layout->controlWidth = 220;
        impl_->beautifyModeRow.layout->controlWidth = 220;
        impl_->UpdateConditionalStates();
    }
}

void DesktopPagePresenter::SetIconThemeInheritance(bool followGlobalTheme)
{
    if (impl_ && !impl_->closed) impl_->followGlobalIconTheme = followGlobalTheme;
}

void DesktopPagePresenter::SetActions(DesktopPageActions actions)
{
    if (impl_ && !impl_->closed)
    {
        impl_->actions = std::move(actions);
        impl_->iconThemes->SetActions(impl_->actions.themeLibrary, impl_->actions.themeAsync, [state = impl_.get()] {
            if (state->closed || !state->active || !state->hasSnapshot) return false;
            state->CommitContinuousEdits(); state->CommitOpenColorEditors(); return true;
        });
        impl_->iconThemes->SetChanged([state = impl_.get()] { state->UpdateConditionalStates(); });
    }
}

mux::FrameworkElement DesktopPagePresenter::Content() const noexcept
{
    return impl_ ? impl_->categoryRoot : nullptr;
}

std::vector<mux::UIElement>
DesktopPagePresenter::LayoutSpacingContent() const
{
    if (!impl_) return {};
    return {impl_->iconSpacing->root,
        impl_->scrollingIconSpacingY->root, impl_->listRowSpacing->root};
}

mux::FrameworkElement
DesktopPagePresenter::DesktopIconsContent() const noexcept
{
    return impl_ ? impl_->desktopIconsRoot : nullptr;
}

mux::FrameworkElement
DesktopPagePresenter::IconBeautificationContent() const noexcept
{
    return impl_ ? impl_->iconBeautificationRoot : nullptr;
}

mux::FrameworkElement
DesktopPagePresenter::CategoryContent() const noexcept
{
    return impl_ ? impl_->categoryRoot : nullptr;
}

void DesktopPagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    if (impl_) impl_->ApplySnapshot(snapshot);
}

void DesktopPagePresenter::RefreshLocalizedText()
{
    if (impl_) impl_->RefreshLocalizedText();
}

mux::FrameworkElement DesktopPagePresenter::FocusTarget(
    std::string_view focusId, bool reveal, SettingsFocusPrerequisite* prerequisite) const noexcept
{
    if (prerequisite) *prerequisite = {};
    return impl_ ? impl_->FocusTarget(focusId, reveal, prerequisite) : nullptr;
}

void DesktopPagePresenter::Activate() noexcept
{
    if (impl_ && !impl_->closed)
        impl_->active = true;
}

void DesktopPagePresenter::SetCategoryPageActive(bool active) noexcept
{
    if (impl_) impl_->SetCategoryPageActive(active);
}

void DesktopPagePresenter::Deactivate() noexcept
{
    if (!impl_ || impl_->closed) return;
    impl_->SetCategoryPageActive(false);
    if (!impl_->active) return;
    impl_->CommitOpenColorEditors();
    impl_->CommitContinuousEdits();
    impl_->active = false;
}

void DesktopPagePresenter::Close() noexcept
{
    if (impl_) impl_->Close();
}

} // namespace snowdesktop::winui
