#include "desktop/desktop_content_directory.h"
#include "drag_drop/default_file_drop_action.h"
#include "pch.h"
#include "theme/surface_theme.h"
#include "../../steam_bridge/src/steam_connection_feedback.h"
#include "start_page_presenter.h"
#include "hotkey_recorder.h"
#include "settings/settings_snapshot.h"
#include "quick_navigation_options.h"

#include "general_page_presenter.h"
#include "system/thermal_authorization.h"
#include <winrt/Microsoft.UI.Dispatching.h>
#include "settings_presenter_controls.h"
#include "number_box_update_rules.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <utility>

namespace snowdesktop::winui
{
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxa = winrt::Microsoft::UI::Xaml::Automation;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
using presenter_controls::SettingRow;

namespace
{

struct SettingsCard
{
    muxc::Border root{nullptr};
    muxc::StackPanel content{nullptr};
    muxc::TextBlock title{nullptr};
};

[[nodiscard]] std::wstring FormatEntitlementExpiryDate(
    std::int64_t unixSeconds) noexcept
{
    if (unixSeconds <= 0) return {};
    const std::time_t timestamp = static_cast<std::time_t>(unixSeconds);
    if (static_cast<std::int64_t>(timestamp) != unixSeconds) return {};
    std::tm localTime{};
    if (localtime_s(&localTime, &timestamp) != 0) return {};
    std::array<wchar_t, 11> buffer{};
    if (std::wcsftime(buffer.data(), buffer.size(), L"%Y-%m-%d",
            &localTime) == 0)
        return {};
    return buffer.data();
}

void InitializeCard(
    SettingsCard& card,
    const mux::Style& style,
    const muxc::StackPanel& page, bool withHeading = true)
{
    card.root = muxc::Border{};
    card.content = muxc::StackPanel{};
    card.content.Spacing(12.0);
    card.title = muxc::TextBlock{};
    card.title.FontWeight(
        winrt::Windows::UI::Text::FontWeights::SemiBold());
    card.title.TextWrapping(mux::TextWrapping::Wrap);
    presenter_controls::InitializeSettingsGroup(card.root,
        withHeading ? card.title.as<mux::FrameworkElement>() : nullptr, card.content, style, !withHeading);
    page.Children().Append(card.root);
}

mux::FrameworkElement FindDisclosurePart(
    const mux::DependencyObject& root, const wchar_t* name)
{
    if (const auto element = root.try_as<mux::FrameworkElement>();
        element && element.Name() == name)
        return element;
    const int count = mux::Media::VisualTreeHelper::GetChildrenCount(root);
    for (int index = 0; index < count; ++index)
    {
        if (const auto part = FindDisclosurePart(
                mux::Media::VisualTreeHelper::GetChild(root, index), name))
            return part;
    }
    return nullptr;
}

void AlignInlineDisclosure(const muxc::Expander& expander)
{
    (void)expander.ApplyTemplate();
    if (const auto header = FindDisclosurePart(expander, L"ExpanderHeader")
            .try_as<muxc::Primitives::ToggleButton>())
    {
        // Header padding is a StaticResource in WinUI's template, so an
        // instance resource override cannot replace it. Set the native header
        // properties once its template is realized and let its star column
        // measure the complete header, including the information button.
        header.Padding({0.0, 0.0, 0.0, 0.0});
        header.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
    }
    if (const auto content = FindDisclosurePart(expander, L"ExpanderContent")
            .try_as<muxc::Border>())
        content.BorderThickness({0.0, 0.0, 0.0, 0.0});
}

void UseInlineDisclosureStyle(const muxc::Expander& expander)
{
    // The surrounding SettingsCard owns the shared background and border.
    // Keep the native disclosure and its focus/chevron states, without drawing
    // another card or a differently colored content surface inside it.
    mux::Media::SolidColorBrush transparent{winrt::Windows::UI::Color{0, 0, 0, 0}};
    expander.Background(transparent);
    expander.BorderBrush(transparent);
    expander.BorderThickness({0.0, 0.0, 0.0, 0.0});
    expander.Padding({0.0, 0.0, 0.0, 0.0});
    expander.MinHeight(0.0);
    for (const auto key : {L"ExpanderHeaderBackground", L"ExpanderHeaderBorderBrush",
             L"ExpanderHeaderBorderPointerOverBrush", L"ExpanderHeaderBorderPressedBrush",
             L"ExpanderHeaderDisabledBorderBrush", L"ExpanderChevronPointerOverBackground",
             L"ExpanderChevronPressedBackground"})
        expander.Resources().Insert(winrt::box_value(key), transparent);
    expander.Resources().Insert(winrt::box_value(L"ExpanderHeaderBorderThickness"),
        winrt::box_value(mux::Thickness{0.0, 0.0, 0.0, 0.0}));
    expander.Resources().Insert(winrt::box_value(L"ExpanderChevronMargin"),
        winrt::box_value(mux::Thickness{8.0, 0.0, 0.0, 0.0}));
    const auto weakExpander = winrt::make_weak(expander);
    expander.Loaded([weakExpander](const auto&, const auto&) {
        if (const auto disclosure = weakExpander.get()) AlignInlineDisclosure(disclosure);
    });
}

// The two authorization surfaces share their layout and action policy.
struct AuthorizationCard
{
    SettingsCard card;
    SettingRow row;
    muxc::Expander expander{nullptr};
    muxc::Button enable{nullptr}, revoke{nullptr};
    std::array<muxc::TextBlock, 3> titles{nullptr, nullptr, nullptr};
    std::array<muxc::TextBlock, 3> descriptions{nullptr, nullptr, nullptr};

    void Initialize(const mux::Style& style, const muxc::StackPanel& page,
        const muxc::HyperlinkButton& detailsLink = nullptr, const muxc::TextBlock& note = nullptr)
    {
        InitializeCard(card, style, page, false);
        expander = muxc::Expander{};
        expander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        expander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        UseInlineDisclosureStyle(expander);
        muxc::StackPanel buttons;
        buttons.Orientation(muxc::Orientation::Horizontal);
        buttons.Spacing(8);
        buttons.HorizontalAlignment(mux::HorizontalAlignment::Right);
        buttons.VerticalAlignment(mux::VerticalAlignment::Center);
        enable = muxc::Button{};
        revoke = muxc::Button{};
        buttons.Children().Append(enable);
        buttons.Children().Append(revoke);
        row.Initialize(buttons, 0.0);
        row.SetControlAlignment(mux::HorizontalAlignment::Right);
        row.root.MinHeight(34.0);
        expander.Header(row.root);
        muxc::StackPanel features;
        features.Spacing(12.0);
        features.Margin({0.0, 12.0, 0.0, 0.0});
        for (std::size_t i = 0; i < titles.size(); ++i)
        {
            muxc::StackPanel feature;
            feature.Spacing(4.0);
            auto& title = titles[i];
            title = muxc::TextBlock{};
            title.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            title.TextWrapping(mux::TextWrapping::Wrap);
            auto& description = descriptions[i];
            description = muxc::TextBlock{};
            description.FontSize(12.0);
            description.Opacity(0.68);
            description.TextWrapping(mux::TextWrapping::Wrap);
            feature.Children().Append(title);
            feature.Children().Append(description);
            if (detailsLink && i + 1 == titles.size())
            {
                muxc::Grid line;
                line.ColumnSpacing(8);
                muxc::ColumnDefinition linkColumn;
                linkColumn.Width(mux::GridLengthHelper::Auto());
                line.ColumnDefinitions().Append(muxc::ColumnDefinition{});
                line.ColumnDefinitions().Append(linkColumn);
                muxc::Grid::SetColumn(detailsLink, 1);
                detailsLink.VerticalAlignment(mux::VerticalAlignment::Center);
                line.Children().Append(feature);
                line.Children().Append(detailsLink);
                features.Children().Append(line);
            }
            else features.Children().Append(feature);
        }
        if (note) features.Children().Append(note);
        expander.Content(features);
        const auto weakFeatures = winrt::make_weak(features);
        expander.SizeChanged([weakFeatures](const auto&, const mux::SizeChangedEventArgs& args) {
            if (const auto body = weakFeatures.get()) body.Width(std::max(0.0, static_cast<double>(args.NewSize().Width)));
        });
        card.content.Children().Append(expander);
    }

    void SetFeature(std::size_t index, const std::wstring& title, const std::wstring& description)
    {
        titles[index].Text(title);
        descriptions[index].Text(description);
    }

    struct State
    {
        bool registered, ready, elevated, updateAvailable, canEnable, canRevoke;
    };

    void Refresh(const std::wstring& title, const std::wstring& status, const State& state, const auto& localize)
    {
        row.SetText(title, status);
        const auto enableText = localize(state.updateAvailable ? "settings.general.windowSupport.update" :
            state.registered ? "settings.general.windowSupport.repair" : "settings.general.windowSupport.enable");
        const auto revokeText = localize("settings.general.windowSupport.disable");
        enable.Content(winrt::box_value(enableText));
        revoke.Content(winrt::box_value(revokeText));
        enable.Visibility(state.elevated || (state.ready && !state.updateAvailable)
            ? mux::Visibility::Collapsed : mux::Visibility::Visible);
        revoke.Visibility(state.registered ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        enable.IsEnabled(state.canEnable);
        revoke.IsEnabled(state.canRevoke);
        muxa::AutomationProperties::SetName(expander, title);
        muxa::AutomationProperties::SetHelpText(expander, status);
        muxa::AutomationProperties::SetName(enable, enableText);
        muxa::AutomationProperties::SetName(revoke, revokeText);
    }
};

struct HotkeySettingRow
{
    SettingRow row;

    void Initialize(HotkeyRecorder& recorder)
    {
        recorder.Root().HorizontalAlignment(mux::HorizontalAlignment::Right);
        row.Initialize(recorder.Root());
        row.SetCompactEditor();
        row.SetControlAlignment(mux::HorizontalAlignment::Right);
    }
};

HotkeyChord Chord(UINT modifiers, UINT virtualKey) noexcept
{
    return {
        static_cast<std::uint32_t>(modifiers),
        static_cast<std::uint32_t>(virtualKey),
    };
}

} // namespace

struct GeneralPagePresenter::Impl
{
    explicit Impl(LocalizeCallback callback, const mux::Style& style, const mux::Style& navigationStyle)
        : localize(std::move(callback)), cardStyle(style), navigationCardStyle(navigationStyle)
    {
        BuildControls();
        HookEvents();
        BindHotkeyRecorders();
        RefreshLocalizedText();
    }

    LocalizeCallback localize;
    GeneralPageActions actions;
    std::unique_ptr<StartPagePresenter> onboarding;
    mux::Style cardStyle{nullptr};
    mux::Style navigationCardStyle{nullptr};
    muxc::StackPanel root{nullptr};
    muxc::StackPanel quickRoot{nullptr};
    std::unique_ptr<QuickNavigationOptions> quickOptions;
    muxc::StackPanel desktopRoot{nullptr};
    muxc::StackPanel pageNavigationRoot{nullptr};
    muxc::StackPanel dockShortcutRoot{nullptr};

    muxc::StackPanel desktopContentStorageRoot{nullptr};
    muxc::ToggleSwitch dockStorageToggle{nullptr};
    muxc::ToggleSwitch storageWidgetsToggle{nullptr};
    muxc::Button dockStorageBrowse{nullptr};
    muxc::Button dockStorageOpen{nullptr};
    muxc::Button dockStorageReset{nullptr};
    muxc::StackPanel dockStorageMigrationPanel{nullptr};
    muxc::InfoBar dockStorageMigrationNotice{nullptr};
    muxc::ProgressBar dockStorageProgress{nullptr};
    SettingRow dockStorageToggleRow;
    SettingRow storageWidgetsToggleRow;
    SettingRow dockStorageDirectoryRow;
    winrt::event_token dockStorageToggleToken{};
    winrt::event_token storageWidgetsToggleToken{};
    winrt::event_token dockStorageBrowseToken{};
    winrt::event_token dockStorageOpenToken{};
    std::wstring dockStorageDirectory;
    bool dockStorageCrossVolume = false;
    std::shared_ptr<const std::wstring> dockStorageConfirmation;
    bool dockStorageEnabled = false;
    bool dockStorageHasCustomDirectory = false;
    DesktopContentMigrationStatus dockStorageMigration;

    muxc::InfoBar nativeDesktopNotice{nullptr};
    muxc::Button enableSoftwareDesktopButton{nullptr};
    SettingsCard startupCard;
    AuthorizationCard thermalCard, windowSupportCard;
    muxc::HyperlinkButton thermalDriver{nullptr};
    muxc::TextBlock thermalHelp{nullptr};
    winrt::event_token enableThermalToken{}, disableThermalToken{}, thermalTick{}, thermalLoaded{};
    std::shared_ptr<int> thermalLifetime = std::make_shared<int>(0);
    ThermalAuthorization thermalStatus = ThermalAuthorization::Disabled;
    ThermalProbeResult thermalResult;
    mux::DispatcherTimer thermalTimer{nullptr};
    ULONGLONG thermalDeadline = 0;
    bool thermalBusy = false, thermalQuery = false, thermalFailed = false, hostElevated = false;
    winrt::event_token enableWindowSupportToken{}, disableWindowSupportToken{};
    SettingsCard advancedFeaturesCard;
    SettingsCard steamRoomCard;
    SettingRow steamRoomRow;
    muxc::Grid steamRoomFeatureRow{nullptr};
    muxc::ContentControl steamRoomFeatureIcon{nullptr};
    muxc::TextBlock steamRoomFeatureName{nullptr}, steamRoomFeatureDescription{nullptr}, steamRoomFeatureUsage{nullptr};
    muxc::TextBlock steamRoomSummary{nullptr};
    muxc::Button steamRoomToggle{nullptr}, steamRoomPrimary{nullptr}, steamRoomLeave{nullptr};
    winrt::event_token steamRoomToggleToken{};
    winrt::event_token steamRoomPrimaryToken{}, steamRoomLeaveToken{};
    steam_room::Status steamRoomState;
    steam_room::Command steamRoomPrimaryCommand = steam_room::Command::Query;
    bool steamRoomVisible = false;
    bool steamRoomListening = false;
    SettingsCard softwareDesktopCard;
    SettingsCard showDesktopCard;
    SettingsCard desktopItemsVisibilityCard;
    SettingsCard languageCard;
    SettingsCard quickNavigationCard;
    SettingsCard pageNavigationCard;
    SettingsCard gridPreviewCard;
    SettingsCard desktopPassthroughCard;

    muxc::ToggleSwitch autoStartToggle{nullptr};
    muxc::ComboBox autoStartPriorityCombo{nullptr};
    SettingRow autoStartPriorityRow;
    winrt::event_token autoStartPriorityToken{};
    int autoStartPriority = kUnavailableAutoStartPriority;
    muxc::ToggleSwitch steamPresenceToggle{nullptr};
    SettingRow steamPresenceRow;
    winrt::event_token steamPresenceToken{};
    muxc::StackPanel advancedFeatureControls{nullptr};
    muxc::Expander advancedFeatureExpander{nullptr};
    muxc::TextBlock advancedFeatureStatus{nullptr};
    muxc::Button registerAdvancedFeaturesButton{nullptr};
    muxc::Button retryAdvancedFeaturesButton{nullptr};
    muxc::TextBlock advancedFeatureNoticeText{nullptr};
    muxc::StackPanel advancedFeatureActions{nullptr};
    muxc::Button advancedFeatureInfoButton{nullptr};
    muxc::Flyout advancedFeatureInfoFlyout{nullptr};
    muxc::TextBlock advancedFeatureInfoTitle{nullptr};
    muxc::TextBlock advancedFeatureInfo{nullptr};
    muxc::TextBlock advancedFeatureTooltip{nullptr};
    muxc::TextBlock advancedFeatureName{nullptr};
    muxc::TextBlock advancedFeatureDescription{nullptr};
    muxc::TextBlock advancedFeatureUsage{nullptr};
    muxc::ContentControl advancedFeatureIconHost{nullptr}, monitorProfilesIcon{nullptr};
    muxc::TextBlock monitorProfilesName{nullptr}, monitorProfilesDescription{nullptr};
    muxc::Button advancedFeatureUpdateButton{nullptr};
    muxc::Flyout advancedFeatureUpdateFlyout{nullptr};
    muxc::TextBlock advancedFeatureUpdateInstructions{nullptr};
    muxc::Expander advancedFeatureErrorExpander{nullptr};
    muxc::TextBlock advancedFeatureErrorDetail{nullptr};
    muxc::ToggleSwitch softwareDesktopToggle{nullptr};
    muxc::ToggleSwitch softwareDesktopHotkeyToggle{nullptr};
    HotkeyRecorder softwareDesktopHotkey;
    muxc::ToggleSwitch doubleClickHideToggle{nullptr};
    muxc::ToggleSwitch showDesktopOnWallpaperClickToggle{nullptr};
    muxc::ToggleSwitch idleHideToggle{nullptr};
    muxc::ToggleSwitch idleHideAutoRestoreToggle{nullptr};
    muxc::ToggleSwitch idleHidePauseToggle{nullptr};
    muxc::NumberBox idleHideDelay{nullptr};
    muxc::ComboBox languageCombo{nullptr};
    muxc::ToggleSwitch quickNavigationToggle{nullptr};
    muxc::TextBlock quickNavigationHotkeyLabel{nullptr};
    HotkeyRecorder quickNavigationHotkey;
    muxc::ToggleSwitch pageNavigationToggle{nullptr};
    muxc::TextBlock previousPageHotkeyLabel{nullptr};
    HotkeyRecorder previousPageHotkey;
    muxc::TextBlock nextPageHotkeyLabel{nullptr};
    HotkeyRecorder nextPageHotkey;
    muxc::ToggleSwitch gridPreviewToggle{nullptr};
    HotkeyRecorder gridPreviewHotkey;
    muxc::ToggleSwitch desktopPassthroughToggle{nullptr};
    muxc::ToggleSwitch desktopPassthroughHoldAltToggle{nullptr};
    muxc::TextBlock desktopPassthroughHotkeyLabel{nullptr};
    HotkeyRecorder desktopPassthroughHotkey;
    muxc::ToggleSwitch floatingDockToggle{nullptr};
    muxc::TextBlock floatingDockHotkeyLabel{nullptr};
    HotkeyRecorder floatingDockHotkey;

    SettingRow autoStartRow;
    SettingRow advancedFeatureRow;
    SettingRow softwareDesktopRow;
    SettingRow softwareDesktopHotkeyToggleRow;
    HotkeySettingRow softwareDesktopHotkeyRow;
    SettingRow doubleClickHideRow;
    SettingRow showDesktopOnWallpaperClickRow;
    SettingRow idleHideRow, idleHideDelayRow, idleHideAutoRestoreRow, idleHidePauseRow;
    SettingRow languageRow;
    SettingRow quickNavigationToggleRow;
    HotkeySettingRow quickNavigationHotkeyRow;
    SettingRow pageNavigationToggleRow;
    HotkeySettingRow previousPageHotkeyRow;
    HotkeySettingRow nextPageHotkeyRow;
    SettingRow gridPreviewToggleRow;
    HotkeySettingRow gridPreviewHotkeyRow;
    SettingRow desktopPassthroughToggleRow;
    SettingRow desktopPassthroughHoldAltRow;
    HotkeySettingRow desktopPassthroughHotkeyRow;
    SettingRow floatingDockToggleRow;
    HotkeySettingRow floatingDockHotkeyRow;
    muxc::InfoBar startupOwnershipNotice{nullptr};
    muxc::InfoBar advancedFeatureNotice{nullptr};

    std::vector<SettingsLanguageOption> languageOptions;
    std::string selectedLanguage = "system";
    std::uint64_t generation = 0;
    std::uint64_t generalRevision = 0;
    std::uint64_t navigationRevision = 0;
    std::uint64_t dockRevision = 0;
    SettingsPage currentPage = SettingsPage::General;
    bool dockEnabled = false;
    bool hasSnapshot = false;
    bool updatingControls = false;
    bool advancedFeatureStoreAction = false;
    bool active = false;
    bool closed = false;

    winrt::event_token autoStartToken{};
    winrt::event_token registerAdvancedFeaturesToken{};
    winrt::event_token retryAdvancedFeaturesToken{};
    winrt::event_token themeToken{};
    winrt::event_token enableSoftwareDesktopToken{};
    winrt::event_token softwareDesktopToken{};
    winrt::event_token softwareDesktopHotkeyToken{};
    winrt::event_token doubleClickHideToken{};
    winrt::event_token showDesktopOnWallpaperClickToken{};
    winrt::event_token idleHideToken{}, idleHideDelayToken{}, idleHideAutoRestoreToken{}, idleHidePauseToken{};
    winrt::event_token languageSelectionToken{};
    winrt::event_token quickNavigationToken{};
    winrt::event_token pageNavigationToken{};
    winrt::event_token gridPreviewToken{};
    winrt::event_token desktopPassthroughToken{};
    winrt::event_token desktopPassthroughHoldAltToken{};
    winrt::event_token floatingDockToken{};

    [[nodiscard]] std::wstring L(std::string_view key) const
    {
        return localize ? localize(key) : std::wstring{};
    }

    void BuildControls()
    {
        root = muxc::StackPanel{};
        root.Spacing(presenter_controls::kSettingsHeadingGap);
        desktopRoot = muxc::StackPanel{};
        desktopRoot.Spacing(24.0);
        pageNavigationRoot = muxc::StackPanel{};
        pageNavigationRoot.Spacing(24.0);
        dockShortcutRoot = muxc::StackPanel{};
        dockShortcutRoot.Spacing(0.0);

        desktopContentStorageRoot = muxc::StackPanel{};
        desktopContentStorageRoot.Spacing(presenter_controls::kSettingsHeadingGap);
        muxc::Border storageGroup;
        muxc::StackPanel storageRows;
        presenter_controls::InitializeSettingsGroup(storageGroup, nullptr, storageRows, cardStyle);
        dockStorageToggle = muxc::ToggleSwitch{};
        storageWidgetsToggle = muxc::ToggleSwitch{};
        dockStorageBrowse = muxc::Button{};
        dockStorageOpen = muxc::Button{};
        muxc::StackPanel directoryActions;
        directoryActions.Orientation(muxc::Orientation::Horizontal);
        directoryActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        directoryActions.Spacing(8.0);
        directoryActions.Children().Append(dockStorageBrowse);
        directoryActions.Children().Append(dockStorageOpen);
        dockStorageToggleRow.Initialize(dockStorageToggle);
        storageWidgetsToggleRow.Initialize(storageWidgetsToggle);
        dockStorageDirectoryRow.Initialize(directoryActions, 0.0);
        for (auto* row : {&dockStorageToggleRow, &storageWidgetsToggleRow, &dockStorageDirectoryRow})
        {
            row->SetControlAlignment(mux::HorizontalAlignment::Right);
            storageRows.Children().Append(row->root);
        }
        dockStorageMigrationPanel = muxc::StackPanel{};
        dockStorageMigrationPanel.Spacing(8.0);
        dockStorageMigrationNotice = muxc::InfoBar{};
        dockStorageMigrationNotice.IsClosable(false);
        dockStorageProgress = muxc::ProgressBar{};
        dockStorageMigrationPanel.Children().Append(dockStorageMigrationNotice);
        dockStorageMigrationPanel.Children().Append(dockStorageProgress);
        dockStorageMigrationPanel.Visibility(mux::Visibility::Collapsed);
        desktopContentStorageRoot.Children().Append(dockStorageMigrationPanel);
        desktopContentStorageRoot.Children().Append(storageGroup);
        presenter_controls::UpdateSettingsSubrows(storageRows, 0.0);
        dockStorageReset = presenter_controls::AddRestoreDefaultAction(dockStorageDirectoryRow,
            L("app.settings.restore_default"), [this] {
                CommitGeneral([](GeneralSettings& settings) { settings.dockContentStorageDirectory.clear(); });
            });

        nativeDesktopNotice = muxc::InfoBar{};
        nativeDesktopNotice.Severity(muxc::InfoBarSeverity::Informational);
        nativeDesktopNotice.IsClosable(false);
        nativeDesktopNotice.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(nativeDesktopNotice);
        enableSoftwareDesktopButton = muxc::Button{};
        enableSoftwareDesktopButton.UseSystemFocusVisuals(true);
        enableSoftwareDesktopButton.HorizontalAlignment(mux::HorizontalAlignment::Right);
        nativeDesktopNotice.ActionButton(enableSoftwareDesktopButton);
        root.Children().Append(nativeDesktopNotice);

        onboarding = std::make_unique<StartPagePresenter>(localize, cardStyle, navigationCardStyle);
        root.Children().Append(onboarding->Content());
        InitializeCard(startupCard, cardStyle, root);
        if (const auto guide = onboarding->Content().try_as<muxc::Expander>())
        {
            guide.CornerRadius({4, 4, 4, 4});
            guide.MinHeight(64.0);
            guide.Style(mux::Markup::XamlReader::Load(LR"(<Style
 xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" TargetType="Expander">
 <Setter Property="Background" Value="{ThemeResource CardBackgroundFillColorDefaultBrush}"/>
 </Style>)").as<mux::Style>());
            if (const auto title = guide.Header().try_as<muxc::TextBlock>())
                title.FontWeight(winrt::Windows::UI::Text::FontWeights::Normal());
        }
        autoStartToggle = muxc::ToggleSwitch{};
        autoStartToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        autoStartRow.Initialize(autoStartToggle);
        autoStartRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        startupCard.content.Children().Append(autoStartRow.root);
        autoStartPriorityCombo = muxc::ComboBox{};
        autoStartPriorityCombo.MinWidth(140.0);
        autoStartPriorityCombo.IsEnabled(false);
        autoStartPriorityRow.Initialize(autoStartPriorityCombo);
        autoStartPriorityRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        startupCard.content.Children().Append(autoStartPriorityRow.root);
        steamPresenceToggle = muxc::ToggleSwitch{};
        steamPresenceRow.Initialize(steamPresenceToggle);
        steamPresenceRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        // The group pass skips collapsed rows. Initialize the shared surface
        // before runtime bridge availability decides whether this row is shown.
        presenter_controls::StyleSettingsSubrow(steamPresenceRow.root, false, 0.0);
        steamPresenceRow.root.MinHeight(66.0);
        steamPresenceRow.root.Visibility(mux::Visibility::Collapsed);
        startupCard.content.Children().Append(steamPresenceRow.root);
        startupOwnershipNotice = muxc::InfoBar{};
        startupOwnershipNotice.Severity(
            muxc::InfoBarSeverity::Informational);
        startupOwnershipNotice.IsClosable(false);
        startupOwnershipNotice.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(startupOwnershipNotice);
        startupCard.content.Children().Append(startupOwnershipNotice);

        windowSupportCard.Initialize(cardStyle, root);
        enableWindowSupportToken = windowSupportCard.enable.Click([this](const auto&, const auto&) {
            if (actions.configureWindowSupport) actions.configureWindowSupport(true);
            RefreshWindowSupport();
        });
        disableWindowSupportToken = windowSupportCard.revoke.Click([this](const auto&, const auto&) {
            if (actions.configureWindowSupport) actions.configureWindowSupport(false);
            RefreshWindowSupport();
        });

        thermalDriver = muxc::HyperlinkButton{};
        thermalDriver.NavigateUri(winrt::Windows::Foundation::Uri(L"https://pawnio.eu/"));
        thermalHelp = muxc::TextBlock{};
        thermalHelp.FontSize(12.0);
        thermalHelp.TextWrapping(mux::TextWrapping::Wrap);
        thermalCard.Initialize(cardStyle, root, thermalDriver, thermalHelp);
        enableThermalToken = thermalCard.enable.Click([this](const auto&, const auto&) { ConfigureThermal(1); });
        disableThermalToken = thermalCard.revoke.Click([this](const auto&, const auto&) { ConfigureThermal(-1); });
        thermalTimer = mux::DispatcherTimer{};
        thermalTimer.Interval(std::chrono::milliseconds(750));
        thermalTick = thermalTimer.Tick([this](const auto&, const auto&) { CheckTemperatures(false); });
        thermalLoaded = thermalCard.expander.Loaded([this](const auto&, const auto&) {
            if (closed) return;
            ConfigureThermal(0);
            CheckTemperatures(true);
        });

        InitializeCard(advancedFeaturesCard, cardStyle, root, false);
        advancedFeaturesCard.content.Children().Clear();
        advancedFeatureExpander = muxc::Expander{};
        advancedFeatureExpander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        advancedFeatureExpander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        UseInlineDisclosureStyle(advancedFeatureExpander);
        advancedFeatureExpander.IsExpanded(false);
        advancedFeatureControls = muxc::StackPanel{};
        advancedFeatureControls.Orientation(muxc::Orientation::Horizontal);
        advancedFeatureControls.Spacing(8.0);
        advancedFeatureControls.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        advancedFeatureControls.VerticalAlignment(mux::VerticalAlignment::Center);
        advancedFeatureStatus = muxc::TextBlock{};
        advancedFeatureStatus.TextWrapping(mux::TextWrapping::Wrap);
        advancedFeatureStatus.MaxWidth(220.0);
        advancedFeatureStatus.VerticalAlignment(
            mux::VerticalAlignment::Center);
        registerAdvancedFeaturesButton = muxc::Button{};
        advancedFeatureInfoButton = muxc::Button{};
        muxc::FontIcon infoIcon;
        infoIcon.Glyph(L"\xE946");
        infoIcon.FontSize(16.0);
        infoIcon.IsTextScaleFactorEnabled(false);
        infoIcon.VerticalAlignment(mux::VerticalAlignment::Center);
        // Match the glyph's optical center to the adjacent text while keeping
        // the button's full 32-DIP hit target centered in the native header.
        infoIcon.Margin({0.0, 2.0, 0.0, 0.0});
        advancedFeatureInfoButton.Content(infoIcon);
        advancedFeatureInfoButton.Width(32.0);
        advancedFeatureInfoButton.Height(32.0);
        advancedFeatureInfoButton.MinWidth(32.0);
        advancedFeatureInfoButton.MinHeight(32.0);
        advancedFeatureInfoButton.Padding({0.0, 0.0, 0.0, 0.0});
        mux::Media::SolidColorBrush transparent{winrt::Windows::UI::Color{0, 0, 0, 0}};
        advancedFeatureInfoButton.Background(transparent);
        // Native Button visual states replace Background on hover/press.
        // Keep these surfaces transparent as well as the resting background.
        for (const auto key : {L"ButtonBackground", L"ButtonBackgroundPointerOver",
                 L"ButtonBackgroundPressed", L"ButtonBackgroundDisabled",
                 L"ButtonBorderBrush", L"ButtonBorderBrushPointerOver",
                 L"ButtonBorderBrushPressed", L"ButtonBorderBrushDisabled"})
            advancedFeatureInfoButton.Resources().Insert(winrt::box_value(key), transparent);
        advancedFeatureInfoButton.BorderThickness({0.0, 0.0, 0.0, 0.0});
        advancedFeatureInfoButton.HorizontalContentAlignment(mux::HorizontalAlignment::Center);
        advancedFeatureInfoButton.VerticalContentAlignment(mux::VerticalAlignment::Center);
        advancedFeatureInfoButton.VerticalAlignment(mux::VerticalAlignment::Center);
        advancedFeatureInfoButton.UseSystemFocusVisuals(true);
        advancedFeatureInfoTitle = muxc::TextBlock{};
        advancedFeatureInfoTitle.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        advancedFeatureInfoTitle.TextWrapping(mux::TextWrapping::Wrap);
        advancedFeatureInfo = muxc::TextBlock{};
        advancedFeatureInfo.TextWrapping(mux::TextWrapping::Wrap);
        muxc::StackPanel infoBody;
        infoBody.MaxWidth(360.0);
        infoBody.Spacing(8.0);
        infoBody.Children().Append(advancedFeatureInfoTitle);
        infoBody.Children().Append(advancedFeatureInfo);
        advancedFeatureInfoFlyout = muxc::Flyout{};
        advancedFeatureInfoFlyout.Content(infoBody);
        advancedFeatureInfoButton.Flyout(advancedFeatureInfoFlyout);
        advancedFeatureTooltip = muxc::TextBlock{};
        advancedFeatureTooltip.MaxWidth(360.0);
        advancedFeatureTooltip.TextWrapping(mux::TextWrapping::Wrap);
        muxc::ToolTip infoTooltip;
        infoTooltip.Content(advancedFeatureTooltip);
        muxc::ToolTipService::SetToolTip(advancedFeatureInfoButton, infoTooltip);
        advancedFeatureControls.Children().Append(advancedFeatureStatus);
        advancedFeatureControls.Children().Append(advancedFeatureInfoButton);
        advancedFeatureControls.Children().Append(
            registerAdvancedFeaturesButton);
        advancedFeatureRow.Initialize(advancedFeatureControls, 0.0);
        advancedFeatureRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        // The shared surface supplies 16 DIP padding and a 1 DIP border.
        advancedFeatureRow.root.MinHeight(34.0);
        advancedFeaturesCard.title = advancedFeatureRow.label;
        advancedFeaturesCard.title.FontWeight(winrt::Windows::UI::Text::FontWeights::Normal());
        advancedFeatureExpander.Header(advancedFeatureRow.root);
        const auto featureRow = [](muxc::ContentControl& icon, muxc::TextBlock& name,
            muxc::TextBlock& description, muxc::TextBlock& usage, const muxc::Button& action) {
            muxc::StackPanel body;
            body.Spacing(4.0);
            name = muxc::TextBlock{};
            name.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            name.TextWrapping(mux::TextWrapping::Wrap);
            description = muxc::TextBlock{};
            description.TextWrapping(mux::TextWrapping::Wrap);
            usage = muxc::TextBlock{};
            usage.TextWrapping(mux::TextWrapping::Wrap);
            usage.FontSize(12.0);
            usage.Opacity(0.68);
            body.Children().Append(name);
            body.Children().Append(description);
            body.Children().Append(usage);
            muxc::Grid row;
            row.ColumnSpacing(12.0);
            muxc::ColumnDefinition iconColumn;
            iconColumn.Width(mux::GridLengthHelper::Auto());
            muxc::ColumnDefinition bodyColumn;
            bodyColumn.Width(mux::GridLengthHelper::FromValueAndType(1.0, mux::GridUnitType::Star));
            row.ColumnDefinitions().Append(iconColumn);
            row.ColumnDefinitions().Append(bodyColumn);
            icon = muxc::ContentControl{};
            icon.Width(24.0);
            icon.Height(24.0);
            icon.VerticalAlignment(mux::VerticalAlignment::Top);
            icon.Margin({0.0, 4.0, 0.0, 0.0});
            muxc::Grid::SetColumn(body, 1);
            row.Children().Append(icon);
            row.Children().Append(body);
            if (action)
            {
                muxc::ColumnDefinition actionColumn;
                actionColumn.Width(mux::GridLengthHelper::Auto());
                row.ColumnDefinitions().Append(actionColumn);
                action.VerticalAlignment(mux::VerticalAlignment::Center);
                muxc::Grid::SetColumn(action, 2);
                row.Children().Append(action);
            }
            row.Margin({0.0, 12.0, 0.0, 0.0});
            return row;
        };
        steamRoomToggle = muxc::Button{};
        steamRoomFeatureRow = featureRow(steamRoomFeatureIcon, steamRoomFeatureName,
            steamRoomFeatureDescription, steamRoomFeatureUsage, steamRoomToggle);
        steamRoomFeatureRow.Visibility(mux::Visibility::Collapsed);
        steamRoomToggleToken = steamRoomToggle.Click([this](const auto&, const auto&) {
            if (!steamRoomVisible && steamRoomState.phase == steam_room::Phase::Locked)
            {
                UpdateSteamRoom(steam_room::Command::Create);
                return;
            }
            if (steamRoomVisible || steamRoomState.phase != steam_room::Phase::Unavailable)
                CommitGeneral([visible = !steamRoomVisible](GeneralSettings& settings) {
                    settings.steamRoomVisible = visible;
                });
        });
        muxc::StackPanel featureList;
        featureList.Spacing(8.0);
        featureList.Children().Append(featureRow(advancedFeatureIconHost, advancedFeatureName,
            advancedFeatureDescription, advancedFeatureUsage, muxc::Button{nullptr}));
        muxc::TextBlock monitorProfilesUsage{nullptr};
        featureList.Children().Append(featureRow(monitorProfilesIcon, monitorProfilesName,
            monitorProfilesDescription, monitorProfilesUsage, muxc::Button{nullptr}));
        monitorProfilesUsage.Visibility(mux::Visibility::Collapsed);
        featureList.Children().Append(steamRoomFeatureRow);
        advancedFeatureExpander.Content(featureList);
        // Header sizing is owned by the native template's star column. Only
        // stretch the expanded body to the card's available content width.
        const auto weakBody = winrt::make_weak(featureList);
        advancedFeatureExpander.SizeChanged([weakBody](const auto&, const mux::SizeChangedEventArgs& args) {
            const double width = static_cast<double>(args.NewSize().Width);
            if (const auto body = weakBody.get()) body.Width(std::max(0.0, width));
        });
        advancedFeaturesCard.content.Children().Append(advancedFeatureExpander);
        advancedFeatureNotice = muxc::InfoBar{};
        advancedFeatureNotice.IsClosable(false);
        advancedFeatureNotice.IsOpen(false);
        presenter_controls::BindInfoBarVisibility(advancedFeatureNotice);
        retryAdvancedFeaturesButton = muxc::Button{};
        advancedFeatureUpdateButton = muxc::Button{};
        advancedFeatureUpdateInstructions = muxc::TextBlock{};
        advancedFeatureUpdateInstructions.TextWrapping(mux::TextWrapping::Wrap);
        advancedFeatureUpdateInstructions.MaxWidth(360.0);
        advancedFeatureUpdateFlyout = muxc::Flyout{};
        advancedFeatureUpdateFlyout.Content(advancedFeatureUpdateInstructions);
        advancedFeatureUpdateButton.Flyout(advancedFeatureUpdateFlyout);
        // Show the message and both actions in a single row with the action
        // group right-aligned. InfoBar.Message would force its own row because
        // ActionButton only accepts one ButtonBase, so this banner moves the
        // message into Content: with Title/Message/ActionButton empty the
        // native template raises Content into the banner row, keeping the
        // severity background/icon and a normal InfoBar height.
        advancedFeatureNoticeText = muxc::TextBlock{};
        advancedFeatureNoticeText.TextWrapping(mux::TextWrapping::Wrap);
        advancedFeatureNoticeText.VerticalAlignment(mux::VerticalAlignment::Center);
        advancedFeatureActions = muxc::StackPanel{};
        advancedFeatureActions.Orientation(muxc::Orientation::Horizontal);
        advancedFeatureActions.Spacing(8.0);
        advancedFeatureActions.HorizontalAlignment(mux::HorizontalAlignment::Right);
        advancedFeatureActions.VerticalAlignment(mux::VerticalAlignment::Center);
        advancedFeatureActions.Children().Append(retryAdvancedFeaturesButton);
        advancedFeatureActions.Children().Append(advancedFeatureUpdateButton);
        muxc::Grid advancedFeatureContent;
        advancedFeatureContent.ColumnSpacing(16.0);
        advancedFeatureContent.Margin({0.0, 12.0, 16.0, 12.0});
        advancedFeatureContent.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::ColumnDefinition messageColumn, actionColumn;
        messageColumn.Width(mux::GridLengthHelper::FromValueAndType(1, mux::GridUnitType::Star));
        actionColumn.Width(mux::GridLengthHelper::Auto());
        advancedFeatureContent.ColumnDefinitions().Append(messageColumn);
        advancedFeatureContent.ColumnDefinitions().Append(actionColumn);
        advancedFeatureContent.Children().Append(advancedFeatureNoticeText);
        muxc::Grid::SetColumn(advancedFeatureActions, 1);
        advancedFeatureContent.Children().Append(advancedFeatureActions);
        advancedFeatureNotice.Content(advancedFeatureContent);
        advancedFeaturesCard.content.Children().Append(advancedFeatureNotice);
        advancedFeatureErrorExpander = muxc::Expander{};
        advancedFeatureErrorExpander.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        advancedFeatureErrorExpander.HorizontalContentAlignment(mux::HorizontalAlignment::Stretch);
        UseInlineDisclosureStyle(advancedFeatureErrorExpander);
        advancedFeatureErrorExpander.IsExpanded(false);
        advancedFeatureErrorDetail = muxc::TextBlock{};
        advancedFeatureErrorDetail.TextWrapping(mux::TextWrapping::Wrap);
        advancedFeatureErrorDetail.IsTextSelectionEnabled(true);
        advancedFeatureErrorExpander.Content(advancedFeatureErrorDetail);
        const auto weakError = winrt::make_weak(advancedFeatureErrorDetail);
        advancedFeatureErrorExpander.SizeChanged([weakError](const auto&, const mux::SizeChangedEventArgs& args) {
            if (const auto detail = weakError.get())
                detail.Width(std::max(0.0, static_cast<double>(args.NewSize().Width)));
        });
        advancedFeaturesCard.content.Children().Append(advancedFeatureErrorExpander);

        InitializeCard(softwareDesktopCard, cardStyle, desktopRoot);
        softwareDesktopToggle = muxc::ToggleSwitch{};
        softwareDesktopToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        doubleClickHideToggle = muxc::ToggleSwitch{};
        doubleClickHideToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        softwareDesktopRow.Initialize(softwareDesktopToggle);
        doubleClickHideRow.Initialize(doubleClickHideToggle);
        softwareDesktopRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        doubleClickHideRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        softwareDesktopCard.content.Children().Append(softwareDesktopRow.root);
        softwareDesktopHotkeyToggle = muxc::ToggleSwitch{};
        softwareDesktopHotkeyToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        softwareDesktopHotkeyToggleRow.Initialize(softwareDesktopHotkeyToggle);
        softwareDesktopHotkeyToggleRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        softwareDesktopCard.content.Children().Append(softwareDesktopHotkeyToggleRow.root);
        softwareDesktopHotkeyRow.Initialize(softwareDesktopHotkey);
        softwareDesktopCard.content.Children().Append(softwareDesktopHotkeyRow.row.root);

        InitializeCard(showDesktopCard, cardStyle, desktopRoot);
        showDesktopOnWallpaperClickToggle = muxc::ToggleSwitch{};
        showDesktopOnWallpaperClickRow.Initialize(showDesktopOnWallpaperClickToggle);
        showDesktopOnWallpaperClickRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        showDesktopCard.content.Children().Append(showDesktopOnWallpaperClickRow.root);

        InitializeCard(desktopItemsVisibilityCard, cardStyle, desktopRoot);
        desktopItemsVisibilityCard.content.Children().Append(doubleClickHideRow.root);
        idleHideToggle = muxc::ToggleSwitch{};
        idleHideRow.Initialize(idleHideToggle);
        idleHideRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        desktopItemsVisibilityCard.content.Children().Append(idleHideRow.root);
        idleHideDelay = muxc::NumberBox{};
        idleHideDelay.Minimum(1);
        idleHideDelay.Maximum(snowdesktop::desktop_idle_hide::kMaxDelaySeconds);
        idleHideDelay.SmallChange(1);
        idleHideDelay.LargeChange(5);
        idleHideDelay.SpinButtonPlacementMode(muxc::NumberBoxSpinButtonPlacementMode::Compact);
        idleHideDelay.Width(140);
        idleHideDelayRow.Initialize(idleHideDelay);
        idleHideDelayRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        desktopItemsVisibilityCard.content.Children().Append(idleHideDelayRow.root);
        idleHideAutoRestoreToggle = muxc::ToggleSwitch{};
        idleHideAutoRestoreRow.Initialize(idleHideAutoRestoreToggle);
        idleHideAutoRestoreRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        desktopItemsVisibilityCard.content.Children().Append(idleHideAutoRestoreRow.root);
        idleHidePauseToggle = muxc::ToggleSwitch{};
        idleHidePauseRow.Initialize(idleHidePauseToggle);
        idleHidePauseRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        desktopItemsVisibilityCard.content.Children().Append(idleHidePauseRow.root);

        InitializeCard(languageCard, cardStyle, root);
        languageCombo = muxc::ComboBox{};
        languageCombo.HorizontalAlignment(mux::HorizontalAlignment::Stretch);
        languageCombo.MaxWidth(520.0);
        languageRow.Initialize(languageCombo);
        languageCard.content.Children().Append(languageRow.root);

        uint32_t advancedFeaturesIndex = 0;
        if (root.Children().IndexOf(advancedFeaturesCard.root, advancedFeaturesIndex))
        {
            root.Children().RemoveAt(advancedFeaturesIndex);
            root.Children().Append(advancedFeaturesCard.root);
        }

        InitializeCard(steamRoomCard, cardStyle, root, false);
        steamRoomSummary = muxc::TextBlock{};
        steamRoomSummary.TextWrapping(mux::TextWrapping::Wrap);
        steamRoomSummary.MaxWidth(205);
        steamRoomSummary.VerticalAlignment(mux::VerticalAlignment::Center);
        muxc::StackPanel roomButtons;
        roomButtons.Orientation(muxc::Orientation::Horizontal);
        roomButtons.Spacing(8);
        steamRoomPrimary = muxc::Button{};
        steamRoomLeave = muxc::Button{};
        roomButtons.Children().Append(steamRoomSummary);
        roomButtons.Children().Append(steamRoomPrimary);
        roomButtons.Children().Append(steamRoomLeave);
        steamRoomRow.Initialize(roomButtons, 0.0);
        steamRoomRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        steamRoomCard.content.Children().Append(steamRoomRow.root);
        steamRoomCard.root.Visibility(mux::Visibility::Collapsed);
        steamRoomPrimaryToken = steamRoomPrimary.Click([this](const auto&, const auto&) {
            UpdateSteamRoom(steamRoomPrimaryCommand);
        });
        steamRoomLeaveToken = steamRoomLeave.Click([this](const auto&, const auto&) {
            UpdateSteamRoom(steam_room::Command::Leave);
        });

        quickRoot = muxc::StackPanel{};
        quickRoot.Spacing(presenter_controls::kSettingsHeadingGap);
        InitializeCard(quickNavigationCard, cardStyle, quickRoot);
        quickNavigationToggle = muxc::ToggleSwitch{};
        quickNavigationToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        quickNavigationToggleRow.Initialize(quickNavigationToggle);
        quickNavigationToggleRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        quickNavigationCard.content.Children().Append(
            quickNavigationToggleRow.root);
        quickNavigationHotkeyLabel = muxc::TextBlock{};
        quickNavigationHotkeyRow.Initialize(quickNavigationHotkey);
        quickNavigationCard.content.Children().Append(
            quickNavigationHotkeyRow.row.root);

        quickOptions = std::make_unique<QuickNavigationOptions>(localize, [this](auto edit) {CommitNavigation(std::move(edit));}, cardStyle);
        quickRoot.Children().Append(quickOptions->Content());
        InitializeCard(pageNavigationCard, cardStyle, pageNavigationRoot);
        pageNavigationToggle = muxc::ToggleSwitch{};
        pageNavigationToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        pageNavigationToggleRow.Initialize(pageNavigationToggle);
        pageNavigationToggleRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        pageNavigationCard.content.Children().Append(
            pageNavigationToggleRow.root);
        previousPageHotkeyLabel = muxc::TextBlock{};
        previousPageHotkeyRow.Initialize(previousPageHotkey);
        pageNavigationCard.content.Children().Append(
            previousPageHotkeyRow.row.root);
        nextPageHotkeyLabel = muxc::TextBlock{};
        nextPageHotkeyRow.Initialize(nextPageHotkey);
        pageNavigationCard.content.Children().Append(
            nextPageHotkeyRow.row.root);

        InitializeCard(gridPreviewCard, cardStyle, pageNavigationRoot);
        gridPreviewToggle = muxc::ToggleSwitch{};
        gridPreviewToggle.HorizontalAlignment(mux::HorizontalAlignment::Right);
        gridPreviewToggleRow.Initialize(gridPreviewToggle);
        gridPreviewToggleRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        gridPreviewCard.content.Children().Append(gridPreviewToggleRow.root);
        gridPreviewHotkeyRow.Initialize(gridPreviewHotkey);
        gridPreviewCard.content.Children().Append(gridPreviewHotkeyRow.row.root);

        InitializeCard(desktopPassthroughCard, cardStyle, desktopRoot);
        desktopPassthroughToggle = muxc::ToggleSwitch{};
        desktopPassthroughToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        desktopPassthroughToggleRow.Initialize(desktopPassthroughToggle);
        desktopPassthroughToggleRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        desktopPassthroughCard.content.Children().Append(
            desktopPassthroughToggleRow.root);
        desktopPassthroughHotkeyLabel = muxc::TextBlock{};
        desktopPassthroughHotkeyRow.Initialize(desktopPassthroughHotkey);
        desktopPassthroughCard.content.Children().Append(
            desktopPassthroughHotkeyRow.row.root);
        desktopPassthroughHoldAltToggle = muxc::ToggleSwitch{};
        desktopPassthroughHoldAltRow.Initialize(desktopPassthroughHoldAltToggle);
        desktopPassthroughHoldAltRow.SetControlAlignment(mux::HorizontalAlignment::Right);
        desktopPassthroughCard.content.Children().Append(desktopPassthroughHoldAltRow.root);
        floatingDockToggle = muxc::ToggleSwitch{};
        floatingDockToggle.HorizontalAlignment(
            mux::HorizontalAlignment::Right);
        floatingDockToggleRow.Initialize(floatingDockToggle);
        floatingDockToggleRow.SetControlAlignment(
            mux::HorizontalAlignment::Right);
        presenter_controls::StyleSettingsSubrow(floatingDockToggleRow.root, false, 0.0);
        dockShortcutRoot.Children().Append(floatingDockToggleRow.root);
        floatingDockHotkeyLabel = muxc::TextBlock{};
        floatingDockHotkeyRow.Initialize(floatingDockHotkey);
        dockShortcutRoot.Children().Append(
            floatingDockHotkeyRow.row.root);
        // Indent only the dependent label; editor trailing edges remain shared
        // with each parent switch, including the two page-navigation shortcuts.
        for (const auto& row : {softwareDesktopHotkeyRow.row.root,
                 quickNavigationHotkeyRow.row.root,
                 previousPageHotkeyRow.row.root, nextPageHotkeyRow.row.root,
                 gridPreviewHotkeyRow.row.root,
                 desktopPassthroughHotkeyRow.row.root,
                 floatingDockHotkeyRow.row.root})
        {
            row.Margin({0.0, 0.0, 0.0, 0.0});
            presenter_controls::StyleSettingsSubrow(row, false, 16.0);
        }
        for (const auto* card : {&startupCard, &softwareDesktopCard, &showDesktopCard,
                 &desktopItemsVisibilityCard, &languageCard,
                 &quickNavigationCard, &pageNavigationCard, &gridPreviewCard, &desktopPassthroughCard})
            presenter_controls::UpdateSettingsSubrows(card->content, 0.0);
        for (const auto& row : {softwareDesktopHotkeyRow.row.root, quickNavigationHotkeyRow.row.root,
                 previousPageHotkeyRow.row.root, nextPageHotkeyRow.row.root,
                 gridPreviewHotkeyRow.row.root, desktopPassthroughHotkeyRow.row.root})
            presenter_controls::StyleSettingsSubrow(row, false, 16.0);
        // Match the native disclosure's 68 DIP header, including the card border.
        autoStartRow.root.MinHeight(66.0);
        autoStartPriorityRow.root.MinHeight(autoStartRow.root.MinHeight());
        languageRow.root.MinHeight(66.0);
        startupOwnershipNotice.Margin({16, 0, 16, 8});
    }

    template <typename Edit>
    void CommitGeneral(Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.commitGeneral)
        {
            actions.commitGeneral(generation,
                GeneralPageActions::GeneralEdit(std::move(edit)));
        }
    }

    void CommitSoftwareDesktopEnabled(bool enabled)
    {
        CommitGeneral([enabled](GeneralSettings& settings) {
            settings.softwareDesktopEnabled = enabled;
        });
    }

    template <typename Edit>
    void CommitNavigation(Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.commitNavigation)
        {
            actions.commitNavigation(generation,
                GeneralPageActions::NavigationEdit(std::move(edit)));
        }
    }

    template <typename Edit>
    void CommitDock(Edit edit)
    {
        if (!closed && active && hasSnapshot && !updatingControls &&
            actions.commitDock)
        {
            actions.commitDock(generation,
                GeneralPageActions::DockEdit(std::move(edit)));
        }
    }

    void CommitContentStorage(bool GeneralSettings::* field, bool enabled)
    {
        // Give immediate feedback in the settings process. Subsequent host
        // snapshots own the real totals, idle state and any rejected change.
        dockStorageMigration = {0, 0, true, false, enabled, true};
        RefreshDockStorageMigration();
        CommitGeneral([field, enabled](GeneralSettings& settings) { settings.*field = enabled; });
    }

    void ToggleContentStorage(bool widgets)
    {
        if (closed || !active || !hasSnapshot || updatingControls || dockStorageConfirmation ||
            dockStorageMigration.running || (!widgets && storageWidgetsToggle.IsOn())) return;
        const auto field = widgets ? &GeneralSettings::nativeStorageWidgetsEnabled : &GeneralSettings::dockContentStorageEnabled;
        const auto& toggle = widgets ? storageWidgetsToggle : dockStorageToggle;
        if (!toggle.IsOn())
        {
            CommitContentStorage(field, false);
            return;
        }
        updatingControls = true;
        toggle.IsOn(false);
        updatingControls = false;
        if (!actions.confirmDockContentStorage) return;

        dockStorageConfirmation = std::make_shared<const std::wstring>(dockStorageDirectory);
        RefreshDockStorageMigration();
        actions.confirmDockContentStorage(generation, *dockStorageConfirmation, widgets,
            [this, field, pending = std::weak_ptr{dockStorageConfirmation}](bool confirmed) {
                const auto directory = pending.lock();
                if (!directory) return;
                dockStorageConfirmation.reset();
                RefreshDockStorageMigration();
                if (confirmed && *directory == dockStorageDirectory && !dockStorageMigration.running)
                    CommitContentStorage(field, true);
            });
    }

    void HookEvents()
    {
        dockStorageToggleToken = dockStorageToggle.Toggled([this](auto&&, auto&&) { ToggleContentStorage(false); });
        storageWidgetsToggleToken = storageWidgetsToggle.Toggled([this](auto&&, auto&&) { ToggleContentStorage(true); });
        dockStorageBrowseToken = dockStorageBrowse.Click([this](auto&&, auto&&) {
            if (closed || !active || dockStorageConfirmation || !actions.selectDockContentStorageDirectory) return;
            const auto selected = actions.selectDockContentStorageDirectory();
            if (!selected || closed || !active || dockStorageConfirmation) return;
            const auto path = (std::filesystem::path(*selected) / desktop_content_directory::kDirectoryName).wstring();
            if (_wcsicmp(path.c_str(), dockStorageDirectory.c_str()) == 0)
            {
                RefreshDockStorageDirectoryText();
                return;
            }
            if (!desktop_content_directory::CanUseNewDirectory(path))
            {
                dockStorageDirectoryRow.SetText(L("settings.desktopContentStorage.directory"),
                    L("settings.desktopContentStorage.chooseEmptyLocation"));
                return;
            }
            CommitGeneral([path](GeneralSettings& settings) { settings.dockContentStorageDirectory = path; });
        });
        dockStorageOpenToken = dockStorageOpen.Click([this](auto&&, auto&&) {
            if (closed || !active || dockStorageConfirmation || dockStorageDirectory.empty() ||
                !actions.openDockContentStorageDirectory) return;
            actions.openDockContentStorageDirectory(dockStorageDirectory);
        });
        themeToken = root.ActualThemeChanged([this](const auto&, const auto&) {
            if (!closed)
            {
                RefreshAdvancedFeatureIcon();
                AlignInlineDisclosure(advancedFeatureExpander);
                AlignInlineDisclosure(advancedFeatureErrorExpander);
            }
        });
        autoStartToken = autoStartToggle.Toggled(
            [this](const auto&, const auto&) {
                if (closed || updatingControls || !active || !hasSnapshot ||
                    !actions.setAutoStart)
                {
                    return;
                }
                const bool enabled = autoStartToggle.IsOn();
                actions.setAutoStart(generation, enabled);
            });
        autoStartPriorityToken = autoStartPriorityCombo.SelectionChanged(
            [this](const auto&, const auto&) {
                if (closed || updatingControls || !active || !hasSnapshot ||
                    !autoStartPriorityCombo.IsEnabled() || !actions.setAutoStartPriority)
                    return;
                const int index = autoStartPriorityCombo.SelectedIndex();
                if (index < 0 || static_cast<std::size_t>(index) >= kAutoStartPriorityChoices.size()) return;
                const int requested = kAutoStartPriorityChoices[static_cast<std::size_t>(index)];
                if (requested == autoStartPriority || actions.setAutoStartPriority(generation, requested)) return;
                const bool wasUpdating = std::exchange(updatingControls, true);
                SelectAutoStartPriority();
                updatingControls = wasUpdating;
            });
        steamPresenceToken = steamPresenceToggle.Toggled([this](const auto&, const auto&) {
            const bool enabled = steamPresenceToggle.IsOn();
            CommitGeneral([enabled](GeneralSettings& settings) { settings.steamShowRunningStatus = enabled; });
        });
        const auto registerClick = [this](const auto&, const auto&) {
                if (closed || !active)
                    return;
                if (advancedFeatureStoreAction)
                {
                    if (actions.openAdvancedFeaturesStore)
                        actions.openAdvancedFeaturesStore();
                }
                else if (actions.registerAdvancedFeatures)
                    actions.registerAdvancedFeatures();
                RefreshAdvancedFeatureStatus();
            };
        registerAdvancedFeaturesToken = registerAdvancedFeaturesButton.Click(registerClick);
        retryAdvancedFeaturesToken = retryAdvancedFeaturesButton.Click(registerClick);
        enableSoftwareDesktopToken = enableSoftwareDesktopButton.Click(
            [this](const auto&, const auto&) {
                CommitSoftwareDesktopEnabled(true);
            });
        softwareDesktopToken = softwareDesktopToggle.Toggled(
            [this](const auto&, const auto&) {
                CommitSoftwareDesktopEnabled(softwareDesktopToggle.IsOn());
            });
        doubleClickHideToken = doubleClickHideToggle.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = doubleClickHideToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.doubleClickHideDesktop = enabled;
                });
            });
        showDesktopOnWallpaperClickToken = showDesktopOnWallpaperClickToggle.Toggled([this](const auto&, const auto&) {
            const bool enabled = showDesktopOnWallpaperClickToggle.IsOn();
            CommitGeneral([enabled](GeneralSettings& settings) {
                settings.showDesktopOnWallpaperClick = enabled;
            });
        });
        idleHideToken = idleHideToggle.Toggled([this](const auto&, const auto&) {
            UpdateDependentEnabledStates();
            const bool enabled = idleHideToggle.IsOn();
            CommitGeneral([enabled](GeneralSettings& settings) {
                settings.desktopIdleHideEnabled = enabled;
            });
        });
        idleHideDelayToken = idleHideDelay.ValueChanged([this](const auto&, const auto&) {
            const double value = idleHideDelay.Value();
            if (!std::isfinite(value)) return;
            const int seconds = snowdesktop::desktop_idle_hide::NormalizeDelay(
                static_cast<int>(std::round(std::clamp(value, 1.0,
                    static_cast<double>(snowdesktop::desktop_idle_hide::kMaxDelaySeconds)))));
            CommitGeneral([seconds](GeneralSettings& settings) {
                settings.desktopIdleHideDelaySeconds = seconds;
            });
        });
        idleHideAutoRestoreToken = idleHideAutoRestoreToggle.Toggled([this](const auto&, const auto&) {
            const bool enabled = idleHideAutoRestoreToggle.IsOn();
            CommitGeneral([enabled](GeneralSettings& settings) {
                settings.desktopIdleHideAutoRestore = enabled;
            });
        });
        idleHidePauseToken = idleHidePauseToggle.Toggled([this](const auto&, const auto&) {
            const bool enabled = idleHidePauseToggle.IsOn();
            CommitGeneral([enabled](GeneralSettings& settings) {
                settings.desktopIdleHidePauseWithWindows = enabled;
            });
        });
        languageSelectionToken = languageCombo.SelectionChanged(
            [this](const auto&, const auto&) {
                if (updatingControls || closed || !active || !hasSnapshot)
                    return;
                const int index = languageCombo.SelectedIndex();
                if (index < 0 ||
                    static_cast<std::size_t>(index) >= languageOptions.size())
                    return;
                const std::string code =
                    languageOptions[static_cast<std::size_t>(index)].code;
                selectedLanguage = code;
                CommitGeneral([code](GeneralSettings& settings) {
                    strncpy_s(settings.language, sizeof(settings.language),
                        code.c_str(), _TRUNCATE);
                });
            });
        quickNavigationToken = quickNavigationToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = quickNavigationToggle.IsOn();
                CommitNavigation([enabled](NavigationSettings& settings) {
                    settings.enabled = enabled;
                });
            });
        pageNavigationToken = pageNavigationToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = pageNavigationToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.pageNavigationKeyboardEnabled = enabled;
                });
            });
        desktopPassthroughToken = desktopPassthroughToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = desktopPassthroughToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.desktopPassthroughHotkeyEnabled = enabled;
                });
            });
        desktopPassthroughHoldAltToken = desktopPassthroughHoldAltToggle.Toggled(
            [this](const auto&, const auto&) {
                const bool enabled = desktopPassthroughHoldAltToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.desktopPassthroughHoldAltEnabled = enabled;
                });
            });
        gridPreviewToken = gridPreviewToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = gridPreviewToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.gridPreviewHotkeyEnabled = enabled;
                });
            });
        softwareDesktopHotkeyToken = softwareDesktopHotkeyToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = softwareDesktopHotkeyToggle.IsOn();
                CommitGeneral([enabled](GeneralSettings& settings) {
                    settings.softwareDesktopHotkeyEnabled = enabled;
                });
            });
        floatingDockToken = floatingDockToggle.Toggled(
            [this](const auto&, const auto&) {
                UpdateDependentEnabledStates();
                const bool enabled = floatingDockToggle.IsOn();
                CommitDock([enabled](DockSettings& settings) {
                    settings.floatingShortcutMode = enabled;
                });
            });
    }

    void BindHotkeyRecorder(
        HotkeyRecorder& recorder,
        SettingsHostActions::HotkeyTarget target,
        HotkeyRecorder::CommittedCallback committed)
    {
        recorder.SetAvailabilityProbe(
            [this, target](HotkeyChord chord,
                           std::uint64_t expectedGeneration,
                           std::uint64_t requestId,
                           HotkeyRecorder::AvailabilityCompletion completion) {
                if (closed || !active || !hasSnapshot ||
                    expectedGeneration != generation ||
                    !actions.probeHotkey)
                {
                    completion(false,
                        L("app.settings.hotkey_status_in_use") + L" — " +
                            L("app.settings.hotkey_conflict_system"));
                    return;
                }
                actions.probeHotkey(target, chord, expectedGeneration,
                    requestId, std::move(completion));
            });
        recorder.SetCommittedCallback(std::move(committed));
    }

    void BindHotkeyRecorders()
    {
        softwareDesktopHotkey.SetDefaultValue(Chord(MOD_CONTROL | MOD_ALT, 'S'));
        BindHotkeyRecorder(softwareDesktopHotkey,
            SettingsHostActions::HotkeyTarget::SoftwareDesktop,
            [this](HotkeyChord chord) {
                CommitGeneral([chord](GeneralSettings& settings) {
                    settings.softwareDesktopHotkeyModifiers = chord.modifiers;
                    settings.softwareDesktopHotkeyVirtualKey = chord.virtualKey;
                });
            });
        quickNavigationHotkey.SetDefaultValue(
            Chord(MOD_CONTROL | MOD_ALT, VK_SPACE));
        previousPageHotkey.SetDefaultValue(Chord(0, VK_PRIOR));
        nextPageHotkey.SetDefaultValue(Chord(0, VK_NEXT));
        gridPreviewHotkey.SetDefaultValue(Chord(0, VK_MENU));
        gridPreviewHotkey.SetAllowStandaloneAlt(true);
        desktopPassthroughHotkey.SetDefaultValue(
            Chord(MOD_CONTROL | MOD_ALT, VK_OEM_3));
        floatingDockHotkey.SetDefaultValue(
            Chord(MOD_CONTROL | MOD_ALT, 'D'));

        BindHotkeyRecorder(quickNavigationHotkey,
            SettingsHostActions::HotkeyTarget::QuickNavigation,
            [this](HotkeyChord chord) {
                CommitNavigation([chord](NavigationSettings& settings) {
                    settings.modifiers = chord.modifiers;
                    settings.virtualKey = chord.virtualKey;
                });
            });
        BindHotkeyRecorder(previousPageHotkey,
            SettingsHostActions::HotkeyTarget::PagePrevious,
            [this](HotkeyChord chord) {
                CommitGeneral([chord](GeneralSettings& settings) {
                    settings.pageNavigationPreviousModifiers = chord.modifiers;
                    settings.pageNavigationPreviousVirtualKey =
                        chord.virtualKey;
                });
            });
        BindHotkeyRecorder(nextPageHotkey,
            SettingsHostActions::HotkeyTarget::PageNext,
            [this](HotkeyChord chord) {
                CommitGeneral([chord](GeneralSettings& settings) {
                    settings.pageNavigationNextModifiers = chord.modifiers;
                    settings.pageNavigationNextVirtualKey = chord.virtualKey;
                });
            });
        BindHotkeyRecorder(desktopPassthroughHotkey,
            SettingsHostActions::HotkeyTarget::DesktopPassthrough,
            [this](HotkeyChord chord) {
                CommitGeneral([chord](GeneralSettings& settings) {
                    settings.desktopPassthroughHotkeyModifiers =
                        chord.modifiers;
                    settings.desktopPassthroughHotkeyVirtualKey =
                        chord.virtualKey;
                });
            });
        BindHotkeyRecorder(gridPreviewHotkey,
            SettingsHostActions::HotkeyTarget::GridPreview,
            [this](HotkeyChord chord) {
                CommitGeneral([chord](GeneralSettings& settings) {
                    settings.gridPreviewHotkeyModifiers = chord.modifiers;
                    settings.gridPreviewHotkeyVirtualKey = chord.virtualKey;
                });
            });
        BindHotkeyRecorder(floatingDockHotkey,
            SettingsHostActions::HotkeyTarget::FloatingDock,
            [this](HotkeyChord chord) {
                CommitDock([chord](DockSettings& settings) {
                    settings.floatingHotkeyModifiers = chord.modifiers;
                    settings.floatingHotkeyVirtualKey = chord.virtualKey;
                });
            });
    }

    void SelectAutoStartPriority()
    {
        const auto& choices = kAutoStartPriorityChoices;
        const auto selected = std::find(choices.begin(), choices.end(), autoStartPriority);
        autoStartPriorityCombo.SelectedIndex(selected == choices.end()
            ? -1 : static_cast<int>(selected - choices.begin()));
        autoStartPriorityCombo.PlaceholderText(autoStartPriority == kUnavailableAutoStartPriority
            ? L"\u2014" : L("app.settings.auto_start_priority_custom"));
    }

    void PatchGeneral(const GeneralSettings& settings)
    {
        const auto directory = desktop_content_directory::Directory(settings.dockContentStorageDirectory);
        if (directory != dockStorageDirectory)
        {
            dockStorageDirectory = directory;
            const auto desktopVolume = default_file_drop_action::Volume(desktop_source::Directory(), false);
            std::optional<ULONGLONG> storageVolume;
            auto path = std::filesystem::path(directory);
            while (!path.empty() && !storageVolume)
            {
                storageVolume = default_file_drop_action::Volume(path.wstring(), false);
                const auto parent = path.parent_path();
                if (parent == path) break;
                path = parent;
            }
            dockStorageCrossVolume = desktopVolume && storageVolume && *desktopVolume != *storageVolume;
        }
        dockStorageEnabled = settings.UsesContentStorage();
        storageWidgetsToggle.IsOn(settings.nativeStorageWidgetsEnabled);
        dockStorageToggle.IsOn(dockStorageEnabled);
        dockStorageHasCustomDirectory = !settings.dockContentStorageDirectory.empty();
        dockStorageOpen.IsEnabled(!dockStorageDirectory.empty() && static_cast<bool>(actions.openDockContentStorageDirectory));
        dockStorageReset.IsEnabled(!settings.dockContentStorageDirectory.empty());
        RefreshDockStorageDirectoryText();

        autoStartToggle.IsOn(settings.autoStartEnabled);
        autoStartPriority = settings.autoStartPriority;
        SelectAutoStartPriority();
        steamPresenceToggle.IsOn(settings.steamShowRunningStatus);
        if (steamRoomVisible != settings.steamRoomVisible)
        {
            steamRoomVisible = settings.steamRoomVisible;
            ApplySteamRoom(steamRoomState);
        }
        softwareDesktopToggle.IsOn(settings.softwareDesktopEnabled);
        nativeDesktopNotice.IsOpen(!settings.softwareDesktopEnabled);
        softwareDesktopHotkeyToggle.IsOn(settings.softwareDesktopHotkeyEnabled);
        softwareDesktopHotkey.SetValue(Chord(settings.softwareDesktopHotkeyModifiers,
            settings.softwareDesktopHotkeyVirtualKey), generation);
        doubleClickHideToggle.IsOn(settings.doubleClickHideDesktop);
        showDesktopOnWallpaperClickToggle.IsOn(settings.showDesktopOnWallpaperClick);
        idleHideToggle.IsOn(settings.desktopIdleHideEnabled);
        const double idleSeconds = snowdesktop::desktop_idle_hide::NormalizeDelay(settings.desktopIdleHideDelaySeconds);
        if (number_box_update_rules::ShouldWriteValue(idleHideDelay.Value(), idleSeconds))
            idleHideDelay.Value(idleSeconds);
        idleHideAutoRestoreToggle.IsOn(settings.desktopIdleHideAutoRestore);
        idleHidePauseToggle.IsOn(settings.desktopIdleHidePauseWithWindows);
        pageNavigationToggle.IsOn(
            settings.pageNavigationKeyboardEnabled);
        previousPageHotkey.SetValue(Chord(
            settings.pageNavigationPreviousModifiers,
            settings.pageNavigationPreviousVirtualKey), generation);
        nextPageHotkey.SetValue(Chord(
            settings.pageNavigationNextModifiers,
            settings.pageNavigationNextVirtualKey), generation);
        gridPreviewToggle.IsOn(settings.gridPreviewHotkeyEnabled);
        gridPreviewHotkey.SetValue(Chord(settings.gridPreviewHotkeyModifiers,
            settings.gridPreviewHotkeyVirtualKey), generation);
        desktopPassthroughToggle.IsOn(
            settings.desktopPassthroughHotkeyEnabled);
        desktopPassthroughHoldAltToggle.IsOn(settings.desktopPassthroughHoldAltEnabled);
        desktopPassthroughHotkey.SetValue(Chord(
            settings.desktopPassthroughHotkeyModifiers,
            settings.desktopPassthroughHotkeyVirtualKey), generation);
        dockEnabled = settings.dockEnabled;
        selectedLanguage = settings.language;
        SelectLanguage();
    }

    void PatchNavigation(const NavigationSettings& settings)
    {
        quickNavigationToggle.IsOn(settings.enabled);
        quickNavigationHotkey.SetValue(
            Chord(settings.modifiers, settings.virtualKey), generation);
    }

    void PatchDock(const DockSettings& settings)
    {
        floatingDockToggle.IsOn(settings.floatingShortcutMode);
        floatingDockHotkey.SetValue(Chord(
            settings.floatingHotkeyModifiers,
            settings.floatingHotkeyVirtualKey), generation);
    }

    void SetRecorderEnabled(
        HotkeyRecorder& recorder,
        SettingsPage owner,
        bool enabled,
        bool localDesktopHotkey = false)
    {
        // This presenter supplies several pages. Validating an enabled chord
        // calls the host synchronously, so only probe the page being shown.
        recorder.SetValidationContext(active && currentPage == owner && enabled, localDesktopHotkey);
        recorder.Root().IsEnabled(enabled);
    }

    void UpdateDependentEnabledStates()
    {
        autoStartPriorityCombo.IsEnabled(active && hasSnapshot && autoStartPriority != kUnavailableAutoStartPriority);
        idleHideDelay.IsEnabled(idleHideToggle.IsOn());
        idleHideDelayRow.SetEnabled(idleHideToggle.IsOn());
        idleHideAutoRestoreToggle.IsEnabled(idleHideToggle.IsOn());
        idleHideAutoRestoreRow.SetEnabled(idleHideToggle.IsOn());
        idleHidePauseToggle.IsEnabled(idleHideToggle.IsOn());
        idleHidePauseRow.SetEnabled(idleHideToggle.IsOn());
        UpdateConditionalHintVisibility();
        SetRecorderEnabled(softwareDesktopHotkey, SettingsPage::Desktop, softwareDesktopHotkeyToggle.IsOn());
        softwareDesktopHotkeyRow.row.SetEnabled(softwareDesktopHotkeyToggle.IsOn());
        SetRecorderEnabled(
            quickNavigationHotkey, SettingsPage::QuickNavigation, quickNavigationToggle.IsOn());
        quickNavigationHotkeyRow.row.SetEnabled(
            quickNavigationToggle.IsOn());
        SetRecorderEnabled(
            previousPageHotkey, SettingsPage::DesktopPages, pageNavigationToggle.IsOn(), true);
        SetRecorderEnabled(
            nextPageHotkey, SettingsPage::DesktopPages, pageNavigationToggle.IsOn(), true);
        previousPageHotkeyRow.row.SetEnabled(pageNavigationToggle.IsOn());
        nextPageHotkeyRow.row.SetEnabled(pageNavigationToggle.IsOn());
        SetRecorderEnabled(gridPreviewHotkey, SettingsPage::DesktopPages, gridPreviewToggle.IsOn(), true);
        gridPreviewHotkeyRow.row.SetEnabled(gridPreviewToggle.IsOn());
        SetRecorderEnabled(desktopPassthroughHotkey,
            SettingsPage::Desktop, desktopPassthroughToggle.IsOn());
        desktopPassthroughHotkeyRow.row.SetEnabled(
            desktopPassthroughToggle.IsOn());
        floatingDockToggle.IsEnabled(dockEnabled);
        floatingDockToggleRow.SetEnabled(dockEnabled);
        SetRecorderEnabled(floatingDockHotkey,
            SettingsPage::Dock, dockEnabled && floatingDockToggle.IsOn());
        floatingDockHotkeyRow.row.SetEnabled(
            dockEnabled && floatingDockToggle.IsOn());
    }

    void UpdateConditionalHintVisibility()
    {
        desktopPassthroughToggleRow.help.Visibility(
            desktopPassthroughToggle.IsOn()
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        floatingDockToggleRow.help.Visibility(
            floatingDockToggle.IsOn()
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
    }

    void SelectLanguage()
    {
        int selectedIndex = 0;
        for (std::size_t index = 0; index < languageOptions.size(); ++index)
        {
            if (languageOptions[index].code == selectedLanguage)
            {
                selectedIndex = static_cast<int>(index);
                break;
            }
        }
        languageCombo.SelectedIndex(selectedIndex);
    }

    void RebuildLanguageOptions()
    {
        languageOptions = actions.languageCatalog
            ? actions.languageCatalog()
            : std::vector<SettingsLanguageOption>{};
        const auto system = std::find_if(
            languageOptions.begin(), languageOptions.end(),
            [](const SettingsLanguageOption& option) {
                return option.code == "system";
            });
        if (system == languageOptions.end())
        {
            languageOptions.insert(languageOptions.begin(),
                {"system", L("app.settings.language_system")});
        }
        languageCombo.Items().Clear();
        for (const auto& option : languageOptions)
            languageCombo.Items().Append(winrt::box_value(option.label));
        SelectLanguage();
    }

    HotkeyRecorderText HotkeyText(std::wstring automationName) const
    {
        HotkeyRecorderText text;
        text.automationName = std::move(automationName);
        text.idleHint = L("app.settings.hotkey_capture_help");
        text.captureHint = L("app.settings.hotkey_press");
        text.checking = L("app.settings.hotkey_status_recording");
        text.available = L("app.settings.hotkey_available");
        text.conflict = L("app.settings.hotkey_status_conflict");
        text.cleared = L("app.settings.hotkey_not_set");
        text.none = L("app.settings.hotkey_not_set");
        text.captureActive = L("app.settings.hotkey_capture_active");
        text.notSetWarning = L("app.settings.hotkey_not_set_warning");
        text.availableStatus = L("app.settings.hotkey_status_available");
        text.inUseStatus = L("app.settings.hotkey_status_in_use");
        text.noModifierStatus =
            L("app.settings.hotkey_status_no_modifier");
        text.noModifierWarning =
            L("app.settings.hotkey_no_modifier_warning");
        text.systemConflict = L("app.settings.hotkey_conflict_system");
        text.apply = L("app.settings.apply");
        text.cancel = L("app.settings.cancel");
        text.edit = L("app.settings.hotkey_edit");
        text.clear = L("app.settings.widget.clear");
        text.restoreDefault = L("app.settings.restore_default");
        return text;
    }

    void SetCardText(SettingsCard& card, std::string_view key)
    {
        card.title.Text(L(key));
        muxa::AutomationProperties::SetName(card.root, card.title.Text());
    }

    void RefreshAdvancedFeatureIcon()
    {
        HIGHCONTRASTW contrast{sizeof(contrast)};
        const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST,
            sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
        const auto setIcon = [highContrast](const muxc::ContentControl& host, const wchar_t* asset,
            const wchar_t* fallback) {
            if (highContrast)
            {
                muxc::FontIcon icon;
                icon.Glyph(fallback);
                icon.FontSize(24.0);
                host.Content(icon);
            }
            else
            {
                mux::Media::Imaging::SvgImageSource source;
                source.UriSource(winrt::Windows::Foundation::Uri{asset});
                muxc::ImageIcon icon;
                icon.Source(source);
                icon.Width(24.0);
                icon.Height(24.0);
                host.Content(icon);
            }
        };
        setIcon(advancedFeatureIconHost,
            L"ms-appx:///Assets/Settings/Icons/appearance-icon-beautification.svg", L"\xE793");
        setIcon(monitorProfilesIcon, L"ms-appx:///Assets/Settings/Icons/dock.svg", L"\xE7F4");
        setIcon(steamRoomFeatureIcon, L"ms-appx:///Assets/Settings/Icons/steam-multiplayer.svg", L"\xE716");
    }

    void RefreshDockStorageDirectoryText()
    {
        auto description = dockStorageDirectory;
        if (dockStorageCrossVolume) description += L"\n" + L("settings.desktopContentStorage.crossVolume");
        dockStorageDirectoryRow.SetText(L("settings.desktopContentStorage.directory"), std::move(description));
    }

    void RefreshDockStorageMigration()
    {
        const auto& status = dockStorageMigration;
        const bool editing = !status.running && !dockStorageConfirmation;
        const bool canChangeDirectory = editing && !dockStorageEnabled && !status.locationLocked;
        dockStorageToggle.IsEnabled(editing && !storageWidgetsToggle.IsOn());
        storageWidgetsToggle.IsEnabled(editing);
        dockStorageBrowse.IsEnabled(canChangeDirectory);
        dockStorageReset.IsEnabled(canChangeDirectory && dockStorageHasCustomDirectory);
        const bool visible = status.running;
        dockStorageMigrationPanel.Visibility(visible ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (!visible)
        {
            dockStorageMigrationNotice.IsOpen(false);
            return;
        }
        const char* key =
            status.storing ? "settings.desktopContentStorage.migratingIn" : "settings.desktopContentStorage.migratingOut";
        auto message = L(key);
        if (status.total > 0)
            message += L" · " + std::to_wstring(status.completed) + L"/" + std::to_wstring(status.total);
        dockStorageMigrationNotice.Severity(muxc::InfoBarSeverity::Informational);
        dockStorageMigrationNotice.Message(message);
        dockStorageMigrationNotice.IsOpen(true);
        dockStorageProgress.IsIndeterminate(status.total == 0);
        muxa::AutomationProperties::SetName(dockStorageProgress, message);
        dockStorageProgress.Maximum(std::max(1, status.total));
        dockStorageProgress.Value(status.completed);
    }

    void SetThermalDevice(std::size_t index, const std::string& model, TemperatureSource source)
    {
        auto title = L(index ? "settings.general.thermal.gpu.title" : "settings.general.thermal.cpu.title");
        if (!model.empty())
        {
            title += L" \u00b7 ";
            title += winrt::to_hstring(model).c_str();
        }
        std::wstring description;
        if (source != TemperatureSource::Unknown)
        {
            const auto method = source == TemperatureSource::IntelIpf ? L"Intel IPF" :
                source == TemperatureSource::WindowsGraphics ? L"Windows (D3DKMT)" : L"LibreHardwareMonitor";
            description = L("settings.general.thermal.readVia");
            if (const auto marker = description.find(L"{0}"); marker != std::wstring::npos)
                description.replace(marker, 3, method);
        }
        else if (!actions.thermalReadings)
            description = L(index ? "settings.general.thermal.gpu.description" : "settings.general.thermal.cpu.description");
        else if (thermalResult.state == ThermalReading::Checking)
            description = L("settings.general.thermal.checking");
        else
            description = L(model.empty() ? "settings.general.thermal.unknown" : "settings.general.thermal.missing");
        thermalCard.SetFeature(index, title, description);
    }

    void RefreshThermal()
    {
        const auto thermalReading = thermalResult.state;
        const bool authorized = thermalStatus == ThermalAuthorization::Enabled;
        const bool update = thermalStatus == ThermalAuthorization::Update;
        const bool repair = thermalStatus == ThermalAuthorization::Repair;
        const bool registered = authorized || repair || update;
        const char* key = thermalQuery ? "settings.general.thermal.checking"
            : thermalBusy ? "settings.general.windowSupport.configuring"
            : thermalFailed ? "settings.general.windowSupport.configurationFailed"
            : !hostElevated && repair ? "settings.general.thermal.unavailable"
            : !hostElevated && update ? "settings.general.windowSupport.updateAvailable"
            : thermalReading == ThermalReading::DriverMissing ? "settings.general.thermal.recommendDriver"
            : thermalReading == ThermalReading::Incomplete ? (authorized || hostElevated
                ? "settings.general.thermal.partial" : "settings.general.thermal.recommendEnable")
            : thermalReading == ThermalReading::Available ? (authorized || hostElevated
                ? "settings.general.thermal.available" : "settings.general.thermal.notRequired")
            : thermalReading == ThermalReading::SomeAvailable ? "settings.general.thermal.someAvailable"
            : thermalReading == ThermalReading::Checking ? "settings.general.thermal.checking"
            : actions.thermalReadings ? "settings.general.thermal.unknown" : "settings.general.windowSupport.disabled";
        thermalCard.Refresh(L("settings.general.thermal.title"), L(key),
            {registered, authorized, hostElevated, update, !thermalBusy, !thermalBusy},
            [this](const char* name) { return L(name); });
        SetThermalDevice(0, thermalResult.cpuName, thermalResult.cpuSource);
        SetThermalDevice(1, thermalResult.gpuName, thermalResult.gpuSource);
        thermalHelp.Text(L("settings.general.thermal.description"));
        thermalCard.SetFeature(2, L("settings.general.thermal.pawnio.title"), L("settings.general.thermal.pawnio.description"));
        thermalDriver.Content(winrt::box_value(L("settings.general.thermal.driver")));
    }

    void CheckTemperatures(bool start, bool authorizationChanged = false)
    {
        if (start)
        {
            thermalTimer.Stop();
            thermalDeadline = GetTickCount64() + 8000;
        }
        if (closed || (!authorizationChanged && !thermalCard.expander.IsLoaded()) || !actions.thermalReadings)
        {
            thermalTimer.Stop();
            return;
        }
        try
        {
            thermalResult = actions.thermalReadings(start, authorizationChanged);
        }
        catch (...) { thermalResult = {}; }
        if (thermalResult.state == ThermalReading::Checking && GetTickCount64() >= thermalDeadline)
            thermalResult = {};
        if (thermalResult.state != ThermalReading::Checking) thermalTimer.Stop();
        else if (start) thermalTimer.Start();
        RefreshThermal();
    }

    winrt::fire_and_forget ConfigureThermal(int operation)
    {
        try
        {
            if (thermalBusy) co_return;
            const std::weak_ptr<int> lifetime = thermalLifetime;
            const auto queue = thermalCard.row.root.DispatcherQueue();
            thermalQuery = operation == 0;
            thermalBusy = true;
            RefreshThermal();
            co_await winrt::resume_background();
            const bool failed = operation != 0 &&
                ThermalAuthorizationCommand(operation > 0 ? L"enable" : L"disable") != 0;
            const auto status = static_cast<ThermalAuthorization>(ThermalAuthorizationCommand(L"status"));
            queue.TryEnqueue([this, lifetime, status, failed, operation] {
                if (lifetime.expired()) return;
                thermalQuery = false;
                thermalBusy = false;
                thermalFailed = failed || status == ThermalAuthorization::Failed;
                thermalStatus = status;
                if (operation != 0 && !thermalFailed) CheckTemperatures(true, true);
                RefreshThermal();
            });
        }
        catch (...) { /* The settings dispatcher may have shut down. */ }
    }

    void RefreshLocalizedText()
    {
        dockStorageToggleRow.SetText(L("settings.desktopContentStorage.enabled"), L("settings.desktopContentStorage.description"));
        storageWidgetsToggleRow.SetText(L("settings.desktopContentStorage.widgets"),
            L("settings.desktopContentStorage.widgetsDescription"));
        RefreshDockStorageMigration();
        RefreshDockStorageDirectoryText();
        presenter_controls::ConfigureRestoreDefaultButton(dockStorageReset, L("app.settings.restore_default"));
        dockStorageBrowse.Content(winrt::box_value(L("settings.desktopContentStorage.chooseDirectory")));
        dockStorageOpen.Content(winrt::box_value(L("app.settings.open")));
        muxa::AutomationProperties::SetName(dockStorageToggle, dockStorageToggleRow.label.Text());
        muxa::AutomationProperties::SetName(storageWidgetsToggle, storageWidgetsToggleRow.label.Text());
        muxa::AutomationProperties::SetName(dockStorageBrowse, L("settings.desktopContentStorage.chooseDirectory"));
        muxa::AutomationProperties::SetName(dockStorageOpen, L("app.interact.open_folder"));
        if (closed) return;
        const bool wasUpdating = updatingControls;
        updatingControls = true;

        nativeDesktopNotice.Message(L("settings.general.nativeDesktopNotice"));
        enableSoftwareDesktopButton.Content(winrt::box_value(L("settings.general.enableSoftwareDesktop")));
        onboarding->RefreshLocalizedText();
        quickOptions->RefreshText();
        SetCardText(startupCard, "settings.general.startup");
        startupCard.title.Visibility(mux::Visibility::Collapsed);
        SetCardText(advancedFeaturesCard,
            "settings.general.advancedFeatures");
        ApplySteamRoom(steamRoomState);
        SetCardText(softwareDesktopCard, "settings.desktop.behavior.softwareDesktop");
        SetCardText(showDesktopCard, "settings.desktop.behavior.showDesktop");
        SetCardText(desktopItemsVisibilityCard, "settings.desktop.behavior.itemsVisibility");
        SetCardText(languageCard, "app.settings.language");
        languageCard.title.Visibility(mux::Visibility::Collapsed);
        SetCardText(quickNavigationCard, "app.settings.quick_navigation");
        SetCardText(pageNavigationCard,
            "settings.general.pageNavigation");
        SetCardText(gridPreviewCard, "settings.pages.gridPreview");
        SetCardText(desktopPassthroughCard,
            "settings.desktop.passthrough");

        autoStartRow.SetText(L("app.settings.auto_start"));
        autoStartPriorityRow.SetText(L("app.settings.auto_start_priority"),
            L("app.settings.auto_start_priority_description"));
        autoStartPriorityCombo.Items().Clear();
        for (const char* key : {"app.settings.auto_start_priority_low", "app.settings.auto_start_priority_high",
                 "app.settings.auto_start_priority_realtime"})
            autoStartPriorityCombo.Items().Append(winrt::box_value(L(key)));
        SelectAutoStartPriority();
        muxa::AutomationProperties::SetName(autoStartPriorityCombo, autoStartPriorityRow.label.Text());
        steamPresenceRow.SetText(L("settings.general.steamRunningStatus"));
        muxa::AutomationProperties::SetName(steamPresenceToggle, L("settings.general.steamRunningStatus"));
        advancedFeatureRow.SetText(L("settings.general.advancedFeatures"));
        muxa::AutomationProperties::SetName(advancedFeatureExpander,
            L("settings.general.advancedFeatures"));
        advancedFeatureName.Text(L("settings.general.advancedFeatures.largeIcons"));
        advancedFeatureDescription.Text(L("settings.general.advancedFeatures.largeIconsDescription"));
        monitorProfilesName.Text(L("settings.general.advancedFeatures.monitorProfiles"));
        monitorProfilesDescription.Text(L("settings.general.advancedFeatures.monitorProfilesDescription"));
        steamRoomFeatureName.Text(L("settings.general.steamRoom"));
        steamRoomFeatureDescription.Text(L("settings.general.steamRoom.description"));
        steamRoomFeatureUsage.Text(L("settings.general.steamRoom.usage"));
        RefreshAdvancedFeatureIcon();
        advancedFeatureInfoTitle.Text(L("settings.general.advancedFeatures.infoTitle"));
        muxa::AutomationProperties::SetName(advancedFeatureInfoButton,
            advancedFeatureInfoTitle.Text());
        retryAdvancedFeaturesButton.Content(winrt::box_value(L("settings.general.advancedFeatures.retry")));
        muxa::AutomationProperties::SetName(retryAdvancedFeaturesButton,
            L("settings.general.advancedFeatures.retry"));
        advancedFeatureUpdateButton.Content(winrt::box_value(L("settings.general.advancedFeatures.updateGuide")));
        muxa::AutomationProperties::SetName(advancedFeatureUpdateButton,
            L("settings.general.advancedFeatures.updateGuide"));
        advancedFeatureUpdateInstructions.Text(L("settings.general.advancedFeatures.updateInstructions"));
        advancedFeatureErrorExpander.Header(winrt::box_value(L("app.interact.show_details")));
        muxa::AutomationProperties::SetName(advancedFeatureErrorExpander,
            L("app.interact.show_details"));
        registerAdvancedFeaturesButton.Content(winrt::box_value(
            L("settings.general.advancedFeatures.register")));
        softwareDesktopRow.SetText(L("app.settings.software_desktop"));
        softwareDesktopHotkeyToggleRow.SetText(L("app.settings.software_desktop_hotkey"));
        softwareDesktopHotkeyRow.row.SetText(L("app.settings.hotkey"));
        softwareDesktopHotkey.SetText(HotkeyText(L("app.settings.software_desktop_hotkey")));
        muxa::AutomationProperties::SetName(softwareDesktopHotkeyToggle,
            softwareDesktopHotkeyToggleRow.label.Text());
        doubleClickHideRow.SetText(L("app.settings.double_click_hide"));
        showDesktopOnWallpaperClickRow.SetText(L("settings.desktop.showDesktopOnWallpaperClick"));
        muxa::AutomationProperties::SetName(showDesktopOnWallpaperClickToggle, showDesktopOnWallpaperClickRow.label.Text());
        idleHideRow.SetText(L("settings.desktop.idleHide"));
        idleHideDelayRow.SetText(L("settings.desktop.idleHide.delay"));
        idleHideAutoRestoreRow.SetText(L("settings.desktop.idleHide.autoRestore"),
            L("settings.desktop.idleHide.autoRestore.description"));
        idleHidePauseRow.SetText(L("settings.desktop.idleHide.pauseWithWindows"));
        muxa::AutomationProperties::SetName(idleHideToggle, idleHideRow.label.Text());
        muxa::AutomationProperties::SetName(idleHideDelay, idleHideDelayRow.label.Text());
        muxa::AutomationProperties::SetName(idleHideAutoRestoreToggle, idleHideAutoRestoreRow.label.Text());
        muxa::AutomationProperties::SetName(idleHidePauseToggle, idleHidePauseRow.label.Text());
        languageRow.SetText(L("app.settings.language"));
        quickNavigationToggleRow.SetText(
            L("app.settings.enable_global_navigation"));
        quickNavigationHotkeyRow.row.SetText(
            L("app.settings.hotkey"));
        pageNavigationToggleRow.SetText(
            L("app.settings.page_navigation_keyboard"));
        previousPageHotkeyRow.row.SetText(
            L("app.settings.page_navigation_previous"));
        nextPageHotkeyRow.row.SetText(
            L("app.settings.page_navigation_next"));
        gridPreviewToggleRow.SetText(L("settings.pages.gridPreview.enabled"),
            L("settings.pages.gridPreview.description"));
        gridPreviewHotkeyRow.row.SetText(L("app.settings.hotkey"));
        desktopPassthroughToggleRow.SetText(
            L("app.settings.desktop_passthrough_hotkey"),
            L("app.settings.desktop_passthrough_hotkey_hint"));
        desktopPassthroughHoldAltRow.SetText(
            L("app.settings.desktop_passthrough_hold_alt"),
            L("app.settings.desktop_passthrough_hold_alt_hint"));
        desktopPassthroughHotkeyRow.row.SetText(
            L("app.settings.hotkey"));
        floatingDockToggleRow.SetText(
            L("app.dock.floating_shortcut_mode"),
            L("app.dock.floating_shortcut_hint"));
        floatingDockHotkeyRow.row.SetText(
            L("app.settings.hotkey"));

        quickNavigationHotkey.SetText(HotkeyText(
            L("app.settings.quick_navigation") + L" — " +
                L("app.settings.hotkey")));
        previousPageHotkey.SetText(HotkeyText(
            L("app.settings.page_navigation_previous")));
        nextPageHotkey.SetText(HotkeyText(
            L("app.settings.page_navigation_next")));
        gridPreviewHotkey.SetText(HotkeyText(
            L("settings.pages.gridPreview")));
        desktopPassthroughHotkey.SetText(HotkeyText(
            L("app.settings.desktop_passthrough_hotkey")));
        floatingDockHotkey.SetText(HotkeyText(
            L("app.dock.floating_shortcut_mode")));

        muxa::AutomationProperties::SetName(
            autoStartToggle, autoStartRow.label.Text());
        muxa::AutomationProperties::SetName(
            registerAdvancedFeaturesButton,
            L("settings.general.advancedFeatures.register"));
        muxa::AutomationProperties::SetName(
            softwareDesktopToggle, softwareDesktopRow.label.Text());
        muxa::AutomationProperties::SetName(
            doubleClickHideToggle, doubleClickHideRow.label.Text());
        muxa::AutomationProperties::SetName(
            quickNavigationToggle, quickNavigationToggleRow.label.Text());
        muxa::AutomationProperties::SetName(
            pageNavigationToggle, pageNavigationToggleRow.label.Text());
        muxa::AutomationProperties::SetName(
            gridPreviewToggle, gridPreviewToggleRow.label.Text());
        muxa::AutomationProperties::SetName(
            desktopPassthroughToggle,
            desktopPassthroughToggleRow.label.Text());
        muxa::AutomationProperties::SetName(desktopPassthroughHoldAltToggle,
            desktopPassthroughHoldAltRow.label.Text());
        muxa::AutomationProperties::SetName(
            floatingDockToggle, floatingDockToggleRow.label.Text());
        muxa::AutomationProperties::SetName(
            languageCombo, L("app.settings.language"));

        RebuildLanguageOptions();
        RefreshStartupConflict();
        RefreshAdvancedFeatureStatus();
        UpdateConditionalHintVisibility();
        updatingControls = wasUpdating;
    }

    void RefreshWindowSupport()
    {
        using namespace window_support;
        const auto status = actions.queryWindowSupport ? actions.queryWindowSupport() : SupportStatus{};
        const bool configuring = AuthorizationPending(status.authorization);
        const bool registered = status.authorization == AuthorizationState::Registered;
        const bool starting = status.capabilities.helperState == ProviderState::Starting;
        const bool helper = status.capabilities.helperState == ProviderState::Ready;
        const auto available = helper ? status.capabilities.helper : status.capabilities.inProcess;
        const bool complete = Contains(available, Capability::PointerObservation) && Contains(available, Capability::WindowPin) &&
            Contains(available, Capability::WindowControl) && Contains(available, Capability::MinimizeAnimation);
        const char* key = status.hostElevated ? "settings.general.windowSupport.native"
            : status.authorization == AuthorizationState::AwaitingConsent ? "settings.general.windowSupport.authorizing"
            : configuring ? "settings.general.windowSupport.configuring"
            : starting ? "settings.general.windowSupport.starting"
            : helper ? "settings.general.windowSupport.helper"
            : status.error && status.error != ERROR_CANCELLED ? "settings.general.windowSupport.configurationFailed"
            : registered || status.authorization == AuthorizationState::Invalid
                ? "settings.general.windowSupport.unavailable" : "settings.general.windowSupport.disabled";
        std::wstring description = L(key);
        if (!status.hostElevated && status.updateAvailable && !configuring && !starting)
            description += L" " + L("settings.general.windowSupport.updateAvailable");
        if ((helper || status.hostElevated) && !complete) description += L" " + L("settings.general.windowSupport.partial");
        if (!configuring && !starting && status.error && status.error != ERROR_CANCELLED)
            description += L" (" + std::to_wstring(status.error) + L")";
        windowSupportCard.SetFeature(0, L("settings.general.windowSupport.features.pin.title"),
            L("settings.general.windowSupport.features.pin.description"));
        windowSupportCard.SetFeature(1, L("settings.general.windowSupport.features.animation.title"),
            L("settings.general.windowSupport.features.animation.description"));
        windowSupportCard.SetFeature(2, L("settings.general.windowSupport.features.dock.title"),
            L("settings.general.windowSupport.features.dock.description"));
        const bool canConfigure = !configuring && static_cast<bool>(actions.configureWindowSupport);
        windowSupportCard.Refresh(L("settings.general.windowSupport.title"), description,
            {registered || status.authorization == AuthorizationState::Invalid, helper && complete,
                status.hostElevated, status.updateAvailable, canConfigure && !starting, canConfigure},
            [this](const char* name) { return L(name); });
        hostElevated = status.hostElevated;
        RefreshThermal();
    }

    void RefreshStartupConflict()
    {
        RefreshWindowSupport();
        GeneralStartupConflict conflict;
        if (actions.queryStartupConflict)
            conflict = actions.queryStartupConflict();

        const bool showNotice = conflict.kind !=
            GeneralStartupConflictKind::None;
        startupOwnershipNotice.Visibility(showNotice
                ? mux::Visibility::Visible
                : mux::Visibility::Collapsed);
        startupOwnershipNotice.IsOpen(showNotice);

        std::wstring message = conflict.kind ==
                GeneralStartupConflictKind::InstalledVersionOwnsStartup
            ? L("app.settings.auto_start_installed_version_active")
            : L("app.settings.auto_start_other_version");
        if (const auto marker = message.find(L"{0}");
            marker != std::wstring::npos)
        {
            message.replace(marker, 3, conflict.ownerCommand);
        }
        startupOwnershipNotice.Message(message);
    }

    void ApplySteamRoom(const steam_room::Status& status)
    {
        using steam_room::Command;
        using steam_room::Failure;
        using steam_room::Phase;
        steamRoomState = status;
        const bool available = status.phase != Phase::Unavailable;
        // Keep Leave reachable even when a Steam invitation opened a hidden card.
        const bool cardVisible = status.inRoom || (steamRoomVisible && available);
        steamRoomFeatureRow.Visibility(available || steamRoomVisible
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        const auto toggleLabel = L(steamRoomVisible
            ? "settings.general.steamRoom.hideCard" : "settings.general.steamRoom.showCard");
        steamRoomToggle.Content(winrt::box_value(toggleLabel));
        muxa::AutomationProperties::SetName(steamRoomToggle, toggleLabel);
        steamRoomCard.root.Visibility(cardVisible ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        steamRoomRow.SetText(L("settings.general.steamRoom"));
        const char* summary = "settings.general.steamRoom.idle";
        const char* primary = "settings.general.steamRoom.create";
        steamRoomPrimaryCommand = Command::Create;
        switch (status.phase)
        {
        case Phase::Unavailable:
            steamRoomPrimaryCommand = Command::Query;
            break;
        case Phase::Locked:
            summary = "settings.general.advancedFeatures.unregistered";
            primary = "settings.general.advancedFeatures.unlock";
            break;
        case Phase::Invited:
            summary = "settings.general.steamRoom.invited";
            primary = "settings.general.steamRoom.join";
            steamRoomPrimaryCommand = Command::Join;
            break;
        case Phase::Waiting:
            summary = "settings.general.steamRoom.waiting";
            primary = "settings.general.steamRoom.invite";
            steamRoomPrimaryCommand = status.host ? Command::Invite : Command::Query;
            break;
        case Phase::Connected:
            summary = "settings.general.steamRoom.connected";
            steamRoomPrimaryCommand = Command::Query;
            break;
        case Phase::Idle:
            break;
        }
        if (status.busy) summary = "settings.general.steamRoom.busy";
        else if (status.failure == Failure::SteamUnavailable) summary = "settings.general.steamRoom.offline";
        else if (status.failure == Failure::NoFriends) summary = "settings.general.steamRoom.noFriends";
        else if (status.failure == Failure::ActionFailed) summary = "settings.general.steamRoom.failed";
        steamRoomSummary.Text(L(summary));
        steamRoomPrimary.Content(winrt::box_value(L(primary)));
        steamRoomPrimary.Visibility(steamRoomPrimaryCommand != Command::Query
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        steamRoomPrimary.IsEnabled(!status.busy);
        steamRoomLeave.Content(winrt::box_value(L(status.inRoom ? "settings.general.steamRoom.leave" : "app.settings.cancel")));
        steamRoomLeave.Visibility(status.inRoom || status.busy ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        SetSteamRoomListening(active && steamRoomVisible && cardVisible);
    }

    void UpdateSteamRoom(steam_room::Command command = steam_room::Command::Query) noexcept
    {
        try { ApplySteamRoom(actions.steamRoom ? actions.steamRoom(command) : steam_room::Status{}); }
        catch (...) {}
    }

    void SetSteamRoomListening(bool listening) noexcept
    {
        if (steamRoomListening == listening || !actions.steamRoom) return;
        try
        {
            (void)actions.steamRoom(listening ? steam_room::Command::Listen : steam_room::Command::StopListening);
            steamRoomListening = listening;
        }
        catch (...) {}
    }

    void RefreshAdvancedFeatureStatus()
    {
        GeneralAdvancedFeatureStatus status;
        if (actions.queryAdvancedFeatureStatus)
            status = actions.queryAdvancedFeatureStatus();
        steamPresenceRow.root.Visibility(status.bridgeAvailable ? mux::Visibility::Visible : mux::Visibility::Collapsed);

        advancedFeaturesCard.root.Visibility(status.cardVisible
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (!status.cardVisible)
        {
            advancedFeatureStoreAction = false;
            registerAdvancedFeaturesButton.Visibility(
                mux::Visibility::Collapsed);
            advancedFeatureNotice.Visibility(mux::Visibility::Collapsed);
            advancedFeatureNotice.IsOpen(false);
            advancedFeatureErrorExpander.Visibility(mux::Visibility::Collapsed);
            advancedFeatureInfoFlyout.Hide();
            advancedFeatureUpdateFlyout.Hide();
            return;
        }

        std::string_view statusKey =
            "settings.general.advancedFeatures.unavailable";
        std::string_view buttonKey =
            "settings.general.advancedFeatures.register";
        bool showButton = false;
        bool buttonEnabled = false;
        bool showNotice = false;
        bool showRetry = false;
        bool showUpdateGuide = false;
        std::string_view noticeKey =
            "settings.general.advancedFeatures.reminder";
        auto severity = muxc::InfoBarSeverity::Informational;

        advancedFeatureStoreAction = status.offerSteamStore &&
            !status.registered && !status.bridgeAvailable;
        if (advancedFeatureStoreAction)
        {
            statusKey = "settings.general.advancedFeatures.portable";
            buttonKey = "settings.general.advancedFeatures.unlock";
            showButton = true;
            buttonEnabled = true;
        }
        else if (status.registered)
        {
            statusKey = "settings.general.advancedFeatures.registered";
            if (status.failure == GeneralAdvancedFeatureFailure::StorageError)
            {
                showNotice = true;
                severity = muxc::InfoBarSeverity::Warning;
                noticeKey = status.state == GeneralAdvancedFeatureState::Registered
                    ? "settings.general.advancedFeatures.sessionOnly"
                    : "settings.general.advancedFeatures.storageFailed";
            }
        }
        else
        {
            switch (status.state)
            {
            case GeneralAdvancedFeatureState::Registered:
                statusKey = "settings.general.advancedFeatures.registered";
                break;
            case GeneralAdvancedFeatureState::Checking:
                statusKey = "settings.general.advancedFeatures.checking";
                showButton = true;
                break;
            case GeneralAdvancedFeatureState::Unregistered:
                statusKey = "settings.general.advancedFeatures.unregistered";
                showButton = status.bridgeAvailable;
                buttonEnabled = showButton;
                showNotice = status.bridgeAvailable;
                break;
            case GeneralAdvancedFeatureState::RegistrationFailed:
                statusKey = "settings.general.advancedFeatures.unregistered";
                showButton = status.bridgeAvailable;
                buttonEnabled = showButton;
                showNotice = status.bridgeAvailable;
                showRetry = showNotice;
                showButton = false;
                severity = muxc::InfoBarSeverity::Warning;
                if (status.failure == GeneralAdvancedFeatureFailure::NotOwned)
                    noticeKey = "settings.general.advancedFeatures.notOwned";
                else if (status.failure ==
                    GeneralAdvancedFeatureFailure::StorageError)
                    noticeKey =
                        "settings.general.advancedFeatures.storageFailed";
                else if (status.connectionProblem == steam_bridge::SteamConnectionProblem::ClientOutdated ||
                    status.connectionProblem == steam_bridge::SteamConnectionProblem::InterfaceUnavailable)
                {
                    noticeKey = "settings.general.advancedFeatures.steamUpdateRequired";
                    showUpdateGuide = true;
                }
                else if (status.connectionProblem !=
                    steam_bridge::SteamConnectionProblem::None)
                {
                    noticeKey = steam_bridge::ConnectionFeedback(
                        status.connectionProblem).key;
                    showUpdateGuide = status.connectionProblem ==
                        steam_bridge::SteamConnectionProblem::InitializationFailed;
                }
                else
                {
                    noticeKey = "settings.general.advancedFeatures.failed";
                    showUpdateGuide = true;
                }
                break;
            case GeneralAdvancedFeatureState::BridgeUnavailable:
                break;
            }
        }

        advancedFeatureStatus.Text(L(statusKey));
        std::wstring infoText = L("settings.general.advancedFeatures.offlineInfo");
        if (status.registered && status.failure == GeneralAdvancedFeatureFailure::StorageError)
            infoText = L("settings.general.advancedFeatures.sessionOnly");
        if (status.registered && status.failure != GeneralAdvancedFeatureFailure::StorageError)
        {
            const std::wstring expiryDate =
                FormatEntitlementExpiryDate(status.validUntil);
            if (!expiryDate.empty())
            {
                infoText = L(
                    "settings.general.advancedFeatures.registeredUntil");
                const std::wstring_view marker = L"{0}";
                const auto position = infoText.find(marker);
                if (position != std::wstring::npos)
                    infoText.replace(position, marker.size(), expiryDate);
            }
        }
        advancedFeatureInfo.Text(infoText);
        advancedFeatureTooltip.Text(infoText);
        muxa::AutomationProperties::SetHelpText(advancedFeatureInfoButton, infoText);
        advancedFeatureInfoButton.Visibility(status.registered
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (!status.registered) advancedFeatureInfoFlyout.Hide();
        advancedFeatureUsage.Text(L(status.registered
            ? "settings.general.advancedFeatures.largeIconsUsage"
            : "settings.general.advancedFeatures.availableAfterUnlock"));
        advancedFeatureUsage.Visibility(status.bridgeAvailable
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        registerAdvancedFeaturesButton.Content(
            winrt::box_value(L(buttonKey)));
        muxa::AutomationProperties::SetName(
            registerAdvancedFeaturesButton, L(buttonKey));
        registerAdvancedFeaturesButton.Visibility(showButton
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        registerAdvancedFeaturesButton.IsEnabled(buttonEnabled);
        retryAdvancedFeaturesButton.Visibility(showRetry ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        retryAdvancedFeaturesButton.IsEnabled(showRetry && buttonEnabled);
        advancedFeatureUpdateButton.Visibility(showUpdateGuide ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        if (!showUpdateGuide) advancedFeatureUpdateFlyout.Hide();
        // Keep the notice compact when it has no action at all: an empty
        // action row would still contribute its bottom inset.
        advancedFeatureActions.Visibility(showRetry || showUpdateGuide
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        advancedFeatureNotice.Severity(severity);
        const std::wstring noticeMessage = L(noticeKey);
        advancedFeatureNoticeText.Text(noticeMessage);
        muxa::AutomationProperties::SetName(advancedFeatureNotice, noticeMessage);
        muxa::AutomationProperties::SetHelpText(advancedFeatureNotice, noticeMessage);
        advancedFeatureNotice.Visibility(showNotice
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
        advancedFeatureNotice.IsOpen(showNotice);
        const bool showErrorDetail = showNotice && !status.errorDetail.empty();
        if (advancedFeatureErrorDetail.Text() != winrt::hstring(status.errorDetail))
            advancedFeatureErrorExpander.IsExpanded(false);
        advancedFeatureErrorDetail.Text(status.errorDetail);
        advancedFeatureErrorExpander.Visibility(showErrorDetail
            ? mux::Visibility::Visible : mux::Visibility::Collapsed);
    }

    void ApplySnapshot(const SettingsSnapshot& snapshot)
    {
        if (closed) return;
        currentPage = snapshot.route.page;
        onboarding->ApplySnapshot(snapshot);
        quickOptions->Apply(snapshot.values.navigation, ResolveSurfaceTheme(snapshot.values.general.quickNavigationAppearance, snapshot.values.personalization, snapshot.values.general.quickNavTheme, true, &snapshot.values.general.globalQuickNavigationAppearance).contentTheme == 1);
        const bool newGeneration =
            !hasSnapshot || snapshot.generation != generation;
        const bool generalChanged = newGeneration ||
            snapshot.domainRevisions.general != generalRevision;
        const bool shortcutsChanged = generalChanged || snapshot.domainRevisions.navigation != navigationRevision ||
            snapshot.domainRevisions.dock != dockRevision;
        if (generation != snapshot.generation) dockStorageConfirmation.reset();
        generation = snapshot.generation;
        const bool wasUpdating = updatingControls;
        updatingControls = true;

        if (generalChanged)
        {
            PatchGeneral(snapshot.values.general);
            generalRevision = snapshot.domainRevisions.general;
        }
        dockStorageMigration = snapshot.desktopContentMigration;
        RefreshDockStorageMigration();
        if (newGeneration ||
            snapshot.domainRevisions.navigation != navigationRevision)
        {
            PatchNavigation(snapshot.values.navigation);
            navigationRevision = snapshot.domainRevisions.navigation;
        }
        if (newGeneration ||
            snapshot.domainRevisions.dock != dockRevision)
        {
            PatchDock(snapshot.values.dock);
            dockRevision = snapshot.domainRevisions.dock;
        }
        hasSnapshot = true;
        if (shortcutsChanged) UpdateDependentEnabledStates();
        if (generalChanged)
            RefreshStartupConflict();
        updatingControls = wasUpdating;
    }

    void CancelCaptures() noexcept
    {
        try
        {
            for (HotkeyRecorder* recorder : {
                     &quickNavigationHotkey,
                     &softwareDesktopHotkey,
                     &previousPageHotkey,
                     &nextPageHotkey,
                     &gridPreviewHotkey,
                     &desktopPassthroughHotkey,
                     &floatingDockHotkey})
            {
                recorder->CancelCapture();
            }
        }
        catch (...)
        {
        }
    }

    void Close() noexcept
    {
        if (closed) return;
        active = false;
        SetSteamRoomListening(false);
        CancelCaptures();
        closed = true;
        try
        {
            onboarding->Close();
            root.ActualThemeChanged(themeToken);
            autoStartToggle.Toggled(autoStartToken);
            autoStartPriorityCombo.SelectionChanged(autoStartPriorityToken);
            steamPresenceToggle.Toggled(steamPresenceToken);
            steamRoomToggle.Click(steamRoomToggleToken);
            steamRoomPrimary.Click(steamRoomPrimaryToken);
            steamRoomLeave.Click(steamRoomLeaveToken);
            thermalLifetime.reset();
            thermalCard.expander.Loaded(thermalLoaded);
            thermalTimer.Stop();
            thermalTimer.Tick(thermalTick);
            thermalCard.enable.Click(enableThermalToken);
            thermalCard.revoke.Click(disableThermalToken);
            windowSupportCard.enable.Click(enableWindowSupportToken);
            windowSupportCard.revoke.Click(disableWindowSupportToken);
            registerAdvancedFeaturesButton.Click(
                registerAdvancedFeaturesToken);
            retryAdvancedFeaturesButton.Click(retryAdvancedFeaturesToken);
            advancedFeatureInfoFlyout.Hide();
            advancedFeatureUpdateFlyout.Hide();
            enableSoftwareDesktopButton.Click(enableSoftwareDesktopToken);
            softwareDesktopToggle.Toggled(softwareDesktopToken);
            dockStorageToggle.Toggled(dockStorageToggleToken);
            storageWidgetsToggle.Toggled(storageWidgetsToggleToken);
            dockStorageBrowse.Click(dockStorageBrowseToken);
            dockStorageOpen.Click(dockStorageOpenToken);
            softwareDesktopHotkeyToggle.Toggled(softwareDesktopHotkeyToken);
            doubleClickHideToggle.Toggled(doubleClickHideToken);
            showDesktopOnWallpaperClickToggle.Toggled(showDesktopOnWallpaperClickToken);
            idleHideToggle.Toggled(idleHideToken);
            idleHideDelay.ValueChanged(idleHideDelayToken);
            idleHideAutoRestoreToggle.Toggled(idleHideAutoRestoreToken);
            idleHidePauseToggle.Toggled(idleHidePauseToken);
            languageCombo.SelectionChanged(languageSelectionToken);
            quickNavigationToggle.Toggled(quickNavigationToken);
            pageNavigationToggle.Toggled(pageNavigationToken);
            gridPreviewToggle.Toggled(gridPreviewToken);
            desktopPassthroughToggle.Toggled(desktopPassthroughToken);
            desktopPassthroughHoldAltToggle.Toggled(desktopPassthroughHoldAltToken);
            floatingDockToggle.Toggled(floatingDockToken);
        }
        catch (...)
        {
        }
        quickOptions->Close();
        quickNavigationHotkey.Close();
        softwareDesktopHotkey.Close();
        previousPageHotkey.Close();
        nextPageHotkey.Close();
        gridPreviewHotkey.Close();
        desktopPassthroughHotkey.Close();
        floatingDockHotkey.Close();
        actions = {};
        localize = {};
    }
};

GeneralPagePresenter::GeneralPagePresenter(
    LocalizeCallback localize,
    const mux::Style& cardStyle, const mux::Style& navigationCardStyle)
    : impl_(std::make_unique<Impl>(std::move(localize), cardStyle, navigationCardStyle))
{
}

GeneralPagePresenter::~GeneralPagePresenter()
{
    Close();
}

void GeneralPagePresenter::SetActions(GeneralPageActions actions)
{
    if (!impl_ || impl_->closed) return;
    impl_->onboarding->SetActions(actions.onboarding);
    impl_->actions = std::move(actions);
    impl_->RefreshLocalizedText();
    impl_->UpdateSteamRoom();
}

muxc::StackPanel GeneralPagePresenter::Root() const noexcept
{
    return impl_ ? impl_->root : nullptr;
}

muxc::StackPanel GeneralPagePresenter::DesktopBehaviorContent() const noexcept
{
    return impl_ ? impl_->desktopRoot : nullptr;
}

muxc::StackPanel GeneralPagePresenter::PageNavigationContent() const noexcept
{
    return impl_ ? impl_->pageNavigationRoot : nullptr;
}

muxc::StackPanel GeneralPagePresenter::DockShortcutContent() const noexcept
{
    return impl_ ? impl_->dockShortcutRoot : nullptr;
}

muxc::StackPanel GeneralPagePresenter::DesktopContentStorageContent() const noexcept
{
    return impl_->desktopContentStorageRoot;
}

void GeneralPagePresenter::ApplySnapshot(const SettingsSnapshot& snapshot)
{
    if (impl_) impl_->ApplySnapshot(snapshot);
}

void GeneralPagePresenter::ApplyContentMigration(const DesktopContentMigrationStatus& status)
{
    if (!impl_ || impl_->closed) return;
    impl_->dockStorageMigration = status;
    impl_->RefreshDockStorageMigration();
}

void GeneralPagePresenter::RefreshLocalizedText()
{
    if (impl_) impl_->RefreshLocalizedText();
}

void GeneralPagePresenter::RefreshRuntimeState() noexcept
{
    if (!impl_ || impl_->closed) return;
    try
    {
        impl_->RefreshStartupConflict();
        impl_->RefreshAdvancedFeatureStatus();
        impl_->UpdateSteamRoom();
    }
    catch (...)
    {
    }
}

void GeneralPagePresenter::RegisterFocusTargets(
    const FocusRegistrar& registrar) const
{
    if (!impl_ || !registrar) return;
    const auto registerAliases = [&registrar](
        const mux::FrameworkElement& element,
        std::initializer_list<std::string_view> ids) {
        for (const auto id : ids)
            registrar(std::string(id), element);
    };

    registerAliases(impl_->dockStorageToggle, {"desktopContentStorage.enabled"});
    registerAliases(impl_->storageWidgetsToggle, {"desktopContentStorage.widgets"});
    registerAliases(impl_->autoStartToggle,
        {"general.startup", "general.autoStart"});
    registerAliases(impl_->autoStartPriorityCombo, {"general.autoStartPriority"});
    registerAliases(impl_->steamPresenceToggle, {"general.steamRunningStatus"});
    registerAliases(impl_->steamRoomRow.root, {"general.steamRoom"});
    registerAliases(impl_->steamRoomToggle, {"general.steamRoom.toggle"});
    registerAliases(impl_->thermalCard.expander, {"general.thermal"});
    registerAliases(impl_->windowSupportCard.expander, {"general.windowSupport"});
    registerAliases(impl_->advancedFeatureExpander,
        {"general.advancedFeatures", "general.advancedFeatures.unlockRequired"});
    registerAliases(impl_->softwareDesktopToggle,
        {"desktop.softwareDesktop", "general.softwareDesktop"});
    registerAliases(impl_->softwareDesktopHotkeyToggle,
        {"desktop.softwareDesktopHotkey"});
    registerAliases(impl_->softwareDesktopHotkey.FocusTarget(),
        {"desktop.softwareDesktopHotkey.hotkey"});
    registerAliases(impl_->languageCombo, {"general.language"});
    impl_->quickOptions->Register(registrar);
    registerAliases(impl_->quickNavigationToggle,
        {"general.hotkeys", "general.quickNavigation",
            "general.quickNavigation.enabled"});
    registerAliases(impl_->quickNavigationHotkey.FocusTarget(),
        {"general.quickNavigation.hotkey"});
    registerAliases(impl_->pageNavigationToggle,
        {"general.navigation", "general.pageNavigation",
            "general.pageNavigation.enabled"});
    registerAliases(impl_->previousPageHotkey.FocusTarget(),
        {"general.pageNavigation.previous"});
    registerAliases(impl_->nextPageHotkey.FocusTarget(),
        {"general.pageNavigation.next"});
    registerAliases(impl_->gridPreviewToggle, {"pages.gridPreview"});
    registerAliases(impl_->desktopPassthroughToggle,
        {"desktop.passthrough", "general.desktopPassthrough",
            "general.desktopPassthrough.enabled"});
    registerAliases(impl_->desktopPassthroughHoldAltToggle, {"desktop.passthrough.holdAlt"});
    registerAliases(impl_->desktopPassthroughHotkey.FocusTarget(),
        {"desktop.passthrough.hotkey",
            "general.desktopPassthrough.hotkey"});
    registerAliases(impl_->floatingDockToggle,
        {"dock.floatingShortcutMode", "general.floatingDock",
            "general.floatingDock.enabled"});
    registerAliases(impl_->floatingDockHotkey.FocusTarget(),
        {"dock.floatingShortcutMode.hotkey",
            "general.floatingDock.hotkey"});
    registerAliases(impl_->doubleClickHideToggle,
        {"desktop.doubleClickHide", "general.doubleClickHide"});
    registerAliases(impl_->showDesktopOnWallpaperClickToggle, {"desktop.showDesktopOnWallpaperClick"});
    registerAliases(impl_->idleHideToggle, {"desktop.idleHide"});
    registerAliases(impl_->idleHideDelay, {"desktop.idleHide.delay"});
    registerAliases(impl_->idleHideAutoRestoreToggle, {"desktop.idleHide.autoRestore"});
    registerAliases(impl_->idleHidePauseToggle, {"desktop.idleHide.pauseWithWindows"});
}

mux::FrameworkElement GeneralPagePresenter::FocusTarget(std::string_view focusId,
    SettingsFocusPrerequisite* prerequisite, bool reveal) const noexcept
{
    if (prerequisite) *prerequisite = {};
    if (!impl_ || impl_->closed) return nullptr;
    if ((focusId == "desktop.idleHide.delay" || focusId == "desktop.idleHide.autoRestore" ||
         focusId == "desktop.idleHide.pauseWithWindows") &&
        !impl_->idleHideToggle.IsOn())
    {
        if (prerequisite)
            *prerequisite = {"settings.search.prerequisite.enable", std::wstring(impl_->idleHideRow.label.Text().c_str())};
        return impl_->idleHideToggle;
    }
    if (focusId == "general.thermal" || focusId == "general.windowSupport")
    {
        const auto& card = focusId == "general.thermal" ? impl_->thermalCard : impl_->windowSupportCard;
        if (reveal) card.expander.IsExpanded(true);
        return card.expander;
    }
    if (focusId == "general.steamRoom" || focusId == "general.steamRoom.toggle")
    {
        if (focusId == "general.steamRoom" && impl_->steamRoomCard.root.Visibility() == mux::Visibility::Visible)
        {
            return impl_->steamRoomRow.root;
        }
        if (impl_->steamRoomFeatureRow.Visibility() == mux::Visibility::Visible)
        {
            if (reveal) impl_->advancedFeatureExpander.IsExpanded(true);
            return impl_->steamRoomToggle;
        }
        return nullptr;
    }
    const auto hotkeyTarget = [prerequisite](const HotkeyRecorder& recorder,
        const muxc::ToggleSwitch& parent, std::wstring_view parentName)
        -> mux::FrameworkElement {
        if (recorder.Root().IsEnabled()) return recorder.FocusTarget();
        if (!parent.IsEnabled()) return nullptr;
        if (prerequisite)
            *prerequisite = {"settings.search.prerequisite.enable", std::wstring(parentName)};
        return parent;
    };
    if (focusId == "desktop.softwareDesktopHotkey.hotkey")
        return hotkeyTarget(impl_->softwareDesktopHotkey, impl_->softwareDesktopHotkeyToggle,
            impl_->softwareDesktopHotkeyToggleRow.label.Text().c_str());
    if (focusId == "general.quickNavigation.hotkey")
        return hotkeyTarget(impl_->quickNavigationHotkey, impl_->quickNavigationToggle,
            impl_->quickNavigationToggleRow.label.Text().c_str());
    if (focusId == "general.pageNavigation.previous")
        return hotkeyTarget(impl_->previousPageHotkey, impl_->pageNavigationToggle,
            impl_->pageNavigationToggleRow.label.Text().c_str());
    if (focusId == "general.pageNavigation.next")
        return hotkeyTarget(impl_->nextPageHotkey, impl_->pageNavigationToggle,
            impl_->pageNavigationToggleRow.label.Text().c_str());
    if (focusId == "desktop.passthrough.hotkey" ||
        focusId == "general.desktopPassthrough.hotkey")
        return hotkeyTarget(impl_->desktopPassthroughHotkey, impl_->desktopPassthroughToggle,
            impl_->desktopPassthroughToggleRow.label.Text().c_str());
    if (focusId == "dock.floatingShortcutMode.hotkey" ||
        focusId == "general.floatingDock.hotkey")
    {
        // The Dock presenter owns its main switch. Let the shell resolve that
        // earlier prerequisite instead of returning our disabled mode switch.
        if (!impl_->dockEnabled) return nullptr;
        return hotkeyTarget(impl_->floatingDockHotkey, impl_->floatingDockToggle,
            impl_->floatingDockToggleRow.label.Text().c_str());
    }
    if (focusId == "dock.floatingShortcutMode" || focusId == "general.floatingDock" ||
        focusId == "general.floatingDock.enabled")
        return impl_->dockEnabled ? impl_->floatingDockToggle.as<mux::FrameworkElement>() : nullptr;
    return impl_->quickOptions ? impl_->quickOptions->FocusTarget(focusId, reveal) : nullptr;
}

void GeneralPagePresenter::ApplyOnboardingStatus(const settings::HomeAboutStatusPatch& patch)
{
    if (impl_ && !impl_->closed) impl_->onboarding->ApplyStatusPatch(patch);
}

void GeneralPagePresenter::Activate(std::string_view focusId) noexcept
{
    if (!impl_ || impl_->closed) return;
    impl_->active = true;
    try
    {
        const bool general = impl_->currentPage == SettingsPage::General || impl_->currentPage == SettingsPage::Home;
        impl_->onboarding->Activate(general);
        if (general) impl_->onboarding->SelectRoute(focusId);
        // Recheck visible chords on entry even if the settings did not change.
        impl_->UpdateDependentEnabledStates();
        impl_->RefreshStartupConflict();
        impl_->RefreshAdvancedFeatureStatus();
        impl_->UpdateSteamRoom();
    }
    catch (...)
    {
    }
}

void GeneralPagePresenter::Deactivate() noexcept
{
    if (!impl_ || impl_->closed) return;
    impl_->active = false;
    impl_->thermalTimer.Stop();
    impl_->dockStorageConfirmation.reset();
    impl_->SetSteamRoomListening(false);
    impl_->onboarding->Activate(false);
    impl_->CancelCaptures();
    try
    {
        impl_->RefreshDockStorageMigration();
        impl_->advancedFeatureInfoFlyout.Hide();
        impl_->advancedFeatureUpdateFlyout.Hide();
    }
    catch (...)
    {
    }
}

bool GeneralPagePresenter::IsHotkeyCaptureActive() const noexcept
{
    if (!impl_ || impl_->closed || !impl_->active) return false;
    return impl_->quickNavigationHotkey.IsCapturing() ||
        impl_->softwareDesktopHotkey.IsCapturing() ||
        impl_->previousPageHotkey.IsCapturing() ||
        impl_->nextPageHotkey.IsCapturing() ||
        impl_->gridPreviewHotkey.IsCapturing() ||
        impl_->desktopPassthroughHotkey.IsCapturing() ||
        impl_->floatingDockHotkey.IsCapturing();
}

void GeneralPagePresenter::CaptureRegisteredHotkey(
    std::uint32_t modifiers,
    std::uint32_t virtualKey)
{
    if (!impl_ || impl_->closed || !impl_->active) return;
    for (HotkeyRecorder* recorder : {
             &impl_->quickNavigationHotkey,
             &impl_->softwareDesktopHotkey,
             &impl_->previousPageHotkey,
             &impl_->nextPageHotkey,
             &impl_->gridPreviewHotkey,
             &impl_->desktopPassthroughHotkey,
             &impl_->floatingDockHotkey})
    {
        if (recorder->IsCapturing())
        {
            recorder->CaptureRegisteredHotkey(modifiers, virtualKey);
            return;
        }
    }
}

void GeneralPagePresenter::Close() noexcept
{
    if (impl_) impl_->Close();
}

muxc::StackPanel GeneralPagePresenter::QuickNavigationContent() const noexcept
{
    return impl_ ? impl_->quickRoot : nullptr;
}

} // namespace snowdesktop::winui
